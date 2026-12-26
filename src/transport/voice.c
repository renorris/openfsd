/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Voice packets: one VOICE frame each, built, encrypted and sent at once
 * (transport.h, "voice"). The only writer of the frame.
 *
 * A server passes one frame on to thousands of listeners every 20 ms, so
 * the cost per listener is what counts here. Building goes over the
 * listeners in passes of a batch: first every connection's checks, packet
 * number, header and frame, into one buffer; then the encryption of the whole
 * batch together; then the socket gets the batch. The first pass reads and
 * writes two cache lines of each connection, fetched a few listeners ahead.
 *
 * What those lines cannot hold is kept small instead of kept elsewhere: which
 * voice packets are under way is a bitmap over the last 128 packet numbers,
 * without a record per packet, and send times are noted only when an ACK may
 * need them. */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "crypto/aead.h"
#include "transport/internal.h"
#include "v2/msg.h" /* V2_CAP_VOICE */

/* Compile-time checks of the layout described in internal.h. */
typedef char voice_line_1[offsetof(tp_conn, addr) == TP_LINE ? 1 : -1];
typedef char voice_line_2[offsetof(tp_conn, cc) + offsetof(tp_cc, budget_rate) == 2u * TP_LINE ? 1 : -1];

#if defined(__GNUC__) || defined(__clang__)
#define PREFETCH(p) __builtin_prefetch((p), 1)
#else
#define PREFETCH(p) ((void)(p))
#endif
#define AHEAD 8u /* listeners */

/* Room in a batch: a usual packet is under 200 bytes, and the largest
 * always fits. */
#define BATCH_BYTES (TP_VOICE_BATCH * 256u)

struct tp_voice_batch {
    uint64_t budget;    /* the endpoint's budget_bytes_per_s, so that nobody looks there */
    int64_t budget_cap;
    uint64_t now;       /* the latest */
    size_t n, used;
    size_t sealed;      /* packets encrypted already */
    uint64_t packets, bytes; /* since the last tp_voice_settle */
    aead_job job[TP_VOICE_BATCH];
    tp_voice_packet pkt[TP_VOICE_BATCH];
    uint8_t buf[BATCH_BYTES];
};

/* ---- on and off ------------------------------------------------------------------- */

static unsigned bits(uint64_t w)
{
    unsigned n = 0;
    for (; w; w &= w - 1u)
        n++;
    return n;
}

uint64_t voice_sent(const tp_conn *c)
{
    return c->st_v_acked + c->st_v_lost + c->st_v_unknown + bits(c->v_out[0]) + bits(c->v_out[1]);
}

static void fold_bytes(tp_conn *c)
{
    c->st_bytes_sent += c->v_bytes;
    c->v_bytes = 0;
}

void voice_off(tp_conn *c)
{
    if (c->voice == NULL)
        return;
    fold_bytes(c);
    c->st_v_unknown += bits(c->v_out[0]) + bits(c->v_out[1]);
    c->v_out[0] = c->v_out[1] = 0;
    c->voice_on = 0;
    c->cc.reserve = 0;
    free(c->voice);
    c->voice = NULL;
}

int tp_conn_set_caps(tp_conn *c, uint64_t ours, uint64_t theirs)
{
    if (c == NULL || c->state != CS_ESTABLISHED)
        return 0;
    if (!(ours & theirs & V2_CAP_VOICE) || c->ep->cfg.on_voice == NULL) {
        voice_off(c);
        return 0;
    }
    if (c->voice == NULL) {
        unsigned i;
        c->voice = calloc(1, sizeof *c->voice);
        if (c->voice == NULL)
            return 0;
        for (i = 0; i < TP_VOICE_TIMES; i++)
            c->voice->sent[i].pn = UINT64_MAX;
        c->voice_on = 1;
        c->cc.reserve = TP_VOICE_RESERVE;
    }
    return 1;
}

void tp_conn_set_budget(tp_conn *c, uint64_t bytes_per_s)
{
    if (c == NULL)
        return;
    c->cc.budget_rate = bytes_per_s;
    c->own_budget = 1;
}

int tp_conn_can_voice(const tp_conn *c) { return c != NULL && c->voice_on && c->state == CS_ESTABLISHED; }

/* ---- acknowledgments --------------------------------------------------------------- */

uint64_t voice_on_ack(tp_conn *c, const v2_frame *f, int *newly)
{
    tp_voice *v = c->voice;
    uint64_t largest = f->ranges[0].largest, low = f->ranges[f->nranges - 1u].smallest, at = 0;
    uint64_t pn = c->next_pn > TP_VOICE_WINDOW ? c->next_pn - TP_VOICE_WINDOW : 0;
    size_t r = f->nranges - 1u; /* ranges run from the newest down, packet numbers here upwards */
    fold_bytes(c);
    for (; pn <= largest && pn < c->next_pn; pn++) {
        uint64_t *w = &c->v_out[(pn >> 6) & 1u], bit = (uint64_t)1 << (pn & 63u);
        if (*w == 0) {
            pn |= 63u; /* none in this word (the window is two of them, not aligned to it) */
            continue;
        }
        if (!(*w & bit))
            continue;
        while (r > 0 && f->ranges[r].largest < pn)
            r--;
        if (pn >= f->ranges[r].smallest) {
            c->st_v_acked++;
            if (pn == largest && v->sent[pn % TP_VOICE_TIMES].pn == pn)
                at = v->sent[pn % TP_VOICE_TIMES].at;
            if (pn == v->ping_pn)
                *newly = 1;
        } else if (pn < low) {
            c->st_v_unknown++; /* the peer lists only its newest ranges */
        } else if (largest - pn >= 3u) {
            /* Lost, by the rule for reordering (RFC 9002, 6.1.1) alone: the
             * number is only for the count, so there is no timer, and the
             * last two before `largest` wait for the next ACK. */
            c->st_v_lost++;
        } else {
            continue;
        }
        *w &= ~bit;
    }
    return at;
}

/* ---- building ------------------------------------------------------------------------ */

/* The frame as everybody gets it, except for the listener's head. */
typedef struct {
    uint8_t type;
    const uint8_t *tail;
    size_t tail_len;
    /* what stands before the head, for bodies of body_len bytes */
    uint8_t pre[8];
    size_t pre_len, body_len;
} vframe;

static void frame_for(vframe *fr, size_t body_len)
{
    v2_writer w;
    v2_writer_init(&w, fr->pre, sizeof fr->pre);
    v2_put_voice_start(&w, fr->type, body_len);
    fr->pre_len = w.len;
    fr->body_len = body_len;
}

/* What few packets have: a PING, an ACK, an address not yet validated.
 * Writes PING and ACK at out + *len. 0, or -1: the address may not have a
 * packet of this size now. */
static int extras(tp_conn *c, uint64_t now, uint8_t *out, size_t *len, size_t frame, int ping)
{
    size_t max = V2_MAX_PACKET - V2_TAG_LEN;
    v2_writer w;
    frame += ping ? 1u : 0u;
    if (c->path_validating) {
        /* Unvalidated address: at most 3x what it sent us, and not all of that. */
        uint64_t spent = c->path_tx + TP_VOICE_PATH_KEEP;
        uint64_t allow = 3u * c->path_rx > spent ? 3u * c->path_rx - spent : 0;
        if (allow < *len + frame + V2_TAG_LEN) {
            c->st_v_path++;
            return -1;
        }
        if (allow < V2_MAX_PACKET)
            max = (size_t)allow - V2_TAG_LEN;
    }
    v2_writer_init(&w, out + *len, max - *len - frame);
    /* An ACK that is owed comes along if there is room, unless a
     * TIME_RESPONSE waits to go with it. */
    if (c->ack_pending && c->rx_pns.n && !c->time_resp_pending && conn_put_owed_ack(c, now, &w)) {
        c->ack_pending = 0;
        c->ack_immediate = 0;
        c->unacked_eliciting = 0;
    }
    if (ping) {
        w.cap++;
        v2_put_ping(&w);
        c->voice->ping_pn = c->next_pn;
        c->last_eliciting_sent = now;
        /* It is not counted in eliciting_in_flight: if it is lost there is
         * nothing to probe for, the next comes in half a second. */
        if (!c->initiator)
            c->last_tx = now; /* a server's keepalive; see keepalive_due */
    }
    *len += w.len;
    return 0;
}

/* The packet in plain text into out (V2_MAX_PACKET bytes of room). Returns
 * its length without the tag, 0 if it was dropped; *hdr_len of it are
 * header.
 *
 * It never makes one of the connection's timers due earlier. Some would be
 * due later, or no more: they go off as they were set and find nothing to
 * do. So nobody has to tell the endpoint about a voice packet. */
static inline size_t build(tp_conn *c, uint64_t now, uint64_t budget, int64_t budget_cap, const vframe *fr,
                           const uint8_t *head, size_t head_len, uint8_t *out, size_t *hdr_len)
{
    uint64_t pn = c->next_pn, bit = (uint64_t)1 << (pn & 63u), *w = &c->v_out[(pn >> 6) & 1u];
    size_t n;
    int ping;
    if (c->own_budget) {
        budget = c->cc.budget_rate;
        budget_cap = cc_budget_cap(budget);
    }
    if (budget) {
        cc_budget_refill(&c->cc, now, budget, budget_cap);
        if (c->cc.budget_tokens < 0) {
            c->st_v_budget++;
            return 0;
        }
    }
    n = *hdr_len = v2_write_short_header(out, V2_MAX_PACKET, c->remote_cid, pn, v2_pn_len(pn, c->largest_acked));
    /* Ask for an ACK now and then if nothing else did. */
    ping = now >= c->last_eliciting_sent + TP_VOICE_PING_MIN_US + c->remote_cid % TP_VOICE_PING_SPREAD * 1000u;
    if (ping | c->ack_pending | c->path_validating) {
        if (extras(c, now, out, &n, fr->pre_len + fr->body_len, ping) != 0)
            return 0;
    }
    memcpy(out + n, fr->pre, fr->pre_len);
    n += fr->pre_len;
    if (head_len)
        memcpy(out + n, head, head_len);
    n += head_len;
    if (fr->tail_len)
        memcpy(out + n, fr->tail, fr->tail_len);
    n += fr->tail_len;

    if (*w & bit)
        c->st_v_unknown++; /* the one 128 before: nobody will say what became of it */
    *w |= bit;
    if (now - c->last_eliciting_sent < TP_VOICE_TIMED_US) {
        c->voice->sent[pn % TP_VOICE_TIMES].pn = pn;
        c->voice->sent[pn % TP_VOICE_TIMES].at = now;
    }
    if (c->path_validating)
        c->path_tx += n + V2_TAG_LEN;
    if (budget)
        c->cc.budget_tokens -= (int64_t)(n + V2_TAG_LEN);
    c->v_bytes += (uint32_t)(n + V2_TAG_LEN);
    c->next_pn = pn + 1u;
    return n;
}

/* ---- one connection --------------------------------------------------------------------- */

size_t tp_conn_voice(tp_conn *c, uint64_t now, uint8_t type, const void *body, size_t len, uint8_t *out,
                     size_t cap, tp_addr *to)
{
    vframe fr;
    size_t hdr_len, n;
    uint64_t budget, pn;
    if (c == NULL)
        return 0;
    if (!tp_conn_can_voice(c) || len > TP_MAX_VOICE || cap < V2_MAX_PACKET) {
        c->st_v_refused++;
        return 0;
    }
    ep_clock(c->ep, now);
    budget = c->ep->cfg.budget_bytes_per_s;
    fr.type = type;
    fr.tail = body;
    fr.tail_len = len;
    frame_for(&fr, len);
    pn = c->next_pn;
    n = build(c, now, budget, cc_budget_cap(budget), &fr, NULL, 0, out, &hdr_len);
    if (n == 0)
        return 0;
    aead_seal(c->tx_key, pn, out, hdr_len, out + hdr_len, n - hdr_len, out + hdr_len, out + n);
    n += V2_TAG_LEN;
    c->ep->st.tx_packets++;
    c->ep->st.tx_bytes += n;
    *to = c->addr;
    return n;
}

/* ---- many connections ----------------------------------------------------------------------- */

tp_voice_batch *tp_voice_batch_new(const tp_endpoint *ep)
{
    tp_voice_batch *b = malloc(sizeof *b);
    if (b == NULL)
        return NULL;
    b->budget = ep->cfg.budget_bytes_per_s;
    b->budget_cap = cc_budget_cap(b->budget);
    b->now = 0;
    b->n = b->used = b->sealed = 0;
    b->packets = b->bytes = 0;
    return b;
}

void tp_voice_batch_free(tp_voice_batch *b) { free(b); }

static inline void fetch(const tp_conn *c)
{
    if (c == NULL)
        return;
    PREFETCH(c);
    PREFETCH(&c->addr);
}

size_t tp_voice_add(tp_voice_batch *b, uint64_t now, uint8_t type, const tp_voice_to *to, size_t n,
                    const void *tail, size_t tail_len)
{
    vframe fr;
    size_t i;
    if (now > b->now)
        b->now = now;
    fr.type = type;
    fr.tail = tail;
    fr.tail_len = tail_len;
    fr.body_len = SIZE_MAX;
    for (i = 0; i < n && i < AHEAD; i++)
        fetch(to[i].conn);
    for (i = 0; i < n; i++) {
        tp_conn *c = to[i].conn;
        size_t head_len = to[i].head_len, hdr_len, len;
        uint8_t *out = b->buf + b->used;
        aead_job *j = &b->job[b->n];
        tp_voice_packet *p = &b->pkt[b->n];
        if (b->n == TP_VOICE_BATCH || sizeof b->buf - b->used < V2_MAX_PACKET)
            break;
        if (n - i > AHEAD)
            fetch(to[i + AHEAD].conn);
        if (c == NULL)
            continue;
        if (!tp_conn_can_voice(c) || head_len > TP_VOICE_HEAD_MAX || tail_len > TP_MAX_VOICE - head_len) {
            c->st_v_refused++;
            continue;
        }
        if (head_len + tail_len != fr.body_len)
            frame_for(&fr, head_len + tail_len);
        j->n = c->next_pn;
        len = build(c, now, b->budget, b->budget_cap, &fr, to[i].head, head_len, out, &hdr_len);
        if (len == 0)
            continue;
        j->key = c->tx_key;
        j->ad = out;
        j->ad_len = hdr_len;
        j->pt = j->ct = out + hdr_len;
        j->len = len - hdr_len;
        j->tag = out + len;
        p->data = out;
        p->len = len + V2_TAG_LEN;
        p->to = c->addr;
        b->bytes += p->len;
        b->used += p->len;
        b->n++;
    }
    return i;
}

void tp_voice_seal(tp_voice_batch *b)
{
    aead_seal_many(b->job + b->sealed, b->n - b->sealed);
    b->sealed = b->n;
}

size_t tp_voice_packets(const tp_voice_batch *b, const tp_voice_packet **p)
{
    *p = b->pkt;
    return b->sealed; /* never one in plain text */
}

void tp_voice_clear(tp_voice_batch *b)
{
    b->packets += b->n;
    b->n = b->used = b->sealed = 0;
}

void tp_voice_settle(tp_endpoint *ep, tp_voice_batch *b)
{
    ep_clock(ep, b->now);
    ep->st.tx_packets += b->packets;
    ep->st.tx_bytes += b->bytes;
    b->packets = b->bytes = 0;
}
