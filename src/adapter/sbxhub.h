/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox as the client's threads see it (adapter.h): the lists as they
 * were last published, the conversation, the numbers given out and the files
 * fetched. It is a part of the hub (hub.h): everything here is called with
 * the hub's mutex held, except what makes a snapshot, which is the library
 * thread's own until it is handed over. No I/O, bounded whatever a server
 * sends: sbxc (client/sweatbox.h) limits its lists, and texts are cut and
 * cleaned here. */
#ifndef OPENFSD_ADAPTER_SBXHUB_H
#define OPENFSD_ADAPTER_SBXHUB_H

#include <stddef.h>
#include <stdint.h>

#include "adapter/adapter.h"
#include "client/sweatbox.h"

#define SBXHUB_LINES 1000u     /* the newest kept */
#define SBXHUB_NUMBERS 64u     /* commands and files under way, and the newest that are done */
#define SBXHUB_TAKE 4u         /* fetched files waiting to be taken */
#define SBXHUB_UPLOADS 4u      /* at once */

/* One state of the lists. */
typedef struct {
    int state;
    v2_sbx_server server;
    uint32_t current;
    oa_sbx_session *sessions;
    oa_sbx_aircraft *ac;
    oa_sbx_file *files;
    size_t nsessions, nac, nfiles;
} sbxsnap;

/* From sbxc's view, or NULL (no memory). id: the session id the client knows
 * someone by. */
sbxsnap *sbxsnap_make(const sbxc_view *v, uint64_t (*id)(void *ud, uint64_t sid), void *ud);
void sbxsnap_free(sbxsnap *s);
void sbx_line_from(const sbxc_line *l, oa_sbx_line *out);

typedef struct sbxhub sbxhub;
sbxhub *sbxhub_new(void);
void sbxhub_free(sbxhub *x);

/* The new state of the lists; returns the one it replaces (free it without
 * the mutex). NULL: there is nothing any more. */
sbxsnap *sbxhub_view(sbxhub *x, sbxsnap *s);
/* Another login: its conversation starts empty, what was under way is refused. */
void sbxhub_forget(sbxhub *x);
/* Append a line (its seq is given here); its command ends with OK or ERROR. */
void sbxhub_line(sbxhub *x, const oa_sbx_line *l);
/* A number for a command (file 0) or a file (1 to the server, 2 from it), 0:
 * too many are under way. */
uint32_t sbxhub_number(sbxhub *x, int file, size_t bytes);
int sbxhub_running(const sbxhub *x, uint32_t cmd);     /* 1 command, 2 a file, 0 not (any more) */
void sbxhub_moved(sbxhub *x, uint32_t cmd, size_t done, size_t all);
/* The file fetched with that number (malloc'ed: it is the hub's from now on). */
void sbxhub_fetched(sbxhub *x, uint32_t cmd, char *data, size_t n);

void sbxhub_status(const sbxhub *x, oa_sbx_status *out);   /* all fields but size */
size_t sbxhub_sessions(const sbxhub *x, void *out, size_t item, size_t cap);
size_t sbxhub_aircraft(const sbxhub *x, void *out, size_t item, size_t cap);
size_t sbxhub_files(const sbxhub *x, void *out, size_t item, size_t cap);
size_t sbxhub_lines(const sbxhub *x, uint64_t after, void *out, size_t item, size_t cap);
void sbxhub_progress(const sbxhub *x, uint32_t cmd, oa_sbx_progress *out);
int sbxhub_take(sbxhub *x, uint32_t cmd, void *out, size_t cap, size_t *n);
const sbxsnap *sbxhub_now(const sbxhub *x);            /* NULL: nothing */

/* An array of the caller's structs, which are item bytes each, from ours. */
size_t sbx_copy_out(void *out, size_t item, size_t cap, const void *ours, size_t size, size_t n);

#endif
