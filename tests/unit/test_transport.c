/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 transport on the simulated network (sim.h): handshake, reliability,
 * datagram reporting, replay and spoofing, amplification, migration,
 * congestion control, keepalive cost, network time, failover, limits. */
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "sim.h"
#include "suites.h"

#include "core/thread.h"
#include "crypto/aead.h"
#include "crypto/noise.h"
#include "net/fjpool.h"
#include "transport/internal.h"
#include "transport/transport.h"
#include "v2/msg.h"

#define SEC 1000000ull
#define MS 1000ull

/* ---- application stand-in ------------------------------------------------------ */

#define DG_MAX 4096

typedef struct {
    int established, closed, failovers, addr_changed, time_samples, resume_tokens, accepts;
    int msgs, dgrams, acked, lost, msg_errors, events_after_close;
    uint64_t close_code;
    int close_remote;
    char close_reason[64];
    tp_conn *conn;
    int64_t time_offset;
    uint64_t time_rtt;
    uint32_t next_seq;
    uint64_t msg_bytes, dgram_bytes;
    uint8_t got_resume[TP_MAX_RESUME], got_hello[64], est_payload[64];
    size_t got_resume_len, got_hello_len, est_payload_len;
    uint8_t token[TP_MAX_RESUME];
    size_t token_len;
    size_t server_index;
    tp_addr new_addr;
    uint64_t established_at, failover_at;
    sim *s;
    /* datagram bookkeeping by cookie */
    uint8_t dg_state[DG_MAX]; /* 0 pending, 1 acked, 2 lost, 3 both/twice (error) */
    uint64_t dg_pn[DG_MAX];
    uint64_t dg_at[DG_MAX]; /* when the report arrived (sim time) */
    int refuse;
    const char *issue_token;
    /* key log (tp_config.keylog) */
    int keylogs;
    uint64_t kl_cid[4];
    uint8_t kl_key[4][32];
    /* voice frames received (on_voice) */
    int voices, voice_bad, voice_late, voice_twice;
    uint32_t voice_next;     /* the number after the highest so far */
    uint64_t voice_last;     /* sim time of the latest */
    uint64_t voice_wait_max; /* longest from microphone to on_voice */
    uint8_t voice_seen[8192];
} app;

static void keylog_cb(void *ud, uint64_t dcid, const uint8_t key[32])
{
    app *a = ud;
    if (a->keylogs < 4) {
        a->kl_cid[a->keylogs] = dcid;
        memcpy(a->kl_key[a->keylogs], key, 32);
    }
    a->keylogs++;
}

static void check_message(app *a, const uint8_t *p, size_t n)
{
    uint32_t seq;
    size_t i;
    if (n < 4) {
        a->msg_errors++;
        return;
    }
    seq = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    if (seq != a->next_seq)
        a->msg_errors++;
    for (i = 4; i < n; i++)
        if (p[i] != (uint8_t)(seq * 31u + i))
            a->msg_errors++;
    a->next_seq = seq + 1u;
}

static size_t make_message(uint8_t *p, uint32_t seq, size_t n)
{
    size_t i;
    p[0] = (uint8_t)(seq >> 24);
    p[1] = (uint8_t)(seq >> 16);
    p[2] = (uint8_t)(seq >> 8);
    p[3] = (uint8_t)seq;
    for (i = 4; i < n; i++)
        p[i] = (uint8_t)(seq * 31u + i);
    return n;
}

static void on_event(void *ud, const tp_event *ev)
{
    app *a = ud;
    if (a->closed && ev->conn == a->conn)
        a->events_after_close++;
    switch (ev->type) {
    case TP_EV_ESTABLISHED:
        a->established++;
        a->conn = ev->conn;
        a->server_index = ev->server_index;
        a->established_at = a->s ? a->s->now : 0;
        a->est_payload_len = ev->len < sizeof a->est_payload ? ev->len : sizeof a->est_payload;
        memcpy(a->est_payload, ev->data, a->est_payload_len);
        if (ev->resume_len) {
            a->got_resume_len = ev->resume_len;
            memcpy(a->got_resume, ev->resume, ev->resume_len);
        }
        if (a->issue_token != NULL)
            tp_conn_set_resume_token(ev->conn, a->issue_token, strlen(a->issue_token));
        break;
    case TP_EV_MESSAGE:
        a->msgs++;
        a->msg_bytes += ev->len;
        check_message(a, ev->data, ev->len);
        break;
    case TP_EV_DATAGRAM:
        a->dgrams++;
        a->dgram_bytes += ev->len;
        break;
    case TP_EV_DGRAM_ACKED:
    case TP_EV_DGRAM_LOST:
        if (ev->type == TP_EV_DGRAM_ACKED)
            a->acked++;
        else
            a->lost++;
        if (ev->cookie < DG_MAX) {
            a->dg_state[ev->cookie] = a->dg_state[ev->cookie] ? 3 : (ev->type == TP_EV_DGRAM_ACKED ? 1 : 2);
            a->dg_pn[ev->cookie] = ev->pn;
            a->dg_at[ev->cookie] = a->s ? a->s->now : 0;
        }
        break;
    case TP_EV_ADDRESS_CHANGED:
        a->addr_changed++;
        a->new_addr = ev->addr;
        break;
    case TP_EV_TIME_SAMPLE:
        a->time_samples++;
        a->time_offset = ev->offset_us;
        a->time_rtt = ev->rtt_us;
        break;
    case TP_EV_RESUME_TOKEN:
        a->resume_tokens++;
        a->token_len = ev->len;
        memcpy(a->token, ev->data, ev->len);
        break;
    case TP_EV_FAILOVER:
        a->failovers++;
        a->server_index = ev->server_index;
        a->failover_at = a->s ? a->s->now : 0;
        break;
    case TP_EV_CLOSED:
        a->closed++;
        a->close_code = ev->code;
        a->close_remote = ev->remote;
        {
            size_t n = ev->len < sizeof a->close_reason - 1 ? ev->len : sizeof a->close_reason - 1;
            memcpy(a->close_reason, ev->data, n);
            a->close_reason[n] = '\0';
        }
        break;
    }
}

static int on_accept(void *ud, const tp_accept_info *info, uint8_t *reply, size_t cap, size_t *reply_len,
                     void **user)
{
    app *a = ud;
    a->accepts++;
    if (a->refuse)
        return -1;
    a->got_hello_len = info->len < sizeof a->got_hello ? info->len : sizeof a->got_hello;
    memcpy(a->got_hello, info->payload, a->got_hello_len);
    a->got_resume_len = info->resume_len;
    memcpy(a->got_resume, info->resume, info->resume_len);
    if (cap >= 7) {
        memcpy(reply, "welcome", 7);
        *reply_len = 7;
    }
    *user = a;
    return 0;
}

/* ---- client/server pair ------------------------------------------------------------- */

typedef struct {
    sim s;
    app sa, ca;
    tp_config scfg, ccfg;
    tp_endpoint *srv, *cli;
    sim_node *ns, *nc;
    tp_peer peer;
    tp_conn *cc;
    tp_addr saddr, caddr;
    uint64_t chat_at;
} pair;

static void key_from(noise_keypair *kp, uint8_t tag)
{
    uint8_t priv[32];
    size_t i;
    for (i = 0; i < 32; i++)
        priv[i] = (uint8_t)(tag * 7u + i * 13u + 1u);
    noise_keypair_from_private(kp, priv);
}

static void pair_init(pair *p, uint64_t seed)
{
    memset(p, 0, sizeof *p);
    sim_init(&p->s, seed);
    p->sa.s = p->ca.s = &p->s;
    tp_config_default(&p->scfg);
    tp_config_default(&p->ccfg);
    key_from(&p->scfg.static_key, 1);
    key_from(&p->ccfg.static_key, 2);
    p->scfg.accept_incoming = 1;
    p->scfg.random = p->ccfg.random = sim_random_cb;
    p->scfg.random_ud = p->ccfg.random_ud = &p->s;
    p->scfg.on_event = p->ccfg.on_event = on_event;
    p->scfg.on_accept = on_accept;
    p->scfg.ud = &p->sa;
    p->ccfg.ud = &p->ca;
    p->saddr = sim_addr4(10, 0, 0, 1, 4000);
    p->caddr = sim_addr4(10, 0, 0, 2, 5000);
}

static void pair_start(pair *p, int64_t server_clock_offset)
{
    p->srv = tp_endpoint_new(&p->scfg, p->s.now + (uint64_t)(server_clock_offset > 0 ? server_clock_offset : 0));
    p->cli = tp_endpoint_new(&p->ccfg, p->s.now);
    p->ns = sim_add(&p->s, p->srv, &p->saddr, server_clock_offset);
    p->nc = sim_add(&p->s, p->cli, &p->caddr, 0);
    p->peer.addr = p->saddr;
    memcpy(p->peer.pub, p->scfg.static_key.pub, 32);
}

static void pair_connect(pair *p)
{
    p->cc = tp_endpoint_connect(p->cli, sim_node_now(p->nc), &p->peer, 1, "hello", 5, "resume-1", 8, &p->ca);
}

static void pair_free(pair *p)
{
    tp_endpoint_free(p->srv);
    tp_endpoint_free(p->cli);
    sim_free(&p->s);
}

/* A first INITIAL to the server with this public key. */
static size_t knocking(uint8_t out[V2_INITIAL_SIZE], const uint8_t pub[32], uint32_t version, uint64_t scid)
{
    uint8_t tok[TP_KNOCK_LEN];
    T_EQ_INT(knock_make(tok, pub, version, scid), 0);
    return v2_write_initial(out, V2_INITIAL_SIZE, version, 0, scid, tok, sizeof tok, NULL, 0);
}

static int both_up(void *ud)
{
    pair *p = ud;
    return p->sa.established > 0 && p->ca.established > 0;
}

static void set_links(pair *p, const sim_link *up, const sim_link *down)
{
    p->nc->out = *up;
    p->ns->out = *down;
}

/* ---- stand-in crypto API sanity (holds for the real implementation too) ------------- */

static void test_crypto_api(void)
{
    noise_keypair si, sr;
    noise_handshake hi, hr;
    uint8_t m1[256], m2[256], pl[256], ki_s[32], ki_r[32], kr_s[32], kr_r[32], ct[64], tag[16], back[64];
    size_t n1, n2, pll;
    T_CASE("Noise IK handshake and AEAD round trip");
    key_from(&si, 3);
    key_from(&sr, 4);
    T_EQ_INT(noise_ik_init(&hi, NOISE_INITIATOR, &si, sr.pub, (const uint8_t *)"p", 1), 0);
    T_EQ_INT(noise_ik_init(&hr, NOISE_RESPONDER, &sr, NULL, (const uint8_t *)"p", 1), 0);
    T_EQ_INT(noise_ik_write_message(&hi, (const uint8_t *)"abc", 3, m1, sizeof m1, &n1), 0);
    T_EQ_INT(n1, 3 + NOISE_IK_MSG1_OVERHEAD);
    {
        noise_handshake bad = hr;
        m1[n1 - 1] ^= 1;
        T_EQ_INT(noise_ik_read_message(&bad, m1, n1, pl, sizeof pl, &pll), -1);
        m1[n1 - 1] ^= 1;
    }
    T_EQ_INT(noise_ik_read_message(&hr, m1, n1, pl, sizeof pl, &pll), 0);
    T_EQ_MEM(pl, pll, "abc");
    T_ASSERT(memcmp(noise_ik_remote_static(&hr), si.pub, 32) == 0);
    T_EQ_INT(noise_ik_write_message(&hr, (const uint8_t *)"xy", 2, m2, sizeof m2, &n2), 0);
    T_EQ_INT(n2, 2 + NOISE_IK_MSG2_OVERHEAD);
    T_EQ_INT(noise_ik_read_message(&hi, m2, n2, pl, sizeof pl, &pll), 0);
    T_EQ_MEM(pl, pll, "xy");
    T_EQ_INT(noise_ik_complete(&hi), 1);
    T_EQ_INT(noise_ik_split(&hi, ki_s, ki_r), 0);
    T_EQ_INT(noise_ik_split(&hr, kr_s, kr_r), 0);
    T_ASSERT(memcmp(ki_s, kr_r, 32) == 0);
    T_ASSERT(memcmp(ki_r, kr_s, 32) == 0);
    T_ASSERT(memcmp(ki_s, ki_r, 32) != 0);
    aead_seal(ki_s, 7, (const uint8_t *)"hd", 2, (const uint8_t *)"secret", 6, ct, tag);
    T_EQ_INT(aead_open(kr_r, 7, (const uint8_t *)"hd", 2, ct, 6, tag, back), 0);
    T_EQ_MEM(back, 6, "secret");
    T_EQ_INT(aead_open(kr_r, 8, (const uint8_t *)"hd", 2, ct, 6, tag, back), -1);
    T_EQ_INT(aead_open(kr_r, 7, (const uint8_t *)"hX", 2, ct, 6, tag, back), -1);
    ct[0] ^= 1;
    T_EQ_INT(aead_open(kr_r, 7, (const uint8_t *)"hd", 2, ct, 6, tag, back), -1);
    {
        /* wrong responder key: message 1 does not decrypt */
        noise_keypair other;
        noise_handshake h1, h2;
        key_from(&other, 9);
        noise_ik_init(&h1, NOISE_INITIATOR, &si, other.pub, (const uint8_t *)"p", 1);
        noise_ik_init(&h2, NOISE_RESPONDER, &sr, NULL, (const uint8_t *)"p", 1);
        noise_ik_write_message(&h1, NULL, 0, m1, sizeof m1, &n1);
        T_EQ_INT(noise_ik_read_message(&h2, m1, n1, pl, sizeof pl, &pll), -1);
    }
}

/* ---- handshake ------------------------------------------------------------------------- */

static void test_handshake_basic(void)
{
    pair p;
    sim_link l;
    tp_endpoint_stats st;
    T_CASE("handshake: retry, Noise IK, payloads, key confirmation");
    pair_init(&p, 1);
    pair_start(&p, 0);
    memset(&l, 0, sizeof l);
    l.delay_us = 20 * MS;
    set_links(&p, &l, &l);
    pair_connect(&p);
    T_ASSERT(p.cc != NULL);
    T_EQ_INT(sim_run(&p.s, p.s.now + 5 * SEC, both_up, &p), 1);
    T_EQ_INT(p.ca.established, 1);
    T_EQ_INT(p.sa.established, 1);
    T_EQ_MEM(p.sa.got_hello, p.sa.got_hello_len, "hello");
    T_EQ_MEM(p.sa.got_resume, p.sa.got_resume_len, "resume-1");
    T_EQ_MEM(p.ca.est_payload, p.ca.est_payload_len, "welcome");
    T_EQ_MEM(p.sa.est_payload, p.sa.est_payload_len, "hello");
    tp_endpoint_get_stats(p.srv, &st);
    T_EQ_INT(st.retries_sent, 1);
    T_EQ_INT(st.handshakes_completed, 1);
    T_EQ_INT(st.conns, 1);
    T_EQ_INT(st.half_open, 0);
    /* INITIAL, RETRY, INITIAL, HANDSHAKE, first short packet: 2.5 round trips */
    T_ASSERT(p.sa.established_at - 1000000000ull <= 110 * MS);
    pair_free(&p);
}

/* Each side reports, per destination CID, the key that protects packets sent
 * to it: the client's send key under the server's CID is the server's receive
 * key there, and the other way round. */
static void test_keylog(void)
{
    pair p;
    sim_link l;
    int i;
    T_CASE("handshake: key log reports matching keys per destination CID");
    pair_init(&p, 7);
    p.scfg.keylog = p.ccfg.keylog = keylog_cb;
    pair_start(&p, 0);
    memset(&l, 0, sizeof l);
    l.delay_us = 10 * MS;
    set_links(&p, &l, &l);
    pair_connect(&p);
    T_EQ_INT(sim_run(&p.s, p.s.now + 5 * SEC, both_up, &p), 1);
    T_EQ_INT(p.ca.keylogs, 2);
    T_EQ_INT(p.sa.keylogs, 2);
    /* client: [0] its own CID + receive key, [1] the server's CID + send key;
     * server: [0] its own CID + receive key, [1] the client's CID + send key */
    T_ASSERT(p.ca.kl_cid[0] != 0 && p.sa.kl_cid[0] != 0 && p.ca.kl_cid[0] != p.sa.kl_cid[0]);
    T_ASSERT(p.ca.kl_cid[1] == p.sa.kl_cid[0]);
    T_ASSERT(p.sa.kl_cid[1] == p.ca.kl_cid[0]);
    T_ASSERT(memcmp(p.ca.kl_key[1], p.sa.kl_key[0], 32) == 0);
    T_ASSERT(memcmp(p.sa.kl_key[1], p.ca.kl_key[0], 32) == 0);
    for (i = 0; i < 32 && p.ca.kl_key[0][i] == p.ca.kl_key[1][i]; i++)
        ;
    T_ASSERT(i < 32); /* one key per direction */
    pair_free(&p);
}

/* ---- handshakes on other threads (tp_endpoint_set_offload) --------------------------- */

#define OFF_MAX 8

typedef struct {
    tp_endpoint *ep;
    tp_hs_job *job[OFF_MAX];
    uint64_t ready_at[OFF_MAX];
    size_t n, offered, max_n;
    uint64_t delay_us;
} offq;

static int off_fn(void *ud, tp_hs_job *j)
{
    offq *q = ud;
    q->offered++;
    if (q->n == OFF_MAX)
        return -1; /* run inline */
    q->job[q->n] = j;
    q->ready_at[q->n] = tp_endpoint_now(q->ep) + q->delay_us;
    q->n++;
    if (q->n > q->max_n)
        q->max_n = q->n;
    return 0;
}

static void off_thread(void *arg) { tp_hs_job_run(arg); }

/* The key work on a real thread (tsan checks it touches only the job),
 * finished on the "loop" once its delay has passed. */
static void off_run_job(tp_hs_job *j)
{
    thread_t t;
    if (thread_start(&t, off_thread, j) == 0)
        thread_join(t);
    else
        tp_hs_job_run(j);
}

static uint64_t off_pump(sim *s, sim_node *n, uint64_t now)
{
    offq *q = n->ud;
    uint64_t next = UINT64_MAX;
    size_t i = 0;
    (void)s;
    while (i < q->n) {
        if (q->ready_at[i] <= now) {
            tp_hs_job *j = q->job[i];
            q->n--;
            q->job[i] = q->job[q->n];
            q->ready_at[i] = q->ready_at[q->n];
            off_run_job(j);
            tp_endpoint_handshake_done(n->ep, now, j);
        } else {
            if (q->ready_at[i] < next)
                next = q->ready_at[i];
            i++;
        }
    }
    return next;
}

static void test_handshake_offload(void)
{
    pair p;
    offq q;
    sim_link l;
    tp_endpoint_stats st;
    tp_conn *c2;
    T_CASE("handshake: key work on another thread, bounded queue, retransmits absorbed");
    pair_init(&p, 131);
    pair_start(&p, 0);
    memset(&q, 0, sizeof q);
    q.ep = p.srv;
    q.delay_us = 700 * MS; /* slow workers: the client retransmits meanwhile */
    tp_endpoint_set_offload(p.srv, off_fn, &q, 1);
    p.ns->pump = off_pump;
    p.ns->ud = &q;
    memset(&l, 0, sizeof l);
    l.delay_us = 10 * MS;
    set_links(&p, &l, &l);
    pair_connect(&p);
    T_ASSERT(p.cc != NULL);
    /* A second connection while the first job is out: the queue (1) is full. */
    c2 = tp_endpoint_connect(p.cli, sim_node_now(p.nc), &p.peer, 1, NULL, 0, NULL, 0, NULL);
    T_ASSERT(c2 != NULL);
    sim_run(&p.s, p.s.now + 600 * MS, NULL, NULL);
    tp_endpoint_get_stats(p.srv, &st);
    T_EQ_INT(q.offered, 1); /* retransmits of the first INITIAL made no second job */
    T_EQ_INT(st.hs_pending, 1);
    T_EQ_INT(st.half_open, 1);
    T_ASSERT(st.rx_shed >= 1); /* the second waits its turn */
    T_EQ_INT(st.rx_replayed, 0);
    T_EQ_INT(p.sa.accepts, 0); /* the application hears of it only when the key work is done */
    T_EQ_INT(sim_run(&p.s, p.s.now + 10 * SEC, both_up, &p), 1);
    T_EQ_MEM(p.ca.est_payload, p.ca.est_payload_len, "welcome");
    sim_run(&p.s, p.s.now + 6 * SEC, NULL, NULL);
    T_ASSERT(tp_conn_established(c2));
    tp_endpoint_get_stats(p.srv, &st);
    T_EQ_INT(st.hs_pending, 0);
    T_EQ_INT(st.half_open, 0);
    T_EQ_INT(st.conns, 2);
    T_EQ_INT(st.handshakes_completed, 2);
    T_EQ_INT(q.offered, 2);
    {
        /* Channel binding works with the key work done elsewhere. */
        uint8_t h1[64], h2[64], hs[64];
        T_EQ_INT(tp_conn_handshake_hash(p.cc, h1), 0);
        T_EQ_INT(tp_conn_handshake_hash(c2, h2), 0);
        T_EQ_INT(tp_conn_handshake_hash(p.sa.conn, hs), 0);
        T_ASSERT(memcmp(hs, h1, 64) == 0 || memcmp(hs, h2, 64) == 0);
        T_ASSERT(memcmp(h1, h2, 64) != 0);
    }
    pair_free(&p);

    T_CASE("handshake: a busy endpoint sheds new handshakes, without RETRY, then accepts");
    pair_init(&p, 132);
    pair_start(&p, 0);
    set_links(&p, &l, &l);
    tp_endpoint_set_busy(p.srv, sim_node_now(p.ns) + SEC);
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 800 * MS, NULL, NULL);
    tp_endpoint_get_stats(p.srv, &st);
    T_EQ_INT(st.retries_sent, 0);
    T_ASSERT(st.rx_shed >= 1);
    T_EQ_INT(st.conns, 0);
    T_EQ_INT(sim_run(&p.s, p.s.now + 10 * SEC, both_up, &p), 1);
    pair_free(&p);

    T_CASE("handshake: a job outlives its endpoint and is discarded");
    pair_init(&p, 133);
    pair_start(&p, 0);
    memset(&q, 0, sizeof q);
    q.ep = p.srv;
    q.delay_us = 10 * SEC;
    tp_endpoint_set_offload(p.srv, off_fn, &q, 4);
    p.ns->pump = off_pump;
    p.ns->ud = &q;
    set_links(&p, &l, &l);
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 500 * MS, NULL, NULL);
    T_EQ_INT(q.n, 1);
    pair_free(&p); /* the waiting connection goes with the endpoint */
    off_run_job(q.job[0]);
    tp_hs_job_discard(q.job[0]);
}

/* A storm of new connections against an endpoint whose handshake workers
 * are slow and few: the connections already up keep exchanging datagrams
 * undisturbed, the key work out stays within its bound, the rest of the
 * storm is shed and gets in later. */
#define FLOOD_UP 8
#define FLOOD_STORM 30
#define FLOOD_EACH 10

typedef struct {
    tp_conn *c;
    uint64_t next_at, sent;
} flood_cli;

static uint64_t flood_pump(sim *s, sim_node *n, uint64_t now)
{
    flood_cli *f = n->ud;
    uint8_t body[64];
    (void)s;
    if (!tp_conn_established(f->c))
        return now + 10 * MS;
    while (now >= f->next_at) {
        memset(body, (int)f->sent, sizeof body);
        if (tp_conn_queue_datagram(f->c, 7, body, sizeof body, 0, f->sent) == 0)
            f->sent++;
        f->next_at += 50 * MS;
    }
    return f->next_at;
}

static void test_handshake_flood(void)
{
    sim s;
    tp_config scfg, ccfg;
    tp_endpoint *srv, *up[FLOOD_UP], *storm[FLOOD_STORM];
    app sa, stormapp;
    static app ua[FLOOD_UP]; /* not on the stack: Windows gives a thread 1-2 MB */
    flood_cli fc[FLOOD_UP];
    tp_conn *sc[FLOOD_STORM * FLOOD_EACH];
    tp_peer peer;
    tp_endpoint_stats st;
    offq q;
    sim_node *ns;
    uint64_t sent = 0, dgrams_before;
    int i, j, ok_up = 0, storm_up = 0, closed = 0;
    tp_addr saddr = sim_addr4(10, 3, 0, 1, 4000);
    T_CASE("handshake flood: established connections keep flowing, key work bounded, storm shed then admitted");
    sim_init(&s, 141);
    memset(&sa, 0, sizeof sa);
    memset(&stormapp, 0, sizeof stormapp);
    tp_config_default(&scfg);
    key_from(&scfg.static_key, 1);
    scfg.accept_incoming = 1;
    scfg.random = sim_random_cb;
    scfg.random_ud = &s;
    scfg.on_event = on_event;
    scfg.on_accept = on_accept;
    scfg.ud = &sa;
    scfg.handshake_rate = 0.0; /* one address may open many: the storm */
    scfg.max_half_open = 4096;
    srv = tp_endpoint_new(&scfg, s.now);
    ns = sim_add(&s, srv, &saddr, 0);
    memset(&q, 0, sizeof q);
    q.ep = srv;
    q.delay_us = 20 * MS; /* each handshake takes the workers 20 ms */
    tp_endpoint_set_offload(srv, off_fn, &q, 4);
    ns->pump = off_pump;
    ns->ud = &q;
    peer.addr = saddr;
    memcpy(peer.pub, scfg.static_key.pub, 32);
    for (i = 0; i < FLOOD_UP; i++) {
        tp_addr a = sim_addr4(10, 4, 0, (uint8_t)(i + 1), 5000);
        sim_node *n;
        memset(&ua[i], 0, sizeof ua[i]);
        ccfg = scfg;
        ccfg.accept_incoming = 0;
        ccfg.on_accept = NULL;
        key_from(&ccfg.static_key, (uint8_t)(20 + i));
        ccfg.ud = &ua[i];
        up[i] = tp_endpoint_new(&ccfg, s.now);
        n = sim_add(&s, up[i], &a, 0);
        n->out.delay_us = 5 * MS;
        memset(&fc[i], 0, sizeof fc[i]);
        fc[i].c = tp_endpoint_connect(up[i], s.now, &peer, 1, NULL, 0, NULL, 0, &ua[i]);
        n->pump = flood_pump;
        n->ud = &fc[i];
    }
    ns->out.delay_us = 5 * MS;
    sim_run(&s, s.now + 3 * SEC, NULL, NULL);
    for (i = 0; i < FLOOD_UP; i++) {
        ok_up += tp_conn_established(fc[i].c);
        fc[i].next_at = s.now;
    }
    T_EQ_INT(ok_up, FLOOD_UP);
    dgrams_before = (uint64_t)sa.dgrams;
    for (i = 0; i < FLOOD_UP; i++)
        sent += fc[i].sent;
    /* The storm: 300 connections at once from 30 addresses. */
    for (i = 0; i < FLOOD_STORM; i++) {
        tp_addr a = sim_addr4(10, 5, 0, (uint8_t)(i + 1), 6000);
        sim_node *n;
        ccfg = scfg;
        ccfg.accept_incoming = 0;
        ccfg.on_accept = NULL;
        ccfg.max_conns = 64;
        ccfg.max_half_open = 64;
        key_from(&ccfg.static_key, (uint8_t)(100 + i));
        ccfg.ud = &stormapp;
        storm[i] = tp_endpoint_new(&ccfg, s.now);
        n = sim_add(&s, storm[i], &a, 0);
        n->out.delay_us = 5 * MS;
        for (j = 0; j < FLOOD_EACH; j++)
            sc[i * FLOOD_EACH + j] = tp_endpoint_connect(storm[i], s.now, &peer, 1, NULL, 0, NULL, 0, NULL);
    }
    sim_run(&s, s.now + 4 * SEC, NULL, NULL);
    tp_endpoint_get_stats(srv, &st);
    T_ASSERT(q.max_n <= 4);
    T_ASSERT(st.rx_shed > 0);
    for (i = 0; i < FLOOD_UP; i++) {
        T_ASSERT(tp_conn_established(fc[i].c));
        closed += ua[i].closed + ua[i].failovers;
    }
    T_EQ_INT(closed, 0);
    /* Every datagram of the 4 s storm arrived (no loss on these links). */
    {
        uint64_t now_sent = 0;
        for (i = 0; i < FLOOD_UP; i++)
            now_sent += fc[i].sent;
        T_ASSERT(now_sent - sent >= (uint64_t)FLOOD_UP * 70u);
        T_ASSERT((uint64_t)sa.dgrams - dgrams_before + (uint64_t)FLOOD_UP >= now_sent - sent);
    }
    /* The storm gets in as the workers keep up (50 per second here). */
    sim_run(&s, s.now + 20 * SEC, NULL, NULL);
    for (i = 0; i < FLOOD_STORM * FLOOD_EACH; i++)
        storm_up += tp_conn_established(sc[i]);
    T_ASSERT(storm_up >= FLOOD_STORM * FLOOD_EACH * 9 / 10);
    for (i = 0; i < FLOOD_UP; i++)
        T_ASSERT(tp_conn_established(fc[i].c));
    for (i = 0; i < FLOOD_UP; i++)
        tp_endpoint_free(up[i]);
    for (i = 0; i < FLOOD_STORM; i++)
        tp_endpoint_free(storm[i]);
    tp_endpoint_free(srv);
    while (q.n > 0)
        tp_hs_job_discard(q.job[--q.n]);
    sim_free(&s);
}

static void test_handshake_loss(void)
{
    uint64_t seed;
    int ok = 0, total = 0;
    uint64_t worst = 0;
    T_CASE("handshake completes under 30% loss each way");
    for (seed = 100; seed < 130; seed++) {
        pair p;
        sim_link l;
        tp_endpoint_stats st;
        pair_init(&p, seed);
        pair_start(&p, 0);
        memset(&l, 0, sizeof l);
        l.delay_us = 30 * MS;
        l.jitter_us = 10 * MS;
        l.loss = 0.30;
        set_links(&p, &l, &l);
        pair_connect(&p);
        total++;
        if (sim_run(&p.s, p.s.now + 30 * SEC, both_up, &p)) {
            ok++;
            if (p.s.now - 1000000000ull > worst)
                worst = p.s.now - 1000000000ull;
        }
        /* Half-open leftovers from failed attempts expire. */
        sim_run(&p.s, p.s.now + 10 * SEC, NULL, NULL);
        tp_endpoint_get_stats(p.srv, &st);
        T_EQ_INT(st.half_open, 0);
        T_ASSERT(st.conns >= 1);
        pair_free(&p);
    }
    T_EQ_INT(ok, total);
    T_ASSERT(worst < 20 * SEC);
}

/* ---- reliable stream ------------------------------------------------------------------- */

typedef struct {
    pair *p;
    uint32_t sent_c, sent_s, target;
} rel_state;

static uint64_t pump_messages(sim *s, sim_node *n, uint64_t now)
{
    rel_state *r = n->ud;
    pair *p = r->p;
    uint8_t msg[TP_MAX_MESSAGE];
    (void)now;
    if (n == p->nc && p->ca.established) {
        while (r->sent_c < r->target) {
            size_t len = 4 + (size_t)(sim_rand(s) % 3000);
            make_message(msg, r->sent_c, len);
            if (tp_conn_send_message(p->cc, msg, len) != 0)
                break;
            r->sent_c++;
        }
    }
    if (n == p->ns && p->sa.established) {
        while (r->sent_s < r->target) {
            size_t len = 4 + (size_t)(sim_rand(s) % 600);
            make_message(msg, r->sent_s, len);
            if (tp_conn_send_message(p->sa.conn, msg, len) != 0)
                break;
            r->sent_s++;
        }
    }
    return UINT64_MAX;
}

static int all_delivered(void *ud)
{
    rel_state *r = ud;
    return r->p->sa.msgs >= (int)r->target && r->p->ca.msgs >= (int)r->target;
}

static void test_reliable(void)
{
    uint64_t seed;
    T_CASE("reliable messages: exactly once, in order, under loss/dup/reorder");
    for (seed = 1; seed <= 4; seed++) {
        pair p;
        sim_link l;
        rel_state r;
        pair_init(&p, seed * 77u);
        p.scfg.stream_send_max = 64u * 1024u;
        p.ccfg.stream_send_max = 64u * 1024u;
        pair_start(&p, 0);
        memset(&l, 0, sizeof l);
        l.delay_us = 25 * MS;
        l.jitter_us = 15 * MS;
        l.loss = 0.10;
        l.dup = 0.05;
        l.reorder = 0.10;
        l.reorder_us = 30 * MS;
        set_links(&p, &l, &l);
        memset(&r, 0, sizeof r);
        r.p = &p;
        r.target = 1500;
        p.nc->pump = p.ns->pump = pump_messages;
        p.nc->ud = p.ns->ud = &r;
        pair_connect(&p);
        T_EQ_INT(sim_run(&p.s, p.s.now + 600 * SEC, all_delivered, &r), 1);
        T_EQ_INT(p.sa.msgs, 1500);
        T_EQ_INT(p.ca.msgs, 1500);
        T_EQ_INT(p.sa.msg_errors, 0);
        T_EQ_INT(p.ca.msg_errors, 0);
        T_EQ_INT(p.sa.closed + p.ca.closed, 0);
        /* acknowledged data is released */
        sim_run(&p.s, p.s.now + 2 * SEC, NULL, NULL);
        T_EQ_INT(tp_conn_stream_pending(p.cc), 0);
        T_EQ_INT(tp_conn_stream_pending(p.sa.conn), 0);
        pair_free(&p);
    }
}

static void test_stream_limits(void)
{
    pair p;
    uint8_t *big;
    int i, refused = 0;
    T_CASE("reliable send limits");
    pair_init(&p, 5);
    p.ccfg.stream_send_max = 8192;
    pair_start(&p, 0);
    pair_connect(&p);
    T_EQ_INT(tp_conn_send_message(p.cc, "x", 1), -1); /* not established yet */
    sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
    big = calloc(1, TP_MAX_MESSAGE + 1);
    T_EQ_INT(tp_conn_send_message(p.cc, big, TP_MAX_MESSAGE + 1), -1);
    for (i = 0; i < 10; i++)
        refused += tp_conn_send_message(p.cc, big, 1000) != 0;
    T_ASSERT(refused > 0);
    T_ASSERT(tp_conn_stream_pending(p.cc) <= 8192);
    /* an empty message is a message */
    T_EQ_INT(tp_conn_send_message(p.cc, NULL, 0), 0);
    free(big);
    pair_free(&p);
}

/* ---- datagrams --------------------------------------------------------------------------- */

typedef struct {
    pair *p;
    uint64_t next_at, count, max;
    uint64_t largest_pn;
    uint8_t *delivered; /* by packet number */
    size_t cap;
} dg_state;

static uint64_t pump_datagrams(sim *s, sim_node *n, uint64_t now)
{
    dg_state *d = n->ud;
    uint8_t body[200];
    (void)s;
    if (!d->p->ca.established || d->count >= d->max)
        return UINT64_MAX;
    while (now >= d->next_at && d->count < d->max) {
        memset(body, (int)d->count, sizeof body);
        T_EQ_INT(tp_conn_queue_datagram(d->p->cc, 7, body, 100 + d->count % 100, 1, d->count), 0);
        d->count++;
        d->next_at = now + 20 * MS;
    }
    return d->next_at;
}

static void tap_pns(void *ud, const sim_node *at, const tp_addr *src, const tp_addr *dst, const uint8_t *pkt,
                    size_t n, int delivered)
{
    dg_state *d = ud;
    v2_header h;
    (void)src;
    (void)dst;
    if (!delivered || at != d->p->ns || v2_parse_header(pkt, n, &h) != 0 || h.type != V2_PKT_SHORT)
        return;
    {
        uint64_t pn = v2_pn_decode(d->largest_pn, h.pn_truncated, h.pn_len);
        if (d->largest_pn == UINT64_MAX || pn > d->largest_pn)
            d->largest_pn = pn;
        if (pn < d->cap)
            d->delivered[pn] = 1;
    }
}

static void test_datagram_reports(void)
{
    pair p;
    sim_link l;
    dg_state d;
    uint64_t i;
    int wrong = 0, missing = 0, twice = 0;
    T_CASE("datagram ack/loss reports match what the network did");
    pair_init(&p, 9);
    pair_start(&p, 0);
    memset(&l, 0, sizeof l);
    l.delay_us = 30 * MS;
    l.loss = 0.20;
    set_links(&p, &l, &l);
    memset(&d, 0, sizeof d);
    d.p = &p;
    d.max = 1000;
    d.largest_pn = UINT64_MAX;
    d.cap = 100000;
    d.delivered = calloc(d.cap, 1);
    p.nc->pump = pump_datagrams;
    p.nc->ud = &d;
    p.s.tap = tap_pns;
    p.s.tap_ud = &d;
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 40 * SEC, NULL, NULL);
    T_EQ_INT(d.count, 1000);
    T_EQ_INT(p.ca.acked + p.ca.lost, 1000);
    for (i = 0; i < 1000; i++) {
        uint8_t st = p.ca.dg_state[i];
        if (st == 0)
            missing++;
        else if (st == 3)
            twice++;
        else if (p.ca.dg_pn[i] != TP_PN_NONE && p.ca.dg_pn[i] < d.cap &&
                 (st == 1) != (d.delivered[p.ca.dg_pn[i]] == 1))
            wrong++;
    }
    T_EQ_INT(missing, 0);
    T_EQ_INT(twice, 0);
    T_EQ_INT(wrong, 0);
    T_EQ_INT(p.sa.dgrams, p.ca.acked);
    T_ASSERT(p.ca.lost > 100 && p.ca.lost < 350);
    free(d.delivered);
    pair_free(&p);
}

/* ---- ACK frequency ---------------------------------------------------------------------- */

typedef struct {
    dg_state d;
    uint64_t sent_at[DG_MAX];
} fast_state;

static uint64_t pump_fast(sim *s, sim_node *n, uint64_t now)
{
    fast_state *f = n->ud;
    dg_state *d = &f->d;
    uint8_t body[100];
    (void)s;
    if (!d->p->ca.established || d->count >= d->max)
        return UINT64_MAX;
    while (now >= d->next_at && d->count < d->max) {
        memset(body, (int)d->count, sizeof body);
        T_EQ_INT(tp_conn_queue_datagram(d->p->cc, 7, body, sizeof body, 1, d->count), 0);
        f->sent_at[d->count] = now;
        d->count++;
        d->next_at = now + 1 * MS;
    }
    return d->next_at;
}

typedef struct {
    double acks_per_pkt;
    uint64_t max_acked_us, max_lost_us, mean_lost_us;
    int lost, wrong;
} fast_result;

/* 4000 datagrams at 1 kHz over 20 ms each way with 3% loss; the server
 * only acknowledges. */
static void run_fast(unsigned max_threshold, fast_result *r)
{
    pair p;
    sim_link l;
    fast_state *f = calloc(1, sizeof *f);
    uint64_t i, cs0, ss0, lost_sum = 0;
    memset(r, 0, sizeof *r);
    pair_init(&p, 41);
    p.ccfg.max_ack_threshold = max_threshold;
    pair_start(&p, 0);
    memset(&l, 0, sizeof l);
    l.delay_us = 20 * MS;
    l.loss = 0.03;
    set_links(&p, &l, &l);
    f->d.p = &p;
    f->d.max = 4000;
    f->d.largest_pn = UINT64_MAX;
    f->d.cap = 100000;
    f->d.delivered = calloc(f->d.cap, 1);
    p.nc->pump = pump_fast;
    p.nc->ud = f;
    p.s.tap = tap_pns;
    p.s.tap_ud = &f->d;
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 5 * SEC, both_up, &p);
    cs0 = p.nc->sent_pkts;
    ss0 = p.ns->sent_pkts;
    sim_run(&p.s, p.s.now + 6 * SEC, NULL, NULL);
    T_EQ_INT(f->d.count, 4000);
    T_EQ_INT(p.ca.acked + p.ca.lost, 4000);
    r->acks_per_pkt = (double)(p.ns->sent_pkts - ss0) / (double)(p.nc->sent_pkts - cs0);
    for (i = 0; i < 4000; i++) {
        uint8_t st = p.ca.dg_state[i];
        uint64_t lat = p.ca.dg_at[i] - f->sent_at[i];
        if (st == 0 || st == 3 ||
            (p.ca.dg_pn[i] != TP_PN_NONE && p.ca.dg_pn[i] < f->d.cap &&
             (st == 1) != (f->d.delivered[p.ca.dg_pn[i]] == 1))) {
            r->wrong++;
            continue;
        }
        if (st == 1 && lat > r->max_acked_us)
            r->max_acked_us = lat;
        if (st == 2) {
            r->lost++;
            lost_sum += lat;
            if (lat > r->max_lost_us)
                r->max_lost_us = lat;
        }
    }
    r->mean_lost_us = r->lost ? lost_sum / (uint64_t)r->lost : 0;
    if (getenv("TP_VERBOSE"))
        fprintf(stderr, "ackfreq max %u: %.3f acks/packet, %d lost (mean %llu us, max %llu us), acked max %llu us\n",
                max_threshold, r->acks_per_pkt, r->lost, (unsigned long long)r->mean_lost_us,
                (unsigned long long)r->max_lost_us, (unsigned long long)r->max_acked_us);
    free(f->d.delivered);
    free(f);
    pair_free(&p);
}

static void test_ack_frequency(void)
{
    fast_result base, af;
    T_CASE("ACK_FREQUENCY: a 1 kHz sender gets fewer ACKs; loss and ack reports stay prompt and exact");
    run_fast(2, &base);  /* never asks: every second packet acknowledged */
    run_fast(16, &af);   /* the default */
    T_EQ_INT(base.wrong, 0);
    T_EQ_INT(af.wrong, 0);
    T_ASSERT(base.acks_per_pkt > 0.4);
    T_ASSERT(af.acks_per_pkt < 0.2);
    T_ASSERT(af.lost > 60 && af.lost < 200);
    /* RTT 40 ms, max ACK delay 25 ms: every report within RTT + delay (+ queueing slack). */
    T_ASSERT(af.max_acked_us < 75 * MS);
    T_ASSERT(af.max_lost_us < 100 * MS);
    /* Gaps are acknowledged at once, so losses are not reported later on average. */
    T_ASSERT(af.mean_lost_us <= base.mean_lost_us + 5 * MS);
}

static void test_datagram_priority(void)
{
    pair p;
    int i;
    uint8_t body[1000];
    T_CASE("datagram queue drops least important first, never queues past its limit");
    pair_init(&p, 11);
    p.ccfg.dgram_queue_bytes = 4000;
    pair_start(&p, 0);
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
    memset(body, 1, sizeof body);
    /* 4 fit; the 5th (priority 0) evicts the oldest priority-3 one */
    for (i = 0; i < 4; i++)
        T_EQ_INT(tp_conn_queue_datagram(p.cc, 1, body, 1000, 3, (uint64_t)i), 0);
    T_EQ_INT(tp_conn_queue_datagram(p.cc, 1, body, 1000, 0, 10), 0);
    /* priority 9 is less important than everything queued: dropped at once */
    T_EQ_INT(tp_conn_queue_datagram(p.cc, 1, body, 1000, 9, 11), 0);
    T_EQ_INT(tp_conn_queue_datagram(p.cc, 1, body, TP_MAX_DATAGRAM + 1, 0, 12), -1);
    T_EQ_INT(p.ca.lost, 0); /* reported later, never from inside the call */
    sim_run(&p.s, p.s.now + 2 * SEC, NULL, NULL);
    T_EQ_INT(p.ca.dg_state[0], 2);
    T_EQ_INT(p.ca.dg_pn[0], TP_PN_NONE);
    T_EQ_INT(p.ca.dg_state[11], 2);
    T_EQ_INT(p.ca.dg_state[10], 1);
    T_EQ_INT(p.ca.dg_state[1], 1);
    T_EQ_INT(p.ca.acked, 4);
    T_EQ_INT(p.ca.lost, 2);
    pair_free(&p);

    T_CASE("datagram queue grows to its slot limit and reports every datagram once");
    {
        int accepted = 0, refused = 0;
        pair_init(&p, 12);
        pair_start(&p, 0);
        pair_connect(&p);
        sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
        /* 64 live; each later one evicts the oldest, whose slot stays
         * until its LOST is reported, so the queue fills all 128 slots */
        for (i = 0; i < 200; i++) {
            if (tp_conn_queue_datagram(p.cc, 1, body, 4, 1, (uint64_t)(1000 + i)) == 0)
                accepted++;
            else
                refused++;
        }
        T_EQ_INT(accepted, 128);
        T_EQ_INT(refused, 72);
        T_EQ_INT(p.ca.lost, 0);
        sim_run(&p.s, p.s.now + 2 * SEC, NULL, NULL);
        T_ASSERT(p.ca.lost >= 64); /* the 64 evicted (plus any the sent packets lost) */
        T_EQ_INT(p.ca.acked + p.ca.lost, accepted);
        for (i = 0; i < accepted; i++)
            if (p.ca.dg_state[1000 + i] != 1 && p.ca.dg_state[1000 + i] != 2)
                break;
        T_EQ_INT(i, accepted); /* each exactly once */
        /* empty again: it starts small next time */
        T_EQ_INT(tp_conn_queue_datagram(p.cc, 1, body, 4, 1, 5000), 0);
        sim_run(&p.s, p.s.now + 2 * SEC, NULL, NULL);
        T_EQ_INT(p.ca.acked + p.ca.lost, accepted + 1);
        pair_free(&p);
    }
}

/* ---- replay, spoofing, amplification ------------------------------------------------------ */

typedef struct {
    uint8_t *pkt[4096];
    size_t len[4096];
    tp_addr src[4096], dst[4096];
    size_t n;
} capture;

static void tap_capture(void *ud, const sim_node *at, const tp_addr *src, const tp_addr *dst, const uint8_t *p,
                        size_t n, int delivered)
{
    capture *c = ud;
    (void)at;
    if (delivered || c->n >= 4096)
        return;
    c->pkt[c->n] = malloc(n);
    memcpy(c->pkt[c->n], p, n);
    c->len[c->n] = n;
    c->src[c->n] = *src;
    c->dst[c->n] = *dst;
    c->n++;
}

static void test_replay(void)
{
    pair p;
    capture *cap = calloc(1, sizeof *cap);
    rel_state r;
    size_t i;
    int msgs_s, msgs_c, dg_s, est_s, est_c;
    tp_endpoint_stats before, after;
    T_CASE("replayed packets are rejected");
    pair_init(&p, 21);
    pair_start(&p, 0);
    p.s.tap = tap_capture;
    p.s.tap_ud = cap;
    memset(&r, 0, sizeof r);
    r.p = &p;
    r.target = 50;
    p.nc->pump = p.ns->pump = pump_messages;
    p.nc->ud = p.ns->ud = &r;
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 2 * SEC, all_delivered, &r);
    {
        uint8_t b[10] = {0};
        tp_conn_queue_datagram(p.cc, 1, b, sizeof b, 0, 1);
    }
    sim_run(&p.s, p.s.now + 1 * SEC, NULL, NULL);
    p.s.tap = NULL;
    p.nc->out.down = p.ns->out.down = 1; /* only replays reach the endpoints now */
    msgs_s = p.sa.msgs;
    msgs_c = p.ca.msgs;
    dg_s = p.sa.dgrams;
    est_s = p.sa.established;
    est_c = p.ca.established;
    tp_endpoint_get_stats(p.srv, &before);
    for (i = 0; i < cap->n; i++)
        sim_inject(&p.s, &cap->src[i], &cap->dst[i], cap->pkt[i], cap->len[i], 1 * MS);
    sim_run(&p.s, p.s.now + 500 * MS, NULL, NULL);
    tp_endpoint_get_stats(p.srv, &after);
    T_ASSERT(cap->n > 50);
    T_EQ_INT(p.sa.msgs, msgs_s);
    T_EQ_INT(p.ca.msgs, msgs_c);
    T_EQ_INT(p.sa.dgrams, dg_s);
    T_EQ_INT(p.sa.established, est_s);
    T_EQ_INT(p.ca.established, est_c);
    T_EQ_INT(p.sa.msg_errors + p.ca.msg_errors, 0);
    T_EQ_INT(after.conns, 1);
    T_EQ_INT(after.half_open, 0);
    T_ASSERT(after.rx_replayed > before.rx_replayed);
    /* replays never reach the AEAD: rejected on the packet number alone */
    T_EQ_INT(after.aead_opens, before.aead_opens);
    T_CASE("a replayed INITIAL after its connection ended creates nothing");
    tp_conn_close(p.cc, 0, NULL);
    p.nc->out.down = p.ns->out.down = 0;
    sim_run(&p.s, p.s.now + 2 * SEC, NULL, NULL);
    tp_endpoint_get_stats(p.srv, &before);
    T_EQ_INT(before.conns, 0);
    for (i = 0; i < cap->n; i++)
        if (cap->len[i] == V2_INITIAL_SIZE)
            sim_inject(&p.s, &cap->src[i], &cap->dst[i], cap->pkt[i], cap->len[i], 1 * MS);
    sim_run(&p.s, p.s.now + 100 * MS, NULL, NULL);
    tp_endpoint_get_stats(p.srv, &after);
    T_EQ_INT(after.conns, 0);
    T_EQ_INT(after.half_open, 0);
    T_EQ_INT(after.handshakes_started, before.handshakes_started);
    T_ASSERT(after.rx_replayed > before.rx_replayed);
    T_EQ_INT(p.sa.accepts, 1);

    T_CASE("a captured message 1 under someone else's valid cookie does not authenticate");
    {
        tp_addr evil = sim_addr4(66, 6, 6, 6, 666), to;
        uint8_t probe[V2_MAX_PACKET], retry[V2_MAX_PACKET], forged[V2_MAX_PACKET];
        size_t n, rn;
        v2_header rh, ih;
        int found = 0;
        /* A server with the same key that has never seen this ephemeral (no
         * replay memory to catch it): only the cookie binding protects it. */
        tp_endpoint *fresh = tp_endpoint_new(&p.scfg, p.s.now);
        T_ASSERT(fresh != NULL);
        if (fresh == NULL)
            return;
        /* the attacker gets a genuine cookie for its own address */
        n = knocking(probe, p.scfg.static_key.pub, V2_VERSION, 0x4242);
        tp_endpoint_receive(fresh, p.s.now, &evil, probe, n);
        rn = tp_endpoint_send(fresh, p.s.now, retry, sizeof retry, &to);
        T_ASSERT(rn > 0 && tp_addr_eq(&to, &evil));
        T_EQ_INT(v2_parse_header(retry, rn, &rh), 0);
        T_EQ_INT(rh.type, V2_PKT_RETRY);
        /* and puts it on the client's captured INITIAL */
        for (i = 0; i < cap->n && !found; i++) {
            if (cap->len[i] != V2_INITIAL_SIZE || v2_parse_header(cap->pkt[i], cap->len[i], &ih) != 0 ||
                ih.token_len == 0 || ih.token_len != rh.token_len)
                continue;
            memcpy(forged, cap->pkt[i], cap->len[i]);
            memcpy(forged + (ih.token - cap->pkt[i]), rh.token, rh.token_len);
            found = 1;
        }
        T_ASSERT(found);
        tp_endpoint_get_stats(fresh, &before);
        tp_endpoint_receive(fresh, p.s.now, &evil, forged, V2_INITIAL_SIZE);
        tp_endpoint_get_stats(fresh, &after);
        T_EQ_INT(after.rx_bad_cookie, before.rx_bad_cookie); /* the cookie itself is fine */
        T_EQ_INT(after.rx_auth_failed, before.rx_auth_failed + 1);
        T_EQ_INT(after.half_open, 0);
        T_EQ_INT(p.sa.accepts, 1); /* the application never saw it */
        T_EQ_INT(tp_endpoint_send(fresh, p.s.now, retry, sizeof retry, &to), 0);
        tp_endpoint_free(fresh);
    }
    for (i = 0; i < cap->n; i++)
        free(cap->pkt[i]);
    free(cap);
    pair_free(&p);
}

static void test_spoofing(void)
{
    pair p;
    tp_endpoint_stats before, after;
    uint8_t pkt[V2_MAX_PACKET];
    int i, ev_before;
    tp_addr evil = sim_addr4(66, 6, 6, 6, 666);
    T_CASE("spoofed packets: unknown connection IDs cost no crypto, wrong keys are dropped");
    pair_init(&p, 31);
    pair_start(&p, 0);
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
    sim_run(&p.s, p.s.now + 1 * SEC, NULL, NULL);
    p.nc->out.down = p.ns->out.down = 1; /* only the attacker's packets arrive now */
    tp_endpoint_get_stats(p.srv, &before);
    ev_before = p.sa.msgs + p.sa.dgrams + p.sa.closed + p.sa.established;
    for (i = 0; i < 500; i++) { /* random short packets: unknown CIDs */
        size_t n = 30 + (size_t)(sim_rand(&p.s) % 1000);
        sim_random_cb(&p.s, pkt, n);
        pkt[0] = 0x40;
        sim_inject(&p.s, &evil, &p.saddr, pkt, n, 1 * MS);
    }
    sim_run(&p.s, p.s.now + 100 * MS, NULL, NULL);
    tp_endpoint_get_stats(p.srv, &after);
    T_EQ_INT(after.rx_unknown_cid - before.rx_unknown_cid, 500);
    T_EQ_INT(after.aead_opens, before.aead_opens);
    /* valid connection ID, wrong key: one failed AEAD each, no state change */
    {
        uint64_t cid = 0;
        tp_conn_stats cs;
        uint8_t real[V2_MAX_PACKET];
        /* learn the server's CID from a real client packet */
        tp_packet pk;
        tp_addr to;
        size_t n;
        T_EQ_INT(tp_conn_packet_begin(p.cc, sim_node_now(p.nc), &pk), 0);
        tp_packet_add_datagram(&pk, 1, "x", 1, 999);
        n = tp_conn_packet_finish(&pk, real, sizeof real, &to);
        T_ASSERT(n > 0);
        T_EQ_INT(v2_peek_dcid(real, n, &cid), 0);
        tp_endpoint_get_stats(p.srv, &before);
        for (i = 0; i < 200; i++) {
            size_t m = 40 + (size_t)(sim_rand(&p.s) % 500);
            sim_random_cb(&p.s, pkt, m);
            v2_write_short_header(pkt, m, cid, 1000000u + (uint64_t)i, 4);
            sim_inject(&p.s, &evil, &p.saddr, pkt, m, 1 * MS);
        }
        sim_run(&p.s, p.s.now + 100 * MS, NULL, NULL);
        tp_endpoint_get_stats(p.srv, &after);
        T_EQ_INT(after.rx_auth_failed - before.rx_auth_failed, 200);
        T_EQ_INT(after.aead_opens - before.aead_opens, 200);
        tp_conn_get_stats(p.sa.conn, &cs);
        T_ASSERT(tp_addr_eq(&cs.addr, &p.caddr)); /* no migration to the attacker */
    }
    T_EQ_INT(p.sa.msgs + p.sa.dgrams + p.sa.closed + p.sa.established, ev_before);
    pair_free(&p);
}

/* A server's round has one time, and may read its sockets while it lasts: a
 * packet built then acknowledges what came after that time. */
static void test_ack_of_the_future(void)
{
    static const uint64_t before[] = {1, 7, 8, 1000, 10 * MS, 100 * MS};
    pair p;
    size_t i, n;
    T_CASE("a packet built with a time from before the last arrival acknowledges it, and is well-formed");
    pair_init(&p, 32);
    pair_start(&p, 0);
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
    for (i = 0; i < sizeof before / sizeof *before; i++) {
        uint8_t out[V2_MAX_PACKET];
        tp_conn_stats at, then;
        tp_packet pk;
        tp_addr to;
        int got = p.ca.dgrams, k;
        sim_run(&p.s, p.s.now + 1 * SEC, NULL, NULL);
        /* An arrival whose ACK is owed, and not sent yet. */
        T_EQ_INT(tp_conn_queue_datagram(p.cc, 1, "x", 1, 1, 5000u + i), 0);
        tp_conn_get_stats(p.sa.conn, &at);
        for (k = 0; k < 400; k++) {
            sim_run(&p.s, p.s.now + MS / 2u, NULL, NULL);
            tp_conn_get_stats(p.sa.conn, &then);
            if (then.last_rx_us > at.last_rx_us)
                break;
        }
        T_ASSERT(k < 400);
        T_EQ_INT(tp_conn_packet_begin_mt(p.sa.conn, sim_node_now(p.ns) - before[i], &pk), 0);
        T_ASSERT(pk.has_ack);
        T_EQ_INT(tp_packet_add_datagram(&pk, 1, "y", 1, 6000u + i), 0);
        n = tp_conn_packet_finish(&pk, out, sizeof out, &to);
        tp_conn_packet_settle(p.sa.conn);
        T_ASSERT(n > 0);
        sim_inject(&p.s, &p.saddr, &p.caddr, out, n, 1 * MS);
        sim_run(&p.s, p.s.now + 200 * MS, NULL, NULL);
        T_EQ_INT(p.ca.dgrams, got + 1);
        T_EQ_INT(p.ca.closed, 0);
        T_EQ_INT(p.sa.closed, 0);
        if (p.ca.closed || p.sa.closed)
            break;
    }
    pair_free(&p);
}

static void test_amplification(void)
{
    tp_config cfg;
    tp_endpoint *ep;
    sim s;
    tp_endpoint_stats st;
    uint8_t pkt[V2_MAX_PACKET], out[V2_MAX_PACKET];
    tp_addr victim = sim_addr4(1, 2, 3, 4, 53), to;
    uint64_t in = 0, out_bytes = 0, now = 5 * SEC;
    size_t n;
    int i;
    T_CASE("amplification: before the cookie returns the server sends less than it received");
    sim_init(&s, 41);
    tp_config_default(&cfg);
    key_from(&cfg.static_key, 1);
    cfg.accept_incoming = 1;
    cfg.hidden = 0; /* it answers the most then */
    cfg.random = sim_random_cb;
    cfg.random_ud = &s;
    ep = tp_endpoint_new(&cfg, now);
    for (i = 0; i < 3000; i++) {
        size_t len;
        uint8_t tok[21];
        switch (i % 6) {
        case 0: /* INITIAL without a token */
            len = v2_write_initial(pkt, sizeof pkt, V2_VERSION, 0, (uint64_t)i + 1, NULL, 0, pkt + 600, 200);
            break;
        case 1: /* INITIAL with a forged token */
            sim_random_cb(&s, tok, sizeof tok);
            len = v2_write_initial(pkt, sizeof pkt, V2_VERSION, 0, (uint64_t)i + 1, tok, sizeof tok, pkt + 600, 200);
            break;
        case 2: /* unknown version, full size */
            len = v2_write_initial(pkt, sizeof pkt, 0x7a7a7a7a, 0, (uint64_t)i + 1, NULL, 0, NULL, 0);
            pkt[1] = 0x7a;
            pkt[2] = 0x7a;
            pkt[3] = 0x7a;
            pkt[4] = 0x7a;
            break;
        case 3: /* unknown version, small: not answered */
            len = 60;
            memset(pkt, 0, len);
            pkt[0] = 0x80;
            pkt[1] = 9;
            break;
        case 4: /* garbage */
            len = 1 + (size_t)(sim_rand(&s) % 1200);
            sim_random_cb(&s, pkt, len);
            break;
        default: /* short packets */
            len = 40;
            sim_random_cb(&s, pkt, len);
            pkt[0] = 0x41;
            break;
        }
        if (len == 0)
            continue;
        in += len;
        tp_endpoint_receive(ep, now, &victim, pkt, len);
        while ((n = tp_endpoint_send(ep, now, out, sizeof out, &to)) > 0) {
            out_bytes += n;
            T_ASSERT(n < len); /* every reply is smaller than what triggered it */
        }
        now += 100;
    }
    tp_endpoint_get_stats(ep, &st);
    T_ASSERT(out_bytes < in / 10);
    T_EQ_INT(st.conns, 0);
    T_EQ_INT(st.half_open, 0);
    T_EQ_INT(st.retries_sent, 1000);
    T_EQ_INT(st.versions_sent, 500);
    T_EQ_INT(st.aead_opens, 0);
    T_EQ_INT(st.handshakes_started, 0); /* no Noise work without a valid cookie */
    /* Every first byte there is, in every kind of size, with our version, none and another one. */
    for (i = 0; i < 256 * 9 * 3; i++) {
        static const size_t sizes[] = {1, 9, 21, 22, 60, 300, 1199, 1200, 1201};
        static const uint32_t versions[] = {V2_VERSION, 0, 0x7a7a7a7a};
        size_t len = sizes[i / 256 % 9];
        uint32_t ver = versions[i / (256 * 9)];
        memset(pkt, 0, sizeof pkt);
        sim_random_cb(&s, pkt, 60);
        pkt[0] = (uint8_t)i;
        pkt[1] = (uint8_t)(ver >> 24);
        pkt[2] = (uint8_t)(ver >> 16);
        pkt[3] = (uint8_t)(ver >> 8);
        pkt[4] = (uint8_t)ver;
        tp_endpoint_receive(ep, now, &victim, pkt, len < sizeof pkt ? len : sizeof pkt);
        for (out_bytes = 0; (n = tp_endpoint_send(ep, now, out, sizeof out, &to)) > 0;)
            out_bytes += n;
        T_ASSERT(out_bytes < len);
        T_ASSERT(out_bytes == 0 || len >= V2_INITIAL_SIZE || out_bytes == V2_UNKNOWN_LEN);
        now += 100;
    }
    tp_endpoint_free(ep);
    sim_free(&s);
}

/* ---- migration ------------------------------------------------------------------------------ */

static void test_migration(void)
{
    pair p;
    rel_state r;
    tp_conn_stats cs;
    sim_link l;
    tp_addr nat = sim_addr4(10, 0, 0, 2, 6123);
    T_CASE("migration: NAT rebinding mid-session, path validated, nothing lost");
    pair_init(&p, 51);
    pair_start(&p, 0);
    memset(&l, 0, sizeof l);
    l.delay_us = 20 * MS;
    set_links(&p, &l, &l);
    memset(&r, 0, sizeof r);
    r.p = &p;
    r.target = 400;
    p.nc->pump = p.ns->pump = pump_messages;
    p.nc->ud = p.ns->ud = &r;
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
    sim_run(&p.s, p.s.now + 300 * MS, NULL, NULL);
    T_ASSERT(p.sa.msgs < 400);
    p.nc->addr = nat; /* the NAT picks a new external port; the old one is gone */
    T_EQ_INT(sim_run(&p.s, p.s.now + 60 * SEC, all_delivered, &r), 1);
    sim_run(&p.s, p.s.now + 2 * SEC, NULL, NULL);
    T_EQ_INT(p.sa.addr_changed, 1);
    T_ASSERT(tp_addr_eq(&p.sa.new_addr, &nat));
    tp_conn_get_stats(p.sa.conn, &cs);
    T_ASSERT(tp_addr_eq(&cs.addr, &nat));
    T_EQ_INT(p.sa.msg_errors + p.ca.msg_errors, 0);
    T_EQ_INT(p.sa.closed + p.ca.closed + p.ca.failovers, 0);
    /* the client changes port again (its own decision): same story */
    p.nc->addr = sim_addr4(192, 168, 7, 7, 7000);
    tp_conn_send_message(p.cc, "\0\0\x01\x90", 4);
    sim_run(&p.s, p.s.now + 3 * SEC, NULL, NULL);
    T_EQ_INT(p.sa.addr_changed, 2);
    T_EQ_INT(p.sa.msgs, 401);
    pair_free(&p);
}

/* ---- what is due can be sent ----
 *
 * conn_wants_send and conn_deadline say that something is due, packet_begin
 * writes it. If something is due that cannot be written, the loop runs in
 * circles at full speed. These tests give the endpoint its turn after every
 * step and then ask whether anything is still due at that very moment. */

/* Timers, then everything there is to send. 1 if nothing is due afterwards. */
static int turn(tp_endpoint *ep, uint64_t now)
{
    uint8_t out[V2_MAX_PACKET];
    tp_addr to;
    unsigned n = 0;
    tp_endpoint_on_timeout(ep, now);
    while (n < 5000 && tp_endpoint_send(ep, now, out, sizeof out, &to) > 0)
        n++;
    return n < 5000 && tp_endpoint_next_timeout(ep) > now;
}

/* A peer that writes its packets itself: what ours would never send, too. */
typedef struct {
    tp_endpoint *ep; /* who gets them */
    tp_conn *c;      /* its connection */
    uint8_t key[32];
    uint64_t pn;
    tp_addr addr;
    uint64_t now;
} forger;

static void forger_init(forger *f, pair *p, int client)
{
    tp_conn *own = client ? p->cc : p->sa.conn;
    f->ep = client ? p->srv : p->cli;
    f->c = client ? p->sa.conn : p->cc;
    memcpy(f->key, own->tx_key, 32);
    f->pn = own->next_pn;
    f->addr = client ? p->caddr : p->saddr;
    f->now = tp_endpoint_now(f->ep);
}

static void forge(forger *f, const v2_writer *w)
{
    uint8_t out[V2_MAX_PACKET + 64];
    size_t h = v2_write_short_header(out, sizeof out, f->c->local_cid, f->pn, 4);
    T_EQ_INT(w->err, 0);
    aead_seal(f->key, f->pn, out, h, w->p, w->len, out + h, out + h + w->len);
    tp_endpoint_receive(f->ep, f->now, &f->addr, out, h + w->len + V2_TAG_LEN);
    f->pn++;
}

/* Its connection has ended and is freed. */
static int gone(const forger *f)
{
    tp_endpoint_stats st;
    tp_endpoint_get_stats(f->ep, &st);
    return st.conns == 0;
}

/* A PING with this much padding. */
static void forge_ping(forger *f, size_t pad)
{
    uint8_t pt[V2_MAX_PACKET];
    v2_writer w;
    v2_writer_init(&w, pt, sizeof pt);
    v2_put_ping(&w);
    if (pad)
        v2_put_padding(&w, pad);
    forge(f, &w);
}

static void due_pair(pair *p, uint64_t seed)
{
    sim_link l;
    memset(&l, 0, sizeof l);
    l.delay_us = 10 * MS;
    pair_init(p, seed);
    pair_start(p, 0);
    set_links(p, &l, &l);
    pair_connect(p);
    sim_run(&p->s, p->s.now + 5 * SEC, both_up, p);
    sim_run(&p->s, p->s.now + 3 * SEC, NULL, NULL);
    T_ASSERT(p->sa.conn != NULL && tp_conn_established(p->cc));
}

/* From an address not validated yet comes one small packet a second, and the
 * server owes a long acknowledgment. */
static void test_due_small_allowance(void)
{
    size_t pad;
    unsigned circles = 0, unasked = 0;
    T_CASE("address change: whatever the allowance, the PATH_CHALLENGE goes out and nothing stays due");
    for (pad = 0; pad < 60; pad++) {
        static pair p; /* large; pair_init clears it */
        forger f;
        int i;
        due_pair(&p, 700);
        forger_init(&f, &p, 1);
        for (i = 0; i < 20; i++) { /* ranges for the ACK, eight bytes each */
            f.pn += 1000000;
            f.now += 2 * MS;
            forge_ping(&f, 0);
            T_ASSERT(turn(f.ep, f.now));
        }
        for (i = 0; i < 5; i++) {
            f.addr = sim_addr4(10, 0, 0, 2, (uint16_t)(7000 + i));
            f.pn += 1000000;
            f.now += SEC + 10 * MS;
            forge_ping(&f, pad);
            circles += !turn(f.ep, f.now);
            T_EQ_INT(f.c->path_validating, 1);
            unasked += f.c->path_chal_pending != 0;
        }
        T_EQ_INT(p.sa.closed, 0);
        pair_free(&p);
    }
    T_EQ_INT(circles, 0);
    T_EQ_INT(unasked, 0);
}

/* Every allowance that changes anything, with everything that can wait at
 * once in every combination, and an ACK of one range or of many. */
static void test_due_every_allowance(void)
{
    static const uint8_t token[30] = {1};
    static pair p; /* large; pair_init clears it */
    forger f;
    unsigned many, what, circles = 0, empty = 0, lost = 0, over = 0;
    T_CASE("address change: every allowance with every combination of frames that wait");
    due_pair(&p, 705);
    forger_init(&f, &p, 1);
    f.addr = sim_addr4(10, 0, 0, 2, 7000);
    for (many = 0; many < 2; many++) {
        int i;
        for (i = 0; many && i < 20; i++) {
            f.pn += 1000000;
            forge_ping(&f, 0);
        }
        for (what = 0; what < 128; what++) {
            uint64_t allow;
            for (allow = 40; allow < 330; allow++) {
                tp_conn *c = f.c;
                uint8_t out[V2_MAX_PACKET];
                tp_packet pk;
                tp_addr to;
                uint64_t sent = c->path_tx;
                c->path_validating = 1;
                c->path_deadline = f.now + 10 * SEC;
                c->path_rx = 100000;
                c->path_tx = 300000 - allow;
                c->ack_pending = (what & 1u) != 0;
                c->path_resp_pending = (what & 2u) != 0;
                c->path_chal_pending = (what & 4u) != 0;
                c->time_resp_pending = (what & 8u) != 0;
                c->time_t1 = ((uint64_t)1 << 61) - 1u;
                c->ping_pending = (what & 16u) != 0;
                c->probe_pending = (what & 32u) != 0;
                if ((what & 64u) && c->rtok_state != 1)
                    tp_conn_set_resume_token(c, token, sizeof token);
                sent = c->path_tx;
                if (tp_conn_packet_begin(c, f.now, &pk) == 0) {
                    lost += tp_conn_packet_finish(&pk, out, sizeof out, &to) == 0 && (what & 0x36u);
                    /* gone if and only if this packet has it */
                    lost += (what & 8u) && c->time_resp_pending == pk.has_time_resp;
                    empty += c->path_tx == sent && (what & 0x37u);
                } else {
                    empty += allow >= TP_PATH_MIN && (what & 0x37u);
                }
                circles += !turn(f.ep, f.now);
                over += c->path_tx > 3u * c->path_rx;
                /* An ACK of ours, so that there is always a record left. */
                if (c->sent_n > 500) {
                    uint8_t pt[64];
                    v2_writer w;
                    v2_range r;
                    r.largest = c->next_pn - 1u;
                    r.smallest = 0;
                    v2_writer_init(&w, pt, sizeof pt);
                    v2_put_ack(&w, &r, 1, 0);
                    forge(&f, &w);
                }
            }
        }
    }
    T_EQ_INT(circles, 0);
    T_EQ_INT(empty, 0);
    T_EQ_INT(lost, 0);
    T_EQ_INT(over, 0);
    pair_free(&p);
}

/* An ordinary client whose packets were lost now and then. */
static void test_due_after_loss(void)
{
    uint64_t seed;
    T_CASE("address change: after some loss the new address is validated in one round trip");
    for (seed = 710; seed < 716; seed++) {
        static pair p; /* large; pair_init clears it */
        sim_link l, lossy;
        uint64_t moved;
        uint8_t body[20];
        int i;
        due_pair(&p, seed);
        memset(&l, 0, sizeof l);
        l.delay_us = 20 * MS;
        lossy = l;
        lossy.loss = 0.01;
        set_links(&p, &lossy, &l);
        memset(body, 0, sizeof body);
        for (i = 0; i < 4000; i++) {
            tp_conn_queue_datagram(p.cc, 3, body, sizeof body, 0, DG_MAX);
            sim_run(&p.s, p.s.now + 5 * MS, NULL, NULL);
        }
        set_links(&p, &l, &l);
        sim_run(&p.s, p.s.now + 200 * MS, NULL, NULL);
        T_ASSERT(p.sa.conn->rx_pns.n >= TP_ACK_RANGES_SENT);
        p.nc->addr = sim_addr4(10, 0, 0, 2, 6123);
        moved = p.s.now;
        while (!p.sa.conn->path_validating && p.s.now < moved + 2 * SEC) /* with its next keepalive */
            sim_run(&p.s, p.s.now + 1 * MS, NULL, NULL);
        moved = p.s.now;
        while (!p.sa.addr_changed && p.s.now < moved + 2 * SEC)
            sim_run(&p.s, p.s.now + 1 * MS, NULL, NULL);
        T_ASSERT(p.s.now - moved <= 42 * MS);
        pair_free(&p);
    }
}

/* What does not fit into a small packet waits for the address. */
static void test_due_wait_for_address(void)
{
    static const uint8_t token[TP_MAX_RESUME] = {7};
    uint8_t big[800], pt[V2_MAX_PACKET];
    char reason[V2_MAX_CLOSE_REASON + 1];
    v2_writer w;
    static pair p; /* large; pair_init clears it */
    forger f;
    uint64_t sent;
    T_CASE("address change: a resume token and a large datagram wait until the address is validated");
    due_pair(&p, 720);
    forger_init(&f, &p, 1);
    T_EQ_INT(turn(f.ep, f.now), 1);
    f.addr = sim_addr4(10, 0, 0, 2, 7000);
    forge_ping(&f, 60);
    T_EQ_INT(tp_conn_set_resume_token(f.c, token, sizeof token), 0);
    memset(big, 1, sizeof big);
    T_EQ_INT(tp_conn_queue_datagram(f.c, 3, big, sizeof big, 0, 1), 0);
    T_EQ_INT(turn(f.ep, f.now), 1);
    T_EQ_INT(f.c->path_chal_pending, 0);
    T_EQ_INT(f.c->rtok_state, 1);
    T_EQ_INT(f.c->nlive, 1);
    f.now += 20 * MS;
    v2_writer_init(&w, pt, sizeof pt);
    v2_put_path(&w, V2_FRAME_PATH_RESPONSE, f.c->path_chal);
    forge(&f, &w);
    T_EQ_INT(p.sa.addr_changed, 1);
    T_EQ_INT(turn(f.ep, f.now), 1);
    T_EQ_INT(f.c->rtok_state, 2);
    T_EQ_INT(f.c->nlive, 0);

    T_CASE("address change: a CLOSE that is too long for the allowance goes without its reason");
    f.addr.port++;
    memset(reason, 'r', sizeof reason - 1);
    reason[sizeof reason - 1] = '\0';
    f.now += 20 * MS;
    forge_ping(&f, 0);
    sent = f.c->st_sent;
    tp_conn_close(f.c, 1234, reason);
    T_EQ_INT(turn(f.ep, f.now), 1);
    T_EQ_INT(f.c->st_sent, sent + 1);
    T_EQ_INT(f.c->close_send, 0);
    T_ASSERT(f.c->path_tx <= 3u * f.c->path_rx);
    pair_free(&p);

    T_CASE("address change: a CLOSE with no allowance left waits for the next packet");
    due_pair(&p, 721);
    forger_init(&f, &p, 1);
    f.addr = sim_addr4(10, 0, 0, 2, 7000);
    forge_ping(&f, 0);
    f.c->path_tx = 3u * f.c->path_rx;
    tp_conn_close(f.c, 1234, "bye");
    T_EQ_INT(turn(f.ep, f.now), 1);
    T_EQ_INT(f.c->close_send, 1);
    forge_ping(&f, 0);
    T_EQ_INT(turn(f.ep, f.now), 1);
    T_EQ_INT(f.c->close_send, 0);
    T_ASSERT(f.c->path_tx <= 3u * f.c->path_rx);
    pair_free(&p);
}

/* As many packets under way as can be remembered, and the peer lost all. */
static void test_due_records_full(void)
{
    static pair p; /* large; pair_init clears it */
    forger f;
    uint8_t pt[64], b = 0;
    v2_writer w;
    v2_range r;
    uint64_t last;
    unsigned i, circles = 0;
    T_CASE("no record left for another packet: data waits, a probe still goes, its ACK frees them");
    due_pair(&p, 730);
    forger_init(&f, &p, 1);
    f.c->cc.cwnd = 1u << 24;
    f.c->cc.pacing_rate = 1u << 30;
    for (i = 0; i < TP_SENT_MAX + 200u; i++) {
        T_EQ_INT(tp_conn_queue_datagram(f.c, 3, &b, 1, 0, DG_MAX), 0);
        f.now += 200;
        circles += !turn(f.ep, f.now);
    }
    T_EQ_INT(f.c->sent_n, TP_SENT_MAX);
    T_ASSERT(f.c->nlive > 0);
    last = f.c->next_pn;
    for (i = 0; i < 4000 && f.c->next_pn == last; i++) {
        f.now += MS;
        circles += !turn(f.ep, f.now);
    }
    T_EQ_INT(circles, 0);
    T_ASSERT(f.c->next_pn > last);
    r.largest = r.smallest = f.c->next_pn - 1u;
    v2_writer_init(&w, pt, sizeof pt);
    v2_put_ack(&w, &r, 1, 0);
    forge(&f, &w);
    T_EQ_INT(turn(f.ep, f.now), 1);
    T_EQ_INT(tp_conn_queue_datagram(f.c, 3, &b, 1, 0, DG_MAX), 0);
    T_EQ_INT(turn(f.ep, f.now), 1);
    T_ASSERT(f.c->sent_n > 0 && f.c->sent_n < 4);
    T_EQ_INT(f.c->nlive, 0);
    pair_free(&p);

    T_CASE("no record left for another datagram: it waits for an ACK");
    due_pair(&p, 731);
    forger_init(&f, &p, 1);
    f.c->cc.cwnd = 1u << 24;
    f.c->cc.pacing_rate = 1u << 30;
    circles = 0;
    for (i = 0; i < TP_DGREC_MAX + 10u; i++) {
        T_EQ_INT(tp_conn_queue_datagram(f.c, 3, &b, 1, 0, DG_MAX), 0);
        if (i % 64u == 63u) {
            f.now += 200;
            circles += !turn(f.ep, f.now);
        }
    }
    circles += !turn(f.ep, f.now);
    T_EQ_INT(circles, 0);
    T_EQ_INT(f.c->nlive, 10);
    r.largest = r.smallest = f.c->next_pn - 1u;
    v2_writer_init(&w, pt, sizeof pt);
    v2_put_ack(&w, &r, 1, 0);
    forge(&f, &w);
    f.now += 10 * MS;
    T_EQ_INT(turn(f.ep, f.now), 1);
    T_EQ_INT(f.c->nlive, 0);
    pair_free(&p);
}

/* One packet with whatever comes to mind. */
static void forge_any(sim *s, forger *f, int client)
{
    uint8_t pt[V2_MAX_PACKET], rnd[8];
    unsigned what = (unsigned)sim_rand(s);
    v2_writer w;
    v2_writer_init(&w, pt, 1100);
    if (what & 1u)
        v2_put_ping(&w);
    if ((what & 6u) == 6u)
        v2_put_time_request(&w, sim_rand(s) >> (2u + sim_rand(s) % 60u));
    if ((what & 0x18u) == 0x18u) {
        sim_random_cb(s, rnd, sizeof rnd);
        v2_put_path(&w, V2_FRAME_PATH_CHALLENGE, rnd);
    }
    if ((what & 0x60u) == 0x60u && client)
        v2_put_path(&w, V2_FRAME_PATH_RESPONSE, f->c->path_chal);
    if ((what & 0x180u) && f->c->next_pn > 4) {
        v2_range r[2];
        size_t n = 1;
        r[0].largest = f->c->next_pn - 1u - sim_rand(s) % (f->c->next_pn > 40 ? 40 : f->c->next_pn);
        r[0].smallest = r[0].largest - sim_rand(s) % (r[0].largest + 1u);
        if (r[0].smallest > 3) {
            r[1].largest = r[0].smallest - 2u;
            r[1].smallest = r[1].largest / 2u;
            n = 2;
        }
        v2_put_ack(&w, r, n, sim_rand(s) % 30000u);
    }
    if (w.len == 0 || (what & 0x600u) == 0)
        v2_put_padding(&w, 1u + (size_t)(sim_rand(s) % ((what & 0x3000u) ? 40u : 1000u)));
    if ((what & 0xc000u) == 0)
        f->pn += (uint64_t)1 << sim_rand(s) % 22u; /* a gap: one more range */
    forge(f, &w);
}

static void test_due_any(void)
{
    static uint8_t junk[5000];
    unsigned round, circles = 0, over = 0, steps = 0, moves = 0;
    T_CASE("whatever comes and whatever waits: nothing stays due that cannot be sent");
    for (round = 0; round < 120; round++) {
        static pair p; /* large; pair_init clears it */
        forger f;
        int client = round % 4u != 3u; /* who is played: mostly the client, against a server */
        unsigned k, last = 100000;
        due_pair(&p, 5000 + round);
        forger_init(&f, &p, client);
        for (k = 0; k < 300 && !gone(&f); k++) {
            sim *s = &p.s;
            uint64_t due;
            unsigned act = (unsigned)(sim_rand(s) % 20u), i, n;
            if (f.c->state == CS_ESTABLISHED && act < 2 && client) {
                f.addr = sim_addr4(10, 0, 0, 2, (uint16_t)(7000 + sim_rand(s) % 5u));
                moves++;
            }
            if (act < 8) {
                forge_any(s, &f, client);
            } else if (act < 10) {
                tp_conn_send_message(f.c, junk, (size_t)(1 + sim_rand(s) % sizeof junk));
            } else if (act < 13) {
                n = (unsigned)(1 + sim_rand(s) % 30u);
                for (i = 0; i < n; i++)
                    tp_conn_queue_datagram(f.c, 3, junk, (size_t)(sim_rand(s) % ((act & 1u) ? 60u : TP_MAX_DATAGRAM + 1u)),
                                           (uint8_t)(sim_rand(s) % 3u), DG_MAX);
            } else if (act == 13) {
                tp_conn_set_resume_token(f.c, junk, (size_t)(1 + sim_rand(s) % TP_MAX_RESUME));
            } else if (act == 14) {
                f.c->probe_pending = 1;
                tp_conn_queue_datagram(f.c, 3, junk, 1, 0, DG_MAX);
            } else if (act == 15) { /* as if there were no memory */
                f.c->rec_retry = f.now + sim_rand(s) % 20000u;
                tp_conn_send_message(f.c, junk, 100);
            } else if (act == 16 && last == 100000 && sim_rand(s) % 20u == 0) {
                char why[V2_MAX_CLOSE_REASON + 1];
                n = (unsigned)(sim_rand(s) % sizeof why);
                memset(why, 'w', sizeof why);
                why[n] = '\0';
                tp_conn_close(f.c, sim_rand(s) >> 2, why);
                last = k;
            }
            steps++;
            circles += !turn(f.ep, f.now);
            if (gone(&f))
                break;
            over += f.c->path_validating && f.c->path_tx > 3u * f.c->path_rx;
            due = tp_endpoint_next_timeout(f.ep);
            if (sim_rand(s) % 3u == 0 && due != UINT64_MAX && due < f.now + 100 * MS)
                f.now = due;
            else
                f.now += sim_rand(s) % (sim_rand(s) % 8u == 0 ? 300000u : 5000u);
            circles += !turn(f.ep, f.now);
            if (last != 100000 && k > last + 20)
                break; /* it was closed a while ago */
        }
        pair_free(&p);
    }
    T_ASSERT(steps > 15000 && moves > 1000);
    T_EQ_INT(circles, 0);
    T_EQ_INT(over, 0);
}

/* ---- congestion control --------------------------------------------------------------------- */

typedef struct {
    pair *p;
    uint64_t start, measure_from;
    uint64_t rx_bytes_at_measure;
    uint64_t sent;
} flood_state;

static uint64_t pump_flood(sim *s, sim_node *n, uint64_t now)
{
    flood_state *f = n->ud;
    tp_conn *c = f->p->cc;
    uint8_t body[1100], out[V2_MAX_PACKET];
    tp_packet pk;
    tp_addr to;
    uint64_t ready;
    if (!f->p->ca.established)
        return UINT64_MAX;
    memset(body, 0x5a, sizeof body);
    while ((ready = tp_conn_data_ready_at(c, now)) <= now) {
        size_t len;
        if (tp_conn_packet_begin(c, now, &pk) != 0)
            break;
        while (tp_packet_add_datagram(&pk, 2, body, tp_packet_room(&pk) > 1104 ? 1100 : 0, f->sent++) == 0 &&
               tp_packet_room(&pk) > 1104)
            ;
        len = tp_conn_packet_finish(&pk, out, sizeof out, &to);
        if (len == 0)
            break;
        sim_transmit(s, n, &to, out, len);
    }
    return ready;
}

static void run_flood(uint64_t seed, uint64_t bottleneck, uint64_t budget, uint64_t *rate_out, uint64_t *srtt_out,
                      uint64_t *loss_pct)
{
    pair p;
    sim_link up, down;
    flood_state f;
    tp_conn_stats cs;
    uint64_t t0, b0;
    pair_init(&p, seed);
    p.ccfg.budget_bytes_per_s = budget;
    pair_start(&p, 0);
    memset(&up, 0, sizeof up);
    up.delay_us = 20 * MS;
    up.bw = bottleneck;
    up.queue_bytes = 200000; /* deep buffer: loss-based control would bloat it */
    memset(&down, 0, sizeof down);
    down.delay_us = 20 * MS;
    set_links(&p, &up, &down);
    memset(&f, 0, sizeof f);
    f.p = &p;
    p.nc->pump = pump_flood;
    p.nc->ud = &f;
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 10 * SEC, NULL, NULL);
    t0 = p.s.now;
    b0 = p.sa.dgram_bytes;
    sim_run(&p.s, p.s.now + 10 * SEC, NULL, NULL);
    *rate_out = (p.sa.dgram_bytes - b0) * SEC / (p.s.now - t0);
    tp_conn_get_stats(p.cc, &cs);
    *srtt_out = cs.srtt_us;
    *loss_pct = cs.packets_sent ? cs.packets_lost * 100u / cs.packets_sent : 0;
    if (getenv("TP_VERBOSE"))
        fprintf(stderr, "flood: bottleneck %llu budget %llu -> %llu B/s, srtt %llu us, min_rtt %llu, lost %llu/%llu, btl_bw %llu cwnd %llu\n",
                (unsigned long long)bottleneck, (unsigned long long)budget, (unsigned long long)*rate_out,
                (unsigned long long)cs.srtt_us, (unsigned long long)cs.min_rtt_us, (unsigned long long)cs.packets_lost,
                (unsigned long long)cs.packets_sent, (unsigned long long)cs.btl_bw, (unsigned long long)cs.cwnd);
    pair_free(&p);
}

static void test_congestion(void)
{
    uint64_t rate, srtt, loss;
    T_CASE("congestion control: fills a bottleneck without bloating its queue");
    run_flood(61, 250000, 0, &rate, &srtt, &loss);
    T_ASSERT(rate > 250000 * 75 / 100);
    T_ASSERT(rate <= 250000);
    T_ASSERT(srtt < 150 * MS); /* base RTT 40 ms; a full 200 KB buffer would add 800 ms */
    T_ASSERT(loss < 5);
    T_CASE("congestion control: respects the hard per-connection budget");
    run_flood(62, 2000000, 60000, &rate, &srtt, &loss);
    T_ASSERT(rate <= 60000);
    T_ASSERT(rate > 60000 * 80 / 100);
    T_ASSERT(srtt < 60 * MS);
}

/* ---- keepalive cost, idle timeout ------------------------------------------------------------ */

static void test_idle(void)
{
    pair p;
    sim_link l;
    uint64_t cs0, ss0, cb0, sb0;
    T_CASE("idle connection costs one small packet per second each way");
    pair_init(&p, 71);
    pair_start(&p, 0);
    memset(&l, 0, sizeof l);
    l.delay_us = 40 * MS;
    set_links(&p, &l, &l);
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
    sim_run(&p.s, p.s.now + 5 * SEC, NULL, NULL); /* time-sync burst over */
    cs0 = p.nc->sent_pkts;
    ss0 = p.ns->sent_pkts;
    cb0 = p.nc->sent_bytes;
    sb0 = p.ns->sent_bytes;
    sim_run(&p.s, p.s.now + 60 * SEC, NULL, NULL);
    T_ASSERT(p.nc->sent_pkts - cs0 >= 58 && p.nc->sent_pkts - cs0 <= 62);
    T_ASSERT(p.ns->sent_pkts - ss0 >= 58 && p.ns->sent_pkts - ss0 <= 62);
    T_ASSERT((p.nc->sent_bytes - cb0) / (p.nc->sent_pkts - cs0) <= 48);
    T_ASSERT((p.ns->sent_bytes - sb0) / (p.ns->sent_pkts - ss0) <= 64);
    T_EQ_INT(p.sa.closed + p.ca.closed + p.ca.failovers, 0);
    pair_free(&p);

    /* A short path with jitter: the client's keepalive and the server's own
     * would fall due together; the server's answer is its keepalive, so
     * neither side sends a second packet (no PING and no ACK of it). */
    T_CASE("idle on a short jittery path: still one packet per second each way");
    pair_init(&p, 73);
    pair_start(&p, 0);
    memset(&l, 0, sizeof l);
    l.delay_us = 300;
    l.jitter_us = 3 * MS;
    set_links(&p, &l, &l);
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
    sim_run(&p.s, p.s.now + 5 * SEC, NULL, NULL);
    cs0 = p.nc->sent_pkts;
    ss0 = p.ns->sent_pkts;
    sim_run(&p.s, p.s.now + 60 * SEC, NULL, NULL);
    T_ASSERT(p.nc->sent_pkts - cs0 >= 58 && p.nc->sent_pkts - cs0 <= 61);
    T_ASSERT(p.ns->sent_pkts - ss0 >= 58 && p.ns->sent_pkts - ss0 <= 61);
    T_EQ_INT(p.sa.closed + p.ca.closed + p.ca.failovers, 0);
    T_CASE("idle: the server's keepalive still covers a client whose keepalives are lost");
    p.nc->out.down = 1; /* the client's packets vanish; the server's still arrive */
    ss0 = p.ns->sent_pkts;
    sim_run(&p.s, p.s.now + 8 * SEC, NULL, NULL);
    T_ASSERT(p.ns->sent_pkts - ss0 >= 5); /* every 1.25 s at most */
    T_EQ_INT(p.ca.failovers, 0);           /* the client kept hearing the server */
    p.nc->out.down = 0;
    sim_run(&p.s, p.s.now + 3 * SEC, NULL, NULL);
    T_EQ_INT(p.sa.closed + p.ca.closed + p.ca.failovers, 0);
    pair_free(&p);

    pair_init(&p, 71);
    pair_start(&p, 0);
    memset(&l, 0, sizeof l);
    l.delay_us = 40 * MS;
    set_links(&p, &l, &l);
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
    T_CASE("server closes a silent client after the idle timeout");
    p.nc->out.down = 1;
    p.nc->in_down = 1;
    sim_run(&p.s, p.s.now + 12 * SEC, NULL, NULL);
    T_EQ_INT(p.sa.closed, 1);
    T_EQ_INT(p.sa.close_code, TP_CLOSE_IDLE);
    {
        tp_endpoint_stats st;
        tp_endpoint_get_stats(p.srv, &st);
        T_EQ_INT(st.conns, 0);
    }
    pair_free(&p);
}

static int server_closed(void *ud) { return ((pair *)ud)->sa.closed > 0; }

/* Timers further out than the timer wheel's round (about 4 s) fire on
 * time, also with an endpoint clock far from zero. */
static void test_idle_far_clock(void)
{
    pair p;
    sim_link l;
    uint64_t cut;
    T_CASE("idle timeout on time past the timer wheel's round, endpoint clock far from zero");
    pair_init(&p, 72);
    pair_start(&p, (int64_t)1 << 42);
    memset(&l, 0, sizeof l);
    l.delay_us = 10 * MS;
    set_links(&p, &l, &l);
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
    sim_run(&p.s, p.s.now + 3 * SEC + 377 * MS, NULL, NULL);
    p.nc->out.down = 1;
    p.nc->in_down = 1;
    cut = p.s.now;
    sim_run(&p.s, p.s.now + 15 * SEC, server_closed, &p);
    T_EQ_INT(p.sa.closed, 1);
    T_EQ_INT(p.sa.close_code, TP_CLOSE_IDLE);
    /* Silent since its last packet, at most a keepalive before the cut. */
    T_ASSERT(p.s.now - cut >= 9 * SEC - 50 * MS && p.s.now - cut <= 10 * SEC + 5 * MS);
    pair_free(&p);
}

/* The server's clock jumps further than the timer wheel's round in one step
 * (the process was stopped, the machine paused): every passed timer fires
 * once and the wheel stays consistent, so the connections carry on. */
static void test_clock_jump(void)
{
    sim s;
    tp_config scfg, ccfg;
    tp_endpoint *srv, *cli[40];
    app sa, *ca = calloc(40, sizeof *ca);
    tp_conn *c[40];
    tp_peer peer;
    sim_link l;
    tp_endpoint_stats st;
    int i, up = 0;
    tp_addr saddr = sim_addr4(10, 1, 0, 1, 4000);
    T_CASE("timer wheel: the clock jumps past a whole round (a paused process)");
    if (ca == NULL)
        return;
    sim_init(&s, 137);
    memset(&sa, 0, sizeof sa);
    tp_config_default(&scfg);
    key_from(&scfg.static_key, 1);
    scfg.accept_incoming = 1;
    scfg.random = sim_random_cb;
    scfg.random_ud = &s;
    scfg.on_event = on_event;
    scfg.ud = &sa;
    srv = tp_endpoint_new(&scfg, s.now);
    sim_add(&s, srv, &saddr, 0);
    peer.addr = saddr;
    memcpy(peer.pub, scfg.static_key.pub, 32);
    memset(&l, 0, sizeof l);
    l.delay_us = 10 * MS;
    l.jitter_us = 5 * MS;
    s.nodes[0].out = l;
    for (i = 0; i < 40; i++) {
        tp_addr a = sim_addr4(10, 2, 0, (uint8_t)(i + 1), 5000);
        sim_node *n;
        ccfg = scfg;
        ccfg.accept_incoming = 0;
        key_from(&ccfg.static_key, (uint8_t)(10 + i));
        ccfg.ud = &ca[i];
        cli[i] = tp_endpoint_new(&ccfg, s.now);
        n = sim_add(&s, cli[i], &a, 0);
        n->out = l;
        c[i] = tp_endpoint_connect(cli[i], s.now, &peer, 1, NULL, 0, NULL, 0, NULL);
        sim_run(&s, s.now + 37 * MS, NULL, NULL); /* spread the timers over the wheel */
    }
    sim_run(&s, s.now + 3 * SEC, NULL, NULL);
    s.nodes[0].clock_offset += 6 * (int64_t)SEC;
    sim_run(&s, s.now + 20 * SEC, NULL, NULL);
    for (i = 0; i < 40; i++)
        up += tp_conn_established(c[i]);
    T_EQ_INT(up, 40);
    tp_endpoint_get_stats(srv, &st);
    T_EQ_INT(st.conns, 40);
    /* The clients go silent: the server closes and frees every connection
     * on its idle timer, and its wheel holds nothing stale. */
    for (i = 1; i <= 40; i++) {
        s.nodes[i].out.down = 1;
        s.nodes[i].in_down = 1;
    }
    sim_run(&s, s.now + 30 * SEC, NULL, NULL);
    T_EQ_INT(sa.closed, 40);
    tp_endpoint_get_stats(srv, &st);
    T_EQ_INT(st.conns, 0);
    T_ASSERT(tp_endpoint_next_timeout(srv) > sim_node_now(&s.nodes[0]));
    sim_run(&s, s.now + 10 * SEC, NULL, NULL);
    for (i = 0; i < 40; i++)
        tp_endpoint_free(cli[i]);
    tp_endpoint_free(srv);
    sim_free(&s);
    free(ca);
}

/* ---- the process was away ----
 *
 * A slow disk, a stopped process, a computer that slept: silence that nobody
 * could have heard says nothing about the peer. The timers come first when it
 * goes on, before anything that waits in the socket is read. */

/* The node does nothing for `us`; what is sent to it waits, or is lost if it
 * was asleep. Then its timers go off. */
static void away(pair *p, sim_node *n, uint64_t us, int asleep)
{
    sim_node *peer = n == p->nc ? p->ns : p->nc;
    n->stall_until = p->s.now + us;
    peer->out.down = asleep;
    sim_run(&p->s, n->stall_until - 1u, NULL, NULL);
    peer->out.down = 0;
    tp_endpoint_on_timeout(n->ep, sim_node_now(n) + 1u);
}

static int moved_on(void *ud)
{
    pair *p = ud;
    return p->ca.failovers > 0;
}

static void test_away(void)
{
    static const uint64_t gone[] = {1600, 3100, 3500, 8000};
    unsigned i, asleep;
    uint64_t back;
    static pair p; /* large; pair_init clears it */
    T_CASE("away for longer than the peer may be silent: the session goes on");
    for (i = 0; i < 4; i++)
        for (asleep = 0; asleep < 2; asleep++) {
            due_pair(&p, 740 + i);
            away(&p, p.nc, gone[i] * MS, (int)asleep);
            sim_run(&p.s, p.s.now + 5 * SEC, NULL, NULL);
            T_EQ_INT(p.ca.failovers + p.ca.closed + p.sa.closed, 0);
            T_EQ_INT(p.sa.accepts, 1);
            T_ASSERT(tp_conn_established(p.cc));
            pair_free(&p);
        }

    T_CASE("away, and the peer went meanwhile: noticed a second later");
    due_pair(&p, 750);
    away(&p, p.nc, 3500 * MS, 1);
    p.ns->out.down = 1;
    back = p.s.now;
    T_EQ_INT(p.ca.failovers, 0);
    sim_run(&p.s, back + 5 * SEC, moved_on, &p);
    T_EQ_INT(p.ca.failovers, 1);
    T_ASSERT(p.s.now - back >= 900 * MS && p.s.now - back <= 1050 * MS);
    pair_free(&p);

    T_CASE("the peer goes and nobody was away: noticed after 3 s, as always");
    due_pair(&p, 751);
    p.ns->out.down = 1;
    back = p.s.now;
    sim_run(&p.s, back + 6 * SEC, moved_on, &p);
    T_EQ_INT(p.ca.failovers, 1);
    T_ASSERT(p.s.now - back >= 1900 * MS && p.s.now - back <= 3050 * MS);
    pair_free(&p);

    T_CASE("asleep for ten minutes: the server has gone on without it, a new connection is up in 1.2 s");
    due_pair(&p, 752);
    away(&p, p.nc, 600 * SEC, 1);
    T_EQ_INT(p.sa.closed, 1);
    sim_run(&p.s, p.s.now + 1200 * MS, NULL, NULL);
    T_EQ_INT(p.ca.failovers, 1);
    T_EQ_INT(p.ca.established, 2);
    T_ASSERT(tp_conn_established(p.cc));
    pair_free(&p);

    T_CASE("away during the handshake: it goes on");
    pair_init(&p, 753);
    pair_start(&p, 0);
    p.ns->out.delay_us = p.nc->out.delay_us = 50 * MS;
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 20 * MS, NULL, NULL);
    away(&p, p.nc, 4 * SEC, 0);
    sim_run(&p.s, p.s.now + 1 * SEC, NULL, NULL);
    T_EQ_INT(p.ca.failovers, 0);
    T_ASSERT(tp_conn_established(p.cc));
    pair_free(&p);
    pair_init(&p, 754); /* both, with the server's answer on the way */
    pair_start(&p, 0);
    p.ns->out.delay_us = p.nc->out.delay_us = 50 * MS;
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 170 * MS, NULL, NULL); /* after a RETRY */
    T_EQ_INT(p.sa.accepts, 1);
    p.ns->clock_offset += 6 * (int64_t)SEC;
    p.nc->clock_offset += 6 * (int64_t)SEC;
    tp_endpoint_on_timeout(p.srv, sim_node_now(p.ns));
    tp_endpoint_on_timeout(p.cli, sim_node_now(p.nc));
    sim_run(&p.s, p.s.now + 1 * SEC, NULL, NULL);
    T_EQ_INT(p.ca.failovers + p.sa.closed, 0);
    T_EQ_INT(p.sa.accepts, 1);
    T_ASSERT(tp_conn_established(p.cc));
    pair_free(&p);
}

/* ---- a server that no longer knows the connection --------------------------------------- */

/* As a pilot's client: something to say five times a second. */
static uint64_t chatter(sim *s, sim_node *n, uint64_t now)
{
    pair *p = n->ud;
    static const uint8_t body[8];
    (void)s;
    if (p->s.now >= p->chat_at) {
        p->chat_at = p->s.now + 200 * MS;
        (void)now;
        (void)tp_conn_queue_datagram(p->cc, 1, body, sizeof body, 0, 0);
    }
    return p->chat_at;
}

static int up_again(void *ud)
{
    pair *p = ud;
    return p->ca.established >= 2;
}

/* A connection in use whose server is replaced by one that has just started. */
static void restart_pair(pair *p, uint64_t seed, double unknown_per_s, uint64_t gone_us)
{
    pair_init(p, seed);
    p->scfg.unknown_per_s = unknown_per_s;
    pair_start(p, 0);
    p->ns->out.delay_us = p->nc->out.delay_us = 20 * MS;
    pair_connect(p);
    sim_run(&p->s, p->s.now + 2 * SEC, both_up, p);
    p->nc->pump = chatter;
    p->nc->ud = p;
    sim_run(&p->s, p->s.now + 3 * SEC, NULL, NULL);
    p->ns->ep = NULL;
    tp_endpoint_free(p->srv);
    memset(&p->sa, 0, sizeof p->sa);
    p->sa.s = &p->s;
    sim_run(&p->s, p->s.now + gone_us, NULL, NULL);
    T_EQ_INT(p->ca.failovers, 0);
    p->srv = tp_endpoint_new(&p->scfg, sim_node_now(p->ns));
    p->ns->ep = p->srv;
}

static uint64_t learn_cid(pair *p)
{
    uint8_t real[V2_MAX_PACKET];
    uint64_t cid = 0;
    tp_packet pk;
    tp_addr to;
    size_t n;
    T_EQ_INT(tp_conn_packet_begin(p->cc, sim_node_now(p->nc), &pk), 0);
    tp_packet_add_datagram(&pk, 1, "x", 1, 999);
    n = tp_conn_packet_finish(&pk, real, sizeof real, &to);
    T_EQ_INT(v2_peek_dcid(real, n, &cid), 0);
    return cid;
}

static void test_unknown(void)
{
    static pair p;
    tp_endpoint_stats st;
    uint8_t pkt[64];
    uint64_t t0, cid;
    size_t n;
    int i;
    tp_addr other = sim_addr4(66, 6, 6, 6, 666);

    T_CASE("a server that was restarted says it does not know the connection: a new one at once");
    restart_pair(&p, 760, 20000.0, 50 * MS);
    t0 = p.s.now;
    sim_run(&p.s, t0 + 6 * SEC, up_again, &p);
    T_EQ_INT(p.ca.established, 2);
    T_EQ_INT(p.ca.failovers, 1);
    T_EQ_INT(p.ca.closed, 0);
    T_ASSERT(p.s.now - t0 >= 50 * MS && p.s.now - t0 <= 600 * MS);
    tp_endpoint_get_stats(p.srv, &st);
    T_ASSERT(st.unknown_sent >= 2);
    tp_endpoint_get_stats(p.cli, &st);
    T_EQ_INT(st.unknown_moves, 1);
    sim_run(&p.s, p.s.now + 5 * SEC, NULL, NULL);
    T_EQ_INT(p.ca.failovers, 1); /* what was still on its way about the old one changes nothing */
    pair_free(&p);

    T_CASE("the same while half of all packets are lost");
    for (i = 0; i < 20; i++) {
        restart_pair(&p, 770 + (uint64_t)i, 20000.0, 50 * MS);
        p.ns->out.loss = p.nc->out.loss = 0.5;
        t0 = p.s.now;
        /* A try in five comes through, one every 3 s: a minute is too short for one seed in thirty. */
        sim_run(&p.s, t0 + 600 * SEC, up_again, &p);
        T_EQ_INT(p.ca.established, 2);
        pair_free(&p);
    }

    T_CASE("a server that says nothing about it (before 2.0): after 3 s, as always");
    restart_pair(&p, 761, 0.0, 50 * MS);
    t0 = p.s.now;
    sim_run(&p.s, t0 + 6 * SEC, up_again, &p);
    T_EQ_INT(p.ca.established, 2);
    T_ASSERT(p.s.now - t0 >= 2500 * MS);
    tp_endpoint_get_stats(p.srv, &st);
    T_EQ_INT(st.unknown_sent, 0);
    pair_free(&p);

    T_CASE("the new connection goes to the same server, which is there, not to the next one");
    pair_init(&p, 762);
    pair_start(&p, 0);
    {
        tp_peer two[2];
        two[0] = p.peer;
        two[1] = p.peer;
        two[1].addr = sim_addr4(10, 0, 0, 9, 4000); /* nobody */
        p.cc = tp_endpoint_connect(p.cli, sim_node_now(p.nc), two, 2, "hello", 5, NULL, 0, &p.ca);
        sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
        p.nc->pump = chatter;
        p.nc->ud = &p;
        p.ns->ep = NULL;
        tp_endpoint_free(p.srv);
        p.srv = tp_endpoint_new(&p.scfg, sim_node_now(p.ns));
        p.ns->ep = p.srv;
        t0 = p.s.now;
        sim_run(&p.s, t0 + 6 * SEC, up_again, &p);
        T_ASSERT(p.s.now - t0 <= 600 * MS);
        T_EQ_INT(p.ca.server_index, 0);
    }
    pair_free(&p);

    T_CASE("forged: the server's own answers count more, with every ID and address right");
    pair_init(&p, 763);
    pair_start(&p, 0);
    p.ns->out.delay_us = p.nc->out.delay_us = 20 * MS;
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
    cid = learn_cid(&p);
    n = v2_write_unknown(pkt, sizeof pkt, cid);
    for (i = 0; i < 1000; i++) {
        sim_inject(&p.s, &p.saddr, &p.caddr, pkt, n, 0);
        sim_run(&p.s, p.s.now + 10 * MS, NULL, NULL);
    }
    T_EQ_INT(p.ca.failovers + p.ca.closed + p.sa.closed, 0);
    /* another address, another connection, one alone: nothing at all */
    tp_endpoint_get_stats(p.cli, &st);
    t0 = st.tx_packets;
    sim_inject(&p.s, &other, &p.caddr, pkt, n, 0);
    n = v2_write_unknown(pkt, sizeof pkt, cid + 1u);
    sim_inject(&p.s, &p.saddr, &p.caddr, pkt, n, 0);
    sim_run(&p.s, p.s.now + 1 * MS, NULL, NULL);
    tp_endpoint_get_stats(p.cli, &st);
    T_ASSERT(st.tx_packets - t0 <= 1);
    T_EQ_INT(st.unknown_moves, 0);

    T_CASE("no answer to an answer, and only so many a second");
    tp_endpoint_get_stats(p.srv, &st);
    t0 = st.tx_packets;
    sim_inject(&p.s, &other, &p.saddr, pkt, n, 0);
    sim_run(&p.s, p.s.now + 1 * MS, NULL, NULL);
    tp_endpoint_get_stats(p.srv, &st);
    T_ASSERT(st.tx_packets - t0 <= 1);
    T_EQ_INT(st.unknown_sent, 0);
    pair_free(&p);
    pair_init(&p, 764);
    p.scfg.unknown_per_s = 100.0;
    p.scfg.hidden = 0;
    pair_start(&p, 0);
    memset(pkt, 0, sizeof pkt);
    pkt[0] = 0x40;
    for (i = 0; i < 1000; i++) { /* 10 s */
        pkt[8] = (uint8_t)(1 + i % 200);
        sim_inject(&p.s, &other, &p.saddr, pkt, sizeof pkt, 0);
        sim_inject(&p.s, &other, &p.saddr, pkt, sizeof pkt, 0);
        sim_run(&p.s, p.s.now + 10 * MS, NULL, NULL);
    }
    tp_endpoint_get_stats(p.srv, &st);
    T_ASSERT(st.unknown_sent >= 900 && st.unknown_sent <= 1030);
    T_EQ_INT((long long)st.tx_bytes, (long long)st.unknown_sent * (long long)V2_UNKNOWN_LEN);
    pair_free(&p);
}

/* A server and its clients on one machine that slept. */
static void test_away_server(void)
{
    enum { N = 300 };
    sim s;
    tp_config scfg, ccfg;
    tp_endpoint *srv, *cli[4];
    static app sa, ca;
    tp_conn *c[N];
    tp_peer peer;
    tp_endpoint_stats st;
    uint64_t back;
    int i, up = 0;
    tp_addr saddr = sim_addr4(10, 1, 0, 1, 4000);
    T_CASE("a server that was away for longer than its idle limit drops nobody who is still there");
    sim_init(&s, 760);
    memset(&sa, 0, sizeof sa);
    memset(&ca, 0, sizeof ca);
    tp_config_default(&scfg);
    key_from(&scfg.static_key, 1);
    scfg.accept_incoming = 1;
    scfg.handshake_rate = scfg.handshake_burst = 1e6;
    scfg.random = sim_random_cb;
    scfg.random_ud = &s;
    scfg.on_event = on_event;
    scfg.ud = &sa;
    srv = tp_endpoint_new(&scfg, s.now);
    sim_add(&s, srv, &saddr, 0);
    peer.addr = saddr;
    memcpy(peer.pub, scfg.static_key.pub, 32);
    ccfg = scfg;
    ccfg.accept_incoming = 0;
    ccfg.ud = &ca;
    for (i = 0; i < 4; i++) {
        tp_addr a = sim_addr4(10, 2, 0, (uint8_t)(i + 1), 5000);
        cli[i] = tp_endpoint_new(&ccfg, s.now);
        sim_add(&s, cli[i], &a, 0);
    }
    for (i = 0; i <= 4; i++)
        s.nodes[i].out.delay_us = 10 * MS;
    for (i = 0; i < N; i++) {
        c[i] = tp_endpoint_connect(cli[i % 4], s.now, &peer, 1, NULL, 0, NULL, 0, NULL);
        sim_run(&s, s.now + 3 * MS, NULL, NULL);
    }
    sim_run(&s, s.now + 3 * SEC, NULL, NULL);
    T_EQ_INT(sa.established, N);
    for (i = 0; i <= 4; i++) {
        s.nodes[i].clock_offset += 12 * (int64_t)SEC;
        tp_endpoint_on_timeout(s.nodes[i].ep, sim_node_now(&s.nodes[i])); /* the server first */
    }
    T_EQ_INT(sa.closed, 0);
    sim_run(&s, s.now + 5 * SEC, NULL, NULL);
    for (i = 0; i < N; i++)
        up += tp_conn_established(c[i]);
    T_EQ_INT(up, N);
    T_EQ_INT(sa.closed + ca.failovers, 0);
    T_EQ_INT(sa.established, N);

    T_CASE("a server that was away: whoever left meanwhile is noticed a second later");
    s.nodes[1].out.down = 1; /* a quarter of them */
    sim_run(&s, s.now + 20 * MS, NULL, NULL);
    s.nodes[0].clock_offset += 12 * (int64_t)SEC;
    back = s.now;
    tp_endpoint_on_timeout(srv, sim_node_now(&s.nodes[0]));
    sim_run(&s, back + 1100 * MS, NULL, NULL);
    T_EQ_INT(sa.closed, N / 4);
    tp_endpoint_get_stats(srv, &st);
    T_EQ_INT(st.conns, N - N / 4);
    for (i = 0; i < 4; i++)
        tp_endpoint_free(cli[i]);
    tp_endpoint_free(srv);
    sim_free(&s);
}

/* ---- network time ------------------------------------------------------------------------------ */

static void test_time_sync(void)
{
    uint64_t seed;
    T_CASE("network time converges within 5 ms on a symmetric-jitter link");
    for (seed = 1; seed <= 5; seed++) {
        pair p;
        sim_link l;
        int64_t truth = 123456789 + (int64_t)seed * 1000, err;
        uint64_t now_c;
        pair_init(&p, 80 + seed);
        pair_start(&p, truth);
        memset(&l, 0, sizeof l);
        l.delay_us = 40 * MS;
        l.jitter_us = 30 * MS;
        set_links(&p, &l, &l);
        pair_connect(&p);
        sim_run(&p.s, p.s.now + 40 * SEC, NULL, NULL);
        T_ASSERT(p.ca.time_samples >= 30);
        err = p.ca.time_offset - truth;
        if (err < 0)
            err = -err;
        T_ASSERT(err < 5000);
        now_c = sim_node_now(p.nc);
        err = (int64_t)(tp_conn_network_time(p.cc, now_c) - sim_node_now(p.ns));
        if (err < 0)
            err = -err;
        T_ASSERT(err < 5000);
        T_EQ_INT(tp_conn_network_time(p.sa.conn, 42), 42); /* a server serves its own clock */
        pair_free(&p);
    }
}

/* ---- failover with resume token ---------------------------------------------------------------- */

static void test_failover(void)
{
    pair p;
    tp_config s2cfg;
    app s2a;
    tp_endpoint *s2;
    sim_node *n2;
    tp_peer peers[2];
    tp_addr s2addr = sim_addr4(10, 0, 0, 3, 4000);
    sim_link l;
    uint64_t cut;
    T_CASE("client fails over to the next server after 3 s of silence and presents its resume token");
    pair_init(&p, 91);
    p.sa.issue_token = "tok-from-s1";
    pair_start(&p, 0);
    memset(&l, 0, sizeof l);
    l.delay_us = 15 * MS;
    set_links(&p, &l, &l);
    memset(&s2a, 0, sizeof s2a);
    s2a.s = &p.s;
    s2cfg = p.scfg;
    key_from(&s2cfg.static_key, 5);
    s2cfg.ud = &s2a;
    s2 = tp_endpoint_new(&s2cfg, p.s.now);
    n2 = sim_add(&p.s, s2, &s2addr, 0);
    n2->out = l;
    peers[0] = p.peer;
    peers[1].addr = s2addr;
    memcpy(peers[1].pub, s2cfg.static_key.pub, 32);
    p.cc = tp_endpoint_connect(p.cli, sim_node_now(p.nc), peers, 2, "hi", 2, NULL, 0, &p.ca);
    sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
    sim_run(&p.s, p.s.now + 1 * SEC, NULL, NULL);
    T_EQ_INT(p.ca.resume_tokens, 1);
    T_EQ_MEM(p.ca.token, p.ca.token_len, "tok-from-s1");
    T_EQ_INT(p.ca.server_index, 0);
    p.ns->out.down = 1; /* server 1 dies */
    p.ns->in_down = 1;
    cut = p.s.now;
    sim_run(&p.s, p.s.now + 10 * SEC, NULL, NULL);
    T_EQ_INT(p.ca.failovers, 1);
    /* 3 s after the last packet it heard, which came at most a keepalive
     * (and the ACK delay) before the cut. */
    T_ASSERT(p.ca.failover_at - cut >= 3 * SEC - 1 * SEC - 60 * MS && p.ca.failover_at - cut < 3 * SEC + 300 * MS);
    T_EQ_INT(p.ca.established, 2);
    T_EQ_INT(p.ca.server_index, 1);
    T_ASSERT(p.ca.established_at - cut < 5 * SEC);
    T_EQ_INT(s2a.established, 1);
    T_EQ_MEM(s2a.got_resume, s2a.got_resume_len, "tok-from-s1");
    T_EQ_MEM(s2a.got_hello, s2a.got_hello_len, "hi");
    T_EQ_INT(tp_conn_send_message(p.cc, "\0\0\0\0", 4), 0);
    sim_run(&p.s, p.s.now + 1 * SEC, NULL, NULL);
    T_EQ_INT(s2a.msgs, 1);
    tp_endpoint_free(s2);
    pair_free(&p);
}

/* ---- close, version, limits ------------------------------------------------------------------------ */

static void test_close(void)
{
    pair p;
    T_CASE("close: code and reason reach the peer; CLOSED is the last event");
    pair_init(&p, 101);
    pair_start(&p, 0);
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
    {
        uint8_t b[4] = {0};
        tp_conn_queue_datagram(p.cc, 1, b, 4, 0, 5);
    }
    tp_conn_close(p.cc, TP_CLOSE_APP + 7, "bye now");
    T_EQ_INT(p.ca.closed, 1);
    T_EQ_INT(p.ca.close_remote, 0);
    T_EQ_INT(p.ca.dg_state[5], 2); /* queued datagram reported before CLOSED */
    T_EQ_INT(tp_conn_send_message(p.cc, "x", 1), -1);
    sim_run(&p.s, p.s.now + 2 * SEC, NULL, NULL);
    T_EQ_INT(p.sa.closed, 1);
    T_EQ_INT(p.sa.close_remote, 1);
    T_EQ_INT(p.sa.close_code, TP_CLOSE_APP + 7);
    T_EQ_STR(p.sa.close_reason, "bye now");
    T_EQ_INT(p.sa.events_after_close + p.ca.events_after_close, 0);
    {
        tp_endpoint_stats a, b;
        tp_endpoint_get_stats(p.srv, &a);
        tp_endpoint_get_stats(p.cli, &b);
        T_EQ_INT(a.conns, 0);
        T_EQ_INT(b.conns, 0);
    }
    pair_free(&p);
}

/* ---- a port that nobody can see ------------------------------------------------------- */

/* What an endpoint says to one datagram: bytes, the first packet of them in out. */
static size_t says(tp_endpoint *ep, uint64_t now, const tp_addr *from, const uint8_t *pkt, size_t len,
                   uint8_t out[V2_MAX_PACKET])
{
    uint8_t more[V2_MAX_PACKET];
    tp_addr to;
    size_t n, all;
    tp_endpoint_receive(ep, now, from, pkt, len);
    all = n = tp_endpoint_send(ep, now, out, V2_MAX_PACKET, &to);
    while (n > 0)
        all += n = tp_endpoint_send(ep, now, more, sizeof more, &to);
    return all;
}

static void test_hidden(void)
{
    static const size_t sizes[] = {1, 9, 21, 22, 27, 60, 300, 1199, 1200};
    static const uint32_t versions[] = {V2_VERSION, 0, 0x7a7a7a7a};
    static uint8_t pkt[V2_MAX_PACKET + 1u], out[V2_MAX_PACKET], tok[V2_MAX_TOKEN], msg[200];
    tp_addr a = sim_addr4(66, 6, 6, 6, 666), b = sim_addr4(66, 6, 6, 7, 666);
    uint64_t now = 5 * SEC;
    uint8_t other[32], real[V2_INITIAL_SIZE];
    tp_config cfg;
    tp_endpoint *ep;
    tp_endpoint_stats st;
    v2_header h;
    size_t n, bit;
    sim s;
    int i;

    T_CASE("hidden: not a byte for whoever does not have the public key");
    sim_init(&s, 45);
    tp_config_default(&cfg);
    T_EQ_INT(cfg.hidden, 1);
    key_from(&cfg.static_key, 1);
    cfg.accept_incoming = 1;
    cfg.random = sim_random_cb;
    cfg.random_ud = &s;
    ep = tp_endpoint_new(&cfg, now);
    /* every first byte, in every kind of size, with our version, none and another, random or empty */
    for (i = 0; i < 256 * 9 * 3 * 2; i++) {
        uint32_t ver = versions[i / (256 * 9) % 3];
        memset(pkt, 0, sizeof pkt);
        if (i >= 256 * 9 * 3)
            sim_random_cb(&s, pkt, sizeof pkt);
        pkt[0] = (uint8_t)i;
        pkt[1] = (uint8_t)(ver >> 24);
        pkt[2] = (uint8_t)(ver >> 16);
        pkt[3] = (uint8_t)(ver >> 8);
        pkt[4] = (uint8_t)ver;
        T_EQ_INT(says(ep, now += 100, &a, pkt, sizes[i / 256 % 9], out), 0);
    }
    /* well-formed INITIALs: no token, tokens of every length, with and without a message 1 */
    for (i = 0; i <= (int)V2_MAX_TOKEN * 2 + 1; i++) {
        sim_random_cb(&s, tok, sizeof tok);
        sim_random_cb(&s, msg, sizeof msg);
        tok[0] = i & 4 ? tok[0] : TP_KNOCK_KIND;
        n = v2_write_initial(pkt, sizeof pkt, V2_VERSION, 0, 77, tok, (size_t)i / 2u, msg, i & 1 ? sizeof msg : 0u);
        T_EQ_INT(n, V2_INITIAL_SIZE);
        T_EQ_INT(says(ep, now += 100, &a, pkt, n, out), 0);
    }
    /* the knock for another server */
    memcpy(other, cfg.static_key.pub, 32);
    other[31] ^= 1u;
    n = knocking(pkt, other, V2_VERSION, 77);
    T_EQ_INT(says(ep, now += 100, &a, pkt, n, out), 0);
    n = knocking(pkt, other, 0x7a7a7a7a, 77);
    T_EQ_INT(says(ep, now += 100, &a, pkt, n, out), 0);
    /* a real one with any bit of its header or token changed */
    n = knocking(real, cfg.static_key.pub, V2_VERSION, 78);
    for (bit = 0; bit < (V2_LONG_HEADER_LEN + 1u + TP_KNOCK_LEN) * 8u; bit++) {
        memcpy(pkt, real, n);
        pkt[bit / 8u] ^= (uint8_t)(1u << bit % 8u);
        T_EQ_INT(says(ep, now += 100, &a, pkt, n, out), 0);
    }
    T_EQ_INT(says(ep, now += 100, &a, real, n - 1u, out), 0);
    tp_endpoint_get_stats(ep, &st);
    T_EQ_INT(st.tx_packets + st.retries_sent + st.versions_sent + st.unknown_sent + st.handshakes_started, 0);
    T_EQ_INT(st.aead_opens, 0);
    T_ASSERT(st.rx_no_key > 200);
    T_EQ_INT(st.rx_bad_cookie, 0);

    T_CASE("hidden: with the key there is an answer, smaller than the question");
    n = says(ep, now += 100, &a, real, n, out);
    T_ASSERT(n > 0 && n <= TP_MAX_RAW);
    T_EQ_INT(v2_parse_header(out, n, &h), 0);
    T_EQ_INT(h.type, V2_PKT_RETRY);
    T_ASSERT(h.dcid == 78);
    n = knocking(pkt, cfg.static_key.pub, 0x7a7a7a7a, 79);
    n = says(ep, now += 100, &a, pkt, n, out);
    T_ASSERT(n > 0 && n <= TP_MAX_RAW);
    T_EQ_INT(v2_parse_header(out, n, &h), 0);
    T_EQ_INT(h.type, V2_PKT_VERSION);

    T_CASE("hidden: a cookie of this server that is no longer valid brings a new one, a forged one nothing");
    n = says(ep, now += 100, &a, real, V2_INITIAL_SIZE, out);
    T_EQ_INT(v2_parse_header(out, n, &h), 0);
    memcpy(tok, h.token, h.token_len);
    bit = h.token_len;
    n = v2_write_initial(pkt, sizeof pkt, V2_VERSION, 0, 80, tok, bit, msg, sizeof msg);
    T_EQ_INT(says(ep, now, &a, pkt, n, out), 0); /* valid, and the message 1 is not: nothing */
    T_ASSERT(says(ep, now, &b, pkt, n, out) > 0); /* its bearer has another address now */
    T_EQ_INT(v2_parse_header(out, n = 51, &h), 0);
    T_EQ_INT(h.type, V2_PKT_RETRY);
    T_ASSERT(says(ep, now + 600 * SEC, &a, pkt, n = V2_INITIAL_SIZE, out) > 0); /* it is ten minutes old */
    tp_endpoint_free(ep);
    ep = tp_endpoint_new(&cfg, now); /* restarted */
    T_ASSERT(says(ep, now += 100, &a, pkt, n, out) > 0);
    for (i = 0; i < (int)bit * 8; i++) {
        tok[i / 8] ^= (uint8_t)(1u << i % 8);
        n = v2_write_initial(pkt, sizeof pkt, V2_VERSION, 0, 80, tok, bit, msg, sizeof msg);
        T_EQ_INT(says(ep, now += 100, &a, pkt, n, out), 0);
        tok[i / 8] ^= (uint8_t)(1u << i % 8);
    }
    tp_endpoint_free(ep);
    key_from(&cfg.static_key, 9); /* another server */
    ep = tp_endpoint_new(&cfg, now);
    n = v2_write_initial(pkt, sizeof pkt, V2_VERSION, 0, 80, tok, bit, msg, sizeof msg);
    T_EQ_INT(says(ep, now += 100, &a, pkt, n, out), 0);
    tp_endpoint_free(ep);
    sim_free(&s);
}

/* A person notices nothing of all that: no round trip more, also when the server
 * starts anew in the middle, and a restarted server says so to its own clients only. */
static void test_hidden_people(void)
{
    static pair p;
    static uint8_t out[V2_MAX_PACKET];
    tp_endpoint_stats st;
    uint8_t pkt[64];
    uint64_t t0, cid;
    tp_addr evil = sim_addr4(66, 6, 6, 6, 666);
    int i;

    T_CASE("hidden: the server is restarted between its cookie and the client's answer: no failover");
    pair_init(&p, 800);
    pair_start(&p, 0);
    p.ns->out.delay_us = p.nc->out.delay_us = 50 * MS;
    t0 = p.s.now;
    pair_connect(&p);
    sim_run(&p.s, t0 + 120 * MS, NULL, NULL);
    tp_endpoint_get_stats(p.srv, &st);
    T_EQ_INT(st.retries_sent, 1);
    T_EQ_INT(st.handshakes_started, 0);
    p.ns->ep = NULL;
    tp_endpoint_free(p.srv);
    p.srv = tp_endpoint_new(&p.scfg, sim_node_now(p.ns));
    p.ns->ep = p.srv;
    T_EQ_INT(sim_run(&p.s, t0 + 5 * SEC, both_up, &p), 1);
    T_ASSERT(p.s.now - t0 <= 400 * MS);
    T_EQ_INT(p.ca.failovers, 0);

    T_CASE("hidden: after a restart its own connection IDs are answered, others are not");
    cid = learn_cid(&p);
    p.ns->ep = NULL;
    tp_endpoint_free(p.srv);
    p.srv = tp_endpoint_new(&p.scfg, sim_node_now(p.ns));
    p.ns->ep = p.srv;
    for (i = 0; i < 64; i++) {
        memset(pkt, 0, sizeof pkt);
        v2_write_short_header(pkt, sizeof pkt, cid ^ (uint64_t)1 << i, 5, 1);
        T_EQ_INT(says(p.srv, sim_node_now(p.ns), &evil, pkt, sizeof pkt, out), 0);
    }
    for (i = 0; i < 20000; i++) {
        sim_random_cb(&p.s, pkt, sizeof pkt);
        pkt[0] = 0x40;
        T_EQ_INT(says(p.srv, sim_node_now(p.ns), &evil, pkt, sizeof pkt, out), 0);
    }
    v2_write_short_header(pkt, sizeof pkt, cid, 5, 1);
    T_EQ_INT(says(p.srv, sim_node_now(p.ns), &evil, pkt, sizeof pkt, out), V2_UNKNOWN_LEN);
    pair_free(&p);

    T_CASE("not hidden: a client of a release before the knock gets its cookie");
    pair_init(&p, 801);
    p.scfg.hidden = 0;
    pair_start(&p, 0);
    i = (int)v2_write_initial(out, sizeof out, V2_VERSION, 0, 5, NULL, 0, NULL, 0);
    {
        static uint8_t first[V2_MAX_PACKET];
        memcpy(first, out, sizeof first);
        T_ASSERT(says(p.srv, sim_node_now(p.ns), &evil, first, (size_t)i, out) > 0);
        T_EQ_INT(out[0], 0x81);
    }
    pair_free(&p);
}

static void test_version(void)
{
    pair p;
    T_CASE("unknown version: VERSION reply closes the client");
    pair_init(&p, 111);
    p.ccfg.version = 0x0badf00d;
    pair_start(&p, 0);
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 2 * SEC, NULL, NULL);
    T_EQ_INT(p.ca.closed, 1);
    T_EQ_INT(p.ca.close_code, TP_CLOSE_VERSION);
    T_EQ_INT(p.sa.accepts, 0);
    pair_free(&p);
}

static void test_limits(void)
{
    pair p;
    tp_conn *c[8];
    tp_endpoint_stats st;
    int i, up = 0;
    T_CASE("limits: max connections and per-address handshake rate");
    pair_init(&p, 121);
    p.scfg.max_conns = 4;
    p.ccfg.max_conns = 16;
    pair_start(&p, 0);
    for (i = 0; i < 6; i++)
        c[i] = tp_endpoint_connect(p.cli, sim_node_now(p.nc), &p.peer, 1, NULL, 0, NULL, 0, NULL);
    sim_run(&p.s, p.s.now + 2 * SEC, NULL, NULL);
    for (i = 0; i < 6; i++)
        up += tp_conn_established(c[i]);
    T_EQ_INT(up, 4);
    tp_endpoint_get_stats(p.srv, &st);
    T_EQ_INT(st.conns, 4);
    T_ASSERT(st.rx_refused > 0);
    pair_free(&p);

    pair_init(&p, 122);
    p.scfg.handshake_rate = 1.0;
    p.scfg.handshake_burst = 2.0;
    p.ccfg.max_conns = 16;
    pair_start(&p, 0);
    for (i = 0; i < 5; i++)
        c[i] = tp_endpoint_connect(p.cli, sim_node_now(p.nc), &p.peer, 1, NULL, 0, NULL, 0, NULL);
    sim_run(&p.s, p.s.now + 200 * MS, NULL, NULL);
    up = 0;
    for (i = 0; i < 5; i++)
        up += tp_conn_established(c[i]);
    T_EQ_INT(up, 2);
    sim_run(&p.s, p.s.now + 5 * SEC, NULL, NULL);
    up = 0;
    for (i = 0; i < 5; i++)
        up += tp_conn_established(c[i]);
    T_EQ_INT(up, 5);
    tp_endpoint_get_stats(p.srv, &st);
    T_ASSERT(st.rx_rate_limited > 0);
    pair_free(&p);

    /* The endpoint-wide handshake bucket sheds the excess, then lets the
     * retries through. */
    pair_init(&p, 124);
    p.scfg.handshake_rate = 0;
    p.scfg.handshakes_per_s = 2.0;
    p.scfg.handshakes_burst = 2.0;
    p.ccfg.max_conns = 16;
    pair_start(&p, 0);
    for (i = 0; i < 5; i++)
        c[i] = tp_endpoint_connect(p.cli, sim_node_now(p.nc), &p.peer, 1, NULL, 0, NULL, 0, NULL);
    sim_run(&p.s, p.s.now + 200 * MS, NULL, NULL);
    up = 0;
    for (i = 0; i < 5; i++)
        up += tp_conn_established(c[i]);
    T_EQ_INT(up, 2);
    sim_run(&p.s, p.s.now + 5 * SEC, NULL, NULL);
    up = 0;
    for (i = 0; i < 5; i++)
        up += tp_conn_established(c[i]);
    T_EQ_INT(up, 5);
    tp_endpoint_get_stats(p.srv, &st);
    T_ASSERT(st.rx_shed > 0);
    pair_free(&p);

    pair_init(&p, 123);
    p.sa.refuse = 1;
    pair_start(&p, 0);
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 2 * SEC, NULL, NULL);
    tp_endpoint_get_stats(p.srv, &st);
    T_EQ_INT(st.conns, 0);
    T_ASSERT(st.rx_refused > 0);
    T_EQ_INT(p.ca.established, 0);
    pair_free(&p);
}

/* ---- a server under attack ------------------------------------------------------------------------------- */

/* A client that goes as far as its second INITIAL: the server has a half-open
 * connection for it, and its HANDSHAKE is on the way. */
typedef struct {
    app a;
    tp_endpoint *ep;
    tp_conn *c;
    tp_addr from;
} knocker;

static tp_addr people_from; /* on_known: their address */

static int on_known(void *ud, const tp_addr *from)
{
    (void)ud;
    return from->ip[0] == people_from.ip[0] && from->ip[1] == people_from.ip[1];
}

static void knock(pair *p, knocker *k, tp_addr from)
{
    tp_config cfg = p->ccfg;
    memset(k, 0, sizeof *k);
    k->from = from;
    k->a.s = &p->s;
    cfg.ud = &k->a;
    cfg.max_conns = 1;
    k->ep = tp_endpoint_new(&cfg, p->s.now);
    k->c = tp_endpoint_connect(k->ep, p->s.now, &p->peer, 1, NULL, 0, NULL, 0, &k->a);
    T_ASSERT(k->c != NULL);
}

/* n round trips between it and the server at this moment. Its last packets
 * went to the server, and what that has to say is not fetched. */
static void knock_on(pair *p, knocker *k, int n)
{
    uint8_t out[V2_MAX_PACKET];
    tp_addr to;
    size_t len;
    for (;;) {
        while ((len = tp_endpoint_send(k->ep, p->s.now, out, sizeof out, &to)) > 0)
            tp_endpoint_receive(p->srv, p->s.now, &k->from, out, len);
        if (n-- == 0)
            return;
        while ((len = tp_endpoint_send(p->srv, p->s.now, out, sizeof out, &to)) > 0)
            if (tp_addr_eq(&to, &k->from))
                tp_endpoint_receive(k->ep, p->s.now, &p->saddr, out, len);
    }
}

/* So many of n new connections from this address began (each has a port of its own). */
static int begun(pair *p, tp_addr from, int n)
{
    tp_endpoint_stats was, is;
    int i;
    tp_endpoint_get_stats(p->srv, &was);
    for (i = 0; i < n; i++) {
        knocker k;
        from.port = (uint16_t)(1000 + i);
        knock(p, &k, from);
        knock_on(p, &k, 1);
        tp_endpoint_free(k.ep);
    }
    tp_endpoint_get_stats(p->srv, &is);
    return (int)(is.handshakes_started - was.handshakes_started);
}

/* The same with an address for each, from this one on. */
static int begun_each(pair *p, tp_addr from, int n)
{
    int i, k = 0;
    for (i = 0; i < n; i++, from.ip[3]++)
        k += begun(p, from, 1);
    return k;
}

static tp_addr net48(unsigned net, unsigned sub)
{
    tp_addr a;
    memset(&a, 0, sizeof a);
    a.family = 6;
    a.ip[0] = 0x20;
    a.ip[1] = 0x01;
    a.ip[5] = (uint8_t)net;
    a.ip[6] = (uint8_t)(sub >> 8);
    a.ip[7] = (uint8_t)sub;
    a.ip[15] = 1;
    a.port = 1000;
    return a;
}

static int jobs_kept_fn(void *ud, tp_hs_job *j)
{
    tp_hs_job **kept = ud;
    while (*kept != NULL)
        kept++;
    *kept = j;
    return 0;
}

static void test_flooded(void)
{
    pair p;
    tp_endpoint_stats st;
    knocker k[6];
    tp_hs_job *jobs[16];
    int i, n;

    T_CASE("flood: of the half-open connections the oldest makes room, and the new one gets in");
    pair_init(&p, 161);
    p.scfg.max_half_open = 4;
    pair_start(&p, 0);
    for (i = 0; i < 6; i++) {
        knock(&p, &k[i], sim_addr4(10, 7, 0, (uint8_t)i, 1000));
        knock_on(&p, &k[i], 1);
        p.s.now += 10 * MS;
    }
    tp_endpoint_get_stats(p.srv, &st);
    T_EQ_INT((long long)st.half_open, 4);
    T_EQ_INT((long long)st.conns, 4);
    T_EQ_INT((long long)st.half_open_ended, 2);
    T_EQ_INT((long long)st.rx_refused, 0);
    knock_on(&p, &k[5], 2);
    T_EQ_INT(k[5].a.established, 1);
    tp_endpoint_get_stats(p.srv, &st);
    T_EQ_INT((long long)st.half_open, 3);
    T_EQ_INT(p.sa.established, 1);
    for (i = 0; i < 6; i++)
        tp_endpoint_free(k[i].ep);
    pair_free(&p);

    T_CASE("flood: whoever is likely to be a person still finds room when all others have used theirs up");
    pair_init(&p, 162);
    p.scfg.handshakes_per_s = p.scfg.handshakes_burst = 16.0;
    p.scfg.handshake_rate = p.scfg.handshake_burst = 100.0;
    p.scfg.known = on_known;
    people_from = sim_addr4(10, 8, 0, 0, 0);
    pair_start(&p, 0);
    T_EQ_INT(begun(&p, sim_addr4(10, 7, 0, 1, 0), 20), 8); /* half */
    T_EQ_INT(begun_each(&p, sim_addr4(10, 7, 1, 0, 0), 10), 2); /* new addresses: what is left of their quarter */
    T_EQ_INT(begun_each(&p, sim_addr4(10, 8, 0, 0, 0), 10), 6); /* and the rest */
    tp_endpoint_get_stats(p.srv, &st);
    T_EQ_INT((long long)st.rx_shed, 12 + 8 + 4);
    /* It goes on like that: what comes back is for the people first. */
    p.s.now += 250 * MS;
    T_EQ_INT(begun(&p, sim_addr4(10, 7, 0, 1, 0), 10), 0);
    T_EQ_INT(begun_each(&p, sim_addr4(10, 7, 1, 20, 0), 2), 1);
    T_EQ_INT(begun_each(&p, sim_addr4(10, 8, 0, 20, 0), 10), 3);
    /* A new address is one for its first two, and again after a minute. */
    p.s.now += 60 * SEC;
    T_EQ_INT(begun(&p, sim_addr4(10, 7, 0, 1, 0), 3), 3);
    pair_free(&p);

    T_CASE("flood: addresses that people log in from leave new ones their quarter, and each other something too");
    pair_init(&p, 166);
    p.scfg.handshakes_per_s = p.scfg.handshakes_burst = 64.0;
    p.scfg.handshake_rate = p.scfg.handshake_burst = 1000.0;
    p.scfg.known = on_known;
    pair_start(&p, 0);
    T_EQ_INT(begun(&p, sim_addr4(10, 8, 0, 1, 0), 100), 12 + 24); /* of 16 and 32 */
    T_EQ_INT(begun_each(&p, sim_addr4(10, 7, 1, 0, 0), 30), 16);
    T_EQ_INT(begun_each(&p, sim_addr4(10, 8, 0, 10, 0), 30), 4 + 8);
    for (i = 0, n = 0; i < 100; i++) { /* ten seconds of it: ten times as many as there are */
        p.s.now += 100 * MS;
        (void)begun(&p, sim_addr4(10, 8, 0, 1, 0), 64);
        n += begun_each(&p, sim_addr4(10, 7, 2, (uint8_t)i, 0), 1);
        n += begun_each(&p, sim_addr4(10, 8, 2, (uint8_t)i, 0), 1);
    }
    T_EQ_INT(n, 200);
    pair_free(&p);

    T_CASE("flood: an address that has more than its share comes last, and is not shut out");
    pair_init(&p, 167);
    p.scfg.handshakes_per_s = p.scfg.handshakes_burst = 64.0;
    p.scfg.handshake_rate = 1.0;
    p.scfg.handshake_burst = 4.0;
    pair_start(&p, 0);
    T_EQ_INT(begun(&p, sim_addr4(10, 7, 0, 1, 0), 100), 16); /* until three quarters of all are left */
    tp_endpoint_get_stats(p.srv, &st);
    T_EQ_INT((long long)st.rx_rate_limited, 84);
    T_EQ_INT(begun_each(&p, sim_addr4(10, 7, 1, 0, 0), 100), 14 + 10); /* theirs, and of what is for all */
    p.s.now += 2 * SEC;
    T_EQ_INT(begun(&p, sim_addr4(10, 7, 0, 1, 0), 1), 1);
    pair_free(&p);

    T_CASE("flood: a port that has most of an address's handshakes is not everybody there");
    pair_init(&p, 168);
    p.scfg.handshakes_per_s = p.scfg.handshakes_burst = 64.0;
    p.scfg.handshake_rate = 1.0;
    p.scfg.handshake_burst = 4.0;
    pair_start(&p, 0);
    for (i = 0; i < 40; i++)
        (void)begun(&p, sim_addr4(10, 7, 0, 1, 0), 1); /* always the same one */
    T_EQ_INT(begun(&p, sim_addr4(10, 7, 0, 1, 0), 1), 0);
    T_EQ_INT(begun(&p, sim_addr4(10, 7, 0, 1, 0), 9), 8); /* that one, and eight others */
    pair_free(&p);

    T_CASE("flood: an overloaded server still answers those people, and keeps them a place for the key work");
    pair_init(&p, 163);
    p.scfg.known = on_known;
    pair_start(&p, 0);
    tp_endpoint_set_busy(p.srv, p.s.now + 1 * SEC);
    T_EQ_INT(begun(&p, sim_addr4(10, 7, 0, 1, 0), 3), 0);
    T_EQ_INT(begun(&p, sim_addr4(10, 8, 0, 1, 0), 3), 3);
    p.s.now += 2 * SEC;
    memset(jobs, 0, sizeof jobs);
    tp_endpoint_set_offload(p.srv, jobs_kept_fn, jobs, 8);
    T_EQ_INT(begun(&p, sim_addr4(10, 7, 0, 1, 0), 10), 6);
    T_EQ_INT(begun(&p, sim_addr4(10, 8, 0, 1, 0), 10), 2);
    for (i = 0; i < 8; i++)
        tp_hs_job_discard(jobs[i]);
    pair_free(&p);

    T_CASE("flood: all of an IPv6 /48 together have a limit too, 16 times an address's");
    pair_init(&p, 164);
    p.scfg.handshake_rate = 1.0;
    p.scfg.handshake_burst = 2.0;
    pair_start(&p, 0);
    T_EQ_INT(begun(&p, net48(1, 0), 5), 2);
    n = 0;
    for (i = 1; i <= 100; i++)
        n += begun(&p, net48(1, (unsigned)i), 1);
    T_EQ_INT(n, 2 * (int)TP_NET_TIMES - 2);
    T_EQ_INT(begun(&p, net48(2, 0), 5), 2);
    p.s.now += 1 * SEC;
    n = 0;
    for (i = 1; i <= 100; i++)
        n += begun(&p, net48(1, 200u + (unsigned)i), 1);
    T_EQ_INT(n, (int)TP_NET_TIMES);
    pair_free(&p);

    T_CASE("flood: the table of addresses grows with them, and is small again when they are gone");
    pair_init(&p, 165);
    p.scfg.max_half_open = 16;
    p.scfg.handshake_rate = 0.01;
    pair_start(&p, 0);
    T_EQ_INT((long long)p.srv->ipslots, TP_IPSLOTS);
    for (i = 0; i < 3000 && p.srv->ipslots == TP_IPSLOTS; i++) {
        p.s.now += 1 * MS;
        T_EQ_INT(begun(&p, sim_addr4(10, 9, (uint8_t)(i >> 8), (uint8_t)i, 0), 1), 1);
    }
    T_EQ_INT((long long)p.srv->ipslots, 2 * TP_IPSLOTS);
    T_ASSERT(i > 500);
    p.s.now += 1 * MS;
    T_EQ_INT(begun(&p, sim_addr4(10, 9, 0, 1, 0), 30), 19); /* what it had done is still known */
    p.s.now += TP_IPSLOTS_KEEP_US + 1 * SEC;
    T_EQ_INT(begun(&p, sim_addr4(10, 7, 0, 1, 0), 1), 1);
    T_EQ_INT((long long)p.srv->ipslots, TP_IPSLOTS);
    pair_free(&p);
}

/* A packet that looks like one of the connection's and is not: who sent it knows
 * its ID, no more. */
static void junk(forger *f, const tp_addr *from)
{
    uint8_t out[80];
    size_t h = v2_write_short_header(out, sizeof out, f->c->local_cid, f->pn + 1000u, 4);
    memset(out + h, (int)(f->now & 0xffu), sizeof out - h);
    tp_endpoint_receive(f->ep, f->now, from, out, sizeof out);
}

/* What somebody else sends in a connected peer's name. */
static void test_rx_junk(void)
{
    pair p;
    forger f;
    tp_endpoint_stats st, was;
    tp_addr other = sim_addr4(10, 9, 9, 9, 999), moved = sim_addr4(10, 0, 0, 3, 7000);
    int i, k, mine;

    T_CASE("one connection: 6,000 forged packets a second do not close it, and cost little");
    due_pair(&p, 173);
    tp_conn_set_rx_limits(p.sa.conn, 5000, 0);
    forger_init(&f, &p, 1);
    tp_endpoint_get_stats(p.srv, &was);
    for (i = 0, mine = 0; i < 30000 && !p.sa.closed; i++) { /* 30 s; and 50 of its own a second */
        uint64_t had = f.c->rx_paid;
        f.now += 1 * MS;
        for (k = 0; k < 6; k++)
            junk(&f, &other);
        if (i % 20 == 0) {
            forge_ping(&f, 0);
            mine += f.c->rx_paid != had;
        }
    }
    T_EQ_INT(p.sa.closed, 0);
    T_EQ_INT(mine, 1500);
    tp_endpoint_get_stats(p.srv, &st);
    T_ASSERT(st.aead_opens - was.aead_opens <= 1500 + 31 * TP_RX_JUNK_PER_S + 1);
    T_ASSERT(st.rx_conn_limited - was.rx_conn_limited >= 145000);

    T_CASE("one connection: ... and it can move to another address meanwhile");
    f.addr = moved;
    for (i = 0; i < 2000 && !tp_addr_eq(&f.c->addr, &moved); i++) {
        f.now += 1 * MS;
        for (k = 0; k < 6; k++) {
            if (i % 20 == 0 && k == i / 20 * 5 % 6) /* somewhere among them */
                forge_ping(&f, 0);
            junk(&f, &other);
        }
    }
    T_ASSERT(i < 2000);

    T_CASE("one connection: forged packets from the peer's own address do not close it either");
    for (i = 0, mine = 0; i < 20000 && !p.sa.closed; i++) {
        uint64_t had = f.c->rx_paid;
        f.now += 1 * MS;
        for (k = 0; k < 6; k++)
            junk(&f, &moved);
        if (i % 20 == 0) {
            forge_ping(&f, 0);
            mine += f.c->rx_paid != had;
        }
    }
    T_EQ_INT(p.sa.closed, 0);
    T_EQ_INT(mine, 1000);
    pair_free(&p);
}

/* What a connected peer may send. */
static void test_rx_limits(void)
{
    pair p;
    forger f;
    tp_endpoint_stats st, was;
    int i, k;
    uint8_t m[600];

    T_CASE("one connection: more packets than any client sends are dropped before they are decrypted");
    due_pair(&p, 171);
    tp_conn_set_rx_limits(p.sa.conn, 100, 0);
    forger_init(&f, &p, 1);
    tp_endpoint_get_stats(p.srv, &was);
    for (i = 0; i < 250; i++)
        forge_ping(&f, 0);
    tp_endpoint_get_stats(p.srv, &st);
    T_EQ_INT((long long)(st.aead_opens - was.aead_opens), 100); /* a second's worth at once */
    T_EQ_INT((long long)st.rx_conn_limited, 150);
    T_EQ_INT(p.sa.closed, 0);
    /* As many as it may send, for a minute: none is dropped. */
    f.now += 1 * SEC;
    for (i = 0; i < 6000; i++) {
        f.now += 10 * MS;
        forge_ping(&f, 0);
    }
    tp_endpoint_get_stats(p.srv, &st);
    T_EQ_INT((long long)st.rx_conn_limited, 150);
    T_EQ_INT(p.sa.closed, 0);
    /* Twice as many: closed after ten seconds of it. */
    for (i = 0; i < 3000 && !p.sa.closed; i++) {
        f.now += 5 * MS;
        forge_ping(&f, 0);
    }
    T_EQ_INT(p.sa.closed, 1);
    T_ASSERT(i >= 2000 && i <= 2300);
    /* And what still comes is not decrypted for long. */
    tp_endpoint_get_stats(p.srv, &was);
    for (k = 0; k < 50 && !gone(&f); k++)
        forge_ping(&f, 0);
    tp_endpoint_get_stats(p.srv, &st);
    T_ASSERT(st.aead_opens - was.aead_opens <= 3);
    pair_free(&p);

    test_rx_junk();

    T_CASE("one connection: more of the stream than it may send waits, and comes when it may");
    due_pair(&p, 172);
    tp_conn_set_rx_limits(p.sa.conn, 0, 1300);
    for (i = 0; i < 3; i++)
        T_EQ_INT(tp_conn_send_message(p.cc, m, make_message(m, (uint32_t)i, sizeof m)), 0);
    sim_run(&p.s, p.s.now + 2 * SEC, NULL, NULL);
    T_EQ_INT(p.sa.msgs, 1);
    T_EQ_INT(p.sa.closed + p.ca.closed, 0);
    tp_conn_set_rx_limits(p.sa.conn, 0, 0);
    sim_run(&p.s, p.s.now + 5 * SEC, NULL, NULL);
    T_EQ_INT(p.sa.msgs, 3);
    T_EQ_INT(p.sa.msg_errors, 0);
    pair_free(&p);
}

/* ---- many clients, random plaintext ------------------------------------------------------------------ */

/* The connection tables start small and grow (rehashing) as connections come. */
static void test_table_growth(void)
{
    sim s;
    tp_config cfg;
    tp_endpoint *ep;
    tp_peer peer;
    tp_endpoint_stats st;
    tp_conn **c;
    app a;
    int i, n = 1500, ok = 1;
    T_CASE("connection tables grow past their first size");
    sim_init(&s, 141);
    memset(&a, 0, sizeof a);
    tp_config_default(&cfg);
    key_from(&cfg.static_key, 3);
    cfg.max_conns = 100000;
    cfg.random = sim_random_cb;
    cfg.random_ud = &s;
    cfg.on_event = on_event;
    cfg.ud = &a;
    ep = tp_endpoint_new(&cfg, s.now);
    T_ASSERT(ep != NULL);
    memset(&peer, 0, sizeof peer);
    peer.addr = sim_addr4(10, 9, 0, 1, 4000);
    key_from(&cfg.static_key, 4);
    memcpy(peer.pub, cfg.static_key.pub, 32);
    c = calloc((size_t)n, sizeof *c);
    T_ASSERT(c != NULL);
    for (i = 0; i < n; i++) {
        c[i] = tp_endpoint_connect(ep, s.now, &peer, 1, NULL, 0, NULL, 0, NULL);
        ok &= c[i] != NULL;
    }
    T_ASSERT(ok);
    tp_endpoint_get_stats(ep, &st);
    T_EQ_INT((long long)st.conns, n);
    for (i = 0; i < n; i += 2)
        tp_conn_close(c[i], 0, "bye");
    tp_endpoint_free(ep);
    free(c);
    sim_free(&s);
}

static void test_many_clients(void)
{
    sim s;
    tp_config scfg, ccfg;
    tp_endpoint *srv, *cli[50];
    app sa;
    static app ca[50]; /* 3.5 MB: not on the stack (Windows gives a thread 1-2 MB) */
    tp_conn *c[50];
    tp_peer peer;
    sim_link l;
    int i, up = 0;
    tp_addr saddr = sim_addr4(10, 1, 0, 1, 4000);
    T_CASE("50 clients through one server endpoint");
    sim_init(&s, 131);
    memset(&sa, 0, sizeof sa);
    tp_config_default(&scfg);
    key_from(&scfg.static_key, 1);
    scfg.accept_incoming = 1;
    scfg.random = sim_random_cb;
    scfg.random_ud = &s;
    scfg.on_event = on_event;
    scfg.ud = &sa;
    srv = tp_endpoint_new(&scfg, s.now);
    sim_add(&s, srv, &saddr, 0);
    peer.addr = saddr;
    memcpy(peer.pub, scfg.static_key.pub, 32);
    memset(&l, 0, sizeof l);
    l.delay_us = 10 * MS;
    l.jitter_us = 5 * MS;
    l.loss = 0.02;
    s.nodes[0].out = l;
    for (i = 0; i < 50; i++) {
        tp_addr a = sim_addr4(10, 2, (uint8_t)(i / 200), (uint8_t)(i % 200 + 1), 5000);
        sim_node *n;
        memset(&ca[i], 0, sizeof ca[i]);
        ccfg = scfg;
        ccfg.accept_incoming = 0;
        key_from(&ccfg.static_key, (uint8_t)(10 + i));
        ccfg.ud = &ca[i];
        cli[i] = tp_endpoint_new(&ccfg, s.now);
        n = sim_add(&s, cli[i], &a, 0);
        n->out = l;
        c[i] = tp_endpoint_connect(cli[i], s.now, &peer, 1, NULL, 0, NULL, 0, NULL);
    }
    sim_run(&s, s.now + 3 * SEC, NULL, NULL);
    for (i = 0; i < 50; i++) {
        up += tp_conn_established(c[i]);
        tp_conn_send_message(c[i], "\0\0\0\0abcdef", 10);
    }
    T_EQ_INT(up, 50);
    sim_run(&s, s.now + 2 * SEC, NULL, NULL);
    T_EQ_INT(sa.established, 50);
    T_EQ_INT(sa.msgs, 50);
    for (i = 0; i < 50; i++)
        tp_endpoint_free(cli[i]);
    tp_endpoint_free(srv);
    sim_free(&s);
}

static void on_voice(void *ud, const tp_voice_rx *v);

static void test_random_frames(void)
{
    pair p;
    int i, closed = 0;
    uint8_t pt[V2_MAX_PACKET];
    T_CASE("random decrypted payloads never crash a connection");
    for (i = 0; i < 300; i++) {
        size_t n;
        if (i % 30 == 0) {
            if (i)
                pair_free(&p);
            pair_init(&p, 200u + (uint64_t)i);
            if (i % 60)
                p.scfg.on_voice = on_voice; /* otherwise VOICE is an unknown frame */
            pair_start(&p, 0);
            pair_connect(&p);
            sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
        }
        if (!tp_conn_established(p.sa.conn))
            continue;
        n = 1 + (size_t)(sim_rand(&p.s) % 200);
        sim_random_cb(&p.s, pt, n);
        pt[0] = (uint8_t)(sim_rand(&p.s) % 13);
        if (tp_conn_inject_plaintext(p.sa.conn, sim_node_now(p.ns), pt, n) != 0) {
            closed++;
            p.sa.conn = NULL;
        }
        sim_run(&p.s, p.s.now + 50 * MS, NULL, NULL);
    }
    pair_free(&p);
    T_ASSERT(closed > 0);
}

/* ---- packets built on several threads (snapshot builders) ------------------------------------------- */

#define MT_CLIENTS 12

typedef struct {
    tp_conn *conn[MT_CLIENTS];
    int nconn;
    int acked, lost, dgrams;
} mt_srv;

typedef struct {
    mt_srv *ms;
    uint64_t now;
    uint64_t next_cookie[MT_CLIENTS];
    uint8_t out[MT_CLIENTS][4][V2_MAX_PACKET];
    size_t len[MT_CLIENTS][4];
    tp_addr to[MT_CLIENTS][4];
    unsigned npk[MT_CLIENTS];
} mt_build;

static void mt_srv_event(void *ud, const tp_event *ev)
{
    mt_srv *m = ud;
    if (ev->type == TP_EV_ESTABLISHED && m->nconn < MT_CLIENTS)
        m->conn[m->nconn++] = ev->conn;
    else if (ev->type == TP_EV_DGRAM_ACKED)
        m->acked++;
    else if (ev->type == TP_EV_DGRAM_LOST)
        m->lost++;
}

static int mt_accept(void *ud, const tp_accept_info *info, uint8_t *reply, size_t cap, size_t *reply_len, void **user)
{
    (void)info;
    (void)reply;
    (void)cap;
    *reply_len = 0;
    *user = ud;
    return 0;
}

static void mt_build_task(void *ctx, size_t a, size_t b, unsigned worker)
{
    mt_build *mb = ctx;
    size_t i;
    (void)worker;
    for (i = a; i < b; i++) {
        tp_packet pk;
        uint8_t body[300];
        unsigned k = 0;
        mb->npk[i] = 0;
        /* Two packets of three datagrams each. */
        while (k < 2 && tp_conn_packet_begin_mt(mb->ms->conn[i], mb->now, &pk) == 0) {
            int d;
            for (d = 0; d < 3; d++) {
                memset(body, (int)(i + 1u), sizeof body);
                if (tp_packet_add_datagram(&pk, 1, body, sizeof body, mb->next_cookie[i]) == 0)
                    mb->next_cookie[i]++;
            }
            mb->len[i][k] = tp_conn_packet_finish(&pk, mb->out[i][k], V2_MAX_PACKET, &mb->to[i][k]);
            if (mb->len[i][k] == 0)
                break;
            k++;
        }
        mb->npk[i] = k;
    }
}

typedef struct {
    mt_build *mb;
    fjpool *pool;
    uint64_t next_at, rounds, packets;
} mt_pump_state;

static uint64_t pump_mt(sim *s, sim_node *n, uint64_t now)
{
    mt_pump_state *st = n->ud;
    mt_build *mb = st->mb;
    int i;
    unsigned k;
    if (mb->ms->nconn < MT_CLIENTS || st->rounds >= 100)
        return mb->ms->nconn < MT_CLIENTS ? now + 10 * MS : UINT64_MAX;
    if (now < st->next_at)
        return st->next_at;
    mb->now = now;
    if (st->rounds % 10 == 0) /* threads come and go between rounds */
        fj_rest(st->pool);
    else if (st->rounds % 10 == 2)
        fj_fill(st->pool);
    fj_run(st->pool, mt_build_task, mb, (size_t)mb->ms->nconn, 1);
    for (i = 0; i < mb->ms->nconn; i++) {
        tp_conn_packet_settle(mb->ms->conn[i]);
        for (k = 0; k < mb->npk[i]; k++) {
            sim_transmit(s, n, &mb->to[i][k], mb->out[i][k], mb->len[i][k]);
            st->packets++;
        }
    }
    st->rounds++;
    st->next_at = now + 50 * MS;
    return st->next_at;
}

static void mt_cli_event(void *ud, const tp_event *ev)
{
    int *got = ud;
    if (ev->type == TP_EV_DATAGRAM && ev->len == 300 && ev->data[0] == ev->data[299])
        (*got)++;
}

static void test_packet_build_mt(void)
{
    sim s;
    tp_config scfg, ccfg;
    tp_endpoint *srv, *cli[MT_CLIENTS];
    mt_srv ms;
    mt_build *mb;
    mt_pump_state ps;
    int got[MT_CLIENTS], i, total = 0;
    tp_peer peer;
    tp_endpoint_stats est;
    sim_node *ns;
    tp_addr saddr = sim_addr4(10, 3, 0, 1, 4000);
    T_CASE("packets built for many connections on several threads, settled on the owner");
    sim_init(&s, 77);
    memset(&ms, 0, sizeof ms);
    mb = calloc(1, sizeof *mb);
    T_ASSERT(mb != NULL);
    if (mb == NULL)
        return;
    mb->ms = &ms;
    tp_config_default(&scfg);
    key_from(&scfg.static_key, 1);
    scfg.accept_incoming = 1;
    scfg.random = sim_random_cb;
    scfg.random_ud = &s;
    scfg.on_event = mt_srv_event;
    scfg.on_accept = mt_accept;
    scfg.ud = &ms;
    srv = tp_endpoint_new(&scfg, s.now);
    ns = sim_add(&s, srv, &saddr, 0);
    ns->out.delay_us = 10 * MS;
    ns->out.loss = 0.1;
    memset(&ps, 0, sizeof ps);
    ps.mb = mb;
    ps.pool = fj_start(3);
    ns->pump = pump_mt;
    ns->ud = &ps;
    peer.addr = saddr;
    memcpy(peer.pub, scfg.static_key.pub, 32);
    for (i = 0; i < MT_CLIENTS; i++) {
        tp_addr a = sim_addr4(10, 4, 0, (uint8_t)(i + 1), 5000);
        sim_node *n;
        got[i] = 0;
        ccfg = scfg;
        ccfg.accept_incoming = 0;
        ccfg.on_event = mt_cli_event;
        ccfg.on_accept = NULL;
        key_from(&ccfg.static_key, (uint8_t)(40 + i));
        ccfg.ud = &got[i];
        cli[i] = tp_endpoint_new(&ccfg, s.now);
        n = sim_add(&s, cli[i], &a, 0);
        n->out.delay_us = 10 * MS;
        (void)tp_endpoint_connect(cli[i], s.now, &peer, 1, NULL, 0, NULL, 0, NULL);
    }
    sim_run(&s, s.now + 10 * SEC, NULL, NULL);
    for (i = 0; i < MT_CLIENTS; i++)
        total += got[i];
    T_EQ_INT(ms.nconn, MT_CLIENTS);
    T_EQ_INT(ps.rounds, 100);
    /* Every datagram is reported once; about 10% are lost. */
    T_EQ_INT(ms.acked + ms.lost, MT_CLIENTS * 100 * 6);
    T_EQ_INT(ms.acked, total);
    T_ASSERT(ms.lost > MT_CLIENTS * 100 * 6 / 20 && ms.lost < MT_CLIENTS * 100 * 6 / 5);
    tp_endpoint_get_stats(srv, &est);
    T_ASSERT(est.tx_packets >= ps.packets);
    for (i = 0; i < MT_CLIENTS; i++)
        tp_endpoint_free(cli[i]);
    tp_endpoint_free(srv);
    fj_stop(ps.pool);
    free(mb);
    sim_free(&s);
}

/* ---- voice ------------------------------------------------------------------------------------------- */

#define VT 3u /* datagram type of the frames here: any */

static void on_voice(void *ud, const tp_voice_rx *v)
{
    app *a = ud;
    uint32_t seq;
    uint64_t at = 0, wait;
    size_t i;
    a->voices++;
    if (v->type != VT || v->len < 12 || v->conn == NULL) {
        a->voice_bad++;
        return;
    }
    seq = (uint32_t)v->data[0] << 24 | (uint32_t)v->data[1] << 16 | (uint32_t)v->data[2] << 8 | v->data[3];
    for (i = 4; i < 12; i++)
        at = at << 8 | v->data[i];
    for (i = 12; i < v->len; i++)
        if (v->data[i] != (uint8_t)(seq + i))
            a->voice_bad++;
    if (seq < sizeof a->voice_seen && a->voice_seen[seq]++)
        a->voice_twice++;
    if (seq < a->voice_next)
        a->voice_late++;
    else
        a->voice_next = seq + 1u;
    a->voice_last = a->s->now;
    wait = a->s->now - at;
    if (wait > a->voice_wait_max)
        a->voice_wait_max = wait;
}

static size_t voice_body(uint8_t *b, uint32_t seq, uint64_t at, size_t len)
{
    size_t i;
    b[0] = (uint8_t)(seq >> 24);
    b[1] = (uint8_t)(seq >> 16);
    b[2] = (uint8_t)(seq >> 8);
    b[3] = (uint8_t)seq;
    for (i = 0; i < 8; i++)
        b[4 + i] = (uint8_t)(at >> (56 - 8 * i));
    for (i = 12; i < len; i++)
        b[i] = (uint8_t)(seq + i);
    return len;
}

/* Someone who talks on a connection: a frame every `every` us from `from` on. */
typedef struct {
    tp_conn **conn;
    uint64_t next, every;
    uint32_t seq, max;
    size_t len;
    unsigned dropped;
} talker;

static int talk_once(sim *s, sim_node *n, tp_conn *c, uint32_t seq, size_t len)
{
    uint8_t body[TP_MAX_VOICE], out[V2_MAX_PACKET];
    tp_addr to;
    size_t k = tp_conn_voice(c, sim_node_now(n), VT, body, voice_body(body, seq, s->now, len), out, sizeof out, &to);
    if (k)
        sim_transmit(s, n, &to, out, k);
    return k > 0;
}

static uint64_t pump_talk(sim *s, sim_node *n, uint64_t now)
{
    talker *t = n->ud;
    if (*t->conn == NULL || t->seq >= t->max)
        return UINT64_MAX;
    if (now < t->next)
        return t->next;
    t->dropped += !talk_once(s, n, *t->conn, t->seq, t->len);
    t->seq++;
    t->next = now + t->every;
    return t->seq < t->max ? t->next : UINT64_MAX;
}

static void talk(talker *t, sim_node *n, tp_conn **conn, uint32_t frames)
{
    memset(t, 0, sizeof *t);
    t->conn = conn;
    t->next = sim_node_now(n);
    t->every = 20 * MS;
    t->max = frames;
    t->len = 85;
    n->pump = pump_talk;
    n->ud = t;
}

static void voice_pair(pair *p, uint64_t seed, const sim_link *l, int agreed)
{
    pair_init(p, seed);
    p->scfg.on_voice = p->ccfg.on_voice = on_voice;
    pair_start(p, 0);
    set_links(p, l, l);
    pair_connect(p);
    sim_run(&p->s, p->s.now + 5 * SEC, both_up, p);
    T_ASSERT(p->sa.conn != NULL && p->cc != NULL);
    if (agreed) {
        T_EQ_INT(tp_conn_set_caps(p->cc, V2_CAP_VOICE, V2_CAP_VOICE), 1);
        T_EQ_INT(tp_conn_set_caps(p->sa.conn, V2_CAP_VOICE, V2_CAP_VOICE), 1);
    }
}

static sim_link voice_link(uint64_t delay)
{
    sim_link l;
    memset(&l, 0, sizeof l);
    l.delay_us = delay;
    return l;
}

/* Every packet whose fate the talker knows went the way it says. */
static void check_voice_counts(const tp_conn_stats *st, int heard, unsigned slack)
{
    T_ASSERT(st->voice_acked + st->voice_lost <= st->voice_sent);
    T_ASSERT(st->voice_acked + st->voice_lost + slack >= st->voice_sent);
    T_ASSERT(st->voice_acked <= (uint64_t)heard && st->voice_acked + slack >= (uint64_t)heard);
}

static void test_voice_negotiation(void)
{
    pair p;
    sim_link l = voice_link(20 * MS);
    tp_conn_stats st;
    tp_voice_batch *b;
    const tp_voice_packet *pk;
    tp_voice_to to;
    uint8_t body[TP_MAX_VOICE + 1], out[V2_MAX_PACKET];
    tp_addr addr;
    uint64_t seen;
    T_CASE("voice: nothing is sent before both sides announced it");
    voice_pair(&p, 301, &l, 0);
    memset(body, 0, sizeof body);
    seen = p.nc->sent_pkts;
    T_EQ_INT(tp_conn_can_voice(p.cc), 0);
    T_EQ_INT(talk_once(&p.s, p.nc, p.cc, 0, 85), 0);
    T_EQ_INT(tp_conn_set_caps(p.cc, V2_CAP_VOICE, 0), 0);
    T_EQ_INT(talk_once(&p.s, p.nc, p.cc, 0, 85), 0);
    T_EQ_INT(tp_conn_set_caps(p.cc, 0, V2_CAP_VOICE), 0);
    T_EQ_INT(talk_once(&p.s, p.nc, p.cc, 0, 85), 0);
    T_EQ_INT(tp_conn_set_caps(p.cc, ~(uint64_t)V2_CAP_VOICE, ~(uint64_t)0), 0);
    T_EQ_INT(talk_once(&p.s, p.nc, p.cc, 0, 85), 0);
    b = tp_voice_batch_new(p.cli);
    T_ASSERT(b != NULL);
    memset(&to, 0, sizeof to);
    to.conn = p.cc;
    T_EQ_INT(tp_voice_add(b, sim_node_now(p.nc), VT, &to, 1, body, 80), 1); /* taken, and dropped */
    tp_voice_seal(b);
    T_EQ_INT(tp_voice_packets(b, &pk), 0);
    tp_conn_get_stats(p.cc, &st);
    T_EQ_INT(st.voice_sent, 0);
    T_EQ_INT(st.voice_refused, 5);
    T_EQ_INT(p.nc->sent_pkts - seen, 0);

    T_EQ_INT(tp_conn_set_caps(p.cc, V2_CAP_VOICE | 1u, V2_CAP_VOICE | 2u), 1);
    T_EQ_INT(tp_conn_can_voice(p.cc), 1);
    T_EQ_INT(talk_once(&p.s, p.nc, p.cc, 0, 85), 1);
    T_CASE("voice: frames too large are refused, the largest goes");
    T_EQ_INT(tp_conn_voice(p.cc, sim_node_now(p.nc), VT, body, TP_MAX_VOICE + 1u, out, sizeof out, &addr), 0);
    T_EQ_INT(tp_conn_voice(p.cc, sim_node_now(p.nc), VT, body, 85, out, V2_MAX_PACKET - 1u, &addr), 0);
    T_EQ_INT(talk_once(&p.s, p.nc, p.cc, 1, TP_MAX_VOICE), 1);
    sim_run(&p.s, p.s.now + 1 * SEC, NULL, NULL);
    T_EQ_INT(p.sa.voices, 2);
    T_EQ_INT(p.sa.voice_bad, 0);

    T_CASE("voice: taking the capability back turns it off");
    T_EQ_INT(tp_conn_set_caps(p.cc, V2_CAP_VOICE, 0), 0);
    T_EQ_INT(tp_conn_can_voice(p.cc), 0);
    T_EQ_INT(talk_once(&p.s, p.nc, p.cc, 2, 85), 0);
    sim_run(&p.s, p.s.now + 3 * SEC, NULL, NULL);
    T_EQ_INT(p.sa.voices, 2);
    T_EQ_INT(tp_conn_set_caps(p.cc, V2_CAP_VOICE, V2_CAP_VOICE), 1);
    T_EQ_INT(talk_once(&p.s, p.nc, p.cc, 3, 85), 1);
    tp_conn_close(p.cc, 0, "bye");
    T_EQ_INT(tp_conn_can_voice(p.cc), 0);
    T_EQ_INT(talk_once(&p.s, p.nc, p.cc, 4, 85), 0);
    sim_run(&p.s, p.s.now + 1 * SEC, NULL, NULL);
    T_EQ_INT(p.sa.closed, 1);
    T_EQ_INT(p.sa.close_code, 0);
    tp_voice_batch_free(b);
    pair_free(&p);

    T_CASE("voice: no capability without on_voice, none before the connection is up");
    pair_init(&p, 302);
    pair_start(&p, 0);
    pair_connect(&p);
    T_EQ_INT(tp_conn_set_caps(p.cc, V2_CAP_VOICE, V2_CAP_VOICE), 0);
    sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
    T_EQ_INT(tp_conn_set_caps(p.cc, V2_CAP_VOICE, V2_CAP_VOICE), 0);
    T_EQ_INT(talk_once(&p.s, p.nc, p.cc, 0, 85), 0);
    pair_free(&p);
}

/* A session as releases before voice have it: login, messages and motion
 * both ways over a bad link, a change of address, silence. Returns a hash of
 * every datagram both sides sent, with its time and addresses. */
typedef struct {
    pair *p;
    uint64_t h, next[2], packets;
    uint32_t seq[2];
    int voice; /* try to send voice too */
} compat_run;

static void compat_mix(compat_run *r, const void *p, size_t n)
{
    const uint8_t *b = p;
    while (n--)
        r->h = (r->h ^ *b++) * 0x100000001b3ull; /* FNV-1a */
}

static void compat_tap(void *ud, const sim_node *from, const tp_addr *src, const tp_addr *dst, const uint8_t *p,
                       size_t n, int delivered)
{
    compat_run *r = ud;
    uint8_t t[8];
    int i;
    (void)from;
    if (delivered)
        return;
    for (i = 0; i < 8; i++)
        t[i] = (uint8_t)(r->p->s.now >> (8 * i));
    compat_mix(r, t, sizeof t);
    compat_mix(r, src->ip, 4);
    compat_mix(r, dst->ip, 4);
    compat_mix(r, p, n);
    r->packets++;
}

static uint64_t compat_pump(sim *s, sim_node *n, uint64_t now)
{
    compat_run *r = n->ud;
    int srv = n == r->p->ns;
    tp_conn *c = srv ? r->p->sa.conn : r->p->ca.conn;
    uint8_t m[300];
    if (c == NULL || r->seq[srv] >= 500)
        return UINT64_MAX;
    if (now >= r->next[srv]) {
        uint32_t k = r->seq[srv]++;
        memset(m, (int)k, sizeof m);
        (void)tp_conn_queue_datagram(c, 1, m, 40 + k % 200, 1, k);
        if (k % 10 == 0)
            (void)tp_conn_send_message(c, m, make_message(m, k / 10, 20 + k % 250));
        if (r->voice)
            T_EQ_INT(talk_once(s, n, c, k, 85), 0);
        r->next[srv] = now + 20 * MS;
    }
    return r->next[srv];
}

static uint64_t compat_hash(int voice)
{
    pair p;
    compat_run r;
    sim_link l;
    uint64_t t0;
    memset(&r, 0, sizeof r);
    memset(&l, 0, sizeof l);
    l.delay_us = 25 * MS;
    l.jitter_us = 5 * MS;
    l.loss = 0.05;
    l.bw = 100000;
    l.queue_bytes = 20000;
    pair_init(&p, 777);
    t0 = p.s.now;
    if (voice)
        p.scfg.on_voice = p.ccfg.on_voice = on_voice;
    p.sa.issue_token = "again";
    pair_start(&p, 123456);
    set_links(&p, &l, &l);
    r.p = &p;
    r.h = 0xcbf29ce484222325ull;
    r.voice = voice;
    p.s.tap = compat_tap;
    p.s.tap_ud = &r;
    p.nc->pump = p.ns->pump = compat_pump;
    p.nc->ud = p.ns->ud = &r;
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 5 * SEC, both_up, &p);
    if (voice) { /* one side announces it, the other is of a release that has none */
        T_EQ_INT(tp_conn_set_caps(p.sa.conn, V2_CAP_VOICE | 7u, 7u), 0);
        T_EQ_INT(tp_conn_set_caps(p.ca.conn, 7u, V2_CAP_VOICE | 7u), 0);
    }
    sim_run(&p.s, t0 + 7 * SEC, NULL, NULL);
    p.nc->addr = sim_addr4(10, 0, 0, 2, 6001);
    sim_run(&p.s, t0 + 30 * SEC, NULL, NULL);
    p.ns->out.down = 1;
    sim_run(&p.s, t0 + 40 * SEC, NULL, NULL);
    T_EQ_INT(p.sa.msg_errors + p.ca.msg_errors, 0);
    T_EQ_INT(p.sa.addr_changed, 1);
    T_ASSERT(r.packets > 1000 && p.sa.msgs == 50 && p.ca.msgs == 50 && p.ca.failovers > 0);
    pair_free(&p);
    return r.h;
}

/* What an endpoint without voice sends in this session. At first it was what the
 * release before voice sent, to tell that voice changed nothing for connections
 * without it; whoever changes on purpose what the transport sends, or when,
 * puts the new number here (the last time: the knock, and marked cookies and IDs). */
#define COMPAT_HASH 0xe4a1825f2de34bbcull

static void test_voice_compat(void)
{
    uint64_t was = compat_hash(0), is = compat_hash(1);
    T_CASE("voice: without the capability every datagram is the same as before voice, to the byte and microsecond");
    if (was != COMPAT_HASH)
        fprintf(stderr, "compat hash 0x%016llx\n", (unsigned long long)was);
    T_ASSERT(was == COMPAT_HASH);
    T_ASSERT(is == was);
}

static void test_voice_unknown(void)
{
    pair p;
    uint8_t pt[8] = {V2_FRAME_VOICE, VT, 4, 'o', 'p', 'u', 's', 0};
    T_CASE("voice: an endpoint without voice closes on the frame, as releases before it do");
    pair_init(&p, 303);
    pair_start(&p, 0);
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
    T_ASSERT(tp_conn_inject_plaintext(p.sa.conn, sim_node_now(p.ns), pt, 7) != 0);
    T_EQ_INT(p.sa.closed, 1);
    T_EQ_INT(p.sa.close_code, TP_CLOSE_PROTOCOL);
    pair_free(&p);

    T_CASE("voice: received before the peer's capabilities are known (packets overtake each other)");
    pair_init(&p, 304);
    p.scfg.on_voice = p.ccfg.on_voice = on_voice;
    pair_start(&p, 0);
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
    T_EQ_INT(tp_conn_set_caps(p.cc, V2_CAP_VOICE, V2_CAP_VOICE), 1);
    T_EQ_INT(talk_once(&p.s, p.nc, p.cc, 0, 85), 1);
    sim_run(&p.s, p.s.now + 1 * SEC, NULL, NULL);
    T_EQ_INT(p.sa.voices, 1);
    T_EQ_INT(p.sa.closed + p.ca.closed, 0);
    pair_free(&p);
}

static void test_voice_quality(void)
{
    pair p;
    sim_link l = voice_link(40 * MS), slow = voice_link(90 * MS);
    talker t;
    tp_conn_stats st;
    uint64_t t0;
    T_CASE("voice: every frame arrives after the path's delay and no later, in the receive pass");
    voice_pair(&p, 310, &l, 1);
    talk(&t, p.nc, &p.cc, 1500);
    sim_run(&p.s, p.s.now + 31 * SEC, NULL, NULL);
    T_EQ_INT(t.dropped, 0);
    T_EQ_INT(p.sa.voices, 1500);
    T_EQ_INT(p.sa.voice_bad + p.sa.voice_late + p.sa.voice_twice, 0);
    T_EQ_INT(p.sa.voice_wait_max, 40 * MS);
    T_EQ_INT(p.sa.dgrams + p.sa.msgs + p.sa.msg_errors, 0);
    tp_conn_get_stats(p.cc, &st);
    T_EQ_INT(st.voice_sent, 1500);
    T_EQ_INT(st.voice_lost, 0);
    check_voice_counts(&st, 1500, 30);
    tp_conn_get_stats(p.sa.conn, &st);
    T_EQ_INT(st.voice_received, 1500);
    T_EQ_INT(st.voice_sent, 0);
    pair_free(&p);

    T_CASE("voice: the round trip time stays known while there is nothing but voice");
    voice_pair(&p, 311, &l, 1);
    talk(&t, p.ns, &p.sa.conn, 4000);
    sim_run(&p.s, p.s.now + 10 * SEC, NULL, NULL);
    tp_conn_get_stats(p.sa.conn, &st);
    T_ASSERT(st.srtt_us >= 79 * MS && st.srtt_us < 90 * MS);
    set_links(&p, &slow, &slow);
    t0 = p.s.now;
    while (p.s.now < t0 + 20 * SEC && st.srtt_us < 170 * MS) {
        sim_run(&p.s, p.s.now + 100 * MS, NULL, NULL);
        tp_conn_get_stats(p.sa.conn, &st);
    }
    T_ASSERT(p.s.now - t0 < 12 * SEC); /* about 25 samples of an average with a weight of 1/8 */
    T_ASSERT(st.srtt_us < 190 * MS);
    pair_free(&p);
}

static void test_voice_loss(void)
{
    pair p;
    sim_link l = voice_link(40 * MS);
    talker t;
    tp_conn_stats st, before;
    uint64_t sent;
    T_CASE("voice: loss is counted, never sent again, and leaves the congestion window alone");
    voice_pair(&p, 320, &l, 1);
    sim_run(&p.s, p.s.now + 5 * SEC, NULL, NULL);
    tp_conn_get_stats(p.sa.conn, &before);
    l.loss = 0.15;
    set_links(&p, &l, &l);
    talk(&t, p.ns, &p.sa.conn, 3000);
    sent = p.ns->sent_pkts;
    sim_run(&p.s, p.s.now + 60 * SEC, NULL, NULL);
    p.ns->out.loss = p.nc->out.loss = 0;
    sim_run(&p.s, p.s.now + 3 * SEC, NULL, NULL);
    T_EQ_INT(t.dropped, 0);
    tp_conn_get_stats(p.sa.conn, &st);
    T_EQ_INT(st.voice_sent, 3000);
    T_EQ_INT(p.ca.voice_twice + p.ca.voice_late + p.ca.voice_bad, 0);
    T_ASSERT(p.ca.voices > 2400 && p.ca.voices < 2700);
    check_voice_counts(&st, p.ca.voices, 60);
    T_ASSERT(st.voice_lost > 300 && st.voice_lost <= 3000u - (unsigned)p.ca.voices);
    T_ASSERT(st.packets_lost - before.packets_lost < 40); /* answers to keepalives and the like */
    T_ASSERT(st.cwnd >= before.cwnd);
    /* Voice, the answers to about 60 keepalives, and hardly a probe more. */
    T_ASSERT(p.ns->sent_pkts - sent < 3000 + 63 + 80);
    T_EQ_INT(p.sa.closed + p.ca.closed + p.ca.failovers, 0);
    pair_free(&p);
}

static void test_voice_reorder(void)
{
    pair p;
    sim_link l = voice_link(30 * MS);
    talker t;
    tp_conn_stats st;
    T_CASE("voice: frames that overtake each other are handed over as they come, and are not called lost");
    voice_pair(&p, 330, &l, 1);
    l.reorder = 0.2;
    l.reorder_us = 25 * MS; /* the next frame overtakes it, and maybe a keepalive */
    l.dup = 0.1;
    set_links(&p, &l, &l);
    talk(&t, p.nc, &p.cc, 2000);
    sim_run(&p.s, p.s.now + 42 * SEC, NULL, NULL);
    T_EQ_INT(p.sa.voices, 2000);
    T_EQ_INT(p.sa.voice_twice + p.sa.voice_bad, 0);
    T_ASSERT(p.sa.voice_late > 200);
    T_EQ_INT(p.sa.voice_wait_max, 55 * MS);
    tp_conn_get_stats(p.cc, &st);
    T_EQ_INT(st.voice_lost, 0);
    check_voice_counts(&st, 2000, 30);
    pair_free(&p);
}

/* Fill the stream's send buffer and the datagram queue of c. */
static void stuff(tp_conn *c, uint32_t *seq)
{
    static uint8_t m[16000];
    int i;
    while (tp_conn_send_message(c, m, make_message(m, *seq, sizeof m)) == 0)
        (*seq)++;
    for (i = 0; i < 64; i++)
        (void)tp_conn_queue_datagram(c, 7, m, 1000, 1, DG_MAX);
}

static uint64_t pump_stuff_and_talk(sim *s, sim_node *n, uint64_t now)
{
    talker *t = n->ud;
    stuff(*t->conn, &t->seq);
    if (now < t->next)
        return t->next;
    t->dropped += !talk_once(s, n, *t->conn, t->max++, t->len);
    return t->next = now + t->every;
}

static void test_voice_full_window(void)
{
    pair p;
    sim_link l = voice_link(30 * MS);
    talker t;
    tp_conn_stats st;
    tp_packet pk;
    uint32_t seq = 0;
    int i;
    T_CASE("voice: leaves at once with the congestion window and every queue full");
    voice_pair(&p, 340, &l, 1);
    sim_run(&p.s, p.s.now + 2 * SEC, NULL, NULL);
    p.ns->out.down = 1; /* the client's packets arrive, their ACKs do not */
    stuff(p.cc, &seq);
    sim_run(&p.s, p.s.now + 200 * MS, NULL, NULL);
    stuff(p.cc, &seq);
    tp_conn_get_stats(p.cc, &st);
    T_ASSERT(st.bytes_in_flight + TP_MSS > st.cwnd);
    T_ASSERT(tp_conn_packet_begin(p.cc, sim_node_now(p.nc), &pk) != 0 || !pk.data_allowed);
    p.sa.voices = 0;
    for (i = 0; i < 25; i++) {
        T_EQ_INT(talk_once(&p.s, p.nc, p.cc, (uint32_t)i, 85), 1);
        sim_run(&p.s, p.s.now + 20 * MS, NULL, NULL);
    }
    sim_run(&p.s, p.s.now + 30 * MS, NULL, NULL);
    T_EQ_INT(p.sa.voices, 25);
    T_EQ_INT(p.sa.voice_wait_max, 30 * MS);
    pair_free(&p);

    T_CASE("voice: a transfer at the edge of the budget leaves it its turn, and loses little by it");
    voice_pair(&p, 341, &l, 1);
    talk(&t, p.nc, &p.cc, 0);
    p.nc->pump = pump_stuff_and_talk;
    sim_run(&p.s, p.s.now + 10 * SEC, NULL, NULL);
    T_ASSERT(t.max >= 499);
    T_EQ_INT(t.dropped, 0);
    T_ASSERT(p.sa.voices >= 497);
    T_EQ_INT(p.sa.voice_wait_max, 30 * MS);
    T_EQ_INT(p.sa.msg_errors, 0);
    /* 512 KiB/s for 10 s, less the start */
    T_ASSERT(p.sa.msg_bytes + p.sa.dgram_bytes > 4000000);
    pair_free(&p);
}

static void test_voice_window_kept(void)
{
    pair p[2];
    sim_link l = voice_link(40 * MS);
    talker t[2];
    tp_conn_stats st[2], mid;
    uint32_t seq[2] = {0, 0};
    int i;
    T_CASE("voice: a minute of it does not make the connection forget the path's bandwidth");
    for (i = 0; i < 2; i++) {
        uint32_t k;
        voice_pair(&p[i], 350, &l, 1);
        for (k = 0; k < 20; k++) {
            stuff(p[i].sa.conn, &seq[i]);
            sim_run(&p[i].s, p[i].s.now + 100 * MS, NULL, NULL);
        }
        sim_run(&p[i].s, p[i].s.now + 3 * SEC, NULL, NULL);
        tp_conn_get_stats(p[i].sa.conn, &mid);
        T_ASSERT(mid.btl_bw > 200000);
        if (i)
            talk(&t[i], p[i].ns, &p[i].sa.conn, 3000);
        sim_run(&p[i].s, p[i].s.now + 61 * SEC, NULL, NULL);
        tp_conn_get_stats(p[i].sa.conn, &st[i]);
    }
    T_EQ_INT(p[1].ca.voices, 3000);
    /* As on a connection that was silent for the minute. */
    T_ASSERT(st[1].btl_bw >= st[0].btl_bw && st[1].cwnd >= st[0].cwnd);
    pair_free(&p[0]);
    pair_free(&p[1]);
}

static void test_voice_budget(void)
{
    pair p;
    sim_link l = voice_link(10 * MS);
    tp_conn_stats st;
    uint64_t t0, bytes;
    int i, went = 0, first = 0;
    T_CASE("voice: over the connection's budget it is dropped and counted, not queued");
    pair_init(&p, 360);
    p.scfg.on_voice = p.ccfg.on_voice = on_voice;
    p.scfg.budget_bytes_per_s = 4000; /* a third of what this talker needs */
    pair_start(&p, 0);
    set_links(&p, &l, &l);
    pair_connect(&p);
    sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
    T_EQ_INT(tp_conn_set_caps(p.sa.conn, V2_CAP_VOICE, V2_CAP_VOICE), 1);
    sim_run(&p.s, p.s.now + 3 * SEC, NULL, NULL);
    t0 = p.s.now;
    tp_conn_get_stats(p.sa.conn, &st);
    bytes = st.bytes_sent;
    for (i = 0; i < 100; i++) /* more than the burst at one instant */
        first += talk_once(&p.s, p.ns, p.sa.conn, (uint32_t)i, 200);
    T_ASSERT(first >= 10 && first <= 12);
    went = first;
    for (; i < 1000; i++) {
        went += talk_once(&p.s, p.ns, p.sa.conn, (uint32_t)i, 200);
        sim_run(&p.s, p.s.now + 20 * MS, NULL, NULL);
    }
    tp_conn_get_stats(p.sa.conn, &st);
    T_EQ_INT(st.voice_sent, went);
    T_EQ_INT(st.voice_dropped_budget, 1000 - went);
    T_ASSERT(st.bytes_sent - bytes <= 4000u * (p.s.now - t0) / SEC + 2u * TP_MSS + V2_MAX_PACKET);
    T_ASSERT(st.bytes_sent - bytes >= 4000u * (p.s.now - t0) / SEC * 9u / 10u);
    sim_run(&p.s, p.s.now + 1 * SEC, NULL, NULL);
    T_EQ_INT(p.ca.voices, went); /* nothing came later */
    T_ASSERT(p.ca.voice_wait_max == 10 * MS);
    T_EQ_INT(p.sa.closed + p.ca.closed + p.ca.failovers, 0);
    pair_free(&p);
}

/* More voice for one listener than his budget holds, and other data for him. */
typedef struct {
    talker t;
    int what;      /* 0 the reliable stream, 1 queued datagrams, 2 snapshots at 30 Hz, 3 nothing */
    uint32_t seq;
    uint64_t snap; /* when the next one is due */
    unsigned snaps, snapped;
} overload;

static uint64_t pump_overload(sim *s, sim_node *n, uint64_t now)
{
    static uint8_t m[600];
    overload *o = n->ud;
    tp_conn *c = *o->t.conn;
    while (now >= o->t.next) { /* the frames first, as in the driver */
        o->t.dropped += !talk_once(s, n, c, o->t.seq++, o->t.len);
        o->t.next += o->t.every;
    }
    if (o->what == 0 && tp_conn_stream_pending(c) < 8000) {
        while (tp_conn_stream_pending(c) < 16000 && tp_conn_send_message(c, m, make_message(m, o->seq, 500)) == 0)
            o->seq++;
    }
    if (o->what == 1 && o->snap <= now) {
        (void)tp_conn_queue_datagram(c, 7, m, sizeof m, 1, DG_MAX);
        o->snap = now + 40 * MS;
    }
    if (o->what == 2 && o->snap <= now) {
        tp_packet pk;
        uint8_t out[V2_MAX_PACKET];
        tp_addr to;
        size_t k;
        o->snap = now + 33333;
        o->snaps++;
        if (tp_conn_packet_begin_mt(c, now, &pk) == 0) {
            o->snapped += tp_packet_add_datagram(&pk, 7, m, sizeof m, DG_MAX) == 0;
            k = tp_conn_packet_finish(&pk, out, sizeof out, &to);
            if (k)
                sim_transmit(s, n, &to, out, k);
            tp_conn_packet_settle(c);
        }
    }
    return o->t.next;
}

static void test_voice_starves_nothing(void)
{
    static const uint64_t rates[] = {512u * 1024u, 16u * 1024u};
    uint64_t voice_alone[2] = {0, 0};
    int what, r;
    T_CASE("voice: with more of it than the budget holds, other data still has its turn every 50 ms");
    for (r = 0; r < 2; r++)
        for (what = 3; what >= 0; what--) {
            static pair p; /* large; pair_init clears it */
            sim_link l = voice_link(10 * MS);
            overload o;
            tp_conn_stats st0, st;
            uint64_t t0, last, gap = 0, had = 0, turn = 50 * MS;
            pair_init(&p, 365);
            p.scfg.on_voice = p.ccfg.on_voice = on_voice;
            p.scfg.budget_bytes_per_s = rates[r];
            pair_start(&p, 0);
            set_links(&p, &l, &l);
            pair_connect(&p);
            sim_run(&p.s, p.s.now + 2 * SEC, both_up, &p);
            T_EQ_INT(tp_conn_set_caps(p.sa.conn, V2_CAP_VOICE, V2_CAP_VOICE), 1);
            sim_run(&p.s, p.s.now + 1 * SEC, NULL, NULL);
            memset(&o, 0, sizeof o);
            o.what = 3;
            o.t.conn = &p.sa.conn;
            o.t.len = 85;
            o.t.every = 115u * SEC / (2u * rates[r]); /* twice the budget */
            o.t.next = sim_node_now(p.ns);
            p.ns->pump = pump_overload;
            p.ns->ud = &o;
            sim_run(&p.s, p.s.now + 1 * SEC, NULL, NULL); /* the burst is used up */
            o.what = what;
            tp_conn_get_stats(p.sa.conn, &st0);
            t0 = last = p.s.now;
            while (p.s.now < t0 + 4 * SEC) {
                uint64_t got;
                sim_run(&p.s, p.s.now + 1 * MS, NULL, NULL);
                got = p.ca.msg_bytes + p.ca.dgram_bytes;
                if (got != had) {
                    had = got;
                    last = p.s.now;
                } else if (p.s.now - last > gap) {
                    gap = p.s.now - last;
                }
            }
            tp_conn_get_stats(p.sa.conn, &st);
            st.bytes_sent -= st0.bytes_sent;
            st.voice_sent -= st0.voice_sent;
            if (getenv("TP_VERBOSE") != NULL)
                fprintf(stderr, "overload: budget %llu, what %d: %llu bytes of data in 4 s, longest gap %llu ms, voice %llu of %llu, all %llu\n",
                        (unsigned long long)rates[r], what, (unsigned long long)had, (unsigned long long)gap / MS,
                        (unsigned long long)st.voice_sent, (unsigned long long)(4u * SEC / o.t.every),
                        (unsigned long long)st.bytes_sent);
            /* the budget is kept whatever happens */
            T_ASSERT(st.bytes_sent <= 4u * rates[r] + 3u * V2_MAX_PACKET);
            if (what == 3) {
                voice_alone[r] = st.voice_sent;
                pair_free(&p);
                continue;
            }
            if (r == 1) /* a small budget: a full packet a turn may be an eighth of it */
                turn = 8u * TP_MSS * SEC / rates[r];
            if (what == 1)
                turn += 40 * MS; /* none waits before */
            if (what == 2)
                turn += 34 * MS; /* the next snapshot */
            T_ASSERT(gap <= turn + 12 * MS); /* and the way */
            T_ASSERT(had >= 4 * SEC / (turn + 12 * MS) * 500u);
            T_ASSERT(st.voice_sent >= voice_alone[r] * 80u / 100u);
            if (r == 0)
                T_ASSERT(st.voice_sent >= voice_alone[r] * 93u / 100u);
            T_EQ_INT(p.ca.msg_errors, 0);
            pair_free(&p);
        }
}

/* What is due can be sent (see turn()), with voice at the same time, up to
 * more than the budget holds. */
static void test_voice_due(void)
{
    static uint8_t junk[3000];
    uint8_t body[TP_MAX_VOICE], out[V2_MAX_PACKET];
    unsigned round, circles = 0, over = 0, went = 0, held = 0, moves = 0;
    T_CASE("voice: whatever is said meanwhile, nothing stays due that cannot be sent");
    memset(body, 0, sizeof body);
    for (round = 0; round < 80; round++) {
        static pair p; /* large; pair_init clears it */
        forger f;
        sim_link l = voice_link(10 * MS);
        int client = round % 4u != 3u;
        unsigned k;
        voice_pair(&p, 5200 + round, &l, 1);
        forger_init(&f, &p, client);
        if (round % 5u == 4u)
            tp_conn_set_budget(f.c, 1000u + sim_rand(&p.s) % 200000u);
        for (k = 0; k < 300 && !gone(&f); k++) {
            sim *s = &p.s;
            unsigned act = (unsigned)(sim_rand(s) % 16u), i, n;
            uint64_t due;
            if (act == 0 && client) {
                f.addr = sim_addr4(10, 0, 0, 2, (uint16_t)(7000 + sim_rand(s) % 5u));
                moves++;
            }
            if (act < 5) {
                forge_any(s, &f, client);
            } else if (act < 7) {
                tp_conn_send_message(f.c, junk, (size_t)(1 + sim_rand(s) % sizeof junk));
            } else if (act < 9) {
                tp_conn_queue_datagram(f.c, 3, junk, (size_t)(sim_rand(s) % (TP_MAX_DATAGRAM + 1u)), 0, DG_MAX);
            } else {
                n = (unsigned)(1 + sim_rand(s) % (act == 9 ? 120u : 8u));
                for (i = 0; i < n; i++) {
                    tp_addr to;
                    size_t len = tp_conn_voice(f.c, f.now, VT, body, (size_t)(sim_rand(s) % (TP_MAX_VOICE + 1u)), out,
                                               sizeof out, &to);
                    went += len > 0;
                    held += len == 0;
                }
            }
            circles += !turn(f.ep, f.now);
            if (gone(&f))
                break;
            over += f.c->path_validating && f.c->path_tx > 3u * f.c->path_rx;
            due = tp_endpoint_next_timeout(f.ep);
            if (sim_rand(s) % 3u == 0 && due != UINT64_MAX && due < f.now + 100 * MS)
                f.now = due;
            else
                f.now += sim_rand(s) % 20000u;
            circles += !turn(f.ep, f.now);
        }
        pair_free(&p);
    }
    T_ASSERT(went > 10000 && held > 1000 && moves > 500);
    T_EQ_INT(circles, 0);
    T_EQ_INT(over, 0);
}

typedef struct {
    tp_addr addr;
    uint64_t out, in; /* bytes to and from it, as the server sees them */
    uint64_t worst;   /* most that went out beyond three times what had come in */
    int stop;         /* the address is validated: no limit any more */
    pair *p;
} path_watch;

static void path_tap(void *ud, const sim_node *at, const tp_addr *src, const tp_addr *dst, const uint8_t *p, size_t n,
                     int delivered)
{
    path_watch *w = ud;
    (void)p;
    if (w->stop)
        return;
    if (delivered && at == w->p->ns && tp_addr_eq(src, &w->addr))
        w->in += n;
    if (!delivered && at == w->p->ns && tp_addr_eq(dst, &w->addr)) {
        w->out += n;
        if (w->out > 3u * w->in && w->out - 3u * w->in > w->worst)
            w->worst = w->out - 3u * w->in;
    }
}

static int moved(void *ud)
{
    path_watch *w = ud;
    return w->p->sa.addr_changed > 0;
}

static void test_voice_migration(void)
{
    pair p;
    sim_link l = voice_link(20 * MS);
    talker up, down;
    path_watch w;
    tp_conn_stats st;
    int heard, i, sent = 0;
    T_CASE("voice: the talker's address changes in the middle of a transmission");
    voice_pair(&p, 370, &l, 1);
    talk(&up, p.nc, &p.cc, 1000);
    talk(&down, p.ns, &p.sa.conn, 1000);
    down.len = 200;
    sim_run(&p.s, p.s.now + 5 * SEC + 7 * MS, NULL, NULL);
    memset(&w, 0, sizeof w);
    w.p = &p;
    w.addr = sim_addr4(10, 0, 0, 2, 6123);
    p.s.tap = path_tap;
    p.s.tap_ud = &w;
    heard = p.ca.voices;
    p.nc->addr = w.addr;
    T_EQ_INT(sim_run(&p.s, p.s.now + 2 * SEC, moved, &w), 1);
    w.stop = 1;
    T_ASSERT(w.in > 0 && w.out > 0);
    T_EQ_INT(w.worst, 0);
    sim_run(&p.s, p.s.now + 20 * SEC, NULL, NULL);
    T_EQ_INT(p.sa.addr_changed, 1);
    T_ASSERT(tp_addr_eq(&p.sa.new_addr, &w.addr));
    T_EQ_INT(p.sa.voices, 1000); /* upwards nothing is missing */
    /* Downwards what went to the old address (one round trip and a frame),
     * and what the new one could not have yet. */
    T_ASSERT(p.ca.voices >= 995);
    T_ASSERT(p.ca.voices > heard);
    T_EQ_INT(p.sa.closed + p.ca.closed + p.ca.failovers, 0);
    pair_free(&p);

    T_CASE("voice: an address that does not answer gets at most three times what it sent");
    voice_pair(&p, 371, &l, 1);
    sim_run(&p.s, p.s.now + 2 * SEC, NULL, NULL);
    memset(&w, 0, sizeof w);
    w.p = &p;
    w.addr = sim_addr4(10, 0, 0, 2, 6124);
    p.s.tap = path_tap;
    p.s.tap_ud = &w;
    p.nc->addr = w.addr;
    p.nc->in_down = 1; /* one packet comes from there, and nothing answers */
    T_EQ_INT(talk_once(&p.s, p.nc, p.cc, 0, 85), 1);
    p.nc->out.down = 1;
    sim_run(&p.s, p.s.now + 21 * MS, NULL, NULL);
    T_EQ_INT(p.sa.voices, 1);
    for (i = 0; i < 25; i++) {
        sent += talk_once(&p.s, p.ns, p.sa.conn, (uint32_t)i, 40);
        sim_run(&p.s, p.s.now + 20 * MS, NULL, NULL);
    }
    T_ASSERT(sent >= 1 && sent <= 4);
    T_EQ_INT(w.worst, 0);
    tp_conn_get_stats(p.sa.conn, &st);
    T_EQ_INT(st.voice_dropped_path, 25 - sent);
    T_EQ_INT(st.voice_sent, sent);
    pair_free(&p);
}

static uint64_t pump_dgrams(sim *s, sim_node *n, uint64_t now)
{
    talker *t = n->ud;
    uint8_t b[85];
    (void)s;
    if (t->seq >= t->max)
        return UINT64_MAX;
    if (now >= t->next) {
        memset(b, 1, sizeof b);
        (void)tp_conn_queue_datagram(*t->conn, 7, b, sizeof b, 0, DG_MAX);
        t->seq++;
        t->next = now + t->every;
    }
    return t->next;
}

static void test_voice_listener(void)
{
    uint64_t packets[2];
    int k;
    T_CASE("voice: a listener who says nothing sends two ACKs a second, not 25");
    for (k = 0; k < 2; k++) {
        pair p;
        sim_link l = voice_link(30 * MS);
        talker t;
        uint64_t n0;
        voice_pair(&p, 380, &l, 1);
        sim_run(&p.s, p.s.now + 5 * SEC, NULL, NULL); /* the time samples of the beginning */
        n0 = p.nc->sent_pkts;
        talk(&t, p.ns, &p.sa.conn, 3000);
        if (k)
            p.ns->pump = pump_dgrams;
        sim_run(&p.s, p.s.now + 60 * SEC, NULL, NULL);
        packets[k] = p.nc->sent_pkts - n0;
        if (k)
            T_ASSERT(p.ca.dgrams >= 2999);
        else
            T_ASSERT(p.ca.voices >= 2999);
        pair_free(&p);
    }
    /* 60 of them are the keepalive that measures network time. */
    if (getenv("TP_VERBOSE"))
        fprintf(stderr, "listener, packets in 60 s: voice frames %llu, datagrams %llu\n",
                (unsigned long long)packets[0], (unsigned long long)packets[1]);
    T_ASSERT(packets[0] >= 60 + 60 && packets[0] <= 60 + 125);
    T_ASSERT(packets[1] >= 1400);
}

static void test_voice_liveness(void)
{
    pair p;
    sim_link l = voice_link(20 * MS);
    talker t;
    uint64_t cut;
    T_CASE("voice: a talking client notices a silent server as soon as a quiet one does");
    voice_pair(&p, 390, &l, 1);
    talk(&t, p.nc, &p.cc, 10000);
    sim_run(&p.s, p.s.now + 5 * SEC, NULL, NULL);
    cut = p.s.now;
    p.ns->out.down = 1; /* the server hears the client, but its packets are lost */
    sim_run(&p.s, p.s.now + 4 * SEC, NULL, NULL);
    T_EQ_INT(p.ca.failovers, 1);
    T_ASSERT(p.ca.failover_at - cut >= 2 * SEC - 60 * MS && p.ca.failover_at - cut <= 3 * SEC + 300 * MS);
    pair_free(&p);

    T_CASE("voice: a server that talks to a client who is gone closes after the idle timeout");
    voice_pair(&p, 391, &l, 1);
    talk(&t, p.ns, &p.sa.conn, 10000);
    sim_run(&p.s, p.s.now + 5 * SEC, NULL, NULL);
    cut = p.s.now;
    p.nc->out.down = p.nc->in_down = 1;
    sim_run(&p.s, p.s.now + 9 * SEC - 100 * MS, NULL, NULL);
    T_EQ_INT(p.sa.closed, 0);
    p.ns->pump = NULL; /* its owner lets go of the connection with CLOSED */
    sim_run(&p.s, p.s.now + 1 * SEC + 200 * MS, NULL, NULL);
    T_EQ_INT(p.sa.closed, 1);
    T_EQ_INT(p.sa.close_code, TP_CLOSE_IDLE);
    pair_free(&p);

    T_CASE("voice: an hour of listening and talking keeps the connection up");
    voice_pair(&p, 392, &l, 1);
    talk(&t, p.ns, &p.sa.conn, 90000);
    t.every = 40 * MS;
    sim_run(&p.s, p.s.now + 3600 * SEC, NULL, NULL);
    T_ASSERT(p.ca.voices >= 89990);
    T_EQ_INT(p.sa.closed + p.ca.closed + p.ca.failovers, 0);
    T_ASSERT(p.sa.conn->eliciting_in_flight <= 2);
    pair_free(&p);
}

/* A program that stood still for a while: it was not scheduled, or the kernel
 * kept it in a send. Its connection is healthy, so it takes every frame at
 * once afterwards, those that were captured meanwhile too. */
static void test_voice_held_up(void)
{
    static const uint64_t held[] = {100 * MS, 500 * MS, 2500 * MS};
    sim_link l = voice_link(20 * MS);
    size_t i;
    int who;
    T_CASE("voice: no frame is refused because the client, the server or both were held up");
    for (i = 0; i < sizeof held / sizeof held[0]; i++)
        for (who = 1; who <= 3; who++) { /* 1: the client, 2: the server, 3: both */
            pair p;
            talker up, down;
            tp_conn_stats st;
            uint32_t k, late = (uint32_t)(held[i] / (20 * MS));
            uint64_t wake;
            voice_pair(&p, 420 + i * 3 + (uint64_t)who, &l, 1);
            talk(&up, p.nc, &p.cc, 100000);
            talk(&down, p.ns, &p.sa.conn, 100000);
            sim_run(&p.s, p.s.now + 3 * SEC, NULL, NULL);
            wake = p.s.now + held[i];
            if (who & 1)
                p.nc->stall_until = wake;
            if (who & 2)
                p.ns->stall_until = wake;
            sim_run(&p.s, wake, NULL, NULL);
            for (k = 0; k < late; k++) {
                if (who & 1)
                    T_EQ_INT(talk_once(&p.s, p.nc, p.cc, 100000 + k, 85), 1);
                if (who & 2)
                    T_EQ_INT(talk_once(&p.s, p.ns, p.sa.conn, 100000 + k, 85), 1);
            }
            sim_run(&p.s, p.s.now + 5 * SEC, NULL, NULL);
            T_EQ_INT(up.dropped + down.dropped, 0);
            T_EQ_INT(p.ca.failovers + p.ca.closed + p.sa.closed, 0);
            tp_conn_get_stats(p.cc, &st);
            T_EQ_INT(st.voice_refused + st.voice_dropped_budget + st.voice_dropped_path, 0);
            tp_conn_get_stats(p.sa.conn, &st);
            T_EQ_INT(st.voice_refused + st.voice_dropped_budget + st.voice_dropped_path, 0);
            T_ASSERT(p.sa.voices > 200 && p.ca.voices > 200);
            pair_free(&p);
        }
}

static void test_voice_failover(void)
{
    pair p;
    sim_link l = voice_link(20 * MS);
    T_CASE("voice: after a failover the next server has to announce it again");
    voice_pair(&p, 400, &l, 1);
    p.ns->out.down = 1;
    sim_run(&p.s, p.s.now + 4 * SEC, NULL, NULL);
    T_EQ_INT(p.ca.failovers, 1);
    T_EQ_INT(tp_conn_can_voice(p.cc), 0);
    p.ns->out.down = 0;
    sim_run(&p.s, p.s.now + 6 * SEC, NULL, NULL);
    T_EQ_INT(p.ca.established, 2);
    T_ASSERT(tp_conn_established(p.cc));
    T_EQ_INT(tp_conn_can_voice(p.cc), 0);
    T_EQ_INT(talk_once(&p.s, p.nc, p.cc, 0, 85), 0);
    T_EQ_INT(tp_conn_set_caps(p.cc, V2_CAP_VOICE, V2_CAP_VOICE), 1);
    T_EQ_INT(talk_once(&p.s, p.nc, p.cc, 1, 85), 1);
    sim_run(&p.s, p.s.now + 1 * SEC, NULL, NULL);
    T_EQ_INT(p.sa.voices, 1);
    pair_free(&p);
}

/* ---- voice for many ---- */

typedef struct {
    uint8_t p[40][V2_MAX_PACKET];
    size_t len[40];
    int n;
} voice_log;

static void log_tap(void *ud, const sim_node *from, const tp_addr *src, const tp_addr *dst, const uint8_t *p, size_t n,
                    int delivered)
{
    voice_log *g = ud;
    (void)from;
    (void)src;
    (void)dst;
    if (!delivered && g->n < 40) {
        memcpy(g->p[g->n], p, n);
        g->len[g->n++] = n;
    }
}

static void test_voice_batch(void)
{
    static voice_log g[2];
    pair p[2];
    sim_link l = voice_link(20 * MS);
    tp_endpoint_stats es[2];
    tp_conn_stats cs[2];
    int k, i;
    T_CASE("voice: a batch gives the same packets as single ones, with the head and the tail joined");
    for (k = 0; k < 2; k++) {
        tp_voice_batch *b;
        g[k].n = 0;
        voice_pair(&p[k], 410, &l, 1);
        sim_run(&p[k].s, p[k].s.now + 2 * SEC, NULL, NULL);
        b = tp_voice_batch_new(p[k].srv);
        T_ASSERT(b != NULL);
        p[k].s.tap = log_tap;
        p[k].s.tap_ud = &g[k];
        for (i = 0; i < 35; i++) {
            size_t len = i % 3 ? 85u : 60u;
            if (k == 0) {
                T_EQ_INT(talk_once(&p[k].s, p[k].ns, p[k].sa.conn, (uint32_t)i, len), 1);
            } else {
                uint8_t body[TP_MAX_VOICE];
                const tp_voice_packet *pk;
                tp_voice_to to;
                (void)voice_body(body, (uint32_t)i, p[k].s.now, len);
                to.conn = p[k].sa.conn;
                to.head_len = (uint8_t)((unsigned)i % (TP_VOICE_HEAD_MAX + 1u));
                memcpy(to.head, body, to.head_len);
                T_EQ_INT(tp_voice_add(b, sim_node_now(p[k].ns), VT, &to, 1, body + to.head_len, len - to.head_len), 1);
                T_EQ_INT(tp_voice_packets(b, &pk), 0); /* not encrypted yet: not to be had */
                tp_voice_seal(b);
                T_EQ_INT(tp_voice_packets(b, &pk), 1);
                sim_transmit(&p[k].s, p[k].ns, &pk->to, pk->data, pk->len);
                tp_voice_clear(b);
                tp_voice_settle(p[k].srv, b);
            }
            sim_run(&p[k].s, p[k].s.now + 20 * MS, NULL, NULL);
        }
        T_EQ_INT(p[k].ca.voices, 35);
        T_EQ_INT(p[k].ca.voice_bad, 0);
        tp_endpoint_get_stats(p[k].srv, &es[k]);
        tp_conn_get_stats(p[k].sa.conn, &cs[k]);
        tp_voice_batch_free(b);
        pair_free(&p[k]);
    }
    T_ASSERT(g[0].n >= 35 && g[0].n == g[1].n);
    for (i = 0; i < g[0].n; i++)
        T_ASSERT(g[0].len[i] == g[1].len[i] && memcmp(g[0].p[i], g[1].p[i], g[0].len[i]) == 0);
    T_EQ_INT(es[0].tx_packets, es[1].tx_packets);
    T_EQ_INT(es[0].tx_bytes, es[1].tx_bytes);
    T_EQ_INT(cs[0].bytes_sent, cs[1].bytes_sent);
    T_EQ_INT(cs[0].voice_sent, cs[1].voice_sent);

    T_CASE("voice: a batch that is full takes no more; those it refuses do not hold the others up");
    {
        pair q;
        tp_voice_batch *b;
        const tp_voice_packet *pk;
        static tp_voice_to to[TP_VOICE_BATCH + 10u];
        uint8_t body[TP_MAX_VOICE];
        size_t took;
        voice_pair(&q, 411, &l, 1);
        sim_run(&q.s, q.s.now + 2 * SEC, NULL, NULL);
        b = tp_voice_batch_new(q.srv);
        memset(to, 0, sizeof to);
        memset(body, 0, sizeof body);
        for (i = 0; i < (int)(TP_VOICE_BATCH + 10u); i++)
            to[i].conn = q.sa.conn;
        to[3].conn = NULL;
        to[4].head_len = TP_VOICE_HEAD_MAX + 1u;
        T_EQ_INT(tp_voice_add(b, sim_node_now(q.ns), VT, to, TP_VOICE_BATCH + 10u, body, 85), TP_VOICE_BATCH + 2u);
        T_EQ_INT(tp_voice_add(b, sim_node_now(q.ns), VT, to, 1, body, 85), 0);
        tp_voice_seal(b);
        T_EQ_INT(tp_voice_packets(b, &pk), TP_VOICE_BATCH);
        tp_voice_clear(b);
        /* The largest frames fill the buffer before the places are used up. */
        took = tp_voice_add(b, sim_node_now(q.ns), VT, to, 40, body, TP_MAX_VOICE);
        T_ASSERT(took >= 20 && took < 40);
        T_EQ_INT(tp_voice_add(b, sim_node_now(q.ns), VT, to, 1, body, TP_MAX_VOICE + 1u), 0);
        tp_voice_seal(b);
        T_ASSERT(tp_voice_packets(b, &pk) == took - 2u);
        tp_voice_clear(b);
        T_EQ_INT(tp_voice_add(b, sim_node_now(q.ns), VT, to, 1, body, TP_MAX_VOICE + 1u), 1);
        T_EQ_INT(tp_voice_packets(b, &pk), 0);
        tp_voice_settle(q.srv, b);
        tp_voice_batch_free(b);
        pair_free(&q);
    }
}

/* Fan-out on several threads: each task has a batch and the listeners [a, b). */
#define VMT_CLIENTS 30
#define VMT_TASKS 4

typedef struct {
    tp_conn *conn[VMT_CLIENTS];
    int nconn, closed;
} vmt_srv;

typedef struct {
    vmt_srv *ms;
    uint64_t now;
    uint32_t seq;
    tp_voice_batch *b[VMT_TASKS];
    size_t took[VMT_TASKS]; /* a task's own; checked after the join (the harness counts without a lock) */
    tp_voice_to to[VMT_CLIENTS];
    uint8_t body[3][100];
} vmt_fan;

typedef struct {
    int got, bad;
    uint32_t next[3];
} vmt_ear;

static void vmt_event(void *ud, const tp_event *ev)
{
    vmt_srv *m = ud;
    if (ev->type == TP_EV_ESTABLISHED && m->nconn < VMT_CLIENTS) {
        T_EQ_INT(tp_conn_set_caps(ev->conn, V2_CAP_VOICE, V2_CAP_VOICE), 1);
        m->conn[m->nconn++] = ev->conn;
    } else if (ev->type == TP_EV_CLOSED) {
        m->closed++;
    }
}

static void vmt_none(void *ud, const tp_event *ev)
{
    (void)ud;
    (void)ev;
}

static void vmt_unwanted(void *ud, const tp_voice_rx *v)
{
    (void)ud;
    (void)v;
    T_ASSERT(0);
}

static void vmt_hear(void *ud, const tp_voice_rx *v)
{
    vmt_ear *e = ud;
    uint32_t seq;
    unsigned who;
    size_t i;
    e->got++;
    if (v->len != 1 + 100 || v->data[1] > 2) {
        e->bad++;
        return;
    }
    who = v->data[1];
    seq = (uint32_t)v->data[2] << 8 | v->data[3];
    for (i = 3; i < 100; i++)
        e->bad += v->data[1 + i] != (uint8_t)(seq + who);
    e->bad += seq != e->next[who]; /* the link loses and reorders nothing */
    e->next[who] = seq + 1u;
}

static void vmt_task(void *ctx, size_t a, size_t b, unsigned worker)
{
    vmt_fan *f = ctx;
    size_t t;
    (void)worker;
    for (t = a; t < b; t++) {
        size_t lo = (size_t)f->ms->nconn * t / VMT_TASKS, hi = (size_t)f->ms->nconn * (t + 1) / VMT_TASKS;
        unsigned who;
        for (who = 0; who < 3; who++) /* three talk at once: 24 packets at most, one batch holds them */
            f->took[t] += tp_voice_add(f->b[t], f->now, VT, f->to + lo, hi - lo, f->body[who], sizeof f->body[who]);
        tp_voice_seal(f->b[t]);
    }
}

static void test_voice_threads(void)
{
    sim s;
    tp_config scfg, ccfg;
    tp_endpoint *srv, *cli[VMT_CLIENTS];
    vmt_srv ms;
    vmt_ear ear[VMT_CLIENTS];
    vmt_fan *f = calloc(1, sizeof *f);
    fjpool *pool = fj_start(3);
    sim_node *ns;
    tp_peer peer;
    tp_addr saddr = sim_addr4(10, 5, 0, 1, 4000);
    tp_endpoint_stats before, after;
    uint64_t packets = 0;
    int i, r;
    T_CASE("voice: fan-out on several threads, each with a batch and listeners of its own");
    fj_fill(pool);
    T_ASSERT(f != NULL);
    if (f == NULL)
        return;
    sim_init(&s, 420);
    memset(&ms, 0, sizeof ms);
    memset(ear, 0, sizeof ear);
    f->ms = &ms;
    tp_config_default(&scfg);
    key_from(&scfg.static_key, 1);
    scfg.accept_incoming = 1;
    scfg.random = sim_random_cb;
    scfg.random_ud = &s;
    scfg.on_event = vmt_event;
    scfg.on_voice = vmt_unwanted;
    scfg.on_accept = mt_accept;
    scfg.ud = &ms;
    srv = tp_endpoint_new(&scfg, s.now);
    ns = sim_add(&s, srv, &saddr, 0);
    ns->out.delay_us = 10 * MS;
    peer.addr = saddr;
    memcpy(peer.pub, scfg.static_key.pub, 32);
    for (i = 0; i < VMT_CLIENTS; i++) {
        tp_addr a = sim_addr4(10, 6, 0, (uint8_t)(i + 1), 5000);
        ccfg = scfg;
        ccfg.accept_incoming = 0;
        ccfg.on_event = vmt_none;
        ccfg.on_voice = vmt_hear;
        ccfg.on_accept = NULL;
        key_from(&ccfg.static_key, (uint8_t)(40 + i));
        ccfg.ud = &ear[i];
        cli[i] = tp_endpoint_new(&ccfg, s.now);
        sim_add(&s, cli[i], &a, 0)->out.delay_us = 10 * MS;
        (void)tp_endpoint_connect(cli[i], s.now, &peer, 1, NULL, 0, NULL, 0, NULL);
    }
    for (i = 0; i < VMT_TASKS; i++)
        T_ASSERT((f->b[i] = tp_voice_batch_new(srv)) != NULL);
    sim_run(&s, s.now + 3 * SEC, NULL, NULL);
    T_EQ_INT(ms.nconn, VMT_CLIENTS);
    for (i = 0; i < ms.nconn; i++) {
        f->to[i].conn = ms.conn[i];
        f->to[i].head_len = 1;
        f->to[i].head[0] = (uint8_t)i;
    }
    for (r = 0; r < 250; r++) {
        for (i = 0; i < 3; i++) {
            memset(f->body[i], r + i, sizeof f->body[i]);
            f->body[i][0] = (uint8_t)i;
            f->body[i][1] = (uint8_t)(r >> 8);
            f->body[i][2] = (uint8_t)r;
        }
        f->now = sim_node_now(ns);
        tp_endpoint_get_stats(srv, &before);
        fj_run(pool, vmt_task, f, VMT_TASKS, 1);
        tp_endpoint_get_stats(srv, &after);
        T_EQ_INT(after.tx_packets, before.tx_packets); /* the endpoint is as it was */
        for (i = 0; i < VMT_TASKS; i++) {
            const tp_voice_packet *pk;
            size_t n = tp_voice_packets(f->b[i], &pk), k;
            T_EQ_INT(f->took[i], n);
            f->took[i] = 0;
            for (k = 0; k < n; k++)
                sim_transmit(&s, ns, &pk[k].to, pk[k].data, pk[k].len);
            packets += n;
            tp_voice_clear(f->b[i]);
            tp_voice_settle(srv, f->b[i]);
        }
        tp_endpoint_get_stats(srv, &after);
        T_EQ_INT(after.tx_packets - before.tx_packets, 3 * VMT_CLIENTS);
        sim_run(&s, s.now + 20 * MS, NULL, NULL);
    }
    sim_run(&s, s.now + 1 * SEC, NULL, NULL);
    T_EQ_INT(packets, 250 * 3 * VMT_CLIENTS);
    for (i = 0; i < VMT_CLIENTS; i++) {
        tp_conn_stats st;
        T_EQ_INT(ear[i].got, 250 * 3);
        T_EQ_INT(ear[i].bad, 0);
        tp_conn_get_stats(ms.conn[i], &st);
        T_EQ_INT(st.voice_sent, 250 * 3);
        T_EQ_INT(st.voice_lost, 0);
        T_ASSERT(st.voice_acked > 600);
    }
    T_EQ_INT(ms.closed, 0);
    for (i = 0; i < VMT_TASKS; i++)
        tp_voice_batch_free(f->b[i]);
    for (i = 0; i < VMT_CLIENTS; i++)
        tp_endpoint_free(cli[i]);
    tp_endpoint_free(srv);
    fj_stop(pool);
    free(f);
    sim_free(&s);
}

/* Range sets keep two ranges in place and use the heap only beyond that,
 * up to their maximum; at the maximum they behave as before (refuse, merge,
 * keep a split range whole). Checked against a bitmap. */
static void test_rset(void)
{
    rset rs;
    uint8_t bits[600];
    uint64_t rng = 7;
    int i, bad = 0, heap = 0;
    T_CASE("range sets: in place up to two ranges, on the heap up to the maximum, back in place after");
    memset(&rs, 0, sizeof rs);
    rset_init(&rs, 16);
    T_ASSERT(rs.r == rs.in && rs.cap == TP_RSET_INLINE);
    T_EQ_INT(rset_add(&rs, 10, 20), 0);
    T_EQ_INT(rset_add(&rs, 30, 40), 0);
    T_ASSERT(rs.r == rs.in);
    T_EQ_INT(rset_add(&rs, 50, 60), 0); /* a third: the heap */
    T_ASSERT(rs.r != rs.in && rs.n == 3);
    T_EQ_INT(rset_add(&rs, 20, 50), 0); /* joins all three: back in place */
    T_ASSERT(rs.r == rs.in && rs.n == 1 && rs.r[0].s == 10 && rs.r[0].e == 60);
    for (i = 0; i < 15; i++)
        T_EQ_INT(rset_add(&rs, 100 + 10 * (uint64_t)i, 105 + 10 * (uint64_t)i), 0);
    T_EQ_INT(rs.n, 16);
    T_EQ_INT(rset_add(&rs, 300, 305), -1); /* the maximum: refused, unchanged */
    T_EQ_INT(rs.n, 16);
    rset_add_merge(&rs, 300, 305); /* merged across the smallest gap instead */
    T_EQ_INT(rs.n, 16);
    T_ASSERT(rset_contains(&rs, 302) && rset_contains(&rs, 10));
    rset_free(&rs);
    T_ASSERT(rs.r == rs.in && rs.n == 0);
    /* Random adds and removes against a bitmap, max 8. */
    rset_init(&rs, 8);
    memset(bits, 0, sizeof bits);
    for (i = 0; i < 20000; i++) {
        uint64_t a, b, x;
        rng = rng * 6364136223846793005ull + 1442695040888963407ull;
        a = (rng >> 33) % 590u;
        b = a + 1u + (rng >> 20) % 9u;
        if ((rng >> 60) & 1u) {
            if (rset_add(&rs, a, b) == 0)
                for (x = a; x < b; x++)
                    bits[x] = 1;
        } else {
            rset_remove(&rs, a, b);
            /* A split refused at the maximum keeps the range: the bitmap
             * only loses what the set lost. */
            for (x = a; x < b; x++)
                if (!rset_contains(&rs, x))
                    bits[x] = 0;
        }
        heap |= rs.r != rs.in;
        T_ASSERT(rs.n <= 8 && rs.cap <= 8);
        if (rs.n <= TP_RSET_INLINE && rs.r != rs.in)
            bad++;
        for (x = 0; x < 600; x++)
            if ((uint8_t)rset_contains(&rs, x) != bits[x]) {
                bad++;
                break;
            }
    }
    T_EQ_INT(bad, 0);
    T_ASSERT(heap);
    rset_free(&rs);
}

void suite_transport(void)
{
    test_rset();
    test_crypto_api();
    test_handshake_basic();
    test_keylog();
    test_handshake_loss();
    test_handshake_offload();
    test_handshake_flood();
    test_reliable();
    test_stream_limits();
    test_datagram_reports();
    test_datagram_priority();
    test_ack_frequency();
    test_replay();
    test_spoofing();
    test_ack_of_the_future();
    test_amplification();
    test_migration();
    test_due_small_allowance();
    test_due_every_allowance();
    test_due_after_loss();
    test_due_wait_for_address();
    test_due_records_full();
    test_due_any();
    test_congestion();
    test_idle();
    test_idle_far_clock();
    test_clock_jump();
    test_away();
    test_unknown();
    test_away_server();
    test_time_sync();
    test_failover();
    test_close();
    test_hidden();
    test_hidden_people();
    test_version();
    test_limits();
    test_flooded();
    test_rx_limits();
    test_table_growth();
    test_many_clients();
    test_random_frames();
    test_packet_build_mt();
    test_voice_negotiation();
    test_voice_compat();
    test_voice_unknown();
    test_voice_quality();
    test_voice_loss();
    test_voice_reorder();
    test_voice_full_window();
    test_voice_window_kept();
    test_voice_budget();
    test_voice_starves_nothing();
    test_voice_due();
    test_voice_migration();
    test_voice_listener();
    test_voice_liveness();
    test_voice_held_up();
    test_voice_failover();
    test_voice_batch();
    test_voice_threads();
}
