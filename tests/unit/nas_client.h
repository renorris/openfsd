/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A SignalR (MessagePack) client for tests: plays the ATC client against
 * the nas hub over a real loopback socket, running the server's loop
 * through a pump callback while it waits. */
#ifndef OPENFSD_TEST_NAS_CLIENT_H
#define OPENFSD_TEST_NAS_CLIENT_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/msgpack.h"
#include "net/sock.h"

#define NC_MAX_CALLS 512

typedef struct {
    char target[64];
    buf args;           /* the arguments array, encoded */
    int taken;
} nc_call;

typedef struct {
    void (*pump)(void *ud, int ms); /* run the server for up to ms */
    void *pump_ud;
    int port;
    sock_t s;
    buf in;             /* raw bytes from the server */
    buf msg;            /* SignalR bytes after the handshake */
    int handshaken;
    int closed;
    unsigned next_id;
    /* the last completion */
    unsigned done_id;
    int done_kind;      /* 1 error, 2 void, 3 value */
    buf done_value;
    char done_error[512];
    nc_call calls[NC_MAX_CALLS];
    size_t ncalls;
    char conn_id[128];
    int split;          /* send each invocation as two WebSocket messages */
} nc;

/* HTTP request on a fresh connection; the whole response (head and body)
 * in out. 0 or -1. */
int nc_http(nc *c, const char *method, const char *path, const char *headers, const char *body, buf *out);
/* Negotiate, upgrade and hub handshake at path ("/hub"), token: the bearer
 * token (NULL: none). 0 or -1. */
int nc_connect(nc *c, const char *path, const char *token);
void nc_close(nc *c);
/* Invoke target with nargs encoded values in args (may be NULL when 0) and
 * wait for the completion: 1 error (text in done_error), 2 void, 3 value
 * (in done_value), -1 timeout or closed. */
int nc_invoke(nc *c, const char *target, const buf *args, uint32_t nargs, int ms);
/* Wait for a server call of target not yet taken; its args, or NULL. */
nc_call *nc_wait(nc *c, const char *target, int ms);
/* Count calls of target received so far (taken or not). */
size_t nc_count(const nc *c, const char *target);
/* Drop every received call. */
void nc_clear(nc *c);
/* Read what has arrived, without running the pump. */
void nc_read(nc *c);
/* Run the pump and read for ms. */
void nc_spin(nc *c, int ms);

#endif
