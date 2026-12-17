/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* WebSocket (RFC 6455), server side: the handshake check and answer, and
 * framing. Pure: the connection is the caller's (http_upgrade_begin).
 *
 * A reader takes the client's bytes in any split, unmasks them, joins
 * fragmented messages and hands each message and control frame to a
 * callback. Every message is limited (max_message); frames from a client
 * must be masked; reserved bits and unknown opcodes are errors.
 */
#ifndef OPENFSD_HTTP_WS_H
#define OPENFSD_HTTP_WS_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "http/http.h"

enum { WS_CONT = 0, WS_TEXT = 1, WS_BINARY = 2, WS_CLOSE = 8, WS_PING = 9, WS_PONG = 10 };

/* Is r a WebSocket upgrade request (GET, Upgrade: websocket, Connection:
 * upgrade, version 13, a 16-byte key)? If so, write the 101 answer's
 * headers (Upgrade, Connection, Sec-WebSocket-Accept) to hdr (NUL-terminated)
 * and return 0; else -1. */
int ws_handshake(const http_req *r, char *hdr, size_t cap);
/* Sec-WebSocket-Accept for a key: base64(SHA-1(key + GUID)), 28 chars + NUL.
 * -1 if the key is not 16 bytes in base64. */
int ws_accept(slice key, char out[29]);

typedef struct {
    buf in;              /* unparsed bytes */
    buf msg;             /* a fragmented message so far */
    int msg_op;          /* its opcode, 0 if none */
    size_t max_message;
    int err;             /* sticky: protocol error (1002) or too big (1009) */
} ws_reader;

/* A message or control frame: op is WS_TEXT, WS_BINARY, WS_CLOSE, WS_PING or
 * WS_PONG. Return nonzero to stop (the reader is then left as it is: the
 * caller is closing). */
typedef int (*ws_on_frame)(void *ud, int op, const uint8_t *p, size_t n);

void ws_reader_init(ws_reader *r, size_t max_message);
void ws_reader_free(ws_reader *r);
/* Feed bytes. 0: fine (perhaps waiting for more); 1: the callback stopped;
 * -1: protocol error, r->err is the close code to send (1002 or 1009). */
int ws_read(ws_reader *r, const void *p, size_t n, ws_on_frame fn, void *ud);

/* Append one unmasked frame (FIN set). */
void ws_put(buf *b, int op, const void *p, size_t n);
/* A close frame with a status code and reason. */
void ws_put_close(buf *b, unsigned code, const char *reason);

#endif
