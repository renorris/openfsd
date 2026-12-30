/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 transport wire format. See packet.h and docs/protocol-v2-transport.md. */
#include "v2/packet.h"

#include <string.h>

/* ---- byte helpers ------------------------------------------------------------- */

static uint64_t get_be(const uint8_t *p, size_t n)
{
    uint64_t v = 0;
    size_t i;
    for (i = 0; i < n; i++)
        v = (v << 8) | p[i];
    return v;
}

static void put_be(uint8_t *p, uint64_t v, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        p[i] = (uint8_t)(v >> (8u * (n - 1u - i)));
}

/* ---- varints ------------------------------------------------------------------ */

size_t v2_varint_len(uint64_t v)
{
    if (v < 64u)
        return 1;
    if (v < 16384u)
        return 2;
    if (v < 1073741824u)
        return 4;
    if (v <= V2_VARINT_MAX)
        return 8;
    return 0;
}

void v2_reader_init(v2_reader *r, const uint8_t *p, size_t n)
{
    r->p = p;
    r->n = n;
    r->off = 0;
}

int v2_get_varint(v2_reader *r, uint64_t *v)
{
    size_t len;
    if (r->off >= r->n)
        return -1;
    len = (size_t)1 << (r->p[r->off] >> 6);
    if (r->n - r->off < len)
        return -1;
    *v = get_be(r->p + r->off, len) & (len == 8 ? V2_VARINT_MAX : (((uint64_t)1 << (8u * len - 2u)) - 1u));
    r->off += len;
    return 0;
}

static int get_u8(v2_reader *r, uint8_t *v)
{
    if (r->off >= r->n)
        return -1;
    *v = r->p[r->off++];
    return 0;
}

static int get_bytes(v2_reader *r, size_t len, const uint8_t **out)
{
    if (r->n - r->off < len)
        return -1;
    *out = r->p + r->off;
    r->off += len;
    return 0;
}

void v2_writer_init(v2_writer *w, uint8_t *p, size_t cap)
{
    w->p = p;
    w->cap = cap;
    w->len = 0;
    w->err = 0;
}

static uint8_t *reserve(v2_writer *w, size_t n)
{
    uint8_t *at;
    if (w->err || w->cap - w->len < n) {
        w->err = 1;
        return NULL;
    }
    at = w->p + w->len;
    w->len += n;
    return at;
}

void v2_put_varint(v2_writer *w, uint64_t v)
{
    size_t len = v2_varint_len(v);
    uint8_t *at;
    if (len == 0) {
        w->err = 1;
        return;
    }
    at = reserve(w, len);
    if (at == NULL)
        return;
    put_be(at, v, len);
    at[0] = (uint8_t)(at[0] | (len == 1 ? 0x00u : len == 2 ? 0x40u : len == 4 ? 0x80u : 0xC0u));
}

void v2_put_bytes(v2_writer *w, const void *p, size_t n)
{
    uint8_t *at = reserve(w, n);
    if (at != NULL && n)
        memcpy(at, p, n);
}

void v2_put_u8(v2_writer *w, unsigned v)
{
    uint8_t *at = reserve(w, 1);
    if (at != NULL)
        *at = (uint8_t)v;
}

/* ---- headers ------------------------------------------------------------------ */

int v2_peek_dcid(const uint8_t *p, size_t n, uint64_t *dcid)
{
    if (n < 1 || (p[0] & 0xC0u) == V2_FORM_UNKNOWN) /* that one names the other side's */
        return -1;
    if (p[0] & V2_FORM_LONG) {
        if (n < V2_LONG_HEADER_LEN)
            return -1;
        *dcid = get_be(p + 5, 8);
        return 0;
    }
    if ((p[0] & 0xC0u) != V2_FORM_SHORT || n < V2_SHORT_HEADER_MIN)
        return -1;
    *dcid = get_be(p + 1, 8);
    return 0;
}

int v2_parse_header(const uint8_t *p, size_t n, v2_header *h)
{
    v2_reader r;
    memset(h, 0, sizeof *h);
    if (n < 1)
        return -1;
    if ((p[0] & 0xC0u) == V2_FORM_SHORT) {
        unsigned pn_len;
        if (p[0] & 0x3Cu) /* reserved bits */
            return -1;
        pn_len = (p[0] & 0x03u) + 1u;
        h->type = V2_PKT_SHORT;
        h->pn_len = pn_len;
        h->header_len = 1u + V2_CID_LEN + pn_len;
        if (n < h->header_len + V2_TAG_LEN + 1u)
            return -1;
        h->dcid = get_be(p + 1, 8);
        h->pn_truncated = get_be(p + 1 + V2_CID_LEN, pn_len);
        return 0;
    }
    if (p[0] == V2_FORM_UNKNOWN) {
        if (n != V2_UNKNOWN_LEN)
            return -1;
        h->type = V2_PKT_UNKNOWN;
        h->dcid = get_be(p + 1, 8);
        return 0;
    }
    if (!(p[0] & V2_FORM_LONG) || (p[0] & 0x7Cu) || n < V2_LONG_HEADER_LEN)
        return -1;
    h->type = (v2_packet_type)(p[0] & 0x03u);
    h->version = (uint32_t)get_be(p + 1, 4);
    h->dcid = get_be(p + 5, 8);
    h->scid = get_be(p + 13, 8);
    v2_reader_init(&r, p, n);
    r.off = V2_LONG_HEADER_LEN;
    if (h->type == V2_PKT_VERSION) {
        uint8_t cnt;
        size_t i;
        const uint8_t *v;
        if (h->version != 0 || get_u8(&r, &cnt) != 0 || cnt == 0 || cnt > V2_MAX_VERSIONS ||
            get_bytes(&r, 4u * cnt, &v) != 0 || r.off != n)
            return -1;
        for (i = 0; i < cnt; i++)
            h->versions[i] = (uint32_t)get_be(v + 4 * i, 4);
        h->nversions = cnt;
        return 0;
    }
    if (h->version != V2_VERSION)
        return 0; /* caller answers with VERSION or drops */
    switch (h->type) {
    case V2_PKT_INITIAL: {
        uint8_t tl;
        const uint8_t *len2;
        if (n != V2_INITIAL_SIZE || get_u8(&r, &tl) != 0 || tl > V2_MAX_TOKEN ||
            get_bytes(&r, tl, &h->token) != 0 || get_bytes(&r, 2, &len2) != 0)
            return -1;
        h->token_len = tl;
        h->body_len = (size_t)get_be(len2, 2);
        if (get_bytes(&r, h->body_len, &h->body) != 0)
            return -1;
        /* The padding must be zero: the first byte is, and each is like the next. */
        if (r.off < n && (p[r.off] != 0 || memcmp(p + r.off, p + r.off + 1u, n - r.off - 1u) != 0))
            return -1;
        return 0;
    }
    case V2_PKT_RETRY: {
        uint8_t tl;
        if (get_u8(&r, &tl) != 0 || tl == 0 || tl > V2_MAX_TOKEN || get_bytes(&r, tl, &h->token) != 0 ||
            r.off != n)
            return -1;
        h->token_len = tl;
        return 0;
    }
    case V2_PKT_HANDSHAKE: {
        const uint8_t *len2;
        if (get_bytes(&r, 2, &len2) != 0)
            return -1;
        h->body_len = (size_t)get_be(len2, 2);
        if (h->body_len == 0 || get_bytes(&r, h->body_len, &h->body) != 0 || r.off != n)
            return -1;
        return 0;
    }
    default:
        return -1;
    }
}

size_t v2_write_unknown(uint8_t *out, size_t cap, uint64_t cid)
{
    if (cap < V2_UNKNOWN_LEN)
        return 0;
    out[0] = V2_FORM_UNKNOWN;
    put_be(out + 1, cid, 8);
    return V2_UNKNOWN_LEN;
}

static size_t write_long(uint8_t *out, size_t cap, v2_packet_type type, uint32_t version, uint64_t dcid,
                         uint64_t scid)
{
    if (cap < V2_LONG_HEADER_LEN)
        return 0;
    out[0] = (uint8_t)(V2_FORM_LONG | (unsigned)type);
    put_be(out + 1, version, 4);
    put_be(out + 5, dcid, 8);
    put_be(out + 13, scid, 8);
    return V2_LONG_HEADER_LEN;
}

size_t v2_write_initial(uint8_t *out, size_t cap, uint32_t version, uint64_t dcid, uint64_t scid,
                        const uint8_t *token, size_t token_len, const uint8_t *msg1, size_t msg1_len)
{
    size_t off;
    if (cap < V2_INITIAL_SIZE || token_len > V2_MAX_TOKEN ||
        V2_LONG_HEADER_LEN + 1u + token_len + 2u + msg1_len > V2_INITIAL_SIZE)
        return 0;
    off = write_long(out, cap, V2_PKT_INITIAL, version, dcid, scid);
    out[off++] = (uint8_t)token_len;
    if (token_len)
        memcpy(out + off, token, token_len);
    off += token_len;
    put_be(out + off, msg1_len, 2);
    off += 2;
    if (msg1_len)
        memcpy(out + off, msg1, msg1_len);
    off += msg1_len;
    memset(out + off, 0, V2_INITIAL_SIZE - off);
    return V2_INITIAL_SIZE;
}

size_t v2_write_retry(uint8_t *out, size_t cap, uint32_t version, uint64_t dcid, uint64_t scid,
                      const uint8_t *token, size_t token_len)
{
    size_t off;
    if (token_len == 0 || token_len > V2_MAX_TOKEN || cap < V2_LONG_HEADER_LEN + 1u + token_len)
        return 0;
    off = write_long(out, cap, V2_PKT_RETRY, version, dcid, scid);
    out[off++] = (uint8_t)token_len;
    memcpy(out + off, token, token_len);
    return off + token_len;
}

size_t v2_write_handshake(uint8_t *out, size_t cap, uint32_t version, uint64_t dcid, uint64_t scid,
                          const uint8_t *msg2, size_t msg2_len)
{
    size_t off;
    if (msg2_len == 0 || msg2_len > V2_MAX_PACKET - V2_LONG_HEADER_LEN - 2u ||
        cap < V2_LONG_HEADER_LEN + 2u + msg2_len)
        return 0;
    off = write_long(out, cap, V2_PKT_HANDSHAKE, version, dcid, scid);
    put_be(out + off, msg2_len, 2);
    memcpy(out + off + 2, msg2, msg2_len);
    return off + 2u + msg2_len;
}

size_t v2_write_version(uint8_t *out, size_t cap, uint64_t dcid, uint64_t scid, const uint32_t *versions,
                        size_t n)
{
    size_t off, i;
    if (n == 0 || n > V2_MAX_VERSIONS || cap < V2_LONG_HEADER_LEN + 1u + 4u * n)
        return 0;
    off = write_long(out, cap, V2_PKT_VERSION, 0, dcid, scid);
    out[off++] = (uint8_t)n;
    for (i = 0; i < n; i++, off += 4)
        put_be(out + off, versions[i], 4);
    return off;
}

size_t v2_write_short_header(uint8_t *out, size_t cap, uint64_t dcid, uint64_t pn, unsigned pn_len)
{
    if (pn_len < 1 || pn_len > 4 || cap < 1u + V2_CID_LEN + pn_len)
        return 0;
    out[0] = (uint8_t)(V2_FORM_SHORT | (pn_len - 1u));
    put_be(out + 1, dcid, 8);
    put_be(out + 1 + V2_CID_LEN, pn, pn_len); /* low pn_len bytes */
    return 1u + V2_CID_LEN + pn_len;
}

/* ---- packet numbers (the QUIC scheme, RFC 9000 appendix A) ------------------- */

unsigned v2_pn_len(uint64_t pn, uint64_t largest_acked)
{
    uint64_t unacked = largest_acked == UINT64_MAX ? pn + 1u : pn - largest_acked;
    /* Twice the distance must fit, so the receiver can place it. */
    if (pn < largest_acked && largest_acked != UINT64_MAX)
        return 4;
    if (unacked < 0x80u)
        return 1;
    if (unacked < 0x8000u)
        return 2;
    if (unacked < 0x800000u)
        return 3;
    return 4;
}

uint64_t v2_pn_decode(uint64_t largest_received, uint64_t truncated, unsigned pn_len)
{
    uint64_t expected = largest_received == UINT64_MAX ? 0 : largest_received + 1u;
    uint64_t win = (uint64_t)1 << (8u * pn_len), hwin = win / 2u, mask = win - 1u;
    uint64_t cand = (expected & ~mask) | (truncated & mask);
    if (cand + hwin <= expected && cand < ((uint64_t)1 << 62) - win)
        return cand + win;
    if (cand > expected + hwin && cand >= win)
        return cand - win;
    return cand;
}

/* ---- frames ------------------------------------------------------------------- */

int v2_frame_ack_eliciting(v2_frame_type t)
{
    return t != V2_FRAME_PADDING && t != V2_FRAME_ACK && t != V2_FRAME_TIME_RESPONSE && t != V2_FRAME_CLOSE &&
           t != V2_FRAME_VOICE;
}

static int get_len_bytes(v2_reader *r, size_t max, const uint8_t **out, size_t *len)
{
    uint64_t l;
    if (v2_get_varint(r, &l) != 0 || l > max || l > r->n - r->off)
        return -1;
    *len = (size_t)l;
    *out = r->p + r->off;
    r->off += (size_t)l;
    return 0;
}

static int parse_ack(v2_reader *r, v2_frame *f)
{
    uint64_t largest, delay, count, first, i;
    if (v2_get_varint(r, &largest) != 0 || v2_get_varint(r, &delay) != 0 || v2_get_varint(r, &count) != 0 ||
        v2_get_varint(r, &first) != 0)
        return -1;
    if (count + 1u > V2_MAX_ACK_RANGES || first > largest)
        return -1;
    f->ack_delay_us = delay << V2_ACK_DELAY_EXPONENT;
    if (delay > (V2_VARINT_MAX >> V2_ACK_DELAY_EXPONENT))
        return -1;
    f->ranges[0].largest = largest;
    f->ranges[0].smallest = largest - first;
    f->nranges = 1;
    for (i = 0; i < count; i++) {
        uint64_t gap, len, prev = f->ranges[f->nranges - 1].smallest, hi;
        if (v2_get_varint(r, &gap) != 0 || v2_get_varint(r, &len) != 0)
            return -1;
        /* next largest = prev smallest - gap - 2 */
        if (prev < gap + 2u)
            return -1;
        hi = prev - gap - 2u;
        if (len > hi)
            return -1;
        f->ranges[f->nranges].largest = hi;
        f->ranges[f->nranges].smallest = hi - len;
        f->nranges++;
    }
    return 0;
}

int v2_frame_next(v2_reader *r, v2_frame *f)
{
    uint8_t t;
    if (r->off >= r->n)
        return 0;
    f->type = (v2_frame_type)r->p[r->off];
    f->data = NULL;
    f->len = 0;
    if (get_u8(r, &t) != 0)
        return -1;
    switch (t) {
    case V2_FRAME_PADDING: {
        size_t start = r->off - 1u;
        while (r->off < r->n && r->p[r->off] == 0)
            r->off++;
        f->padding_len = r->off - start;
        return 1;
    }
    case V2_FRAME_PING:
        return 1;
    case V2_FRAME_ACK:
        return parse_ack(r, f) == 0 ? 1 : -1;
    case V2_FRAME_STREAM:
        if (v2_get_varint(r, &f->offset) != 0 || get_len_bytes(r, V2_MAX_PACKET, &f->data, &f->len) != 0 ||
            f->offset + f->len > V2_VARINT_MAX)
            return -1;
        return 1;
    case V2_FRAME_DATAGRAM:
    case V2_FRAME_VOICE:
        if (get_u8(r, &f->dgram_type) != 0 || get_len_bytes(r, V2_MAX_PACKET, &f->data, &f->len) != 0)
            return -1;
        return 1;
    case V2_FRAME_TIME_REQUEST:
        return v2_get_varint(r, &f->t1) == 0 ? 1 : -1;
    case V2_FRAME_TIME_RESPONSE:
        return v2_get_varint(r, &f->t1) == 0 && v2_get_varint(r, &f->t2) == 0 && v2_get_varint(r, &f->t3) == 0
                   ? 1
                   : -1;
    case V2_FRAME_CLOSE:
        if (v2_get_varint(r, &f->code) != 0 || get_len_bytes(r, V2_MAX_CLOSE_REASON, &f->data, &f->len) != 0)
            return -1;
        return 1;
    case V2_FRAME_RESUME_TOKEN:
        if (get_len_bytes(r, V2_MAX_RESUME_TOKEN, &f->data, &f->len) != 0 || f->len == 0)
            return -1;
        return 1;
    case V2_FRAME_PATH_CHALLENGE:
    case V2_FRAME_PATH_RESPONSE:
        if (get_bytes(r, V2_PATH_DATA_LEN, &f->data) != 0)
            return -1;
        f->len = V2_PATH_DATA_LEN;
        return 1;
    case V2_FRAME_ACK_FREQUENCY:
        if (v2_get_varint(r, &f->ack_seq) != 0 || v2_get_varint(r, &f->ack_threshold) != 0 ||
            f->ack_threshold == 0 || f->ack_threshold > V2_MAX_ACK_THRESHOLD)
            return -1;
        return 1;
    default:
        return -1;
    }
}

void v2_put_padding(v2_writer *w, size_t n)
{
    uint8_t *at = reserve(w, n);
    if (at != NULL && n)
        memset(at, 0, n);
}

void v2_put_ping(v2_writer *w) { v2_put_u8(w, V2_FRAME_PING); }

void v2_put_ack(v2_writer *w, const v2_range *ranges, size_t n, uint64_t ack_delay_us)
{
    size_t i;
    if (n == 0 || n > V2_MAX_ACK_RANGES || ranges[0].smallest > ranges[0].largest) {
        w->err = 1;
        return;
    }
    v2_put_u8(w, V2_FRAME_ACK);
    v2_put_varint(w, ranges[0].largest);
    v2_put_varint(w, ack_delay_us >> V2_ACK_DELAY_EXPONENT);
    v2_put_varint(w, n - 1u);
    v2_put_varint(w, ranges[0].largest - ranges[0].smallest);
    for (i = 1; i < n; i++) {
        if (ranges[i].smallest > ranges[i].largest || ranges[i].largest + 2u > ranges[i - 1].smallest) {
            w->err = 1;
            return;
        }
        v2_put_varint(w, ranges[i - 1].smallest - ranges[i].largest - 2u);
        v2_put_varint(w, ranges[i].largest - ranges[i].smallest);
    }
}

size_t v2_stream_overhead(uint64_t offset, size_t len)
{
    return 1u + v2_varint_len(offset) + v2_varint_len((uint64_t)len);
}

void v2_put_stream(v2_writer *w, uint64_t offset, const void *data, size_t len)
{
    v2_put_u8(w, V2_FRAME_STREAM);
    v2_put_varint(w, offset);
    v2_put_varint(w, (uint64_t)len);
    v2_put_bytes(w, data, len);
}

size_t v2_datagram_overhead(size_t len) { return 2u + v2_varint_len((uint64_t)len); }

static void put_typed(v2_writer *w, v2_frame_type frame, uint8_t type, size_t len)
{
    v2_put_u8(w, (unsigned)frame);
    v2_put_u8(w, type);
    v2_put_varint(w, (uint64_t)len);
}

void v2_put_datagram(v2_writer *w, uint8_t type, const void *body, size_t len)
{
    put_typed(w, V2_FRAME_DATAGRAM, type, len);
    v2_put_bytes(w, body, len);
}

void v2_put_voice_start(v2_writer *w, uint8_t type, size_t len) { put_typed(w, V2_FRAME_VOICE, type, len); }

void v2_put_voice(v2_writer *w, uint8_t type, const void *body, size_t len)
{
    v2_put_voice_start(w, type, len);
    v2_put_bytes(w, body, len);
}

void v2_put_time_request(v2_writer *w, uint64_t t1)
{
    v2_put_u8(w, V2_FRAME_TIME_REQUEST);
    v2_put_varint(w, t1);
}

void v2_put_time_response(v2_writer *w, uint64_t t1, uint64_t t2, uint64_t t3)
{
    v2_put_u8(w, V2_FRAME_TIME_RESPONSE);
    v2_put_varint(w, t1);
    v2_put_varint(w, t2);
    v2_put_varint(w, t3);
}

void v2_put_close(v2_writer *w, uint64_t code, const void *reason, size_t len)
{
    if (len > V2_MAX_CLOSE_REASON)
        len = V2_MAX_CLOSE_REASON;
    v2_put_u8(w, V2_FRAME_CLOSE);
    v2_put_varint(w, code);
    v2_put_varint(w, (uint64_t)len);
    v2_put_bytes(w, reason, len);
}

void v2_put_resume_token(v2_writer *w, const void *token, size_t len)
{
    if (len == 0 || len > V2_MAX_RESUME_TOKEN) {
        w->err = 1;
        return;
    }
    v2_put_u8(w, V2_FRAME_RESUME_TOKEN);
    v2_put_varint(w, (uint64_t)len);
    v2_put_bytes(w, token, len);
}

void v2_put_path(v2_writer *w, v2_frame_type type, const uint8_t data[V2_PATH_DATA_LEN])
{
    if (type != V2_FRAME_PATH_CHALLENGE && type != V2_FRAME_PATH_RESPONSE) {
        w->err = 1;
        return;
    }
    v2_put_u8(w, (unsigned)type);
    v2_put_bytes(w, data, V2_PATH_DATA_LEN);
}

void v2_put_ack_frequency(v2_writer *w, uint64_t seq, uint64_t threshold)
{
    if (threshold == 0 || threshold > V2_MAX_ACK_THRESHOLD) {
        w->err = 1;
        return;
    }
    v2_put_u8(w, V2_FRAME_ACK_FREQUENCY);
    v2_put_varint(w, seq);
    v2_put_varint(w, threshold);
}
