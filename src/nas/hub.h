/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* One SignalR hub connection over a WebSocket (server side), on the loop
 * thread: the upgrade, the hub handshake, framing, keep-alive pings and
 * the server's timeout, invocations in and calls out.
 *
 * The owner creates a hub from the upgrade request (nas_hub_accept), gets
 * its invocations through on_invoke and answers each one that has an id
 * (nas_hub_complete_*), and calls client methods with nas_hub_begin_call /
 * nas_hub_send. When the connection ends for any reason on_close runs once
 * and nas_hub_dead becomes true; the owner then frees it (nas_hub_free),
 * never from inside one of its own callbacks.
 */
#ifndef OPENFSD_NAS_HUB_H
#define OPENFSD_NAS_HUB_H

#include <stddef.h>

#include "core/buf.h"
#include "http/http.h"
#include "nas/signalr.h"

typedef struct nas_hub nas_hub;

typedef struct {
    void (*on_open)(void *ud, nas_hub *h);                      /* handshake done */
    void (*on_invoke)(void *ud, nas_hub *h, const sr_msg *m);   /* SR_INVOCATION */
    void (*on_close)(void *ud, nas_hub *h);
    void *ud;
    size_t max_message;       /* largest message from the client (default 1 MiB) */
    int ping_ms;              /* ping the client this often (default 10 s) */
    int timeout_ms;           /* close if the client sends nothing this long (default 60 s) */
} nas_hub_config;

/* Answer a WebSocket upgrade request and start the hub. NULL if r is not
 * a valid upgrade (r is still the caller's to answer, with 400). */
nas_hub *nas_hub_accept(http_req *r, const nas_hub_config *cfg);
void nas_hub_free(nas_hub *h);
int nas_hub_dead(const nas_hub *h);
int nas_hub_open(const nas_hub *h);             /* handshake done, not dead */
/* Pings and the timeout. Call about once a second. */
void nas_hub_tick(nas_hub *h, long long now_ms);
/* Send a Close message with an error (NULL: none) and end the connection. */
void nas_hub_close(nas_hub *h, const char *error);

void nas_hub_set_user(nas_hub *h, void *user);
void *nas_hub_user(const nas_hub *h);

/* Answers to an invocation with an id. */
/* Completions. An empty invocation id (a call that wants no result)
 * sends nothing. */
void nas_hub_complete_void(nas_hub *h, slice invocation_id);
void nas_hub_complete_error(nas_hub *h, slice invocation_id, const char *error);
/* A result: append one MessagePack value to the returned buf, then
 * nas_hub_send. */
buf *nas_hub_begin_result(nas_hub *h, slice invocation_id);
/* A call of a client method: append nargs values, then nas_hub_send. */
buf *nas_hub_begin_call(nas_hub *h, const char *target, uint32_t nargs);
void nas_hub_send(nas_hub *h);

typedef struct {
    unsigned long long msgs_in, msgs_out, bytes_out;
} nas_hub_stats;
void nas_hub_get_stats(const nas_hub *h, nas_hub_stats *out);

#endif
