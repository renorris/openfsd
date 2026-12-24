/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* oa_msg <-> v2 messages (docs/protocol-v2.md). Pure: no I/O; callsigns and
 * session ids are the caller's to translate. */
#ifndef OPENFSD_ADAPTER_CONVERT_H
#define OPENFSD_ADAPTER_CONVERT_H

#include <stddef.h>
#include <stdint.h>

#include "adapter/adapter.h"
#include "v2/msg.h"

/* Somebody a message to the network names: by id, or (id 0) by callsign. */
typedef struct {
    uint8_t used;
    uint64_t id;
    char name[V2_LABEL_MAX + 1];
} conv_ref;

/* Read *m (sent by the client; its size field says how much of it there is)
 * into *out, which borrows its strings. The session ids of *to and *target
 * are filled in later with conv_set_refs (until then a placeholder). 0, or
 * -1: not a message a client can send, or a field is not valid. */
int conv_out(const oa_msg *m, v2_msg *out, conv_ref *to, conv_ref *target);
void conv_set_refs(v2_msg *m, uint64_t to, uint64_t target);

typedef struct {
    void *ud;
    uint64_t (*id)(void *ud, uint64_t session);        /* v2 session -> the client's id */
    const char *(*name)(void *ud, uint64_t session);   /* the client's callsign for it, never NULL */
} conv_names;

typedef struct {
    oa_msg m;
    oa_plan plan;
    size_t used;
    char arena[2u * V2_MSG_MAX];
} conv_in_t;

/* A message from the network as the client sees it: c->m, valid until c is
 * used again. 1, or 0 if clients do not see this type. */
int conv_in(conv_in_t *c, const v2_msg *m, const conv_names *n);
/* Who a message from the network came from (0: the server, or none). */
uint64_t conv_sender(const v2_msg *m);

/* UTF-8 text without control characters, cut at a character within cap - 1
 * bytes; what is not UTF-8 becomes '?'. */
void conv_clean(char *dst, size_t cap, const char *src);

/* One allocation (free()) with a copy of m and everything it points to;
 * strings that were NULL are "". *bytes is its size. NULL: out of memory. */
oa_msg *conv_dup(const oa_msg *m, size_t *bytes);

#endif
