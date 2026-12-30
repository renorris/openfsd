/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* One v2 connection after the handshake: packet protection, acknowledgments,
 * loss detection (RFC 9002 style), the reliable stream, datagrams, network
 * time, path validation, keepalive and close. */
#include <stdlib.h>
#include <string.h>

#include "crypto/aead.h"
#include "text/common.h"
#include "transport/internal.h"

#define DEFAULT_RTT_US 100000u
#define HS_RETRANSMIT_US 300000u     /* first INITIAL retransmit */
#define HS_RETRANSMIT_MAX_US 2000000u /* doubling up to this, kept across failovers until one
                                       * succeeds, so a crowd of clients cannot flood a busy server */
#define TIME_BURST 8u
#define TIME_BURST_US 250000u
#define PTO_MAX_SHIFT 6u
/* The least room the PTO leaves for the variation of the round trip. More
 * than RFC 9002's 1 ms: an acknowledgment is often a few ms later than the
 * peer's max ACK delay (its timers run on a busy event loop), and a probe
 * that fires just before it costs a packet each way for nothing. */
#define PTO_GRANULARITY_US 10000u

static uint64_t min64(uint64_t a, uint64_t b) { return a < b ? a : b; }
static uint64_t max64(uint64_t a, uint64_t b) { return a > b ? a : b; }

static int64_t sdiff(uint64_t a, uint64_t b)
{
    return a >= b ? (int64_t)(a - b) : -(int64_t)(b - a);
}

/* ---- lifecycle ---------------------------------------------------------------- */

static void dgq_free_all(tp_conn *c)
{
    size_t i;
    if (c->dgq != NULL)
        for (i = 0; i < c->ndgq; i++)
            free(c->dgq[i].data);
    free(c->dgq);
    c->dgq = NULL;
    c->dgq_cap = 0;
    c->ndgq = c->nlive = c->dgq_bytes = 0;
}

void conn_reset_transport(tp_conn *c, uint64_t now)
{
    tp_endpoint *ep = c->ep;
    free(c->sent);
    free(c->sbuf);
    free(c->rring);
    free(c->mbuf);
    free(c->dgrec);
    free(c->tsamp_off);
    free(c->tsamp_rtt);
    c->tsamp_off = NULL;
    c->tsamp_rtt = NULL;
    dgq_free_all(c);
    voice_off(c); /* the next server has yet to say what it knows */
    c->sent = NULL;
    c->sent_cap = c->sent_head = c->sent_n = 0;
    c->sbuf = c->rring = c->mbuf = NULL;
    c->dgrec = NULL;
    c->dgrec_cap = 0;
    c->dg_next = c->dg_floor = 0;

    c->next_pn = 0;
    c->largest_acked = UINT64_MAX;
    c->largest_rx = UINT64_MAX;
    c->largest_rx_time = 0;
    c->replay_floor = 0;
    rset_init(&c->rx_pns, TP_RX_RANGES);
    c->ack_pending = 0;
    c->ack_immediate = 0;
    c->unacked_eliciting = 0;
    c->ack_threshold = TP_ACK_THRESHOLD_DEFAULT;
    c->ack_deadline = 0;
    c->avg_pkt = 0;
    c->ackf_want = c->ackf_sent = TP_ACK_THRESHOLD_DEFAULT;
    c->ackf_state = 0;
    c->ackf_seq = 0;
    c->ackf_rx_next = 0;
    c->bytes_in_flight = 0;
    c->rec_retry = 0;
    c->eliciting_in_flight = 0;
    c->loss_time = 0;
    c->last_eliciting_sent = 0;
    c->pto_count = 0;
    c->probe_pending = c->ping_pending = 0;
    c->srtt = c->rttvar = c->latest_rtt = 0;
    c->min_rtt = UINT64_MAX;
    c->has_rtt = 0;
    cc_init(&c->cc, now, ep->cfg.budget_bytes_per_s);
    c->own_budget = 0;

    c->scap = c->shead = c->slen = 0;
    c->sbase = c->snext = 0;
    rset_init(&c->sacked, TP_STREAM_RANGES);
    rset_init(&c->sretx, TP_STREAM_RANGES);
    c->rdelivered = 0;
    rset_init(&c->rhave, TP_RECV_RANGES);
    c->mhdr_len = 0;
    c->in_body = 0;
    c->mlen = c->mhave = 0;

    c->path_validating = 0;
    c->path_chal_pending = c->path_resp_pending = 0;
    c->rtok_len = 0;
    c->rtok_state = 0;
    c->time_resp_pending = 0;
    c->time_next_req = 0;
    c->time_reqs = 0;
    c->ntsamp = c->tsamp_pos = 0;
    c->time_offset = 0;
    c->time_valid = 0;
    c->last_rx = c->last_tx = c->last_probe = now;
    c->unk_n = 0;
}

tp_conn *conn_new(tp_endpoint *ep, int initiator, uint64_t now)
{
    /* On a cache line boundary: the hot fields are laid out by lines. */
    uint8_t *raw = calloc(1, sizeof(tp_conn) + TP_LINE - 1u);
    size_t off;
    tp_conn *c;
    if (raw == NULL)
        return NULL;
    off = (size_t)((uintptr_t)raw % TP_LINE);
    c = (tp_conn *)(void *)(raw + (off ? TP_LINE - off : 0u));
    c->raw = raw;
    c->ep = ep;
    c->initiator = initiator;
    c->created = now;
    c->in_wheel = 0;
    c->deadline = UINT64_MAX;
    conn_reset_transport(c, now);
    return c;
}

void conn_free(tp_conn *c)
{
    if (c->hs != NULL) {
        crypto_wipe_mem(c->hs, sizeof *c->hs);
        free(c->hs);
    }
    free(c->hs_blob);
    free(c->est_payload);
    free(c->est_resume);
    free(c->servers);
    free(c->hello);
    free(c->sent);
    free(c->sbuf);
    free(c->rring);
    free(c->mbuf);
    free(c->dgrec);
    free(c->tsamp_off);
    free(c->tsamp_rtt);
    rset_free(&c->rx_pns);
    rset_free(&c->sacked);
    rset_free(&c->sretx);
    rset_free(&c->rhave);
    dgq_free_all(c);
    voice_off(c);
    crypto_wipe_mem(c->tx_key, sizeof c->tx_key);
    crypto_wipe_mem(c->rx_key, sizeof c->rx_key);
    free(c->raw);
}

/* ---- small helpers -------------------------------------------------------------- */

uint64_t conn_pto(const tp_conn *c)
{
    uint64_t base = c->has_rtt ? c->srtt + max64(4u * c->rttvar, PTO_GRANULARITY_US) : 2u * DEFAULT_RTT_US;
    return base + c->ep->cfg.max_ack_delay_us;
}

static void emit_dgram(tp_conn *c, tp_event_type t, uint64_t pn, uint64_t cookie)
{
    tp_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = t;
    ev.pn = pn;
    ev.cookie = cookie;
    if (t == TP_EV_DGRAM_LOST)
        c->st_dg_dropped += pn == TP_PN_NONE;
    ep_emit(c, &ev);
}

static int alive(const tp_conn *c) { return c->state == CS_ESTABLISHED; }

/* ---- sent-packet deque ------------------------------------------------------------ */

static tp_sent *sent_at(const tp_conn *c, uint32_t i) { return &c->sent[(c->sent_head + i) & (c->sent_cap - 1u)]; }

static int sent_room(tp_conn *c)
{
    if (c->sent_n < c->sent_cap)
        return 0;
    if (c->sent_cap >= TP_SENT_MAX)
        return -1;
    {
        uint32_t ncap = c->sent_cap ? c->sent_cap * 2u : TP_SENT_MIN, i;
        tp_sent *ns = malloc(ncap * sizeof *ns);
        if (ns == NULL)
            return -1;
        for (i = 0; i < c->sent_n; i++)
            ns[i] = *sent_at(c, i);
        free(c->sent);
        c->sent = ns;
        c->sent_cap = ncap;
        c->sent_head = 0;
    }
    return 0;
}

static void sent_trim(tp_conn *c)
{
    while (c->sent_n && !(sent_at(c, 0)->flags & SF_USED)) {
        c->sent_head = (c->sent_head + 1u) & (c->sent_cap - 1u);
        c->sent_n--;
    }
    if (c->sent_n == 0 && c->sent_cap > 0) { /* nothing in flight: an idle connection holds none */
        free(c->sent);
        c->sent = NULL;
        c->sent_cap = c->sent_head = 0;
    }
}

/* First index with pn >= x. */
static uint32_t sent_find(const tp_conn *c, uint64_t x)
{
    uint32_t lo = 0, hi = c->sent_n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (sent_at(c, mid)->pn < x)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

/* ---- datagram cookie records (by sent packet) ------------------------------------- */

static uint64_t dg_live_floor(const tp_conn *c, const tp_packet *p)
{
    uint32_t i;
    uint64_t f = c->dg_next;
    for (i = 0; i < c->sent_n; i++) {
        const tp_sent *s = sent_at(c, i);
        if ((s->flags & SF_USED) && s->dg_count) {
            f = s->dg_first;
            break;
        }
    }
    if (p != NULL && p->dg_count && p->dg_first < f)
        f = p->dg_first;
    return f;
}

static int dgrec_push(tp_conn *c, const tp_packet *p, uint64_t cookie)
{
    if (c->dgrec_cap == 0 || c->dg_next - c->dg_floor >= c->dgrec_cap) {
        c->dg_floor = dg_live_floor(c, p);
        if (c->dgrec_cap == 0 || c->dg_next - c->dg_floor >= c->dgrec_cap) {
            uint32_t ncap = c->dgrec_cap ? c->dgrec_cap * 2u : 64u;
            uint64_t *nr, k;
            if (ncap > TP_DGREC_MAX)
                return -1;
            nr = malloc(ncap * sizeof *nr);
            if (nr == NULL)
                return -1;
            for (k = c->dg_floor; k < c->dg_next; k++)
                nr[k & (ncap - 1u)] = c->dgrec[k & (c->dgrec_cap - 1u)];
            free(c->dgrec);
            c->dgrec = nr;
            c->dgrec_cap = ncap;
        }
    }
    c->dgrec[c->dg_next & (c->dgrec_cap - 1u)] = cookie;
    c->dg_next++;
    return 0;
}

static uint64_t dgrec_get(const tp_conn *c, uint64_t idx) { return c->dgrec[idx & (c->dgrec_cap - 1u)]; }

/* ---- datagram queue ------------------------------------------------------------------- */

static void dgq_flush_dropped(tp_conn *c)
{
    size_t i, j = 0;
    if (c->dgq == NULL)
        return;
    /* Compact first, then report, so a callback that queues again sees a
     * consistent queue. */
    {
        uint64_t lost[TP_DGQ_SLOTS];
        size_t nl = 0;
        for (i = 0; i < c->ndgq; i++) {
            if (c->dgq[i].dropped) {
                lost[nl++] = c->dgq[i].cookie;
                free(c->dgq[i].data);
            } else {
                c->dgq[j++] = c->dgq[i];
            }
        }
        c->ndgq = j;
        if (c->ndgq == 0) {
            free(c->dgq);
            c->dgq = NULL;
            c->dgq_cap = 0;
        }
        for (i = 0; i < nl; i++)
            emit_dgram(c, TP_EV_DGRAM_LOST, TP_PN_NONE, lost[i]);
    }
}

static void dgq_mark_dropped(tp_conn *c, size_t i)
{
    tp_dgq *d = &c->dgq[i];
    if (d->dropped)
        return;
    d->dropped = 1;
    free(d->data);
    d->data = NULL;
    c->dgq_bytes -= d->len;
    c->nlive--;
}

/* Least important live entry: highest priority number, then oldest. */
static size_t dgq_victim(const tp_conn *c)
{
    size_t i, v = (size_t)-1;
    for (i = 0; i < c->ndgq; i++) {
        const tp_dgq *d = &c->dgq[i];
        if (d->dropped)
            continue;
        if (v == (size_t)-1 || d->prio > c->dgq[v].prio || (d->prio == c->dgq[v].prio && d->enq < c->dgq[v].enq))
            v = i;
    }
    return v;
}

void conn_drop_datagrams(tp_conn *c)
{
    uint32_t i;
    if (c->dgq != NULL) {
        size_t k;
        for (k = 0; k < c->ndgq; k++)
            dgq_mark_dropped(c, k);
        dgq_flush_dropped(c);
    }
    for (i = 0; i < c->sent_n; i++) {
        tp_sent *s = sent_at(c, i);
        uint16_t k, n;
        uint64_t first;
        if (!(s->flags & SF_USED) || s->dg_count == 0)
            continue;
        n = s->dg_count;
        first = s->dg_first;
        s->dg_count = 0;
        for (k = 0; k < n; k++)
            emit_dgram(c, TP_EV_DGRAM_LOST, s->pn, dgrec_get(c, first + k));
    }
}

int tp_conn_queue_datagram(tp_conn *c, uint8_t type, const void *body, size_t len, uint8_t priority,
                           uint64_t cookie)
{
    tp_endpoint *ep;
    tp_dgq *d;
    if (c == NULL || !alive(c) || len > TP_MAX_DATAGRAM)
        return -1;
    ep = c->ep;
    /* Make room: drop the least important (possibly this one). */
    while (c->nlive > 0 && (c->nlive >= TP_DGQ_MAX || c->dgq_bytes + len > ep->cfg.dgram_queue_bytes)) {
        size_t v = dgq_victim(c);
        if (c->dgq[v].prio < priority)
            break; /* everything queued matters more: drop the new one */
        dgq_mark_dropped(c, v);
    }
    if (c->ndgq >= TP_DGQ_SLOTS)
        return -1; /* only reported drops occupy the slots; cannot even record */
    if (c->ndgq == c->dgq_cap) {
        /* Start small and double: the queue usually holds a datagram or
         * two and is freed whenever it empties. */
        size_t ncap = c->dgq_cap ? 2u * c->dgq_cap : TP_DGQ_FIRST;
        tp_dgq *nq;
        if (ncap > TP_DGQ_SLOTS)
            ncap = TP_DGQ_SLOTS;
        nq = realloc(c->dgq, ncap * sizeof *nq);
        if (nq == NULL)
            return -1;
        c->dgq = nq;
        c->dgq_cap = ncap;
    }
    d = &c->dgq[c->ndgq++];
    memset(d, 0, sizeof *d);
    d->cookie = cookie;
    d->enq = ep->now;
    d->type = type;
    d->prio = priority;
    d->len = (uint16_t)len;
    if (c->nlive >= TP_DGQ_MAX || c->dgq_bytes + len > ep->cfg.dgram_queue_bytes) {
        d->dropped = 1;
    } else {
        d->data = malloc(len ? len : 1u);
        if (d->data == NULL) {
            c->ndgq--;
            return -1;
        }
        if (len)
            memcpy(d->data, body, len);
        c->dgq_bytes += len;
        c->nlive++;
    }
    ep_ready(c);
    return 0;
}

/* ---- reliable stream: sending ---------------------------------------------------- */

static int stream_has_data(const tp_conn *c)
{
    uint64_t end = c->sbase + c->slen, lim = c->sbase + TP_STREAM_WINDOW;
    return c->sretx.n > 0 || (c->snext < end && c->snext < lim);
}

size_t tp_conn_stream_pending(const tp_conn *c) { return c ? c->slen : 0; }

int tp_conn_send_message(tp_conn *c, const void *data, size_t len)
{
    size_t need;
    uint8_t hdr[8];
    v2_writer w;
    if (c == NULL || !alive(c) || len > TP_MAX_MESSAGE)
        return -1;
    v2_writer_init(&w, hdr, sizeof hdr);
    v2_put_varint(&w, (uint64_t)len);
    need = w.len + len;
    if (c->slen + need > c->ep->cfg.stream_send_max)
        return -1;
    if (c->shead + c->slen + need > c->scap) {
        if (c->shead > 0 && c->slen > 0)
            memmove(c->sbuf, c->sbuf + c->shead, c->slen);
        c->shead = 0;
        if (c->slen + need > c->scap) {
            size_t ncap = c->scap ? c->scap : 256u;
            uint8_t *nb;
            while (ncap < c->slen + need)
                ncap *= 2u;
            nb = realloc(c->sbuf, ncap);
            if (nb == NULL)
                return -1;
            c->sbuf = nb;
            c->scap = ncap;
        }
    }
    memcpy(c->sbuf + c->shead + c->slen, hdr, w.len);
    if (len)
        memcpy(c->sbuf + c->shead + c->slen + w.len, data, len);
    c->slen += need;
    ep_ready(c);
    return 0;
}

static void stream_advance(tp_conn *c)
{
    while (c->sacked.n && c->sacked.r[0].s <= c->sbase) {
        uint64_t e = c->sacked.r[0].e;
        rset_drop_first(&c->sacked);
        if (e > c->sbase) {
            size_t k = (size_t)(e - c->sbase);
            c->shead += k;
            c->slen -= k;
            c->sbase = e;
        }
    }
    if (c->snext < c->sbase)
        c->snext = c->sbase;
    rset_remove(&c->sretx, 0, c->sbase);
    if (c->slen == 0) {
        /* All acknowledged: an idle connection keeps no send buffer. */
        c->shead = 0;
        if (c->scap > 0) {
            free(c->sbuf);
            c->sbuf = NULL;
            c->scap = 0;
        }
    } else if (c->shead > c->scap / 2u) {
        memmove(c->sbuf, c->sbuf + c->shead, c->slen);
        c->shead = 0;
    }
}

static void stream_acked(tp_conn *c, uint64_t off, uint64_t len)
{
    uint64_t s = max64(off, c->sbase), e = off + len;
    if (s >= e)
        return;
    if (rset_add(&c->sacked, s, e) != 0) {
        /* No room to remember it: resend instead (it will be acked again). */
        rset_add_merge(&c->sretx, s, e);
        return;
    }
    rset_remove(&c->sretx, s, e);
    stream_advance(c);
}

static void stream_lost(tp_conn *c, uint64_t off, uint64_t len)
{
    uint64_t s = max64(off, c->sbase), e = off + len;
    uint32_t i;
    if (s >= e)
        return;
    rset_add_merge(&c->sretx, s, e);
    for (i = 0; i < c->sacked.n; i++)
        rset_remove(&c->sretx, c->sacked.r[i].s, c->sacked.r[i].e);
}

/* ---- reliable stream: receiving -------------------------------------------------- */

static int deliver_message(tp_conn *c, const uint8_t *data, size_t len)
{
    tp_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = TP_EV_MESSAGE;
    ev.data = data;
    ev.len = len;
    ep_emit(c, &ev);
    return alive(c) ? 0 : -1;
}

/* Feed in-order stream bytes to the message parser. -1: stop (closed). */
static int msg_feed(tp_conn *c, const uint8_t *data, size_t n)
{
    while (n > 0) {
        if (!c->in_body) {
            size_t need = (size_t)1 << ((c->mhdr_len ? c->mhdr[0] : data[0]) >> 6), take;
            v2_reader r;
            uint64_t l;
            take = need - c->mhdr_len < n ? need - c->mhdr_len : n;
            memcpy(c->mhdr + c->mhdr_len, data, take);
            c->mhdr_len += (unsigned)take;
            data += take;
            n -= take;
            if (c->mhdr_len < need)
                return 0;
            v2_reader_init(&r, c->mhdr, c->mhdr_len);
            (void)v2_get_varint(&r, &l);
            c->mhdr_len = 0;
            if (l > TP_MAX_MESSAGE) {
                conn_close_why(c, c->ep->now, TP_CLOSE_PROTOCOL, TR(common_transport_message_too_large));
                return -1;
            }
            c->mlen = (size_t)l;
            c->mhave = 0;
            c->in_body = 1;
            if (l == 0) {
                c->in_body = 0;
                if (deliver_message(c, data, 0) != 0)
                    return -1;
            }
            continue;
        }
        if (c->mhave == 0 && n >= c->mlen) { /* whole message in hand: no copy */
            size_t l = c->mlen;
            c->in_body = 0;
            if (deliver_message(c, data, l) != 0)
                return -1;
            data += l;
            n -= l;
            continue;
        }
        {
            size_t take = c->mlen - c->mhave < n ? c->mlen - c->mhave : n;
            if (c->mbuf == NULL) {
                c->mbuf = malloc(c->mlen);
                if (c->mbuf == NULL) {
                    conn_close_why(c, c->ep->now, TP_CLOSE_INTERNAL, TR(common_transport_out_of_memory));
                    return -1;
                }
            }
            memcpy(c->mbuf + c->mhave, data, take);
            c->mhave += take;
            data += take;
            n -= take;
            if (c->mhave == c->mlen) {
                uint8_t *m = c->mbuf;
                int rc;
                c->mbuf = NULL;
                c->in_body = 0;
                rc = deliver_message(c, m, c->mlen);
                free(m);
                if (rc != 0)
                    return -1;
            }
        }
    }
    return 0;
}

/* 0 acceptable, -1 beyond the window (protocol violation). */
static int stream_check(const tp_conn *c, uint64_t off, size_t len)
{
    uint64_t end = off + len;
    if (end <= c->rdelivered)
        return 0;
    return end > c->rdelivered + TP_STREAM_WINDOW ? -1 : 0;
}

static int stream_recv(tp_conn *c, uint64_t off, const uint8_t *data, size_t len)
{
    if (off + len <= c->rdelivered)
        return 0;
    if (off < c->rdelivered) {
        size_t skip = (size_t)(c->rdelivered - off);
        data += skip;
        len -= skip;
        off = c->rdelivered;
    }
    if (off == c->rdelivered && c->rhave.n == 0) {
        c->rdelivered += len;
        return msg_feed(c, data, len);
    }
    if (c->rring == NULL) {
        c->rring = malloc(TP_STREAM_WINDOW);
        if (c->rring == NULL) {
            conn_close_why(c, c->ep->now, TP_CLOSE_INTERNAL, TR(common_transport_out_of_memory));
            return -1;
        }
    }
    {
        size_t pos = (size_t)(off % TP_STREAM_WINDOW), first = TP_STREAM_WINDOW - pos;
        if (first > len)
            first = len;
        memcpy(c->rring + pos, data, first);
        if (len > first)
            memcpy(c->rring, data + first, len - first);
    }
    (void)rset_add(&c->rhave, off, off + len); /* room checked before (pass 1) */
    while (c->rhave.n && c->rhave.r[0].s <= c->rdelivered) {
        uint64_t e = c->rhave.r[0].e;
        rset_drop_first(&c->rhave);
        while (c->rdelivered < e) {
            size_t pos = (size_t)(c->rdelivered % TP_STREAM_WINDOW);
            size_t chunk = TP_STREAM_WINDOW - pos;
            if (chunk > e - c->rdelivered)
                chunk = (size_t)(e - c->rdelivered);
            c->rdelivered += chunk;
            if (msg_feed(c, c->rring + pos, chunk) != 0)
                return -1;
        }
    }
    if (c->rhave.n == 0) {
        free(c->rring);
        c->rring = NULL;
    }
    return 0;
}

/* ---- RTT, ACK processing, loss detection -------------------------------------------- */

static void rtt_update(tp_conn *c, uint64_t latest, uint64_t ack_delay)
{
    uint64_t adj = latest;
    c->latest_rtt = latest;
    if (latest < c->min_rtt)
        c->min_rtt = latest;
    if (ack_delay > c->ep->cfg.max_ack_delay_us)
        ack_delay = c->ep->cfg.max_ack_delay_us;
    if (latest >= c->min_rtt + ack_delay)
        adj = latest - ack_delay;
    if (!c->has_rtt) {
        c->srtt = adj;
        c->rttvar = adj / 2u;
        c->has_rtt = 1;
    } else {
        uint64_t d = c->srtt > adj ? c->srtt - adj : adj - c->srtt;
        c->rttvar = (3u * c->rttvar + d) / 4u;
        c->srtt = (7u * c->srtt + adj) / 8u;
    }
    c->cc.srtt_hint = c->srtt;
}

/* Clear a record; returns its datagram range for reporting. */
static void sent_resolve(tp_conn *c, tp_sent *s, int acked, uint64_t now)
{
    if (s->flags & SF_ELICITING) {
        c->bytes_in_flight -= s->cc.size;
        c->eliciting_in_flight--;
        if (acked)
            cc_on_packet_acked(&c->cc, now, &s->cc);
        else
            cc_on_lost(&c->cc, s->cc.size);
    }
    if (s->flags & SF_STREAM) {
        if (acked)
            stream_acked(c, s->stream_off, s->stream_len);
        else
            stream_lost(c, s->stream_off, s->stream_len);
    }
    if ((s->flags & SF_TOKEN) && c->rtok_state == 2)
        c->rtok_state = acked ? 3 : 1;
    if ((s->flags & SF_ACKFREQ) && c->ackf_state == 2) /* lost: send the current wish again */
        c->ackf_state = !acked || c->ackf_want != c->ackf_sent ? 1u : 0u;
    if (!acked)
        c->st_lost++;
    s->flags = 0;
}

static void report_dgrams(tp_conn *c, uint64_t pn, uint64_t first, uint16_t n, int acked)
{
    uint16_t k;
    for (k = 0; k < n && alive(c); k++)
        emit_dgram(c, acked ? TP_EV_DGRAM_ACKED : TP_EV_DGRAM_LOST, pn, dgrec_get(c, first + k));
}

static void detect_lost(tp_conn *c, uint64_t now)
{
    uint64_t delay, rtt;
    uint32_t i;
    if (c->largest_acked == UINT64_MAX)
        return;
    rtt = c->has_rtt ? max64(c->latest_rtt, c->srtt) : DEFAULT_RTT_US;
    delay = max64(rtt + rtt / 8u, 1000u);
    c->loss_time = 0;
    for (i = 0; i < c->sent_n && alive(c); i++) {
        tp_sent *s = sent_at(c, i);
        if (!(s->flags & SF_USED))
            continue;
        if (s->pn > c->largest_acked)
            break;
        if (s->cc.time_sent + delay <= now || c->largest_acked >= s->pn + 3u) {
            uint64_t pn = s->pn, first = s->dg_first;
            uint16_t n = s->dg_count;
            sent_resolve(c, s, 0, now);
            report_dgrams(c, pn, first, n, 0);
        } else {
            uint64_t t = s->cc.time_sent + delay;
            if (c->loss_time == 0 || t < c->loss_time)
                c->loss_time = t;
        }
    }
    if (alive(c))
        sent_trim(c);
}

/* How many eliciting packets the peer may hold before acknowledging: about
 * four acknowledgments per congestion window (so the window never waits for
 * the ACK delay timer), a power of two so it rarely changes, at least the
 * default 2 and at most the configured maximum. A change is sent as
 * ACK_FREQUENCY, one request in flight at a time. */
static void ackf_update(tp_conn *c)
{
    unsigned max = c->ep->cfg.max_ack_threshold, t = TP_ACK_THRESHOLD_DEFAULT;
    uint64_t per = 4u * (uint64_t)(c->avg_pkt ? c->avg_pkt : TP_MSS), fit;
    if (max <= TP_ACK_THRESHOLD_DEFAULT && c->ackf_sent == TP_ACK_THRESHOLD_DEFAULT)
        return;
    fit = c->cc.cwnd / per;
    while (2u * t <= fit && 2u * t <= max)
        t *= 2u;
    c->ackf_want = (uint16_t)t;
    if (c->ackf_state == 0 && c->ackf_want != c->ackf_sent)
        c->ackf_state = 1;
}

static void on_ack(tp_conn *c, uint64_t now, const v2_frame *f)
{
    size_t r;
    int newly = 0, newly_voice = 0;
    uint64_t voice_at = 0;
    tp_cc_pkt newest;
    uint64_t newest_pn = 0, rtt = 0;
    if (c->largest_acked == UINT64_MAX || f->ranges[0].largest > c->largest_acked)
        c->largest_acked = f->ranges[0].largest;
    memset(&newest, 0, sizeof newest);
    if (c->voice_on)
        voice_at = voice_on_ack(c, f, &newly_voice);
    for (r = 0; r < f->nranges && alive(c); r++) {
        uint32_t i = sent_find(c, f->ranges[r].smallest);
        for (; i < c->sent_n && alive(c); i++) {
            tp_sent *s = sent_at(c, i);
            uint64_t pn = s->pn, first;
            uint16_t n;
            if (pn > f->ranges[r].largest)
                break;
            if (!(s->flags & SF_USED))
                continue;
            if (pn == f->ranges[0].largest && (s->flags & SF_ELICITING))
                rtt = now > s->cc.time_sent ? now - s->cc.time_sent : 1u;
            if (!newly || pn > newest_pn) {
                newest = s->cc;
                newest_pn = pn;
            }
            newly = 1;
            first = s->dg_first;
            n = s->dg_count;
            sent_resolve(c, s, 1, now);
            report_dgrams(c, pn, first, n, 1);
        }
    }
    if (!alive(c))
        return;
    /* The newest packet the peer had was a voice packet: as good a sample,
     * if something in this ACK had asked for it (RFC 9002, 5.1). */
    if (rtt == 0 && voice_at && (newly || newly_voice))
        rtt = now > voice_at ? now - voice_at : 1u;
    if (rtt)
        rtt_update(c, rtt, f->ack_delay_us);
    if (newly || newly_voice)
        c->pto_count = 0;
    if (newly) { /* a voice packet's PING is no sample for congestion control */
        cc_on_ack(&c->cc, now, &newest, rtt, c->bytes_in_flight);
        ackf_update(c);
    }
    detect_lost(c, now);
}

/* ---- network time --------------------------------------------------------------------- */

static void time_sample(tp_conn *c, uint64_t now, uint64_t t1, uint64_t t2, uint64_t t3)
{
    uint64_t rtt, best = UINT64_MAX;
    int64_t off;
    unsigned i;
    tp_event ev;
    if (t1 > now || t3 < t2 || now - t1 < t3 - t2)
        return;
    rtt = (now - t1) - (t3 - t2);
    if (rtt > UINT32_MAX)
        return;
    if (c->tsamp_off == NULL) {
        c->tsamp_off = malloc(TP_TIME_SAMPLES * sizeof *c->tsamp_off);
        c->tsamp_rtt = malloc(TP_TIME_SAMPLES * sizeof *c->tsamp_rtt);
        if (c->tsamp_off == NULL || c->tsamp_rtt == NULL)
            return;
    }
    off = (sdiff(t2, t1) + sdiff(t3, now)) / 2;
    c->tsamp_off[c->tsamp_pos] = off;
    c->tsamp_rtt[c->tsamp_pos] = (uint32_t)rtt;
    c->tsamp_pos = (c->tsamp_pos + 1u) % TP_TIME_SAMPLES;
    if (c->ntsamp < TP_TIME_SAMPLES)
        c->ntsamp++;
    for (i = 0; i < c->ntsamp; i++) {
        if (c->tsamp_rtt[i] < best) {
            best = c->tsamp_rtt[i];
            c->time_offset = c->tsamp_off[i];
        }
    }
    c->time_valid = 1;
    if (rtt > TP_TIME_SLOW_US && c->time_reqs < TIME_BURST)
        c->time_next_req = now;
    memset(&ev, 0, sizeof ev);
    ev.type = TP_EV_TIME_SAMPLE;
    ev.offset_us = c->time_offset;
    ev.rtt_us = best;
    ev.sample_offset_us = off;
    ev.sample_rtt_us = rtt;
    ep_emit(c, &ev);
}

uint64_t tp_conn_network_time(const tp_conn *c, uint64_t now)
{
    if (c == NULL || !c->initiator || !c->time_valid)
        return now;
    return c->time_offset >= 0 ? now + (uint64_t)c->time_offset : now - (uint64_t)(-c->time_offset);
}

/* ---- receiving -------------------------------------------------------------------------- */

static void start_migration(tp_conn *c, uint64_t now, const tp_addr *from, size_t wire_len)
{
    if (c->path_validating && tp_addr_eq(from, &c->path_old)) {
        /* Back on the validated path (the change was spurious or spoofed). */
        c->addr = c->path_old;
        c->path_validating = 0;
        c->path_chal_pending = 0;
        return;
    }
    if (!c->path_validating)
        c->path_old = c->addr;
    c->addr = *from;
    c->path_validating = 1;
    ep_random(c->ep, c->path_chal, sizeof c->path_chal);
    c->path_chal_pending = 1;
    c->path_rx = wire_len;
    c->path_tx = 0;
    c->path_deadline = now + max64(3u * conn_pto(c), TP_US);
    c->path_resend = now + conn_pto(c);
}

static void handle_frame(tp_conn *c, uint64_t now, uint64_t pn, const v2_frame *f)
{
    tp_event ev;
    switch (f->type) {
    case V2_FRAME_ACK:
        on_ack(c, now, f);
        break;
    case V2_FRAME_STREAM:
        (void)stream_recv(c, f->offset, f->data, f->len);
        break;
    case V2_FRAME_DATAGRAM:
        memset(&ev, 0, sizeof ev);
        ev.type = TP_EV_DATAGRAM;
        ev.dgram_type = f->dgram_type;
        ev.data = f->data;
        ev.len = f->len;
        ep_emit(c, &ev);
        break;
    case V2_FRAME_VOICE: {
        tp_voice_rx v;
        v.conn = c;
        v.user = c->user;
        v.pn = pn;
        v.type = f->dgram_type;
        v.data = f->data;
        v.len = f->len;
        c->st_v_recv++;
        c->ep->cfg.on_voice(c->ep->cfg.ud, &v); /* set: process_payload checked */
        break;
    }
    case V2_FRAME_TIME_REQUEST:
        c->time_resp_pending = 1;
        c->time_t1 = f->t1;
        c->time_t2 = now;
        break;
    case V2_FRAME_TIME_RESPONSE:
        if (c->initiator)
            time_sample(c, now, f->t1, f->t2, f->t3);
        break;
    case V2_FRAME_CLOSE:
        c->state = CS_DRAINING;
        c->drain_until = now + 3u * conn_pto(c);
        conn_drop_datagrams(c);
        memset(&ev, 0, sizeof ev);
        ev.type = TP_EV_CLOSED;
        ev.code = f->code;
        ev.remote = 1;
        ev.data = f->data;
        ev.len = f->len;
        c->ep->st.conns_closed++;
        if (c->app_knows)
            ep_emit(c, &ev);
        break;
    case V2_FRAME_RESUME_TOKEN:
        memcpy(c->resume, f->data, f->len);
        c->resume_len = f->len;
        memset(&ev, 0, sizeof ev);
        ev.type = TP_EV_RESUME_TOKEN;
        ev.data = f->data;
        ev.len = f->len;
        ep_emit(c, &ev);
        break;
    case V2_FRAME_PATH_CHALLENGE:
        memcpy(c->path_resp, f->data, 8);
        c->path_resp_pending = 1;
        break;
    case V2_FRAME_PATH_RESPONSE:
        if (c->path_validating && crypto_ct_equal(f->data, c->path_chal, 8)) {
            c->path_validating = 0;
            c->path_chal_pending = 0;
            memset(&ev, 0, sizeof ev);
            ev.type = TP_EV_ADDRESS_CHANGED;
            ev.addr = c->addr;
            ep_emit(c, &ev);
        }
        break;
    case V2_FRAME_ACK_FREQUENCY:
        /* The newest request wins; reordered older ones are ignored. */
        if (f->ack_seq >= c->ackf_rx_next) {
            c->ackf_rx_next = f->ack_seq + 1u;
            c->ack_threshold = (unsigned)f->ack_threshold;
        }
        break;
    default: /* PADDING, PING */
        break;
    }
}

/* Process the decrypted payload of packet pn. */
static void process_payload(tp_conn *c, uint64_t now, const tp_addr *from, uint64_t pn, const uint8_t *pt,
                            size_t n, size_t wire_len)
{
    v2_reader r;
    v2_frame f;
    int rc, eliciting = 0, is_largest;
    unsigned nstream = 0;
    int early = 0;
    uint64_t prev_largest = c->largest_rx;

    /* Pass 1: validate everything before acting on anything. */
    v2_reader_init(&r, pt, n);
    while ((rc = v2_frame_next(&r, &f)) == 1) {
        eliciting |= v2_frame_ack_eliciting(f.type);
        if (f.type == V2_FRAME_STREAM) {
            if (stream_check(c, f.offset, f.len) != 0)
                rc = -1;
            else if (c->rx_stream_max != 0 && f.offset + f.len > c->rx_stream_max)
                early = 1;
            nstream++;
        } else if (f.type == V2_FRAME_RESUME_TOKEN && !c->initiator) {
            rc = -1;
        } else if (f.type == V2_FRAME_ACK && f.ranges[0].largest >= c->next_pn) {
            rc = -1;
        } else if (f.type == V2_FRAME_VOICE && c->ep->cfg.on_voice == NULL) {
            rc = -1; /* this owner has no voice and never announced it: an unknown frame */
        }
        if (rc < 0)
            break;
    }
    if (rc < 0 || n == 0) {
        conn_close_why(c, now, TP_CLOSE_PROTOCOL, TR(common_transport_malformed_frame));
        return;
    }
    if (early || (nstream && c->rhave.n + nstream > TP_RECV_RANGES))
        return; /* over its limit, or too fragmented to buffer: drop unacknowledged, the peer resends */

    /* Remember the packet number (replay protection and ACK ranges). */
    while (rset_add(&c->rx_pns, pn, pn + 1u) != 0) {
        if (c->rx_pns.r[0].s > pn) {
            c->ep->st.rx_replayed++; /* older than anything we still track */
            return;
        }
        c->replay_floor = c->rx_pns.r[0].e;
        rset_drop_first(&c->rx_pns);
    }
    is_largest = c->largest_rx == UINT64_MAX || pn > c->largest_rx;
    if (is_largest) {
        c->largest_rx = pn;
        c->largest_rx_time = now;
    }
    c->last_rx = now;
    c->unk_n = 0;
    c->st_recv++;
    c->st_bytes_recv += wire_len;

    if (!tp_addr_eq(from, &c->addr)) {
        if (!c->initiator && is_largest && c->state == CS_ESTABLISHED)
            start_migration(c, now, from, wire_len);
    } else if (c->path_validating) {
        c->path_rx += wire_len;
    }

    if (c->state == CS_SERVER_HANDSHAKE) {
        conn_set_established(c, now);
        if (!alive(c))
            return;
    }

    if (eliciting) {
        if (!c->ack_pending)
            c->ack_deadline = now + c->ep->cfg.max_ack_delay_us;
        c->ack_pending = 1;
        c->unacked_eliciting++;
        if (c->unacked_eliciting >= c->ack_threshold || !is_largest ||
            (prev_largest != UINT64_MAX && pn > prev_largest + 1u))
            c->ack_immediate = 1;
    }

    v2_reader_init(&r, pt, n);
    while (alive(c) && v2_frame_next(&r, &f) == 1)
        handle_frame(c, now, pn, &f);
}

void tp_conn_set_rx_limits(tp_conn *c, unsigned packets_per_s, uint64_t stream_bytes)
{
    if (c == NULL)
        return;
    c->rx_each = packets_per_s ? (uint32_t)(TP_US / packets_per_s) : 0u;
    c->rx_paid = c->rx_over = c->rx_junk = 0;
    c->rx_stream_max = stream_bytes;
}

static uint64_t rx_owes(uint64_t paid, uint64_t now) { return paid > now ? paid - now : 0; }

/* One more packet within the connection's limits? A second's worth may come at
 * once: after an outage, or when this side was away. Only the peer's own packets
 * count for the first (conn_receive_short), so nobody else can have it closed.
 * When many come that are not the peer's, those from other addresses than its
 * present one are mostly dropped; one who just moved gets through within a second or two. */
static int rx_rate_ok(tp_conn *c, uint64_t now, const tp_addr *from)
{
    uint64_t owes = rx_owes(c->rx_paid, now);
    if (owes < TP_US) {
        if (owes < TP_US / 2u)
            c->rx_over = 0;
        if (rx_owes(c->rx_junk, now) < TP_US || tp_addr_eq(from, &c->addr))
            return 1;
        c->ep->st.rx_conn_limited++;
        return 0;
    }
    c->ep->st.rx_conn_limited++;
    if (c->rx_over == 0)
        c->rx_over = now;
    else if (now - c->rx_over >= TP_RX_OVER_US)
        conn_close_why(c, now, TP_CLOSE_PROTOCOL, TR(common_transport_too_many_packets));
    return 0;
}

void conn_receive_short(tp_conn *c, uint64_t now, const tp_addr *from, const uint8_t *pkt, size_t len,
                        const v2_header *h)
{
    tp_endpoint *ep = c->ep;
    uint8_t pt[V2_MAX_PACKET];
    uint64_t pn;
    size_t ct_len;
    if (c->state != CS_ESTABLISHED && c->state != CS_SERVER_HANDSHAKE &&
        (c->state != CS_CLOSING || (c->close_resends >= 3 && !c->path_validating)))
        return;
    pn = v2_pn_decode(c->largest_rx, h->pn_truncated, h->pn_len);
    if (pn < c->replay_floor || rset_contains(&c->rx_pns, pn)) {
        ep->st.rx_replayed++;
        return;
    }
    if (c->rx_each != 0 && !rx_rate_ok(c, now, from))
        return;
    ct_len = len - h->header_len - V2_TAG_LEN;
    ep->st.aead_opens++;
    if (aead_open(c->rx_key, pn, pkt, h->header_len, pkt + h->header_len, ct_len, pkt + len - V2_TAG_LEN, pt) != 0) {
        ep->st.rx_auth_failed++;
        if (c->rx_each != 0 && rx_owes(c->rx_junk, now) < TP_US)
            c->rx_junk = now + rx_owes(c->rx_junk, now) + TP_US / TP_RX_JUNK_PER_S;
        return;
    }
    if (c->rx_each != 0)
        c->rx_paid = now + rx_owes(c->rx_paid, now) + c->rx_each;
    if (c->state == CS_CLOSING) {
        if (c->path_validating && tp_addr_eq(from, &c->addr))
            c->path_rx += len;
        /* The peer has not seen our CLOSE yet: repeat it a few times. */
        if (c->close_resends < 3) {
            c->close_resends++;
            c->close_send = 1;
            ep_ready(c);
        }
        return;
    }
    dgq_flush_dropped(c);
    process_payload(c, now, from, pn, pt, ct_len, len);
    ep_update(c);
}

int tp_conn_inject_plaintext(tp_conn *c, uint64_t now, const uint8_t *pt, size_t len)
{
    uint64_t pn;
    if (c == NULL || len > V2_MAX_PACKET || !alive(c))
        return -1;
    ep_clock(c->ep, now);
    pn = c->largest_rx == UINT64_MAX ? 0 : c->largest_rx + 1u;
    process_payload(c, now, &c->addr, pn, pt, len, len + 29u);
    if (alive(c))
        ep_update(c);
    return alive(c) ? 0 : -1;
}

/* ---- established (server) and close ----------------------------------------------------- */

void conn_set_established(tp_conn *c, uint64_t now)
{
    tp_event ev;
    tp_endpoint *ep = c->ep;
    c->state = CS_ESTABLISHED;
    ep_not_half_open(c);
    free(c->hs_blob);
    c->hs_blob = NULL;
    c->hs_blob_len = 0;
    c->hs_send_now = 0;
    c->last_rx = now;
    c->app_knows = 1;
    ep->st.handshakes_completed++;
    memset(&ev, 0, sizeof ev);
    ev.type = TP_EV_ESTABLISHED;
    ev.data = c->est_payload;
    ev.len = c->est_payload_len;
    ev.resume = c->est_resume;
    ev.resume_len = c->est_resume_len;
    ev.remote_static = c->remote_static;
    ev.addr = c->addr;
    ep_emit(c, &ev);
    free(c->est_payload);
    free(c->est_resume);
    c->est_payload = c->est_resume = NULL;
    c->est_payload_len = c->est_resume_len = 0;
}

void conn_close_local(tp_conn *c, uint64_t now, uint64_t code, const char *reason, size_t rlen)
{
    tp_event ev;
    int was = c->state;
    if (was == CS_DEAD || was == CS_CLOSING || was == CS_DRAINING)
        return;
    if (rlen > sizeof c->close_reason)
        rlen = sizeof c->close_reason;
    if (rlen)
        memcpy(c->close_reason, reason, rlen);
    c->close_reason_len = rlen;
    c->close_code = code;
    if (was == CS_ESTABLISHED && code != TP_CLOSE_IDLE) {
        c->state = CS_CLOSING;
        c->close_send = 1;
        c->drain_until = now + 3u * conn_pto(c);
    } else {
        c->state = CS_DEAD;
    }
    conn_drop_datagrams(c);
    c->ep->st.conns_closed++;
    memset(&ev, 0, sizeof ev);
    ev.type = TP_EV_CLOSED;
    ev.code = code;
    ev.data = (const uint8_t *)c->close_reason;
    ev.len = rlen;
    if (c->app_knows)
        ep_emit(c, &ev);
    if (c->state == CS_DEAD)
        ep_kill(c);
    else
        ep_ready(c);
}

void conn_close_why(tp_conn *c, uint64_t now, uint64_t code, text_ref why)
{
    const char *s = text_get(c->initiator ? text_lang_now : TEXT_ENGLISH, why);
    conn_close_local(c, now, code, s, strlen(s));
}

void tp_conn_close(tp_conn *c, uint64_t code, const char *reason)
{
    size_t n = 0;
    if (c == NULL)
        return;
    if (reason != NULL)
        while (reason[n] && n < V2_MAX_CLOSE_REASON)
            n++;
    conn_close_local(c, c->ep->now, code, reason, n);
}

/* ---- what can go now ------------------------------------------------------------------------
 *
 * conn_wants_send and conn_deadline say when something is due, packet_begin
 * writes it. What is due but cannot be written keeps the loop running in
 * circles, so both sides go by the functions here, and this holds:
 * - A frame that asks for a packet at once fits into every packet: PATH
 *   frames, PING, the newest range of an ACK, a CLOSE without its reason.
 *   Of the ACK and the PATH frames together the PATH frames go first if the
 *   packet is too small for all; then the ACK has the next one.
 * - Or it is not due as long as it cannot go: a resume token (up to 131
 *   bytes) and data that is too large for what an unvalidated address may be
 *   sent, and both without room for a record of the packet.
 * - Or it only comes along: TIME_RESPONSE, ACK_FREQUENCY. */

/* Bytes of frames that the next packet may hold. 0: none may go, an address
 * that is not validated has had 3x what it sent. */
static size_t packet_room(const tp_conn *c)
{
    size_t size = V2_MAX_PACKET;
    if (c->path_validating) {
        uint64_t got = 3u * c->path_rx, allow = got > c->path_tx ? got - c->path_tx : 0;
        if (allow < TP_PATH_MIN)
            return 0;
        if (allow < size)
            size = (size_t)allow;
    }
    return size - (1u + V2_CID_LEN + v2_pn_len(c->next_pn, c->largest_acked)) - V2_TAG_LEN;
}

static int amp_blocked(const tp_conn *c) { return c->path_validating && packet_room(c) == 0; }

/* When there is room for the record of another packet. Data and the resume
 * token need one; everything else can go without. UINT64_MAX: TP_SENT_MAX
 * are under way, and an ACK or a loss has to free one (if all are lost, a
 * PING without a record gets the ACK that says so). */
static uint64_t record_at(const tp_conn *c, uint64_t now)
{
    if (c->sent_n >= TP_SENT_MAX)
        return UINT64_MAX;
    return max64(now, c->rec_retry);
}

/* Stream data leaves this much of a packet to queued datagrams. */
static size_t stream_leaves(const tp_conn *c) { return c->nlive ? 600u : 0u; }

/* Does any of the waiting data fit into the next packet? */
static int data_fits(const tp_conn *c)
{
    size_t i, room;
    if (!c->path_validating)
        return 1; /* TP_MAX_DATAGRAM is what a full packet holds */
    room = packet_room(c);
    if (stream_has_data(c) && room > stream_leaves(c) + 16u)
        return 1;
    for (i = 0; i < c->ndgq; i++)
        if (!c->dgq[i].dropped && v2_datagram_overhead(c->dgq[i].len) + c->dgq[i].len <= room)
            return 1;
    return 0;
}

/* When waiting data can go; UINT64_MAX: none waits, or something else has to
 * happen first (an ACK, or a packet from the new address). */
static uint64_t data_at(tp_conn *c, uint64_t now)
{
    if ((c->nlive == 0 && !stream_has_data(c)) || !data_fits(c))
        return UINT64_MAX;
    return max64(record_at(c, now), cc_ready_at(&c->cc, now, c->bytes_in_flight));
}

/* The resume token waits for a new address to be validated. */
static int token_due(const tp_conn *c) { return c->rtok_state == 1 && !c->path_validating; }

/* When something other than data and an ACK asks for a packet. */
static uint64_t control_at(const tp_conn *c, uint64_t now)
{
    if (amp_blocked(c))
        return UINT64_MAX;
    /* A TIME_RESPONSE is not urgent: its request was eliciting, so it goes
     * out with that ACK (within the max ACK delay), and t3 says when. */
    if (c->path_resp_pending || c->path_chal_pending || c->ping_pending || c->probe_pending)
        return now;
    return token_due(c) ? record_at(c, now) : UINT64_MAX;
}

/* ---- sending ------------------------------------------------------------------------------ */

static uint64_t keepalive_due(const tp_conn *c, uint64_t now)
{
    const tp_config *cfg = &c->ep->cfg;
    /* last_tx is not set by voice packets: they ask for no ACK, so if they
     * stood for the keepalive, a talking client would hear nothing from a
     * server that has nothing to say, take that for silence and leave it;
     * and they would hold back the probes of a server that really is
     * silent. The two a second with a PING do count, for a server: it needs
     * no PING of its own beside them. A client goes on with its keepalive,
     * which is also what measures network time. */
    /* A silent server gets probed often so failover reflects real silence,
     * not a few lost keepalives. */
    if (c->initiator && now > c->last_rx + cfg->keepalive_us)
        return min64(c->last_tx + cfg->keepalive_us, max64(c->last_tx, c->last_probe) + TP_PATH_PROBE_US);
    /* The responder answers the initiator's keepalive (an eliciting
     * TIME_REQUEST, every keepalive), and that answer is its own keepalive.
     * Its timer runs a quarter longer, so it fires only when the
     * initiator's keepalive went missing: due at the same moment, the two
     * would race on a short path and cost a PING and the ACK of it. */
    if (!c->initiator)
        return c->last_tx + cfg->keepalive_us + cfg->keepalive_us / 4u;
    return c->last_tx + cfg->keepalive_us;
}

/* A client's TIME_REQUEST needs a packet of its own only during the burst
 * after the handshake. Later ones ride on the next packet that goes out
 * anyway (an ACK, data, or the keepalive, which always carries one). */
static int time_req_due(const tp_conn *c, uint64_t now)
{
    return c->initiator && c->time_reqs < TIME_BURST && now >= c->time_next_req;
}

static int packet_begin(tp_conn *c, uint64_t now, tp_packet *p, int mt);

int tp_conn_packet_begin(tp_conn *c, uint64_t now, tp_packet *p) { return packet_begin(c, now, p, 0); }

int tp_conn_packet_begin_mt(tp_conn *c, uint64_t now, tp_packet *p) { return packet_begin(c, now, p, 1); }

void tp_conn_packet_settle(tp_conn *c)
{
    tp_endpoint *ep;
    if (c == NULL)
        return;
    ep = c->ep;
    ep_clock(ep, c->mt_now);
    ep->st.tx_packets += c->mt_packets;
    ep->st.tx_bytes += c->mt_bytes;
    c->mt_packets = c->mt_bytes = 0;
    ep_update(c);
}

int conn_put_owed_ack(const tp_conn *c, uint64_t now, v2_writer *w)
{
    v2_range rg[TP_ACK_RANGES_SENT];
    size_t nr = 0, save = w->len;
    uint32_t i = c->rx_pns.n;
    /* The caller's time may be from before the newest arrival (a round that
     * read its sockets meanwhile): then it is acknowledged at once. */
    uint64_t delay = now > c->largest_rx_time ? now - c->largest_rx_time : 0;
    while (i > 0 && nr < TP_ACK_RANGES_SENT) {
        i--;
        rg[nr].largest = c->rx_pns.r[i].e - 1u;
        rg[nr].smallest = c->rx_pns.r[i].s;
        nr++;
    }
    v2_put_ack(w, rg, nr, delay);
    if (w->err) { /* not enough room for every range: just the newest */
        w->err = 0;
        w->len = save;
        v2_put_ack(w, rg, 1, delay);
    }
    if (!w->err)
        return 1;
    w->err = 0;
    w->len = save;
    return 0;
}

static int packet_begin(tp_conn *c, uint64_t now, tp_packet *p, int mt)
{
    size_t room, cap;
    int can_record, keepalive;
    if (c == NULL)
        return -1;
    p->mt = mt;
    if (mt) {
        if (now > c->mt_now)
            c->mt_now = now;
    } else {
        ep_clock(c->ep, now);
    }
    if (c->state != CS_ESTABLISHED && !(c->state == CS_CLOSING && c->close_send))
        return -1;
    p->c = c;
    p->now = now;
    p->pn = c->next_pn;
    p->pn_len = v2_pn_len(p->pn, c->largest_acked);
    p->hdr_len = v2_write_short_header(p->hdr, sizeof p->hdr, c->remote_cid, p->pn, p->pn_len);
    p->ack_eliciting = p->has_data = p->data_allowed = p->has_ack = p->has_token = p->has_stream = 0;
    p->has_time_req = p->has_time_resp = 0;
    p->has_ackf = 0;
    p->stream_off = 0;
    p->stream_len = 0;
    p->dg_first = 0;
    p->dg_count = 0;
    p->max_pt = packet_room(c);
    if (p->max_pt == 0)
        return -1;
    v2_writer_init(&p->w, p->pt, p->max_pt);

    if (c->state == CS_CLOSING) {
        v2_put_close(&p->w, c->close_code, c->close_reason, c->close_reason_len);
        if (p->w.err) { /* little may go to this address: the code is what counts */
            v2_writer_init(&p->w, p->pt, p->max_pt);
            v2_put_close(&p->w, c->close_code, c->close_reason, 0);
        }
        return 0;
    }

    can_record = record_at(c, now) <= now;
    if (can_record && sent_room(c) != 0) {
        c->rec_retry = now + TP_REC_RETRY_US;
        can_record = 0;
    }
    keepalive = now >= keepalive_due(c, now);

    /* The ACK leaves room for the PATH frames after it, and it and the
     * TIME_RESPONSE for a PING. (In a packet of full size there is room for
     * all frames up to the data at once: under 500 bytes.) */
    cap = p->w.cap;
    p->w.cap = cap - (c->path_resp_pending ? 1u + V2_PATH_DATA_LEN : 0u) -
               (c->path_chal_pending ? 1u + V2_PATH_DATA_LEN : 0u) - 1u;
    if (c->ack_pending && c->rx_pns.n)
        p->has_ack = conn_put_owed_ack(c, now, &p->w);
    p->w.cap = cap;
    if (c->path_resp_pending)
        v2_put_path(&p->w, V2_FRAME_PATH_RESPONSE, c->path_resp);
    if (c->path_chal_pending)
        v2_put_path(&p->w, V2_FRAME_PATH_CHALLENGE, c->path_chal);
    if (c->time_resp_pending) {
        size_t save = p->w.len;
        p->w.cap = cap - 1u;
        v2_put_time_response(&p->w, c->time_t1, (uint64_t)((int64_t)c->time_t2 + c->ep->cfg.time_offset_us),
                             (uint64_t)((int64_t)now + c->ep->cfg.time_offset_us));
        p->has_time_resp = !p->w.err;
        if (p->w.err) { /* it goes with a later packet */
            p->w.err = 0;
            p->w.len = save;
        }
        p->w.cap = cap;
    }
    if (can_record && token_due(c)) {
        v2_put_resume_token(&p->w, c->rtok, c->rtok_len);
        p->has_token = 1;
        p->ack_eliciting = 1;
    }
    if (can_record && c->ackf_state == 1 && !c->path_validating) {
        v2_put_ack_frequency(&p->w, c->ackf_seq, c->ackf_want);
        p->has_ackf = 1;
        p->ack_eliciting = 1;
    }
    if (c->initiator && (now >= c->time_next_req || keepalive)) {
        v2_put_time_request(&p->w, now);
        p->ack_eliciting = 1;
        p->has_time_req = 1;
    }
    if (c->path_resp_pending || c->path_chal_pending)
        p->ack_eliciting = 1;
    /* A responder's keepalive only has to exist: any packet will do. */
    if (!p->ack_eliciting &&
        (c->ping_pending || c->probe_pending || (keepalive && (c->initiator || p->w.len == 0)))) {
        v2_put_ping(&p->w);
        p->ack_eliciting = 1;
    }
    p->data_allowed = can_record && cc_can_send(&c->cc, now, c->bytes_in_flight);
    if (p->w.err) { /* cannot be: see above */
        p->w.err = 0;
        p->w.len = 0;
        return -1;
    }

    if (p->data_allowed && stream_has_data(c)) {
        size_t reserve = stream_leaves(c), budget;
        room = p->w.cap - p->w.len;
        if (room > reserve + 16u) {
            uint64_t off, end;
            size_t len;
            budget = room - reserve - 12u; /* type + offset varint (8) + length varint (2) + 1 */
            if (c->sretx.n) {
                off = c->sretx.r[0].s;
                end = c->sretx.r[0].e;
            } else {
                off = c->snext;
                end = min64(c->sbase + c->slen, c->sbase + TP_STREAM_WINDOW);
            }
            len = end - off < budget ? (size_t)(end - off) : budget;
            if (len > 0) {
                v2_put_stream(&p->w, off, c->sbuf + c->shead + (size_t)(off - c->sbase), len);
                if (c->sretx.n)
                    rset_remove(&c->sretx, off, off + len);
                else
                    c->snext = off + len;
                p->has_stream = 1;
                p->stream_off = off;
                p->stream_len = len;
                p->has_data = 1;
                p->ack_eliciting = 1;
            }
        }
    }
    if (p->w.len == 0 && !p->data_allowed)
        return -1;
    return 0;
}

size_t tp_packet_room(const tp_packet *p)
{
    if (!p->data_allowed || p->w.err)
        return 0;
    return p->w.cap - p->w.len;
}

int tp_packet_add_datagram(tp_packet *p, uint8_t type, const void *body, size_t len, uint64_t cookie)
{
    tp_conn *c = p->c;
    if (!p->data_allowed || v2_datagram_overhead(len) + len > tp_packet_room(p) || p->dg_count >= 0xFFFFu)
        return -1;
    if (p->dg_count == 0)
        p->dg_first = c->dg_next;
    if (dgrec_push(c, p, cookie) != 0) {
        c->rec_retry = p->now + TP_REC_RETRY_US;
        return -1;
    }
    v2_put_datagram(&p->w, type, body, len);
    p->dg_count++;
    p->has_data = 1;
    p->ack_eliciting = 1;
    return 0;
}

/* Add queued datagrams, most important first, while they fit. */
static void add_queued(tp_packet *p)
{
    tp_conn *c = p->c;
    while (c->nlive > 0 && p->data_allowed) {
        size_t i, best = (size_t)-1, room = tp_packet_room(p);
        for (i = 0; i < c->ndgq; i++) {
            const tp_dgq *d = &c->dgq[i];
            if (d->dropped || v2_datagram_overhead(d->len) + d->len > room)
                continue;
            if (best == (size_t)-1 || d->prio < c->dgq[best].prio ||
                (d->prio == c->dgq[best].prio && d->enq < c->dgq[best].enq))
                best = i;
        }
        if (best == (size_t)-1)
            return;
        {
            tp_dgq d = c->dgq[best];
            if (tp_packet_add_datagram(p, d.type, d.data, d.len, d.cookie) != 0)
                return;
            free(d.data);
            c->dgq_bytes -= d.len;
            c->nlive--;
            memmove(c->dgq + best, c->dgq + best + 1, (c->ndgq - best - 1u) * sizeof *c->dgq);
            c->ndgq--;
        }
    }
}

size_t tp_conn_packet_finish(tp_packet *p, uint8_t *out, size_t cap, tp_addr *to)
{
    tp_conn *c = p->c;
    size_t size, room_left;
    if (c->state == CS_ESTABLISHED)
        add_queued(p);
    if (p->w.len == 0 || p->w.err || cap < p->hdr_len + p->w.len + V2_TAG_LEN) {
        if (!p->mt)
            ep_update(c);
        return 0;
    }
    size = p->hdr_len + p->w.len + V2_TAG_LEN;
    memcpy(out, p->hdr, p->hdr_len);
    aead_seal(c->tx_key, p->pn, p->hdr, p->hdr_len, p->pt, p->w.len, out + p->hdr_len, out + p->hdr_len + p->w.len);
    room_left = p->w.cap - p->w.len;

    if (p->ack_eliciting && sent_room(c) == 0) {
        tp_sent *s = sent_at(c, c->sent_n);
        c->sent_n++;
        memset(s, 0, sizeof *s);
        s->pn = p->pn;
        s->flags = (uint8_t)(SF_USED | SF_ELICITING | (p->has_data ? SF_DATA : 0u) |
                             (p->has_token ? SF_TOKEN : 0u) | (p->has_stream ? SF_STREAM : 0u) |
                             (p->has_ackf ? SF_ACKFREQ : 0u));
        s->stream_off = p->stream_off;
        s->stream_len = (uint32_t)p->stream_len;
        s->dg_first = p->dg_first;
        s->dg_count = (uint16_t)p->dg_count;
        cc_on_sent(&c->cc, p->now, (uint32_t)size, p->has_data, c->bytes_in_flight, &s->cc);
        c->bytes_in_flight += size;
        c->eliciting_in_flight++;
        c->avg_pkt = c->avg_pkt ? (uint32_t)((7u * (uint64_t)c->avg_pkt + size) / 8u) : (uint32_t)size;
        if (p->has_ackf) {
            c->ackf_sent = c->ackf_want;
            c->ackf_seq++;
            c->ackf_state = 2;
        }
    } else {
        tp_cc_pkt dummy;
        cc_on_sent(&c->cc, p->now, (uint32_t)size, 0, c->bytes_in_flight, &dummy);
    }
    if (p->ack_eliciting)
        c->last_eliciting_sent = p->now;
    if (p->data_allowed && room_left > 200u && !stream_has_data(c) && c->nlive == 0)
        cc_app_limited(&c->cc, c->bytes_in_flight);
    if (p->has_ack) {
        c->ack_pending = 0;
        c->ack_immediate = 0;
        c->unacked_eliciting = 0;
    }
    if (c->state == CS_CLOSING)
        c->close_send = 0;
    c->path_resp_pending = 0;
    if (c->path_chal_pending) {
        c->path_chal_pending = 0;
        c->path_resend = p->now + conn_pto(c);
    }
    if (p->has_time_resp)
        c->time_resp_pending = 0;
    if (p->has_time_req) {
        c->time_reqs++;
        c->time_next_req = p->now + (c->time_reqs < TIME_BURST ? TIME_BURST_US : c->ep->cfg.time_sync_interval_us);
    }
    if (p->ack_eliciting) {
        c->ping_pending = 0;
        c->probe_pending = 0;
    }
    if (p->has_token && c->rtok_state == 1)
        c->rtok_state = 2;
    if (p->has_ackf && c->ackf_state == 1) { /* sent without a record: never resolves, so send again */
        c->ackf_sent = c->ackf_want;
        c->ackf_seq++;
    }
    if (c->path_validating)
        c->path_tx += size;
    if (c->initiator && p->now > c->last_rx + c->ep->cfg.keepalive_us)
        c->last_probe = p->now;
    if (c->voice_on)
        voice_slot_clear(c, p->pn);
    c->next_pn++;
    c->last_tx = p->now;
    c->st_sent++;
    c->st_bytes_sent += size;
    *to = c->addr;
    if (p->mt) {
        c->mt_packets++;
        c->mt_bytes += size;
        return size;
    }
    c->ep->st.tx_packets++;
    c->ep->st.tx_bytes += size;
    ep_update(c);
    return size;
}

uint64_t tp_conn_data_ready_at(tp_conn *c, uint64_t now)
{
    if (c == NULL || !alive(c))
        return UINT64_MAX;
    return max64(record_at(c, now), cc_ready_at(&c->cc, now, c->bytes_in_flight));
}

/* ---- scheduling ----------------------------------------------------------------------------- */

int conn_wants_send(tp_conn *c, uint64_t now)
{
    switch (c->state) {
    case CS_CLOSING:
        return c->close_send && !amp_blocked(c);
    case CS_CLIENT_INITIAL:
        return c->hs_send_now || now >= c->hs_next_send;
    case CS_SERVER_HANDSHAKE:
        return c->hs_send_now;
    case CS_ESTABLISHED:
        if (amp_blocked(c))
            return 0;
        if (c->ack_pending && (c->ack_immediate || now >= c->ack_deadline))
            return 1;
        if (control_at(c, now) <= now)
            return 1;
        if (time_req_due(c, now))
            return 1;
        if (now >= keepalive_due(c, now))
            return 1;
        return data_at(c, now) <= now;
    default:
        return 0;
    }
}

/* A peer that was last heard at `since` is given up after `limit` of
 * silence, but not in the first moments after we were away ourselves. */
static uint64_t given_up_at(const tp_conn *c, uint64_t since, uint64_t limit)
{
    uint64_t at = since + limit;
    return c->ep->back ? max64(at, c->ep->back + min64(TP_BACK_US, limit)) : at;
}

static uint64_t silent_until(const tp_conn *c)
{
    const tp_config *cfg = &c->ep->cfg;
    return given_up_at(c, c->last_rx, c->initiator ? cfg->failover_us : cfg->idle_timeout_us);
}

/* When the server's word that it does not know the connection counts: twice
 * said, and nothing from the server itself for two PTOs: the PING and the
 * probe one PTO after it would both have been lost. (The next probe is due
 * after three.) Until then it may be anybody's. */
static uint64_t unknown_at(const tp_conn *c)
{
    return c->unk_n < 2u ? UINT64_MAX : c->unk_at + max64(2u * conn_pto(c), TP_UNKNOWN_US);
}

void conn_unknown(tp_conn *c, uint64_t now)
{
    if (c->unk_n == 0) {
        c->unk_at = now;
        c->ping_pending = 1; /* a server that is there answers this */
    }
    if (c->unk_n < 2u)
        c->unk_n++; /* and conn_on_timer does the rest */
}

uint64_t conn_deadline(tp_conn *c, uint64_t now)
{
    const tp_config *cfg = &c->ep->cfg;
    uint64_t d = UINT64_MAX;
    switch (c->state) {
    case CS_CLOSING:
    case CS_DRAINING:
        return conn_wants_send(c, now) ? now : c->drain_until;
    case CS_CLIENT_INITIAL:
        if (c->hs_send_now)
            return now;
        return min64(c->hs_next_send, silent_until(c));
    case CS_SERVER_HANDSHAKE:
        if (c->hs_send_now)
            return now;
        return given_up_at(c, c->created, cfg->handshake_timeout_us);
    case CS_ESTABLISHED:
        break;
    default:
        return UINT64_MAX;
    }
    if (amp_blocked(c)) /* nothing can go out until the new path sends more or validation ends */
        return min64(c->path_deadline, silent_until(c));
    if (c->ack_pending)
        d = min64(d, c->ack_immediate ? now : c->ack_deadline);
    d = min64(d, control_at(c, now));
    if (c->loss_time)
        d = min64(d, c->loss_time);
    if (c->eliciting_in_flight)
        d = min64(d, c->last_eliciting_sent + (conn_pto(c) << min64(c->pto_count, PTO_MAX_SHIFT)));
    d = min64(d, keepalive_due(c, now));
    d = min64(d, min64(silent_until(c), unknown_at(c)));
    if (c->initiator && c->time_reqs < TIME_BURST)
        d = min64(d, c->time_next_req);
    if (c->nlive) {
        size_t i;
        for (i = 0; i < c->ndgq; i++)
            if (!c->dgq[i].dropped)
                d = min64(d, c->dgq[i].enq + cfg->dgram_max_age_us);
    }
    d = min64(d, data_at(c, now));
    if (c->path_validating)
        d = min64(d, min64(c->path_deadline, c->path_chal_pending ? now : c->path_resend));
    if (c->ndgq > c->nlive)
        d = now; /* dropped datagrams to report */
    return d;
}

void conn_on_timer(tp_conn *c, uint64_t now)
{
    const tp_config *cfg = &c->ep->cfg;
    switch (c->state) {
    case CS_CLOSING:
    case CS_DRAINING:
        if (now >= c->drain_until)
            ep_kill(c);
        return;
    case CS_CLIENT_INITIAL:
        if (now >= silent_until(c))
            ep_client_failover(c, now);
        return;
    case CS_SERVER_HANDSHAKE:
        if (now >= given_up_at(c, c->created, cfg->handshake_timeout_us))
            conn_close_why(c, now, TP_CLOSE_HANDSHAKE_TIMEOUT, TR(common_transport_handshake_timeout));
        return;
    case CS_ESTABLISHED:
        break;
    default:
        return;
    }
    dgq_flush_dropped(c);
    if (!alive(c))
        return;
    if (now >= silent_until(c)) {
        if (c->initiator)
            ep_client_failover(c, now);
        else
            conn_close_why(c, now, TP_CLOSE_IDLE, TR(common_transport_idle_timeout));
        return;
    }
    if (now >= unknown_at(c)) {
        ep_client_again(c, now);
        return;
    }
    if (c->loss_time && now >= c->loss_time)
        detect_lost(c, now);
    if (!alive(c))
        return;
    if (c->eliciting_in_flight &&
        now >= c->last_eliciting_sent + (conn_pto(c) << min64(c->pto_count, PTO_MAX_SHIFT))) {
        if (c->pto_count < 16u)
            c->pto_count++;
        c->probe_pending = 1;
        c->last_eliciting_sent = now; /* re-arm from the probe */
    }
    if (c->nlive) {
        size_t i;
        for (i = 0; i < c->ndgq; i++)
            if (!c->dgq[i].dropped && c->dgq[i].enq + cfg->dgram_max_age_us <= now)
                dgq_mark_dropped(c, i);
        dgq_flush_dropped(c);
        if (!alive(c))
            return;
    }
    if (c->path_validating) {
        if (now >= c->path_deadline) {
            c->addr = c->path_old;
            c->path_validating = 0;
            c->path_chal_pending = 0;
        } else if (!c->path_chal_pending && now >= c->path_resend) {
            c->path_chal_pending = 1;
        }
    }
}

size_t conn_produce(tp_conn *c, uint64_t now, uint8_t *out, size_t cap, tp_addr *to)
{
    tp_packet p;
    switch (c->state) {
    case CS_CLIENT_INITIAL:
        if (c->hs_send_now || now >= c->hs_next_send) {
            size_t n = ep_client_initial(c, now, out, cap);
            uint16_t r = 0;
            if (c->hs_rto == 0)
                c->hs_rto = HS_RETRANSMIT_US;
            ep_random(c->ep, &r, sizeof r);
            c->hs_send_now = 0;
            /* the delay, randomized by +-25% */
            c->hs_next_send = now + c->hs_rto * 3u / 4u + (c->hs_rto / 2u) * r / 65536u;
            c->hs_rto = c->hs_rto * 2u > HS_RETRANSMIT_MAX_US ? HS_RETRANSMIT_MAX_US : c->hs_rto * 2u;
            if (n) {
                *to = c->addr;
                c->last_tx = now;
            }
            return n;
        }
        return 0;
    case CS_SERVER_HANDSHAKE:
        if (c->hs_send_now && c->hs_blob != NULL && cap >= c->hs_blob_len) {
            c->hs_send_now = 0;
            memcpy(out, c->hs_blob, c->hs_blob_len);
            *to = c->addr;
            c->last_tx = now;
            return c->hs_blob_len;
        }
        c->hs_send_now = 0;
        return 0;
    case CS_ESTABLISHED:
        dgq_flush_dropped(c);
        if (!alive(c))
            return 0;
        /* fall through */
    case CS_CLOSING:
        if (tp_conn_packet_begin(c, now, &p) != 0)
            return 0;
        return tp_conn_packet_finish(&p, out, cap, to);
    default:
        return 0;
    }
}

/* ---- accessors -------------------------------------------------------------------------- */

void tp_conn_set_user(tp_conn *c, void *user)
{
    if (c != NULL)
        c->user = user;
}

void *tp_conn_user(const tp_conn *c) { return c ? c->user : NULL; }

int tp_conn_established(const tp_conn *c) { return c != NULL && c->state == CS_ESTABLISHED; }

int tp_conn_handshake_hash(const tp_conn *c, uint8_t out[64])
{
    uint8_t any = 0;
    size_t i;
    if (c == NULL)
        return -1;
    for (i = 0; i < sizeof c->hs_hash; i++)
        any |= c->hs_hash[i];
    if (any == 0)
        return -1; /* not computed yet (a real hash is never all zero) */
    memcpy(out, c->hs_hash, sizeof c->hs_hash);
    return 0;
}

int tp_conn_set_resume_token(tp_conn *c, const void *token, size_t len)
{
    if (c == NULL || !alive(c) || c->initiator || len == 0 || len > TP_MAX_RESUME)
        return -1;
    memcpy(c->rtok, token, len);
    c->rtok_len = len;
    c->rtok_state = 1;
    ep_ready(c);
    return 0;
}

void tp_conn_get_stats(const tp_conn *c, tp_conn_stats *st)
{
    memset(st, 0, sizeof *st);
    if (c == NULL)
        return;
    st->srtt_us = c->srtt;
    st->rttvar_us = c->rttvar;
    st->min_rtt_us = c->min_rtt == UINT64_MAX ? 0 : c->min_rtt;
    st->latest_rtt_us = c->latest_rtt;
    st->cwnd = c->cc.cwnd;
    st->pacing_rate = c->cc.pacing_rate;
    st->btl_bw = c->cc.btl_bw;
    st->bytes_in_flight = c->bytes_in_flight;
    st->voice_sent = voice_sent(c);
    st->packets_sent = c->st_sent + st->voice_sent;
    st->packets_received = c->st_recv;
    st->packets_lost = c->st_lost;
    st->bytes_sent = c->st_bytes_sent + c->v_bytes;
    st->bytes_received = c->st_bytes_recv;
    st->dgrams_dropped = c->st_dg_dropped;
    st->voice_acked = c->st_v_acked;
    st->voice_lost = c->st_v_lost;
    st->voice_received = c->st_v_recv;
    st->voice_dropped_budget = c->st_v_budget;
    st->voice_dropped_path = c->st_v_path;
    st->voice_refused = c->st_v_refused;
    st->last_rx_us = c->last_rx;
    st->time_offset_us = c->time_offset;
    st->time_valid = c->time_valid;
    st->addr = c->addr;
    st->server_index = c->server_idx;
}
