/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 transport wire format: packet headers, packet numbers, varints, frames.
 *
 * Pure: no I/O, no globals, no allocation, no crypto. Parsers never read past
 * the end of their input and return slices into it. Normative description:
 * docs/protocol-v2-transport.md.
 */
#ifndef OPENFSD_V2_PACKET_H
#define OPENFSD_V2_PACKET_H

#include <stddef.h>
#include <stdint.h>

#define V2_VERSION 0x00000001u /* the transport version this code speaks */
#define V2_MAX_PACKET 1200u     /* largest UDP payload sent or accepted */
#define V2_INITIAL_SIZE 1200u   /* every INITIAL is exactly this long */
#define V2_CID_LEN 8u
#define V2_LONG_HEADER_LEN 21u  /* form/type, version, DCID, SCID */
#define V2_SHORT_HEADER_MIN 10u /* form, DCID, 1-byte packet number */
#define V2_UNKNOWN_LEN 9u       /* an UNKNOWN packet: form, CID */
#define V2_TAG_LEN 16u
#define V2_MAX_TOKEN 64u          /* RETRY / INITIAL token */
#define V2_MAX_VERSIONS 16u       /* entries in a VERSION packet */
#define V2_MAX_ACK_RANGES 32u     /* ranges in one ACK frame */
#define V2_MAX_CLOSE_REASON 256u  /* bytes of reason text in CLOSE */
#define V2_MAX_RESUME_TOKEN 128u  /* bytes in a RESUME_TOKEN frame */
#define V2_PATH_DATA_LEN 8u
#define V2_VARINT_MAX ((uint64_t)0x3FFFFFFFFFFFFFFFull)
#define V2_ACK_DELAY_EXPONENT 3u  /* ACK delay on the wire is microseconds >> 3 */
#define V2_MAX_ACK_THRESHOLD 64u  /* largest threshold an ACK_FREQUENCY frame may request */

/* First byte. Long headers have bit 7 set and the type in the low bits;
 * short headers have 0b01 in the top two bits and the packet number length
 * minus one in the low two bits; bits 2..5 must be zero. UNKNOWN has a form of
 * its own, 0b11 with the rest zero: every version before it dropped that. */
#define V2_FORM_LONG 0x80u
#define V2_FORM_SHORT 0x40u
#define V2_FORM_UNKNOWN 0xC0u

typedef enum {
    V2_PKT_INITIAL = 0,
    V2_PKT_RETRY = 1,
    V2_PKT_HANDSHAKE = 2,
    V2_PKT_VERSION = 3,
    V2_PKT_SHORT = 16,
    V2_PKT_UNKNOWN = 17
} v2_packet_type;

typedef struct {
    v2_packet_type type;
    uint32_t version;   /* long headers; 0 in VERSION packets */
    uint64_t dcid;      /* destination connection ID (big-endian on the wire); UNKNOWN: the one that nobody
                           has here, as the packet that brought it had it */
    uint64_t scid;      /* long headers only */
    /* INITIAL and RETRY */
    const uint8_t *token;
    size_t token_len;
    /* INITIAL (Noise message 1) and HANDSHAKE (Noise message 2) */
    const uint8_t *body;
    size_t body_len;
    /* VERSION */
    uint32_t versions[V2_MAX_VERSIONS];
    size_t nversions;
    /* SHORT: header length (the AEAD associated data), packet number as sent */
    size_t header_len;
    unsigned pn_len;
    uint64_t pn_truncated;
} v2_header;

/* Destination connection ID of any well-formed-looking packet, for demux
 * before full parsing. 0 ok, -1 too short or unknown form. */
int v2_peek_dcid(const uint8_t *p, size_t n, uint64_t *dcid);
/* Parse the cleartext header. For SHORT packets the rest (ciphertext and
 * tag) starts at header_len and must be at least V2_TAG_LEN + 1 bytes.
 * 0 ok, -1 malformed. A long header with a version other than V2_VERSION
 * parses (type and CIDs set, nothing else) so callers can answer it; check
 * h->version. */
int v2_parse_header(const uint8_t *p, size_t n, v2_header *h);

/* Writers return the bytes written, or 0 if cap is too small or an argument
 * is out of range. */
size_t v2_write_initial(uint8_t *out, size_t cap, uint32_t version, uint64_t dcid, uint64_t scid,
                        const uint8_t *token, size_t token_len, const uint8_t *msg1, size_t msg1_len);
size_t v2_write_retry(uint8_t *out, size_t cap, uint32_t version, uint64_t dcid, uint64_t scid,
                      const uint8_t *token, size_t token_len);
size_t v2_write_handshake(uint8_t *out, size_t cap, uint32_t version, uint64_t dcid, uint64_t scid,
                          const uint8_t *msg2, size_t msg2_len);
size_t v2_write_version(uint8_t *out, size_t cap, uint64_t dcid, uint64_t scid, const uint32_t *versions,
                        size_t n);
size_t v2_write_short_header(uint8_t *out, size_t cap, uint64_t dcid, uint64_t pn, unsigned pn_len);
size_t v2_write_unknown(uint8_t *out, size_t cap, uint64_t cid);

/* Bytes needed to send pn when the peer has acknowledged up to largest_acked
 * (UINT64_MAX: nothing yet): 1, 2, 3 or 4. */
unsigned v2_pn_len(uint64_t pn, uint64_t largest_acked);
/* Full packet number from its truncated form, closest to largest_received + 1
 * (largest_received UINT64_MAX: nothing received yet). */
uint64_t v2_pn_decode(uint64_t largest_received, uint64_t truncated, unsigned pn_len);

/* ---- varints (2-bit length prefix: 1, 2, 4 or 8 bytes; max 2^62-1) ------- */

size_t v2_varint_len(uint64_t v); /* 0 if v > V2_VARINT_MAX */

typedef struct {
    const uint8_t *p;
    size_t n, off;
} v2_reader;

typedef struct {
    uint8_t *p;
    size_t cap, len;
    int err; /* sticky: set when a write did not fit or was out of range */
} v2_writer;

void v2_reader_init(v2_reader *r, const uint8_t *p, size_t n);
int v2_get_varint(v2_reader *r, uint64_t *v); /* 0 ok, -1 truncated */
void v2_writer_init(v2_writer *w, uint8_t *p, size_t cap);
void v2_put_varint(v2_writer *w, uint64_t v);
void v2_put_bytes(v2_writer *w, const void *p, size_t n);
void v2_put_u8(v2_writer *w, unsigned v);

/* ---- frames (inside the AEAD-protected payload of SHORT packets) -------- */

typedef enum {
    V2_FRAME_PADDING = 0x00,
    V2_FRAME_PING = 0x01,
    V2_FRAME_ACK = 0x02,
    V2_FRAME_STREAM = 0x03,
    V2_FRAME_DATAGRAM = 0x04,
    V2_FRAME_TIME_REQUEST = 0x05,
    V2_FRAME_TIME_RESPONSE = 0x06,
    V2_FRAME_CLOSE = 0x07,
    V2_FRAME_RESUME_TOKEN = 0x08,
    V2_FRAME_PATH_CHALLENGE = 0x09,
    V2_FRAME_PATH_RESPONSE = 0x0a,
    V2_FRAME_ACK_FREQUENCY = 0x0b,
    V2_FRAME_VOICE = 0x0c /* only to a peer that announced V2_CAP_VOICE: others close the connection */
} v2_frame_type;

typedef struct {
    uint64_t largest, smallest; /* inclusive */
} v2_range;

typedef struct {
    v2_frame_type type;
    /* PADDING: run length */
    size_t padding_len;
    /* ACK: ranges in descending order, delay in microseconds */
    uint64_t ack_delay_us;
    size_t nranges;
    v2_range ranges[V2_MAX_ACK_RANGES];
    /* STREAM */
    uint64_t offset;
    /* DATAGRAM, VOICE */
    uint8_t dgram_type;
    /* STREAM data, DATAGRAM and VOICE body, CLOSE reason, RESUME_TOKEN, PATH_* data */
    const uint8_t *data;
    size_t len;
    /* TIME_REQUEST (t1) and TIME_RESPONSE (t1, t2, t3) */
    uint64_t t1, t2, t3;
    /* CLOSE */
    uint64_t code;
    /* ACK_FREQUENCY: request sequence number, ack-eliciting threshold (1..V2_MAX_ACK_THRESHOLD) */
    uint64_t ack_seq, ack_threshold;
} v2_frame;

/* Next frame from r. 1 = frame decoded, 0 = end of input, -1 = malformed
 * (unknown type, truncated, out-of-range field). */
int v2_frame_next(v2_reader *r, v2_frame *f);
/* 1 if receiving this frame type obliges the receiver to acknowledge. */
int v2_frame_ack_eliciting(v2_frame_type t);

void v2_put_padding(v2_writer *w, size_t n);
void v2_put_ping(v2_writer *w);
/* ranges: descending, non-overlapping, at least one; at most V2_MAX_ACK_RANGES. */
void v2_put_ack(v2_writer *w, const v2_range *ranges, size_t n, uint64_t ack_delay_us);
void v2_put_stream(v2_writer *w, uint64_t offset, const void *data, size_t len);
/* Bytes a STREAM frame header takes for this offset and length. */
size_t v2_stream_overhead(uint64_t offset, size_t len);
void v2_put_datagram(v2_writer *w, uint8_t type, const void *body, size_t len);
size_t v2_datagram_overhead(size_t len); /* of a VOICE frame too */
void v2_put_voice(v2_writer *w, uint8_t type, const void *body, size_t len);
/* The frame up to its body of len bytes, which the caller puts behind it. */
void v2_put_voice_start(v2_writer *w, uint8_t type, size_t len);
void v2_put_time_request(v2_writer *w, uint64_t t1);
void v2_put_time_response(v2_writer *w, uint64_t t1, uint64_t t2, uint64_t t3);
void v2_put_close(v2_writer *w, uint64_t code, const void *reason, size_t len);
void v2_put_resume_token(v2_writer *w, const void *token, size_t len);
void v2_put_path(v2_writer *w, v2_frame_type type, const uint8_t data[V2_PATH_DATA_LEN]);
/* threshold 1..V2_MAX_ACK_THRESHOLD (anything else sets w->err). */
void v2_put_ack_frequency(v2_writer *w, uint64_t seq, uint64_t threshold);

#endif
