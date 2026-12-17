/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The SignalR hub protocol, MessagePack encoding, server side: the
 * handshake, the length-prefixed framing and the hub messages
 * (invocation, completion, ping, close).
 *
 * Enums are member names (strings) in this encoding: SignalR's resolver
 * puts DynamicEnumAsStringResolver first. Pure: no I/O, no allocation
 * beyond the caller's bufs.
 *
 * Framing: every message is a VarInt length (7 bits a byte, least
 * significant group first, at most 5 bytes) and a MessagePack array whose
 * first element is the message type. One WebSocket message may carry
 * several. The handshake before them is JSON ending in 0x1E.
 */
#ifndef OPENFSD_NAS_SIGNALR_H
#define OPENFSD_NAS_SIGNALR_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/msgpack.h"
#include "core/slice.h"

enum {
    SR_INVOCATION = 1,
    SR_STREAM_ITEM = 2,
    SR_COMPLETION = 3,
    SR_STREAM_INVOCATION = 4,
    SR_CANCEL_INVOCATION = 5,
    SR_PING = 6,
    SR_CLOSE = 7
};

#define SR_RS 0x1e

/* The client's handshake request: "{"protocol":"messagepack","version":N}"
 * followed by 0x1E; versions 1 and 2 are accepted (2 adds only Ack and
 * Sequence messages for stateful reconnect, which this server never
 * offers, so the encoding is the same). Returns the bytes it took (through the separator), 0
 * if the separator has not arrived, or -1 if it is malformed or asks for
 * another protocol (answer with sr_put_handshake_error, then close). */
long sr_handshake_parse(const uint8_t *p, size_t n);
/* The answers: "{}" 0x1E, or an error object 0x1E. */
void sr_put_handshake_ok(buf *b);
void sr_put_handshake_error(buf *b, const char *msg);

/* The next framed message in p..n (max: the largest message accepted):
 * the bytes taken (prefix + payload), 0 if it is incomplete, -1 if the
 * prefix is malformed or the message is too large. */
long sr_frame_next(const uint8_t *p, size_t n, size_t max, slice *payload);

/* A message from the client. Strings point into the payload. */
typedef struct {
    int type;               /* SR_* */
    int has_id;             /* the invocation id was not nil (a result is expected) */
    slice invocation_id;
    slice target;           /* SR_INVOCATION, SR_STREAM_INVOCATION */
    slice args;             /* the encoded arguments array, as is */
    uint32_t nargs;
    slice error;            /* SR_CLOSE, SR_COMPLETION kind 1 */
} sr_msg;

/* Parse one message payload. Unknown message types parse (type set, the
 * rest empty) so the caller can ignore them. 0 or -1 (malformed). */
int sr_parse(slice payload, sr_msg *m);

/* ---- writing ----
 *
 * Each writer appends one framed message to out. The ones that take a
 * value (results, arguments) work in two steps: sr_begin_* starts the
 * payload in scratch, the caller appends the MessagePack value(s), and
 * sr_end frames scratch into out. */
void sr_put_ping(buf *out);
void sr_put_close(buf *out, const char *error, int allow_reconnect);
void sr_put_completion_void(buf *out, slice invocation_id);
void sr_put_completion_error(buf *out, slice invocation_id, const char *error);
/* Then append exactly one value: the result. */
void sr_begin_completion(buf *scratch, slice invocation_id);
/* A non-blocking invocation of a client method (no invocation id); then
 * append exactly nargs values. */
void sr_begin_invocation(buf *scratch, const char *target, uint32_t nargs);
void sr_end(buf *out, const buf *scratch);

#endif
