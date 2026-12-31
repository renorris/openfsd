/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: lifecycle, the transport endpoint, sessions, login and
 * resume, closing, housekeeping. See v2srv.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

#include "core/log.h"
#include "core/text.h"
#include "crypto/crypto.h"
#include "net/srv.h"
#include "text/server.h"
#include "v2srv/internal.h"
#include "v2srv/p2p.h"
/* after internal.h: winsock2.h (net/) must come before windows.h */
#include "core/thread.h"

#define CLOSE_GRACE_MS 1000
#define GOODBYE_MS 100 /* a stop may wait this long for a full socket */
#define TOKEN_VERSION 1u
#define TOKEN_MAC_LEN 16u
/* Packets a second from one client, on average (tp_conn_set_rx_limits). The
 * busiest there is, a sweatbox upload, sends about 260, and never more than 450
 * at the 512 KiB/s a client may send; who flies and talks sends under 100. */
#define CLIENT_PPS 5000u
/* Reliable bytes before a client is logged in: a LOGIN has at most 2.3 KB. */
#define LOGIN_STREAM_MAX 8192u
#define NET_TIMES 16u /* an IPv6 /48 may have this many times what an address may */

void v2srv_config_defaults(v2srv_config *c)
{
    memset(c, 0, sizeof *c);
    c->listen = ":6810";
    c->hidden = 1;
    c->edge_id = 1;
    c->server_version = "openfsd";
    c->network_name = "";
    c->auth_concurrency = 8;
    c->auth_queue = FSD_AUTH_QUEUE_DEFAULT;
    c->max_sessions = V2SRV_MAX_SESSIONS_DEFAULT;
    c->max_per_ip = V2SRV_MAX_PER_IP_DEFAULT;
    c->max_per_account = V2SRV_MAX_PER_ACCOUNT_DEFAULT;
    c->login_burst = 10;
    c->handshakes_per_s = -1.0;
    c->build_threads = -1;
    c->hs_threads = -1;
    c->rx_sockets = -1;
    c->tick_hz = 30;
    c->pass_ms = 1000;
    c->resume_lifetime_s = 120;
    c->held_ms = 20000;
    c->sector_grace_ms = 120000;
    c->fp_relink_s = 86400;
    c->login_timeout_ms = 15000;
    c->auth_timeout_ms = 25000;
    c->pilot_range_nm = 50.0;
    c->max_vis_range_nm = 1500.0;
    c->p2p = 0; /* the operator turns it on (docs/p2p.md) */
    c->p2p_range_nm = 5.0;
    c->p2p_peer_cap = 8;
    c->p2p_ticket_s = 300;
    c->demo_lat = 53.42; /* EIDW, Dublin Airport */
    c->demo_lon = -6.27;
    c->voice = 1;
    c->voice_sunspots = 100.0;
    c->voice_slice_us = 1000;
    c->voice_loop_bytes = 64u * 1024u * 1024u;
    c->sweatbox = V2SRV_SBX_NONE; /* main turns it on for an all-in-one server */
    c->sweatbox_sessions = 16;
    c->sweatbox_aircraft = 200;
    c->sweatbox_total = 500;
    c->sweatbox_lib_mb = 64;
}

/* ---- clocks ----------------------------------------------------------------- */

void v2s_strcpy(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (cap == 0)
        return;
    if (n >= cap)
        n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

size_t v2s_putu(char *dst, size_t cap, size_t len, unsigned long long v, unsigned base)
{
    char t[24];
    size_t n = 0;
    do {
        t[n++] = "0123456789abcdef"[v % base];
        v /= base;
    } while (v && n < sizeof t);
    while (n > 0 && len + 1u < cap)
        dst[len++] = t[--n];
    if (cap)
        dst[len < cap ? len : cap - 1u] = '\0';
    return len;
}

uint64_t v2s_clock_us(const v2srv *v)
{
    if (v->cfg.external && v->cfg.clock)
        return v->cfg.clock(v->cfg.clock_ud);
    return tp_driver_now();
}

uint32_t v2s_now_ms(const v2srv *v) { return (uint32_t)((uint64_t)((int64_t)v->now_us + v->net_off_us) / 1000u); }
long long v2s_wall_ms(const v2srv *v) { return (long long)(v->now_us / 1000u); }

void v2srv_bare_ip(const char *ip, char out[64])
{
    const char *from = ip, *end = strrchr(ip, ':');
    size_t n;
    if (*from == '[')
        end = strchr(++from, ']');
    n = end != NULL ? (size_t)(end - from) : strlen(from);
    if (n >= 64u)
        n = 0;
    memcpy(out, from, n);
    out[n] = '\0';
}

/* ---- id maps ---------------------------------------------------------------------- */

static size_t idh(uint64_t id, size_t cap)
{
    id ^= id >> 33;
    id *= 0xff51afd7ed558ccdull;
    id ^= id >> 33;
    return (size_t)id & (cap - 1u);
}

static int idmap_grow(v2s_idmap *m)
{
    size_t ncap = m->cap ? m->cap * 2u : 256u, i;
    uint64_t *nk;
    void **nv;
    if (m->n * 4u < m->cap)
        ncap = m->cap; /* mostly tombstones: rehash in place */
    nk = calloc(ncap, sizeof *nk);
    nv = calloc(ncap, sizeof *nv);
    if (nk == NULL || nv == NULL) {
        free(nk);
        free(nv);
        return -1;
    }
    for (i = 0; i < m->cap; i++) {
        size_t j;
        if (m->k[i] <= 1u)
            continue;
        for (j = idh(m->k[i], ncap); nk[j] != 0; j = (j + 1u) & (ncap - 1u)) {
        }
        nk[j] = m->k[i];
        nv[j] = m->v[i];
    }
    free(m->k);
    free(m->v);
    m->k = nk;
    m->v = nv;
    m->cap = ncap;
    m->used = m->n;
    return 0;
}

static size_t idmap_slot(const v2s_idmap *m, uint64_t id)
{
    size_t j;
    if (m->cap == 0 || id <= 1u)
        return (size_t)-1;
    for (j = idh(id, m->cap); m->k[j] != 0; j = (j + 1u) & (m->cap - 1u))
        if (m->k[j] == id)
            return j;
    return (size_t)-1;
}

int v2s_idmap_add(v2s_idmap *m, uint64_t id, void *p)
{
    size_t j;
    if (id <= 1u || idmap_slot(m, id) != (size_t)-1)
        return -1;
    if ((m->used + 1u) * 2u > m->cap && idmap_grow(m) != 0)
        return -1;
    for (j = idh(id, m->cap); m->k[j] > 1u; j = (j + 1u) & (m->cap - 1u)) {
    }
    if (m->k[j] == 0)
        m->used++;
    m->k[j] = id;
    m->v[j] = p;
    m->n++;
    return 0;
}

void *v2s_idmap_get(const v2s_idmap *m, uint64_t id)
{
    size_t j = idmap_slot(m, id);
    return j == (size_t)-1 ? NULL : m->v[j];
}

void v2s_idmap_del(v2s_idmap *m, uint64_t id, const void *p)
{
    size_t j = idmap_slot(m, id);
    if (j == (size_t)-1 || m->v[j] != p)
        return;
    m->k[j] = 1u;
    m->v[j] = NULL;
    m->n--;
}

void v2s_idmap_free(v2s_idmap *m)
{
    free(m->k);
    free(m->v);
    memset(m, 0, sizeof *m);
}

/* ---- session ids ------------------------------------------------------------------ */

v2s_sess *v2s_find(v2srv *v, uint64_t id) { return v2s_idmap_get(&v->ids, id); }

uint64_t v2s_new_session_id(v2srv *v)
{
    int tries;
    if (v->fsd != NULL) {
        for (tries = 0; tries < 8; tries++) {
            uint64_t id = fsd_new_session_id(v->fsd);
            if (v2s_find(v, id) == NULL)
                return id;
        }
    }
    for (tries = 0; tries < 64; tries++) {
        uint8_t r[6];
        uint64_t id = (uint64_t)(v->cfg.edge_id & 0xffffu) << 48;
        size_t i;
        if (crypto_random(r, sizeof r) != 0)
            continue;
        for (i = 0; i < sizeof r; i++)
            id |= (uint64_t)r[i] << (8u * i);
        char cs[V2_FSD_CALLSIGN_MAX];
        if (id > 1u && v2s_find(v, id) == NULL && (v->fsd == NULL || fsd_callsign_of(v->fsd, id, cs, sizeof cs) < 0))
            return id;
    }
    return 0;
}

int v2s_online(const v2s_sess *s) { return s->state == VS_ONLINE && s->conn != NULL; }
int v2s_listens(const v2s_sess *s) { return s->state == VS_ONLINE && (s->conn != NULL || s->held_until != 0); }
int v2s_reachable(const v2s_sess *s) { return v2s_listens(s) || (s->state == VS_ONLINE && s->virt != NULL); }

/* ---- virtual sessions ------------------------------------------------------------------ */

/* The messages a client would act on or answer. The rest is about others (their
 * radio, weather, plans) or for the screen. */
static int virtual_takes(const v2_msg *m)
{
    switch (m->type) {
    case V2_MSG_TEXT: return m->u.text.to.kind == V2_DEST_SESSION;
    case V2_MSG_QUERY: return m->u.query.to.kind == V2_DEST_SESSION;
    case V2_MSG_FLIGHT_PLAN: return m->u.fp.op == V2_FP_AMEND;
    case V2_MSG_PLANE_INFO_REQUEST:
    case V2_MSG_SQUAWK_ASSIGN:
    case V2_MSG_HANDOFF:
    case V2_MSG_POINTOUT: return 1;
    default: return 0;
    }
}

/* Queued, because the sender may be inside FSD's handlers or use the
 * server's buffers for m. */
static int virtual_send(v2s_sess *s, const v2_msg *m)
{
    v2srv *v = s->srv;
    unsigned char head[12];
    size_t at = v->vq.len, n;
    unsigned i;
    if (s->state != VS_ONLINE)
        return -1;
    if (!virtual_takes(m))
        return 0;
    memset(head, 0, sizeof head);
    buf_put(&v->vq, head, sizeof head);
    if (v->vq.err || v2_msg_encode(&v->vq, m) != V2_MSG_OK || v->vq.err) {
        v->vq.err = 0;
        v->vq.len = at;
        v->st.virtual_dropped++;
        return -1;
    }
    n = v->vq.len - at - sizeof head;
    for (i = 0; i < 8; i++)
        v->vq.p[at + i] = (char)(unsigned char)(s->id >> (56u - 8u * i));
    for (i = 0; i < 4; i++)
        v->vq.p[at + 8u + i] = (char)(unsigned char)(n >> (24u - 8u * i));
    return 0;
}

void v2s_virtual_run(v2srv *v)
{
    unsigned k;
    for (k = 0; k < V2S_VIRTUAL_PER_TICK && v->vq_off < v->vq.len; k++) {
        const unsigned char *p = (const unsigned char *)v->vq.p + v->vq_off;
        uint8_t b[V2_MSG_MAX]; /* a copy: what it brings about may queue more */
        uint64_t id = 0;
        size_t n = 0;
        unsigned i;
        v2s_sess *s;
        v2_msg m;
        for (i = 0; i < 8; i++)
            id = id << 8 | p[i];
        for (i = 8; i < 12; i++)
            n = n << 8 | p[i];
        v->vq_off += 12u + n;
        if (n > sizeof b)
            continue;
        memcpy(b, p + 12, n);
        s = v2s_find(v, id);
        if (s != NULL && s->virt != NULL && s->owner != NULL && s->state == VS_ONLINE &&
            v2_msg_decode(slice_make((const char *)b, n), &m) == V2_MSG_OK)
            s->virt->message(s, &m);
    }
    if (v->vq_off > 0) {
        memmove(v->vq.p, v->vq.p + v->vq_off, v->vq.len - v->vq_off);
        v->vq.len -= v->vq_off;
        v->vq_off = 0;
    }
}

static void link_sess(v2srv *v, v2s_sess *s)
{
    s->all_next = v->all;
    if (v->all)
        v->all->all_prev = s;
    v->all = s;
}

v2s_sess *v2s_virtual_open(v2srv *v, const v2s_virtual *ops, void *owner, const world_info *in)
{
    v2s_sess *s;
    if (v->stopping || v->draining || (s = calloc(1, sizeof *s)) == NULL)
        return NULL;
    s->magic = V2S_SESS_MAGIC;
    s->srv = v;
    s->virt = ops;
    s->owner = owner;
    s->created_ms = v2s_wall_ms(v);
    s->id = v2s_plane_id_of(v, in->label);
    if (s->id == 0)
        s->id = v2s_new_session_id(v);
    s->role = in->kind;
    v2s_strcpy(s->label, sizeof s->label, in->label);
    s->cid = (int)in->cid;
    s->rating = s->max_rating = in->rating;
    s->sim_type = in->sim_type;
    v2s_strcpy(s->real_name, sizeof s->real_name, in->real_name);
    v2s_strcpy(s->aircraft, sizeof s->aircraft, in->aircraft);
    v2s_strcpy(s->client_name, sizeof s->client_name, "openfsd sweatbox");
    s->client_caps = V2_CAP_AIRCRAFT_CONFIG; /* its state has one, for plaintext clients that ask (acconfig.c) */
    s->slot = s->id != 0 ? world_add(v->wd, s->id, 0, in, s) : WORLD_NONE; /* observes nothing */
    if (s->slot == WORLD_NONE || v2s_idmap_add(&v->ids, s->id, s) != 0) {
        if (s->slot != WORLD_NONE)
            world_remove(v->wd, s->slot, V2_UNBIND_LOGOFF);
        free(s);
        return NULL;
    }
    s->state = VS_ONLINE;
    s->logged_in = 1;
    link_sess(v, s);
    v->nvirtual++;
    v2s_bridge_join(s);
    return s;
}

void v2s_virtual_close(v2s_sess *s, uint8_t unbind_reason, const char *why)
{
    s->owner = NULL;
    v2s_close(s, unbind_reason, why);
}

void v2s_virtual_relabel(v2s_sess *s, const char *label)
{
    world_info in;
    v2s_strcpy(s->label, sizeof s->label, label);
    v2s_world_info(s, &in);
    world_set_info(s->srv->wd, s->slot, &in);
    if (s->peer)
        (void)fsd_peer_relabel(s->peer, s->label);
    s->acc_told = 0; /* someone new for plaintext clients */
}

void v2s_virtual_amended(v2s_sess *s, uint64_t by)
{
    uint8_t b[V2_MSG_MAX];
    v2_msg m;
    if (s->fp == NULL || s->fp_len > sizeof b)
        return;
    memcpy(b, s->fp, s->fp_len);
    if (v2_msg_decode(slice_make((const char *)b, s->fp_len), &m) != V2_MSG_OK)
        return;
    m.u.fp.op = V2_FP_AMEND;
    m.u.fp.from = by;
    (void)v2s_send(s, &m);
    if (s->peer != NULL && fsd_real_online(s->srv->fsd) == 0) {
        /* FSD did not see the amendment: the plan the web pages show. */
        m.u.fp.op = V2_FP_FILE;
        m.u.fp.from = s->id;
        v2s_bridge_send(s, &m);
    }
}

/* ---- sending ---------------------------------------------------------------------- */

int v2s_send(v2s_sess *s, const v2_msg *m)
{
    v2srv *v = s->srv;
    size_t before;
    int r;
    if (s->virt != NULL)
        return virtual_send(s, m);
    if (v2s_away(s))
        return v2s_put_by(s, m);
    if (s->conn == NULL)
        return -1;
    v2s_names_before(s, m);
    buf_reset(&v->mb);
    r = v2_msg_encode(&v->mb, m);
    if (r != V2_MSG_OK || v->mb.err) {
        log_debug(TE(server_v2_log_cannot_encode), v2_msg_name(m->type), (unsigned long long)s->id,
                  v2_status_name(r));
        return -1;
    }
    if (v->cfg.msg_tap)
        v->cfg.msg_tap(v->cfg.msg_tap_ud, s->id, (const uint8_t *)v->mb.p, v->mb.len);
    before = tp_conn_stream_pending(s->conn);
    if (tp_conn_send_message(s->conn, v->mb.p, v->mb.len) != 0) {
        /* The send buffer is full: a client this far behind is gone. */
        if (s->state != VS_CLOSING)
            v2s_close(s, V2_UNBIND_TIMEOUT, TE(server_v2_log_closed_send_buffer));
        return -1;
    }
    s->written += tp_conn_stream_pending(s->conn) - before;
    v->st.messages_out++;
    return 0;
}

void v2s_error(v2s_sess *s, uint8_t code, uint32_t ref_type, uint64_t subject, const char *param,
               const char *message)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_ERROR);
    m.u.error.code = code;
    m.u.error.ref_type = ref_type;
    m.u.error.subject = subject;
    m.u.error.param = slice_cstr(param ? param : "");
    m.u.error.message = slice_cstr(message ? message : "");
    (void)v2s_send(s, &m);
}

void v2s_fatal(v2s_sess *s, uint8_t code, uint32_t ref_type, text_ref message)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_ERROR);
    m.u.error.code = code;
    m.u.error.flags = V2_ERROR_FATAL;
    m.u.error.ref_type = ref_type;
    m.u.error.message = slice_cstr(text_get(s->lang, message));
    (void)v2s_send(s, &m);
    v2s_close(s, V2_UNBIND_LOGOFF, text_get(TEXT_ENGLISH, message));
}

static void login_fail(v2s_sess *s, uint8_t code, text_ref message)
{
    v2_msg m;
    const char *name = v2_error_name(code), *why = text_get(TEXT_ENGLISH, message);
    int cid = s->cid > 0 ? s->cid : s->asked_cid;
    /* Who was refused and why, never what they sent: no secrets. */
    if (cid > 0)
        log_limited_info(&s->srv->login_log, v2s_wall_ms(s->srv), TE(server_v2_log_login_refused_cid), s->ip, cid,
                         name ? name : "error", why);
    else
        log_limited_info(&s->srv->login_log, v2s_wall_ms(s->srv), TE(server_v2_log_login_refused), s->ip,
                         name ? name : "error", why);
    v2_msg_init(&m, V2_MSG_LOGIN_RESULT);
    m.u.login_result.result = code;
    m.u.login_result.message = slice_cstr(text_get(s->lang, message));
    (void)v2s_send(s, &m);
    s->srv->st.login_failures++;
    v2s_close(s, V2_UNBIND_LOGOFF, why);
}

/* ---- closing -------------------------------------------------------------------------- */

static void notify_session(v2s_sess *s, int event, int resumed, int held);
static void count_online(v2s_sess *s, int on);
static void count_session(v2s_sess *s, int on);
static void quiet_end(v2s_sess *s);

void v2s_close(v2s_sess *s, uint8_t unbind_reason, const char *why)
{
    v2srv *v = s->srv;
    if (s->closing_queued)
        return;
    s->closing_queued = 1;
    quiet_end(s);
    if (unbind_reason == V2_UNBIND_KILLED && s->id != 0 && s->virt == NULL && v2s_killed_add(v, s->id) &&
        v->cfg.hooks.killed != NULL)
        v->cfg.hooks.killed(v->cfg.hooks.ud, s->id);
    s->unbind_reason = unbind_reason;
    s->close_why = why ? why : TE(server_v2_log_closed_unknown);
    if (s->virt != NULL) {
        v->nvirtual -= s->state == VS_ONLINE;
        if (s->owner != NULL)
            s->virt->closed(s, s->close_why);
        s->owner = NULL;
    } else if (s->state == VS_ONLINE && v->nonline) {
        v->nonline--;
    }
    count_online(s, 0);
    v2s_held_over(s);
    v2s_later_drop(s);
    s->state = VS_CLOSING;
    s->created_ms = v2s_wall_ms(v); /* now the close deadline's start */
    s->close_next = v->closing;
    v->closing = s;
}

/* It has sent a LOGIN, or it is gone. */
static void hello_end(v2s_sess *s)
{
    quiet_end(s);
    s->srv->nhello -= s->hello;
    s->hello = 0;
}

static void unlink_sess(v2srv *v, v2s_sess *s)
{
    hello_end(s);
    count_online(s, 0);
    count_session(s, 0);
    if (s->all_prev)
        s->all_prev->all_next = s->all_next;
    else
        v->all = s->all_next;
    if (s->all_next)
        s->all_next->all_prev = s->all_prev;
    s->all_prev = s->all_next = NULL;
    v->nsess -= s->virt == NULL;
}

static void sess_free(v2s_sess *s)
{
    v2s_p2p_sess_free(s);
    v2s_names_forget(s);
    free(s->fp);
    free(s);
}

/* Tear down one closing session; 1 if done, 0 to retry later (output still
 * flowing, or jobs out). */
static int finish_close(v2srv *v, v2s_sess *s)
{
    if (s->conn != NULL) {
        /* Give a final error or KILL a moment to arrive. */
        if (tp_conn_stream_pending(s->conn) > 0 && v2s_wall_ms(v) - s->created_ms < CLOSE_GRACE_MS && !v->stopping)
            return 0;
        tp_conn_set_user(s->conn, NULL);
        tp_conn_close(s->conn, TP_CLOSE_APP, s->close_why ? s->close_why : TE(server_v2_log_closed_unknown));
        s->conn = NULL;
    }
    if (s->virt != NULL) {
        if (s->logged_in) { /* once: this may run again, and the slot is somebody else's by then */
            s->logged_in = 0;
            world_remove(v->wd, s->slot, s->unbind_reason ? s->unbind_reason : V2_UNBIND_LOGOFF);
            s->slot = WORLD_NONE;
            v2s_bridge_leave(s);
            v2s_idmap_del(&v->ids, s->id, s);
        }
    } else if (s->logged_in) {
        v2s_voice_drop(s);
        if (s->in_log)
            log_info(TE(server_v2_log_left), s->label, (unsigned long long)s->id, s->cid,
                     s->close_why ? s->close_why : "");
        s->logged_in = 0;
        v2s_sbx_left(v, s->id);
        v2s_p2p_leave(s);
        if (s->slot != WORLD_NONE)
            world_remove(v->wd, s->slot, s->unbind_reason ? s->unbind_reason : V2_UNBIND_TIMEOUT);
        s->slot = WORLD_NONE;
        v2s_bridge_leave(s);
        /* A dropped session may come back: its sectors and plan wait. An
         * orderly logoff or a kill gives them up. */
        notify_session(s, V2SRV_SESSION_DOWN, 0, !s->release_sectors && s->unbind_reason != V2_UNBIND_KILLED);
        v2s_sectors_leave(s, !s->release_sectors && s->unbind_reason != V2_UNBIND_KILLED);
        /* However it ended, its plan stays stored under its account and
         * label, and relinks within the window from now. */
        v2s_fp_detach(s);
        v2s_idmap_del(&v->ids, s->id, s);
    }
    if (s->pending_jobs > 0)
        return 0;
    unlink_sess(v, s);
    sess_free(s);
    return 1;
}

void v2s_close_pending(v2srv *v)
{
    v2s_sess **pp = &v->closing;
    while (*pp) {
        v2s_sess *s = *pp, *next = s->close_next;
        if (finish_close(v, s)) /* freed s */
            *pp = next;
        else
            pp = &s->close_next;
    }
}

/* ---- resume tokens --------------------------------------------------------------------- */

/* The keys resume tokens are signed with (out[0]) and checked against. */
size_t v2s_token_keys(v2srv *v, uint8_t (*out)[32])
{
    size_t n = 0;
    if (v->cfg.token_keys != NULL) {
        n = v->cfg.token_keys(v->cfg.token_keys_ud, out, V2S_TOKEN_KEYS - 1u);
        if (n > V2S_TOKEN_KEYS - 1u)
            n = V2S_TOKEN_KEYS - 1u;
    }
    /* The key of this server's own: signs while no other is given, and
     * still verifies what it signed before. */
    memcpy(out[n], v->resume_key, 32);
    return n + 1u;
}

/* version(1) id(8) cid(4) role(1) rating(1) max_rating(1) expiry_s(8) nonce(8) label_len(1) label
 * mac(16)
 *
 * The first half of the nonce is the account's epoch (killed.c), where a server
 * of an older release has random bits too: so either takes the other's. */
static size_t token_make(v2srv *v, const v2s_sess *s, uint32_t life_s, uint8_t *out)
{
    uint8_t mac[32];
    uint64_t expiry = (uint64_t)(v2s_unix_ms(v) / 1000) + life_s + V2S_TOKEN_REFRESH_MS / 1000u;
    uint64_t nonce;
    uint32_t once = 0;
    size_t n = 0, i, ll = strlen(s->label);
    (void)crypto_random(&once, sizeof once);
    nonce = (uint64_t)s->epoch << 32 | once;
    out[n++] = TOKEN_VERSION;
    for (i = 0; i < 8; i++)
        out[n++] = (uint8_t)(s->id >> (56u - 8u * i));
    for (i = 0; i < 4; i++)
        out[n++] = (uint8_t)((uint32_t)s->cid >> (24u - 8u * i));
    out[n++] = s->role;
    out[n++] = (uint8_t)s->rating;
    out[n++] = (uint8_t)s->max_rating;
    for (i = 0; i < 8; i++)
        out[n++] = (uint8_t)(expiry >> (56u - 8u * i));
    for (i = 0; i < 8; i++)
        out[n++] = (uint8_t)(nonce >> (56u - 8u * i));
    out[n++] = (uint8_t)ll;
    memcpy(out + n, s->label, ll);
    n += ll;
    {
        uint8_t keys[V2S_TOKEN_KEYS][32];
        size_t nk = v2s_token_keys(v, keys);
        hmac_sha256(keys[0], sizeof keys[0], out, n, mac);
        crypto_wipe_mem(keys, sizeof keys[0] * nk);
    }
    memcpy(out + n, mac, TOKEN_MAC_LEN);
    return n + TOKEN_MAC_LEN;
}

typedef struct {
    uint64_t id, expiry, nonce;
    uint32_t epoch;
    int cid, rating, max_rating;
    uint8_t role;
    char label[V2_LABEL_MAX + 1];
} token_info;

static int token_check(v2srv *v, slice t, token_info *ti)
{
    uint8_t mac[32];
    const uint8_t *p = (const uint8_t *)t.p;
    size_t n, i, ll;
    if (t.n < 33u + TOKEN_MAC_LEN || t.n > V2S_TOKEN_MAX || p[0] != TOKEN_VERSION)
        return -1;
    n = t.n - TOKEN_MAC_LEN;
    {
        uint8_t keys[V2S_TOKEN_KEYS][32];
        size_t nk = v2s_token_keys(v, keys), k;
        int ok = 0;
        for (k = 0; k < nk && !ok; k++) {
            hmac_sha256(keys[k], sizeof keys[k], p, n, mac);
            ok = crypto_ct_equal(mac, p + n, TOKEN_MAC_LEN);
        }
        crypto_wipe_mem(keys, sizeof keys[0] * nk);
        if (!ok)
            return -1;
    }
    memset(ti, 0, sizeof *ti);
    for (i = 0; i < 8; i++)
        ti->id = ti->id << 8 | p[1 + i];
    {
        uint32_t c = 0;
        for (i = 0; i < 4; i++)
            c = c << 8 | p[9 + i];
        ti->cid = (int)(c & 0x7fffffffu);
    }
    ti->role = p[13];
    ti->rating = p[14];
    ti->max_rating = p[15];
    for (i = 0; i < 8; i++)
        ti->expiry = ti->expiry << 8 | p[16 + i];
    for (i = 0; i < 8; i++)
        ti->nonce = ti->nonce << 8 | p[24 + i];
    ti->epoch = (uint32_t)(ti->nonce >> 32);
    ll = p[32];
    if (ll < V2_LABEL_MIN || ll > V2_LABEL_MAX || 33u + ll != n)
        return -1;
    memcpy(ti->label, p + 33, ll);
    ti->label[ll] = '\0';
    return 0;
}

void v2s_send_token(v2s_sess *s, unsigned keep_s)
{
    v2srv *v = s->srv;
    uint32_t life = keep_s > v->cfg.resume_lifetime_s ? keep_s : v->cfg.resume_lifetime_s;
    uint8_t tok[V2S_TOKEN_MAX];
    size_t n = token_make(v, s, life, tok);
    v2_msg m;
    v2_msg_init(&m, V2_MSG_RESUME_TOKEN);
    m.u.resume_token.token = slice_make((const char *)tok, n);
    m.u.resume_token.lifetime_s = life;
    (void)v2s_send(s, &m);
    if (s->conn)
        (void)tp_conn_set_resume_token(s->conn, tok, n);
    s->token_ms = v2s_wall_ms(v);
}

static void send_token(v2s_sess *s) { v2s_send_token(s, 0); }

/* 1 if the nonce was unused (and is now used). */
/* ---- hashed lookups (resume nonces, login addresses) ------------------------------------- */

static uint64_t mix64(uint64_t x)
{
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ull;
    return x ^ (x >> 33);
}

static uint64_t nonce_hash(const v2srv *v, size_t i) { return mix64(v->nonces[i].nonce); }

static uint64_t str_hash(const char *k)
{
    uint64_t h = 14695981039346656037ull; /* FNV-1a, then mixed */
    while (*k)
        h = (h ^ (uint8_t)*k++) * 1099511628211ull;
    return mix64(h);
}

static uint64_t addr_hash(const v2srv *v, size_t i) { return str_hash(v->addrs[i].key); }

static void ix_put(uint32_t *ix, size_t cap, uint64_t h, size_t i)
{
    size_t m = cap - 1u, p = (size_t)h & m;
    while (ix[p] != 0)
        p = (p + 1u) & m;
    ix[p] = (uint32_t)(i + 1u);
}

/* Make the index fit n entries and fill it from entries 0..n-1 (after a
 * compaction or growth); on failure drop it (lookups then scan). */
static void ix_rebuild(const v2srv *v, uint32_t **ix, size_t *cap, size_t n, uint64_t (*hash)(const v2srv *, size_t))
{
    size_t want = 64u, i;
    while (want < 2u * n + 2u)
        want *= 2u;
    if (*ix == NULL || want > *cap) {
        uint32_t *nx = realloc(*ix, want * sizeof *nx);
        if (nx == NULL) {
            free(*ix);
            *ix = NULL;
            *cap = 0;
            return;
        }
        *ix = nx;
        *cap = want;
    }
    memset(*ix, 0, *cap * sizeof **ix);
    for (i = 0; i < n; i++)
        ix_put(*ix, *cap, hash(v, i), i);
}

/* Entry n was appended: index it, growing first if the table is half full. */
static void ix_added(const v2srv *v, uint32_t **ix, size_t *cap, size_t n, uint64_t (*hash)(const v2srv *, size_t))
{
    if (*ix == NULL || 2u * (n + 1u) + 2u > *cap)
        ix_rebuild(v, ix, cap, n + 1u, hash);
    else
        ix_put(*ix, *cap, hash(v, n), n);
}

/* 1 if the resume token's nonce is unused here (now taken), or was used by
 * the same client (key: its transport key on this connection): the answer to
 * that resume, with the token that replaced it, never reached it (the
 * connection died first), so it asks again with the one it has. A token
 * taken from someone else does not come with their transport key. */
static int same_key(const uint8_t *a, int have, const uint8_t *b) { return have && b && memcmp(a, b, 32) == 0; }

static int nonce_take(v2srv *v, uint64_t nonce, uint64_t expiry, const uint8_t *key)
{
    size_t i;
    if (v->nonce_ix != NULL) {
        size_t m = v->nonce_ixcap - 1u, p = (size_t)mix64(nonce) & m;
        for (; v->nonce_ix[p] != 0; p = (p + 1u) & m)
            if (v->nonces[v->nonce_ix[p] - 1u].nonce == nonce)
                return same_key(v->nonces[v->nonce_ix[p] - 1u].key, v->nonces[v->nonce_ix[p] - 1u].have_key, key);
    } else {
        for (i = 0; i < v->nnonces; i++)
            if (v->nonces[i].nonce == nonce)
                return same_key(v->nonces[i].key, v->nonces[i].have_key, key);
    }
    if (v->nnonces == v->capnonces) {
        size_t ncap = v->capnonces ? v->capnonces * 2u : 64u;
        void *nn = realloc(v->nonces, ncap * sizeof *v->nonces);
        if (nn == NULL)
            return 0;
        v->nonces = nn;
        v->capnonces = ncap;
    }
    v->nonces[v->nnonces].nonce = nonce;
    v->nonces[v->nnonces].until = (long long)expiry;
    v->nonces[v->nnonces].have_key = key != NULL;
    if (key != NULL)
        memcpy(v->nonces[v->nnonces].key, key, 32);
    ix_added(v, &v->nonce_ix, &v->nonce_ixcap, v->nnonces, nonce_hash);
    v->nnonces++;
    return 1;
}

/* ---- login ------------------------------------------------------------------------------- */

static void copy_slice(char *dst, size_t cap, slice v)
{
    size_t n = v.n < cap - 1u ? v.n : cap - 1u;
    memcpy(dst, v.p, n);
    dst[n] = '\0';
}

void v2s_world_info(const v2s_sess *s, world_info *in)
{
    memset(in, 0, sizeof *in);
    in->kind = s->role;
    in->flags = v2s_owns_sector(s) ? V2_BIND_VERIFIED_ATC : 0u;
    memcpy(in->label, s->label, sizeof in->label);
    in->cid = (uint32_t)s->cid;
    in->rating = (uint8_t)s->rating;
    in->sim_type = s->sim_type;
    memcpy(in->aircraft, s->aircraft, sizeof in->aircraft);
    memcpy(in->real_name, s->real_name, sizeof in->real_name);
}

/* What the person reads from here on: the first language of these that this
 * server has. */
static void language_settle(v2s_sess *s)
{
    text_lang l = s->lang_chosen ? s->lang_asked : -1;
    if (l < 0)
        l = text_lang_find(s->account_lang);
    if (l < 0)
        l = s->lang_asked;
    if (l < 0)
        l = TEXT_ENGLISH;
    if (l == s->lang)
        return;
    s->lang = l;
    if (s->peer != NULL)
        fsd_peer_set_language(s->peer, l);
    v2s_sbx_language(s);
}

static void account_language(v2s_sess *s, const char *tag)
{
    v2s_strcpy(s->account_lang, sizeof s->account_lang, tag);
    s->lang_known = 1;
    language_settle(s);
}

void v2s_on_language(v2s_sess *s, const v2_language *m)
{
    char tag[V2_LANGUAGE_MAX + 1u];
    copy_slice(tag, sizeof tag, m->tag);
    s->lang_asked = text_lang_find(tag);
    s->lang_chosen = m->chosen;
    language_settle(s);
}

/* The account's, for a program that has none chosen. */
static void send_language(v2s_sess *s)
{
    v2_msg m;
    if (!s->lang_known || !(s->client_caps & V2_CAP_LANGUAGE))
        return;
    v2_msg_init(&m, V2_MSG_LANGUAGE);
    m.u.language.tag = slice_cstr(s->account_lang);
    m.u.language.chosen = s->account_lang[0] != '\0';
    (void)v2s_send(s, &m);
}

void v2srv_account_language(v2srv *v, int cid, const char *tag)
{
    v2s_sess *s;
    for (s = v->all; s; s = s->all_next)
        if (s->state == VS_ONLINE && s->virt == NULL && s->cid == cid) {
            account_language(s, tag);
            send_language(s);
        }
}

/* s goes on with the connection of the client that `with` is. */
static void language_takeover(v2s_sess *s, const v2s_sess *with)
{
    s->lang_asked = with->lang_asked;
    s->lang_chosen = with->lang_chosen;
    language_settle(s);
}

static void send_admin_notice(v2s_sess *s)
{
    v2srv *v = s->srv;
    const char *text;
    v2_msg m;
    if (s->max_rating < 12 || v->cfg.admin_notice == NULL) /* the account holds ADM (12) */
        return;
    text = v->cfg.admin_notice(v->cfg.admin_notice_ctx, s->lang);
    if (text == NULL || *text == '\0' || strlen(text) > 1024)
        return;
    v2_msg_init(&m, V2_MSG_SERVER_NOTICE);
    m.u.notice.kind = V2_NOTICE_MOTD;
    m.u.notice.text = slice_cstr(text);
    if (v2_text_valid(m.u.notice.text))
        (void)v2s_send(s, &m);
}

/* One notice for each line; clients show an empty one for a blank line, so
 * those are left out. */
static void send_motd(v2s_sess *s)
{
    v2srv *v = s->srv;
    const char *text = v->cfg.motd ? v->cfg.motd(v->cfg.motd_ctx) : NULL;
    slice rest = slice_cstr(text ? text : ""), line;
    v2_msg m;
    v2_msg_init(&m, V2_MSG_SERVER_NOTICE);
    m.u.notice.kind = V2_NOTICE_MOTD;
    if (!slice_next_line(&rest, &line))
        line = slice_cstr(TL(s->lang, server_v2_greeting));
    do {
        m.u.notice.text = slice_make(line.p, line.n > 1024 ? 1024 : line.n);
        if (v2_text_valid(m.u.notice.text))
            (void)v2s_send(s, &m);
    } while (slice_next_line(&rest, &line));
    send_admin_notice(s);
}

static void notify_session(v2s_sess *s, int event, int resumed, int held)
{
    v2srv *v = s->srv;
    v2srv_session_info si;
    char ip[64];
    if (v->cfg.hooks.session == NULL)
        return;
    memset(&si, 0, sizeof si);
    si.id = s->id;
    si.label = s->label;
    si.cid = s->cid;
    si.rating = s->rating;
    si.role = s->role;
    si.facility = s->facility;
    si.resumed = resumed;
    si.held = held;
    v2srv_bare_ip(s->ip, ip);
    si.ip = ip;
    v->cfg.hooks.session(v->cfg.hooks.ud, event, &si);
}

void v2s_session_changed(v2s_sess *s) { notify_session(s, V2SRV_SESSION_UPDATE, 0, 0); }

static int send_raw(v2s_sess *s, const uint8_t *p, size_t n)
{
    size_t before;
    if (s->conn == NULL)
        return -1;
    before = tp_conn_stream_pending(s->conn);
    if (tp_conn_send_message(s->conn, p, n) != 0)
        return -1;
    s->written += tp_conn_stream_pending(s->conn) - before;
    s->srv->st.messages_out++;
    return 0;
}

/* An account that came online more often than log_each allows. */
static void say_logins(int cid, unsigned long long more) { log_info(TE(server_v2_log_logged_in_more), cid, more); }

/* Online: id assigned, identity set. */
static void go_online(v2s_sess *s, int resumed)
{
    v2srv *v = s->srv;
    const char *role;
    world_info in;
    v2_msg m;
    v2_demand d;
    if (v2s_idmap_add(&v->ids, s->id, s) != 0) {
        login_fail(s, V2_EC_INTERNAL, TR(server_v2_login_session_id_used));
        return;
    }
    v2s_world_info(s, &in);
    s->slot = world_add(v->wd, s->id, WE_V2, &in, s);
    if (s->slot == WORLD_NONE) {
        v2s_idmap_del(&v->ids, s->id, s);
        login_fail(s, V2_EC_SERVER_FULL, TR(server_v2_login_no_room));
        return;
    }
    v2_demand_default(V2_TIER_A, 0, &d);
    v2_validator_init(&s->val, d.ceiling_mhz);
    v2_hist_init(&s->hist);
    s->state = VS_ONLINE;
    s->logged_in = 1;
    v->nonline++;
    count_online(s, 1);
    tp_conn_set_rx_limits(s->conn, CLIENT_PPS, 0);
    s->next_fsd_pos = v2s_now_ms(v);
    v2_msg_init(&m, V2_MSG_LOGIN_RESULT);
    m.u.login_result.result = V2_EC_OK;
    m.u.login_result.session = s->id;
    m.u.login_result.cid = (uint32_t)s->cid;
    m.u.login_result.rating = (uint8_t)s->rating;
    m.u.login_result.role = s->role;
    m.u.login_result.message = slice_cstr(
        text_get(s->lang, resumed ? TR(server_v2_login_resumed) : TR(server_v2_login_welcome)));
    (void)v2s_send(s, &m);
    send_language(s);
    send_token(s);
    if (v->edge_list != NULL)
        (void)send_raw(s, v->edge_list, v->edge_list_len);
    v2s_voice_online(s);
    v2s_bridge_join(s);
    notify_session(s, V2SRV_SESSION_UP, resumed, 0);
    v2s_p2p_online(s);
    if (resumed) {
        v2s_sectors_resume(s);
        v->st.resumes++;
    } else {
        send_motd(s);
        v->st.logins++;
    }
    v2s_fp_lookup(s); /* its stored plan, if any, relinks */
    role = s->role == V2_ROLE_ATC ? "atc" : s->role == V2_ROLE_PILOT ? "pilot" : "observer";
    s->in_log = (uint8_t)log_each_ok(&v->online_log, s->cid, v2s_wall_ms(v), say_logins);
    if (!s->in_log)
        return;
    if (resumed)
        log_info(TE(server_v2_log_resumed), s->label, (unsigned long long)s->id, s->cid, role, s->ip);
    else
        log_info(TE(server_v2_log_logged_in), s->label, (unsigned long long)s->id, s->cid, role, s->ip);
}

/* As go_online, for a session of the server before (held.c): others see it, and
 * its client takes it over when it comes (resume). */
int v2s_hold(v2s_sess *s)
{
    v2srv *v = s->srv;
    world_info in;
    v2_demand d;
    if (v->stopping || v->draining || v2s_idmap_add(&v->ids, s->id, s) != 0)
        return -1;
    v2s_world_info(s, &in);
    s->slot = world_add(v->wd, s->id, WE_V2, &in, s);
    if (s->slot == WORLD_NONE) {
        v2s_idmap_del(&v->ids, s->id, s);
        return -1;
    }
    v2_demand_default(V2_TIER_A, 0, &d);
    v2_validator_init(&s->val, d.ceiling_mhz);
    v2_hist_init(&s->hist);
    s->created_ms = v2s_wall_ms(v);
    s->state = VS_ONLINE;
    s->logged_in = s->in_log = 1;
    link_sess(v, s);
    v->nsess++;
    v->nonline++;
    count_session(s, 1);
    count_online(s, 1);
    s->next_fsd_pos = v2s_now_ms(v);
    v2s_bridge_join(s);
    v2s_p2p_online(s);
    v2s_sectors_resume(s);
    s->fp_known = 1; /* controllers have its plan */
    v2s_fp_lookup(s);
    return 0;
}

typedef struct {
    gate_job g; /* the first member */
    pwg_try guard;
    v2s_sess *s;
    int cid;
    char secret[2048];
    size_t secret_len;
    fsd_auth_result res;
    fsd_auth_fn fn;
    void *ctx;
    store *db;
    long long now_s;
    char ip[64];
    int banned;
    int device;          /* LOGIN auth 3: secret = key (32) || signature (64) over hash */
    uint8_t hash[64];
    uint8_t dev_pub[32]; /* the device key, kept past the secret's wipe (peer to peer) */
} auth_job;

int v2srv_banned(store *db, int cid, const char *ip, long long now_s)
{
    store_ban b;
    char num[16];
    int rc;
    v2s_putu(num, sizeof num, 0, (unsigned long long)(cid > 0 ? cid : 0), 10);
    rc = store_ban_find(db, "cid", num, now_s, &b);
    if (rc == STORE_NOT_FOUND && ip[0])
        rc = store_ban_find(db, "ip", ip, now_s, &b);
    return rc == 0 ? 1 : rc == STORE_NOT_FOUND ? 0 : -1;
}

static void auth_run(job *j)
{
    auth_job *a = (auth_job *)j;
    if (a->device)
        memcpy(a->dev_pub, a->secret, 32);
    if (a->device)
        (void)v2s_devkey_check(a->db, a->cid, (const uint8_t *)a->secret, a->hash, (const uint8_t *)a->secret + 32,
                               &a->res);
    else if (a->fn)
        a->fn(a->ctx, a->cid, a->secret, a->secret_len, &a->res);
    a->g.then = a->res.then;
    if (a->res.ok && a->db != NULL && (a->banned = v2srv_banned(a->db, a->cid, a->ip, a->now_s)) < 0) {
        a->banned = a->res.ok = 0;
        a->res.unavailable = 1;
    }
}

static int over_session_limits(v2s_sess *s, int cid);

/* The account was changed after this login read it, and those who were online
 * have been sent away already: refused, and its client asks again by itself. */
static int changed_meanwhile(v2s_sess *s, int old)
{
    if (!old)
        return 0;
    login_fail(s, V2_EC_UNAVAILABLE, v2s_login_old_text(s->srv, s->cid));
    return 1;
}

/* A waiting check whose session has gone (timed out, closed) is not run. */
static int auth_stale(gate_job *g)
{
    return ((auth_job *)g)->s->state != VS_AUTH;
}

/* What came of the check, for the limits on attempts. */
static void auth_settle(auth_job *a)
{
    v2srv *v = a->s->srv;
    int known = a->g.ran && (a->res.ok || !a->res.unavailable);
    pwg_done(v->guard, &a->guard, !known ? PWG_UNCHECKED : a->res.ok ? PWG_RIGHT : PWG_WRONG, v2s_wall_ms(v));
}

static void auth_done(job *j)
{
    auth_job *a = (auth_job *)j;
    v2s_sess *s = a->s;
    v2srv *v = s->srv;
    fsd_auth_result res = a->res;
    int banned = a->banned, device = a->device, ran = a->g.ran;
    uint8_t dev_pub[32];
    memcpy(dev_pub, a->dev_pub, sizeof dev_pub);
    v->auth_inflight--;
    auth_settle(a);
    crypto_wipe_mem(a, sizeof *a); /* a check that never ran still holds the secret */
    free(a);
    s->pending_jobs--;
    if (s->state != VS_AUTH)
        return;
    if (!ran) {
        v->st.login_busy++;
        login_fail(s, V2_EC_UNAVAILABLE, TR(server_v2_login_busy));
        return;
    }
    if (!res.ok && res.unavailable) {
        /* Nobody knows whether the password is right. */
        login_fail(s, V2_EC_UNAVAILABLE, TR(server_v2_login_unavailable));
        return;
    }
    if (!res.ok) {
        login_fail(s, V2_EC_AUTH_FAILED, TR(server_v2_login_bad_credentials));
        return;
    }
    account_language(s, res.language); /* the refusals below are in it too */
    /* The same account checks as a plaintext login, and bans. */
    if (banned || res.max_rating < 1 || s->rating < 1) {
        login_fail(s, V2_EC_SUSPENDED, TR(server_v2_login_suspended));
        return;
    }
    if (s->rating > res.max_rating) {
        login_fail(s, V2_EC_RATING_TOO_HIGH, TR(server_v2_login_level_too_high));
        return;
    }
    if (changed_meanwhile(s, v2srv_login_old(v, s->cid, res.epoch)))
        return;
    s->max_rating = res.max_rating;
    s->epoch = res.epoch;
    if (v->stopping || v->draining) {
        login_fail(s, V2_EC_SERVER_FULL, TR(server_v2_login_shutting_down));
        return;
    }
    if (over_session_limits(s, s->cid)) /* again: others got in while the check ran */
        return;
    s->id = v2s_new_session_id(v);
    if (s->id == 0) {
        login_fail(s, V2_EC_INTERNAL, TR(server_v2_login_no_session_id));
        return;
    }
    go_online(s, 0);
    if (device && s->state == VS_ONLINE)
        v2s_p2p_device_ok(s, dev_pub); /* the login proved the device key */
}

/* The control plane checked the credentials (hooks.login). */
typedef struct {
    v2srv *v;
    v2s_sess *s; /* kept alive by pending_jobs */
    pwg_try guard;
    uint32_t kills; /* v2srv_kills when the core was asked */
} hook_login;

static void hook_login_done(void *ctx, const v2srv_login_res *r)
{
    hook_login *h = ctx;
    v2srv *v = h->v;
    v2s_sess *s = h->s;
    uint32_t kills = h->kills;
    v->auth_inflight--;
    pwg_done(v->guard, &h->guard,
             r->result == V2SRV_LOGIN_OK || r->result == V2SRV_LOGIN_BANNED ? PWG_RIGHT
             : r->result == V2SRV_LOGIN_BAD                                 ? PWG_WRONG
                                                                            : PWG_UNCHECKED,
             v2s_wall_ms(v));
    free(h);
    s->pending_jobs--;
    if (s->state != VS_AUTH)
        return;
    if (r->result == V2SRV_LOGIN_UNAVAILABLE) {
        login_fail(s, V2_EC_UNAVAILABLE, TR(server_v2_login_unavailable));
        return;
    }
    if (r->result == V2SRV_LOGIN_BUSY) {
        v->st.login_busy++;
        login_fail(s, V2_EC_UNAVAILABLE, TR(server_v2_login_busy));
        return;
    }
    if (r->result == V2SRV_LOGIN_GUESSED) {
        login_fail(s, V2_EC_SERVER_FULL, TR(server_v2_login_guessed));
        return;
    }
    if (r->result == V2SRV_LOGIN_BAD) {
        login_fail(s, V2_EC_AUTH_FAILED, TR(server_v2_login_bad_credentials));
        return;
    }
    account_language(s, r->language);
    if (r->result == V2SRV_LOGIN_BANNED || r->max_rating < 1 || s->rating < 1) {
        login_fail(s, V2_EC_SUSPENDED, TR(server_v2_login_suspended));
        return;
    }
    if (s->rating > r->max_rating) {
        login_fail(s, V2_EC_RATING_TOO_HIGH, TR(server_v2_login_level_too_high));
        return;
    }
    if (r->has_epoch && changed_meanwhile(s, v2s_core_login_old(v, s->cid, r->epoch, kills)))
        return;
    s->max_rating = r->max_rating;
    s->epoch = v2s_login_epoch(v, s->cid, r->has_epoch, r->epoch);
    if (v->stopping || v->draining) {
        login_fail(s, V2_EC_SERVER_FULL, TR(server_v2_login_shutting_down));
        return;
    }
    if (over_session_limits(s, s->cid)) /* again: others got in while the check ran */
        return;
    s->id = v2s_new_session_id(v);
    if (s->id == 0) {
        login_fail(s, V2_EC_INTERNAL, TR(server_v2_login_no_session_id));
        return;
    }
    go_online(s, 0);
}

static v2s_addr *addr_find(v2srv *v, const char *key)
{
    size_t i;
    if (v->addr_ix != NULL) {
        size_t m = v->addr_ixcap - 1u, p = (size_t)str_hash(key) & m;
        for (; v->addr_ix[p] != 0; p = (p + 1u) & m)
            if (strcmp(v->addrs[v->addr_ix[p] - 1u].key, key) == 0)
                return &v->addrs[v->addr_ix[p] - 1u];
        return NULL;
    }
    for (i = 0; i < v->naddrs; i++)
        if (strcmp(v->addrs[i].key, key) == 0)
            return &v->addrs[i];
    return NULL;
}

/* The entry for key, made if missing; NULL only when memory runs out. The
 * pointer is good until the next addr_get. */
static v2s_addr *addr_get(v2srv *v, const char *key)
{
    v2s_addr *a = addr_find(v, key);
    if (a != NULL)
        return a;
    if (v->naddrs == v->capaddrs) {
        size_t ncap = v->capaddrs ? v->capaddrs * 2u : 64u;
        v2s_addr *na = realloc(v->addrs, ncap * sizeof *na);
        if (na == NULL)
            return NULL;
        v->addrs = na;
        v->capaddrs = ncap;
    }
    a = &v->addrs[v->naddrs];
    memset(a, 0, sizeof *a);
    memcpy(a->key, key, strlen(key) < sizeof a->key ? strlen(key) + 1u : sizeof a->key - 1u);
    ix_added(v, &v->addr_ix, &v->addr_ixcap, v->naddrs, addr_hash);
    v->naddrs++;
    return a;
}

/* Sessions per address (max_per_ip): off without a limit, and with every
 * per-address limit lifted (login_burst 0, load tests). */
static int per_ip_on(const v2srv *v) { return v->cfg.max_per_ip != 0 && v->cfg.login_burst != 0; }

/* The key of the IPv6 /48 that ipkey (a /64: "2001:0db8:0001:0002::/64") is in. 0: IPv4. */
static int net_key(const char *ipkey, char out[64])
{
    if (strchr(ipkey, ':') == NULL)
        return 0;
    memcpy(out, ipkey, 14);
    memcpy(out + 14, "::/48", 6);
    return 1;
}

/* One more (on) or one less of what (AC_*) from this address and its /48. 0,
 * or -1: there is no memory to count it. */
static int addr_count(v2srv *v, const char *ipkey, int what, int on)
{
    char net[64];
    v2s_addr *a = on ? addr_get(v, ipkey) : addr_find(v, ipkey);
    if (a == NULL)
        return -1;
    if (on)
        a->n[what]++;
    else if (a->n[what] > 0)
        a->n[what]--;
    if (net_key(ipkey, net) && (a = on ? addr_get(v, net) : addr_find(v, net)) != NULL) {
        if (on)
            a->n[what]++;
        else if (a->n[what] > 0)
            a->n[what]--;
    }
    return 0;
}

/* Are there most or more of what from this address? 2: from its /48, NET_TIMES as many. */
static int addr_full(v2srv *v, const char *ipkey, int what, size_t most)
{
    char net[64];
    const v2s_addr *a = addr_find(v, ipkey);
    if (a != NULL && a->n[what] >= most)
        return 1;
    return net_key(ipkey, net) && (a = addr_find(v, net)) != NULL && a->n[what] >= most * NET_TIMES ? 2 : 0;
}

static void count_session(v2s_sess *s, int on)
{
    if (!s->counted == !on || (on && !per_ip_on(s->srv)) || addr_count(s->srv, s->ipkey, AC_SESSIONS, on) != 0)
        return;
    s->counted = (uint8_t)(on != 0);
}

static void count_online(v2s_sess *s, int on)
{
    if (!s->online_counted == !on || (on && !per_ip_on(s->srv)) || addr_count(s->srv, s->ipkey, AC_ONLINE, on) != 0)
        return;
    s->online_counted = (uint8_t)(on != 0);
}

/* ---- connections that say nothing ---- */

static void quiet_end(v2s_sess *s)
{
    v2srv *v = s->srv;
    if (!s->quiet)
        return;
    s->quiet = 0;
    if (s->quiet_prev != NULL)
        s->quiet_prev->quiet_next = s->quiet_next;
    else
        v->quiet_head = s->quiet_next;
    if (s->quiet_next != NULL)
        s->quiet_next->quiet_prev = s->quiet_prev;
    else
        v->quiet_tail = s->quiet_prev;
    s->quiet_prev = s->quiet_next = NULL;
    v->nquiet--;
    if (per_ip_on(v))
        (void)addr_count(v, s->ipkey, AC_QUIET, 0);
}

/* The handshake is done, and now the client logs in: it takes one round trip.
 * Whoever wants to fill the server does not. So there is room for quiet_max
 * of them, and for max_per_ip from one address; past that the one that has
 * said nothing for the longest time goes, never the new one. */
static void quiet_add(v2s_sess *s)
{
    v2srv *v = s->srv;
    v2s_sess *q = NULL;
    int full = per_ip_on(v) ? addr_full(v, s->ipkey, AC_QUIET, v->cfg.max_per_ip) : 0;
    if (full) {
        size_t n = full == 1 ? strlen(s->ipkey) : 14u;
        for (q = v->quiet_head; q != NULL && strncmp(q->ipkey, s->ipkey, n) != 0;)
            q = q->quiet_next;
    } else if (v->nquiet >= v->quiet_max) {
        q = v->quiet_head;
    }
    if (q != NULL) {
        v->st.quiet_ended++;
        v2s_fatal(q, V2_EC_AUTH_TIMEOUT, 0, TR(server_v2_login_timed_out));
    }
    s->quiet = 1;
    s->quiet_next = NULL;
    s->quiet_prev = v->quiet_tail;
    if (v->quiet_tail != NULL)
        v->quiet_tail->quiet_next = s;
    else
        v->quiet_head = s;
    v->quiet_tail = s;
    v->nquiet++;
    if (per_ip_on(v))
        (void)addr_count(v, s->ipkey, AC_QUIET, 1);
}

/* Has this account most or more sessions online from the address of s? */
static int account_full(const v2s_sess *s, int cid, size_t most)
{
    const v2srv *v = s->srv;
    const v2s_sess *o;
    size_t n = 0;
    for (o = v->all; o != NULL && n < most; o = o->all_next)
        n += o->cid == cid && o->online_counted && strcmp(o->ipkey, s->ipkey) == 0;
    return n >= most;
}

/* A new session online here would be over a limit: refused (1), else 0. Not for
 * a resume that takes over a session still here (it is already counted). cid:
 * whose it will be; 0: not proven yet. */
static int over_session_limits(v2s_sess *s, int cid)
{
    v2srv *v = s->srv;
    if (v->cfg.max_sessions && v->nonline >= v->cfg.max_sessions) {
        v->st.refused_full++;
        login_fail(s, V2_EC_SERVER_FULL, TR(server_v2_login_full));
        return 1;
    }
    if (per_ip_on(v) && addr_full(v, s->ipkey, AC_ONLINE, v->cfg.max_per_ip)) {
        v->st.refused_per_ip++;
        login_fail(s, V2_EC_UNAVAILABLE, TR(server_v2_login_too_many_from_address)); /* its client tries again */
        return 1;
    }
    /* Looked for only where there are so many at all. */
    if (per_ip_on(v) && cid > 0 && v->cfg.max_per_account != 0 &&
        addr_full(v, s->ipkey, AC_ONLINE, v->cfg.max_per_account) == 1 && account_full(s, cid, v->cfg.max_per_account)) {
        v->st.refused_per_account++;
        login_fail(s, V2_EC_SERVER_FULL, TR(server_v2_login_too_many_of_account));
        return 1;
    }
    return 0;
}

/* New password checks would be refused now (shed, or the gate full). */
static int auth_busy(v2srv *v)
{
    if (jobgate_shedding(v->gate))
        return 1;
    if (v->cfg.hooks.login != NULL) /* the core checks: bound what waits for it */
        /* As many as may wait there for a check, and as many again: there may
         * be some that need none. */
        return v->cfg.auth_concurrency != 0 &&
               v->auth_inflight >= 2u * (v->cfg.auth_concurrency + v->cfg.auth_queue);
    return jobgate_check(v->gate) != JOBGATE_OK;
}

/* A resume is not limited here: its token cannot be guessed, and looking at one
 * costs next to nothing beside the handshake before it. */
static void resume(v2s_sess *s, const v2_login *lg)
{
    v2srv *v = s->srv;
    token_info ti;
    v2s_sess *old;
    char ip[64];
    if (token_check(v, lg->secret, &ti) != 0 || (uint64_t)(v2s_unix_ms(v) / 1000) > ti.expiry ||
        ti.cid != (int)lg->cid) {
        v->st.resume_failures++;
        login_fail(s, V2_EC_RESUME_EXPIRED, TR(server_v2_login_resume_expired));
        return;
    }
    if (v2s_kill_told(s, ti.id))
        return;
    if (v2s_was_killed(v, ti.id) || v2s_account_old(v, ti.cid, ti.epoch)) {
        v->st.resume_failures++;
        login_fail(s, V2_EC_RESUME_EXPIRED, TR(server_v2_login_resume_expired));
        return;
    }
    old = v2s_find(v, ti.id);
    if (old != NULL && old->virt != NULL) { /* no token names one */
        login_fail(s, V2_EC_RESUME_EXPIRED, TR(server_v2_login_resume_expired));
        return;
    }
    /* Taking over a session still online here adds nothing; anything else
     * is a new session here and meets the limits (before the token is used
     * up, so it still works elsewhere). */
    if ((old == NULL || old->state != VS_ONLINE) && over_session_limits(s, ti.cid))
        return;
    if (!pwg_again(v->guard, ti.cid, PWG_LANE_V2, v2s_wall_ms(v))) {
        login_fail(s, V2_EC_UNAVAILABLE, TR(server_v2_login_too_often));
        return;
    }
    /* With its session: half of the nonce is the same in all tokens of an epoch. */
    if (!nonce_take(v, ti.nonce ^ mix64(ti.id), ti.expiry, v2s_p2p_conn_key(s))) {
        v->st.resume_failures++;
        login_fail(s, V2_EC_RESUME_EXPIRED, TR(server_v2_login_resume_used));
        return;
    }
    v2srv_bare_ip(s->ip, ip);
    pwg_known(v->guard, ti.cid, ip, v2s_wall_ms(v));
    s->id = ti.id;
    s->cid = ti.cid;
    s->role = ti.role;
    s->rating = ti.rating;
    s->max_rating = ti.max_rating;
    s->epoch = ti.epoch;
    memcpy(s->label, ti.label, sizeof s->label);
    old = v2s_find(v, ti.id);
    if (old != NULL && old->closing_queued) {
        /* Already going: finish it now, and this login starts afresh. */
        if (old->lang_known)
            account_language(s, old->account_lang);
        if (old->conn) {
            tp_conn_set_user(old->conn, NULL);
            tp_conn_close(old->conn, TP_CLOSE_APP, TE(server_v2_log_closed_resumed_elsewhere));
            old->conn = NULL;
        }
        v2s_close_pending(v);
        if (v2s_find(v, ti.id) != NULL) {
            login_fail(s, V2_EC_UNAVAILABLE, TR(server_v2_login_resume_busy));
            return;
        }
        old = NULL;
    }
    if (old != NULL && old != s) {
        /* The old connection has not timed out yet: this one takes over.
         * Its world entity and peer stay (others keep their handles); only
         * what the client was told is forgotten. */
        tp_conn *nc = s->conn;
        if (old->conn) {
            tp_conn_set_user(old->conn, NULL);
            tp_conn_close(old->conn, TP_CLOSE_APP, TE(server_v2_log_closed_resumed_elsewhere));
        }
        old->conn = nc;
        tp_conn_set_rx_limits(nc, CLIENT_PPS, 0);
        tp_conn_set_user(nc, old);
        if (strcmp(old->ipkey, s->ipkey) != 0) {
            /* It counts against the address it now comes from. */
            int was_online = old->online_counted, was_counted = old->counted;
            count_online(old, 0);
            count_session(old, 0);
            memcpy(old->ipkey, s->ipkey, sizeof old->ipkey);
            memcpy(old->ip, s->ip, sizeof old->ip);
            if (was_counted)
                count_session(old, 1);
            if (was_online)
                count_online(old, 1);
        }
        v2s_p2p_takeover(old, s);
        s->conn = NULL;
        old->written = 0;
        old->demand_cookie = 0;
        old->have_disc = 0;
        old->client_proto = s->client_proto;
        old->client_caps = s->client_caps;
        v2s_held_over(old);
        language_takeover(old, s);
        v2s_names_forget(old);
        v2_hist_init(&old->hist);
        if (old->slot != WORLD_NONE)
            (void)world_obs_reset(v->wd, old->slot);
        /* The handshake session itself goes away quietly. */
        s->closing_queued = 1;
        s->state = VS_CLOSING;
        s->close_why = TE(server_v2_log_closed_merged);
        s->close_next = v->closing;
        v->closing = s;
        {
            v2_msg m;
            v2_msg_init(&m, V2_MSG_LOGIN_RESULT);
            m.u.login_result.result = V2_EC_OK;
            m.u.login_result.session = old->id;
            m.u.login_result.cid = (uint32_t)old->cid;
            m.u.login_result.rating = (uint8_t)old->rating;
            m.u.login_result.role = old->role;
            m.u.login_result.message = slice_cstr(TL(old->lang, server_v2_login_resumed));
            (void)v2s_send(old, &m);
        }
        send_language(old);
        send_token(old);
        if (v->edge_list != NULL)
            (void)send_raw(old, v->edge_list, v->edge_list_len);
        v2s_voice_online(old);
        notify_session(old, V2SRV_SESSION_UP, 1, 0);
        v2s_sectors_resume(old);
        v2s_demand_resume(old);
        v2s_later_send(old);
        v->st.resumes++;
        if (log_each_ok(&v->online_log, old->cid, v2s_wall_ms(v), say_logins))
            log_info(TE(server_v2_log_resumed_new_connection), old->label, (unsigned long long)old->id);
        return;
    }
    if (s->role == V2_ROLE_PILOT && lg->label.n > 0 && v2s_label_ok(lg->label))
        copy_slice(s->label, sizeof s->label, lg->label);
    go_online(s, 1);
}

/* hooks.login: the core checks. */
static int login_ask_core(auth_job *a)
{
    v2s_sess *s = a->s;
    v2srv *v = s->srv;
    v2srv_login_req req;
    hook_login *h = calloc(1, sizeof *h);
    if (h == NULL)
        return -1;
    h->v = v;
    h->s = s;
    h->guard = a->guard;
    h->kills = v->kills;
    req.cid = a->cid;
    req.secret = (const uint8_t *)a->secret;
    req.secret_len = a->secret_len;
    req.ip = a->ip;
    req.device = a->device;
    req.hash = a->device ? a->hash : NULL;
    v->auth_inflight++;
    v->cfg.hooks.login(v->cfg.hooks.ud, &req, hook_login_done, h);
    crypto_wipe_mem(a, sizeof *a);
    free(a);
    return 0;
}

/* The limits on attempts have decided (net/pwguard.h): check the credentials,
 * or refuse the login. At once from v2s_login, or when others from the same
 * address are done. Takes the job. */
static void login_go(pwg_try *t, int verdict)
{
    auth_job *a = (auth_job *)(void *)((char *)t - offsetof(auth_job, guard));
    v2s_sess *s = a->s;
    v2srv *v = s->srv;
    uint8_t code = V2_EC_SERVER_FULL;
    text_ref why = TR(server_v2_login_too_many_attempts);
    if (verdict == PWG_CHECK) {
        if (s->state == VS_AUTH && !auth_busy(v)) {
            if (v->cfg.hooks.login != NULL) {
                if (login_ask_core(a) == 0)
                    return;
            } else {
                a->g.first = t->known;
                jobgate_from(&a->g, a->ip);
                v->auth_inflight++;
                if (jobgate_submit(v->gate, &a->g) == JOBGATE_OK)
                    return;
                v->auth_inflight--;
            }
        }
        pwg_done(v->guard, t, PWG_UNCHECKED, v2s_wall_ms(v));
        v->st.login_busy += s->state == VS_AUTH; /* else it has left */
        code = V2_EC_UNAVAILABLE;
        why = TR(server_v2_login_busy);
    } else if (verdict == PWG_ACCOUNT) {
        why = TR(server_v2_login_guessed);
    } else if (verdict == PWG_TOO_OFTEN) {
        code = V2_EC_UNAVAILABLE; /* its client tries again by itself */
        why = TR(server_v2_login_too_often);
    }
    crypto_wipe_mem(a, sizeof *a);
    free(a);
    s->pending_jobs--;
    if (verdict != PWG_GONE && s->state == VS_AUTH)
        login_fail(s, code, why);
}

static void rest_look(v2srv *v);

int v2s_label_ok(slice label) { return v2_label_valid(label) && !slice_eq_cstr(label, FSD_DESK_CALLSIGN); }

void v2s_login(v2s_sess *s, const v2_msg *m)
{
    v2srv *v = s->srv;
    const v2_login *lg = &m->u.login;
    auth_job *a;
    int verdict;
    if (s->state != VS_HELLO) {
        v2s_fatal(s, V2_EC_ALREADY_LOGGED_IN, V2_MSG_LOGIN, TR(server_v2_login_already_logged_in));
        return;
    }
    hello_end(s);
    if (v->resting) { /* its connection alone did not wake the server */
        v->now_us = v2s_clock_us(v);
        v->now_ms = v2s_now_ms(v);
        rest_look(v);
    }
    s->asked_cid = lg->cid <= 0x7fffffff ? (int)lg->cid : 0;
    if (v->draining || v->stopping || v->away) {
        /* It is back in a moment: the client tries again by itself. */
        login_fail(s, v->away ? V2_EC_UNAVAILABLE : V2_EC_SERVER_FULL, TR(server_v2_login_shutting_down));
        return;
    }
    if (lg->role < V2_ROLE_PILOT || lg->role > V2_ROLE_OBSERVER || lg->cid < 1 || lg->cid > 0x7fffffffu) {
        login_fail(s, V2_EC_SYNTAX, TR(server_v2_login_invalid));
        return;
    }
    if (!v2s_label_ok(lg->label)) {
        login_fail(s, V2_EC_LABEL_INVALID, TR(server_v2_login_label_invalid));
        return;
    }
    if (lg->auth != V2_AUTH_RESUME && auth_busy(v)) {
        /* Overloaded, or as many password checks waiting as the workers
         * finish in a few seconds (shared with FSD logins). Resumes need no password check and still go through. Clients
         * retry UNAVAILABLE later, with backoff. */
        v->st.login_busy++;
        login_fail(s, V2_EC_UNAVAILABLE, TR(server_v2_login_busy));
        return;
    }
    /* Session limits first; a resume is checked once it is known whether it
     * takes over a session still here. */
    if (lg->auth != V2_AUTH_RESUME && over_session_limits(s, 0))
        return;
    s->role = lg->role;
    s->cid = (int)lg->cid;
    s->rating = lg->rating;
    s->sim_type = lg->sim_type;
    s->fsd_rev = lg->fsd_rev;
    copy_slice(s->label, sizeof s->label, lg->label);
    copy_slice(s->real_name, sizeof s->real_name, lg->real_name);
    if (lg->auth == V2_AUTH_RESUME) {
        resume(s, lg);
        return;
    }
    if (lg->auth != V2_AUTH_PASSWORD && lg->auth != V2_AUTH_TOKEN && lg->auth != V2_AUTH_DEVICE) {
        login_fail(s, V2_EC_AUTH_FAILED, TR(server_v2_login_method_unsupported));
        return;
    }
    if (lg->secret.n == 0 || lg->secret.n >= sizeof a->secret ||
        (lg->auth == V2_AUTH_DEVICE && lg->secret.n != 96)) {
        login_fail(s, V2_EC_AUTH_FAILED, TR(server_v2_login_bad_credentials));
        return;
    }
    a = calloc(1, sizeof *a);
    if (a == NULL) {
        login_fail(s, V2_EC_SERVER_FULL, TR(server_v2_login_no_room));
        return;
    }
    a->g.base.run = auth_run;
    a->g.base.done = auth_done;
    a->g.owner = v;
    a->g.stale = auth_stale;
    a->g.then = JOBGATE_PLAIN;
    a->s = s;
    a->cid = s->cid;
    a->fn = v->cfg.auth;
    a->ctx = v->cfg.auth_ctx;
    a->db = v2s_db(v);
    a->now_s = v2s_unix_ms(v) / 1000;
    v2srv_bare_ip(s->ip, a->ip);
    memcpy(a->secret, lg->secret.p, lg->secret.n);
    a->secret_len = lg->secret.n;
    if (lg->auth == V2_AUTH_DEVICE) {
        a->device = 1;
        if (s->conn == NULL || tp_conn_handshake_hash(s->conn, a->hash) != 0) {
            crypto_wipe_mem(a, sizeof *a);
            free(a);
            login_fail(s, V2_EC_AUTH_FAILED, TR(server_v2_login_device_key_invalid));
            return;
        }
    }
    s->state = VS_AUTH;
    s->created_ms = v2s_wall_ms(v); /* since when it waits for its check */
    s->pending_jobs++;
    a->guard.cid = a->cid;
    a->guard.password = !a->device && !pwg_is_token(v->guard, a->secret, a->secret_len);
    a->guard.lane = PWG_LANE_V2;
    a->guard.elsewhere = v->cfg.hooks.login != NULL; /* the core keeps the account's limit */
    a->guard.owner = v;
    a->guard.go = login_go;
    verdict = pwg_ask(v->guard, &a->guard, a->ip, v2s_wall_ms(v));
    if (verdict != PWG_WAIT)
        login_go(&a->guard, verdict);
}

/* ---- transport events ----------------------------------------------------------------------- */

static void addr_text(const tp_addr *a, char *out, size_t cap, char *key, size_t keycap)
{
    udp_addr u;
    char t[80];
    tp_addr_to_udp(&u, a);
    udp_addr_format(&u, t, sizeof t);
    v2s_strcpy(out, cap, t);
    /* The rate-limit key: the IPv4 address, or the IPv6 /64. */
    if (keycap == 0)
        return;
    key[0] = '\0';
    if (a->family == 4) {
        size_t n = 0;
        int i;
        for (i = 0; i < 4; i++) {
            if (i && n + 1u < keycap) {
                key[n++] = '.';
                key[n] = '\0';
            }
            n = v2s_putu(key, keycap, n, a->ip[i], 10);
        }
    } else {
        size_t n = 0;
        int i;
        for (i = 0; i < 8; i++) {
            if (i && i % 2 == 0 && n + 1u < keycap)
                key[n++] = ':';
            if (a->ip[i] < 16 && n + 1u < keycap)
                key[n++] = '0';
            n = v2s_putu(key, keycap, n, a->ip[i], 16);
        }
        v2s_strcpy(key + n, keycap - n, "::/64");
    }
}

/* Before any key work (tp_config.admit): a new connection from an address
 * with twice max_per_ip sessions here (online or logging in) is dropped.
 * The exact limit is at login (over_session_limits), where a resume of a
 * session still here can be told apart; the headroom is for those. */
static int addr_busy(v2srv *v, const char *ipkey)
{
    char net[64];
    size_t most = 2u * v->cfg.max_per_ip;
    const v2s_addr *a = addr_find(v, ipkey);
    /* Those without a LOGIN keep nobody out: the oldest of them goes. */
    if (a != NULL && a->n[AC_SESSIONS] - a->n[AC_QUIET] >= most)
        return 1;
    return net_key(ipkey, net) && (a = addr_find(v, net)) != NULL &&
           a->n[AC_SESSIONS] - a->n[AC_QUIET] >= most * NET_TIMES;
}

static int v2s_admit(void *ud, const tp_addr *from)
{
    v2srv *v = ud;
    char ip[80], key[64];
    if (v->cfg.hold || v2s_sbx_coming(v))
        return -1; /* the other server is the one that serves, still */
    if (!per_ip_on(v))
        return 0;
    addr_text(from, ip, sizeof ip, key, sizeof key);
    if (addr_busy(v, key)) {
        v->st.refused_per_ip_hs++;
        return -1;
    }
    return 0;
}

/* Do people log in from this address (tp_config.known)? */
static int v2s_known(void *ud, const tp_addr *from)
{
    v2srv *v = ud;
    return pwg_seen(v->guard, from->ip, from->family, v2s_wall_ms(v));
}

static int on_accept(void *ud, const tp_accept_info *info, uint8_t *reply, size_t cap, size_t *reply_len,
                     void **user)
{
    v2srv *v = ud;
    v2s_sess *s;
    (void)reply;
    (void)cap;
    *reply_len = 0;
    if (v->cfg.handoff.accept != NULL) {
        int r = v->cfg.handoff.accept(v->cfg.handoff.ud, info, reply, cap, reply_len, user);
        if (r != -2)
            return r;
        *reply_len = 0;
    }
    if (v->cfg.hooks.accept != NULL) {
        int r = v->cfg.hooks.accept(v->cfg.hooks.ud, info, reply, cap, reply_len, user);
        if (r == 0) { /* another server of the network: first in line when it comes back */
            char at[80], ip[64];
            addr_text(info->addr, at, sizeof at, NULL, 0);
            v2srv_bare_ip(at, ip);
            pwg_known(v->guard, 0, ip, v2s_wall_ms(v));
        }
        if (r != -2)
            return r;
        *reply_len = 0;
    }
    if (v->draining || v->stopping || v->cfg.no_clients)
        return -1;
    s = calloc(1, sizeof *s);
    if (s == NULL)
        return -1;
    s->magic = V2S_SESS_MAGIC;
    s->srv = v;
    s->state = VS_HELLO;
    s->slot = WORLD_NONE;
    s->lang_asked = -1;
    s->created_ms = v2s_wall_ms(v);
    s->msg_tokens = 100.0;
    s->msg_t = s->created_ms;
    s->search_tokens = 5.0;
    s->search_t = s->created_ms;
    s->write_tokens = V2S_WRITE_BURST;
    s->write_t = s->created_ms;
    addr_text(info->addr, s->ip, sizeof s->ip, s->ipkey, sizeof s->ipkey);
    if (per_ip_on(v) && addr_busy(v, s->ipkey)) {
        /* INITIALs that passed v2s_admit together (half-open ones are
         * not counted there): this one is over. */
        v->st.refused_per_ip_hs++;
        free(s);
        return -1;
    }
    count_session(s, 1);
    link_sess(v, s);
    v->nsess++;
    s->hello = 1;
    v->nhello++;
    *user = s;
    return 0;
}

/* What SERVER_INFO calls the network: "" when it has no name, or one the
 * field cannot carry (the settings take any text). */
static slice network_name(const v2srv *v)
{
    const char *z = v->cfg.network != NULL ? v->cfg.network(v->cfg.network_ctx) : v->cfg.network_name;
    slice s = slice_cstr(z != NULL ? z : "");
    if (s.n > V2_NETWORK_MAX) { /* whole characters */
        s.n = V2_NETWORK_MAX;
        while (s.n > 0 && ((unsigned char)s.p[s.n] & 0xc0u) == 0x80u)
            s.n--;
    }
    return v2_text_valid(s) ? s : slice_make("", 0);
}

uint64_t v2s_caps(const v2srv *v)
{
    return V2_CAP_TUNNEL | V2_CAP_LABEL_SEARCH | V2_CAP_SECTORS | V2_CAP_RESUME | V2_CAP_VIS_CENTERS |
           V2_CAP_DEVICE_LOGIN | V2_CAP_SESSION_NAMES | V2_CAP_PRESSURE_DELTA | V2_CAP_AIRCRAFT_CONFIG |
           V2_CAP_GROUND | V2_CAP_LANGUAGE | V2_CAP_AWAY | (v->cfg.p2p ? V2_CAP_P2P : 0u) | (v2s_voice_on(v) ? V2_CAP_VOICE : 0u) |
           (v->sbx ? V2_CAP_SWEATBOX : 0u);
}

static void send_server_info(v2s_sess *s)
{
    v2srv *v = s->srv;
    v2_msg m;
    v2_msg_init(&m, V2_MSG_SERVER_INFO);
    m.u.server_info.version = V2_APP_VERSION;
    m.u.server_info.edge = (uint16_t)v->cfg.edge_id;
    m.u.server_info.caps = v2s_caps(v);
    m.u.server_info.software = slice_cstr(v->cfg.server_version ? v->cfg.server_version : "openfsd");
    m.u.server_info.network = network_name(v);
    (void)v2s_send(s, &m);
}

static void on_event(void *ud, const tp_event *ev)
{
    v2srv *v = ud;
    v2s_sess *s = ev->user;
    if (s == NULL)
        return;
    if (s->magic != V2S_SESS_MAGIC) {
        /* A control-plane connection (src/ctl), or a handoff's. They do
         * not log in, and none of the limits below is for them. */
        if (*(const uint32_t *)ev->user == V2SRV_FOREIGN_MAGIC && v->cfg.hooks.event != NULL)
            v->cfg.hooks.event(v->cfg.hooks.ud, ev);
        else if (*(const uint32_t *)ev->user == V2SRV_HANDOFF_MAGIC && v->cfg.handoff.event != NULL)
            v->cfg.handoff.event(v->cfg.handoff.ud, ev);
        return;
    }
    switch (ev->type) {
    case TP_EV_ESTABLISHED:
        s->conn = ev->conn;
        tp_conn_set_rx_limits(s->conn, CLIENT_PPS, LOGIN_STREAM_MAX);
        quiet_add(s);
        v2s_p2p_established(s, ev->remote_static, &ev->addr);
        send_server_info(s);
        break;
    case TP_EV_MESSAGE:
        if (s->state != VS_CLOSING)
            v2s_on_message(s, ev->data, ev->len);
        break;
    case TP_EV_DATAGRAM:
        if (ev->dgram_type == V2_DGRAM_STATE && s->state == VS_ONLINE)
            v2s_on_state(s, ev->data, ev->len);
        break;
    case TP_EV_DGRAM_ACKED:
    case TP_EV_DGRAM_LOST:
        v2s_on_dgram_outcome(s, ev->cookie, ev->type == TP_EV_DGRAM_ACKED);
        break;
    case TP_EV_ADDRESS_CHANGED: {
        char key[64];
        addr_text(&ev->addr, s->ip, sizeof s->ip, key, sizeof key);
        v2s_p2p_address(s, &ev->addr);
        break;
    }
    case TP_EV_CLOSED:
        s->conn = NULL;
        if (s->away && s->state == VS_ONLINE) { /* it looks for the next server already */
            v2s_hold_on(s);
            break;
        }
        v->fell_silent += ev->code == TP_CLOSE_IDLE && s->state == VS_ONLINE;
        v2s_close(s, ev->code == TP_CLOSE_IDLE ? V2_UNBIND_TIMEOUT : V2_UNBIND_LOGOFF,
                  ev->code == TP_CLOSE_IDLE ? TE(server_v2_log_closed_timed_out)
                                            : TE(server_v2_log_closed_connection));
        break;
    default:
        break;
    }
}

/* ---- housekeeping --------------------------------------------------------------------------- */

static void housekeep(v2srv *v)
{
    long long now = v2s_wall_ms(v), unix_now = v2s_unix_ms(v) / 1000;
    v2s_sess *s;
    size_t i, k;
    for (s = v->all; s; s = s->all_next) {
        if (s->state == VS_HELLO && now - s->created_ms > (long long)v->cfg.login_timeout_ms) {
            v2s_fatal(s, V2_EC_AUTH_TIMEOUT, 0, TR(server_v2_login_timed_out));
        } else if (s->state == VS_AUTH && now - s->created_ms > (long long)v->cfg.auth_timeout_ms) {
            v->st.login_busy++;
            login_fail(s, V2_EC_UNAVAILABLE, TR(server_v2_login_busy)); /* its client tries again */
        } else if (s->state == VS_ONLINE && s->conn && now - s->token_ms >= V2S_TOKEN_REFRESH_MS) {
            send_token(s);
        }
        if (s->state == VS_ONLINE && s->pd.due)
            v2s_pdelta_set(v, s->slot, &s->pd, s->pd.want);
        if (s->bad > 0 && now - s->bad_t >= 1000) {
            s->bad -= (int)((now - s->bad_t) / 1000);
            if (s->bad < 0)
                s->bad = 0;
            s->bad_t = now;
        }
    }
    jobgate_cancel(v->gate, v, 0); /* waiting checks of sessions that have gone */
    log_each_end(&v->online_log, now, 0, say_logins);
    v2s_killed_tick(v, now);
    v2s_held_expire(v, now);
    v2s_sectors_expire(v);
    v2s_fp_housekeep(v);
    v2s_p2p_housekeep(v);
    {
        tp_endpoint_stats es;
        long long dt = now - v->rate_ms;
        tp_endpoint_get_stats(v->ep, &es);
        if (v->rate_ms != 0 && dt > 0) {
            double sec = (double)dt / 1000.0;
            v->rx_pps = (double)(es.rx_packets - v->rate_rx_p) / sec;
            v->tx_pps = (double)(es.tx_packets - v->rate_tx_p) / sec;
            v->rx_bps = (double)(es.rx_bytes - v->rate_rx_b) / sec;
            v->tx_bps = (double)(es.tx_bytes - v->rate_tx_b) / sec;
        }
        v->rate_ms = now;
        v->rate_rx_p = es.rx_packets;
        v->rate_tx_p = es.tx_packets;
        v->rate_rx_b = es.rx_bytes;
        v->rate_tx_b = es.tx_bytes;
    }
    for (i = 0, k = 0; i < v->nnonces; i++)
        if (v->nonces[i].until >= unix_now)
            v->nonces[k++] = v->nonces[i];
    if (k != v->nnonces || v->nonce_ix == NULL)
        ix_rebuild(v, &v->nonce_ix, &v->nonce_ixcap, k, nonce_hash);
    v->nnonces = k;
    for (i = 0, k = 0; i < v->nkilled; i++)
        if (v->killed[i].until >= unix_now)
            v->killed[k++] = v->killed[i];
    v->nkilled = k;
    for (i = 0, k = 0; i < v->naccounts; i++)
        if (v->accounts[i].until >= unix_now)
            v->accounts[k++] = v->accounts[i];
    v->naccounts = k;
    for (i = 0, k = 0; i < v->naddrs; i++)
        if (v->addrs[i].n[AC_SESSIONS] > 0 || v->addrs[i].n[AC_ONLINE] > 0 || v->addrs[i].n[AC_QUIET] > 0)
            v->addrs[k++] = v->addrs[i];
    if (k != v->naddrs || v->addr_ix == NULL)
        ix_rebuild(v, &v->addr_ix, &v->addr_ixcap, k, addr_hash);
    v->naddrs = k;
}

/* ---- nobody here ---------------------------------------------------------------------------- */

/* With cfg.rest the ticks stop when nobody is connected and nothing is left to
 * do, and the server sleeps until somebody comes or something is due. Whoever
 * connects and does not log in is nobody: they cost what their packets cost, and
 * one wakeup when their time is over. What only expires needs no wakeup: used
 * nonces, killed sessions, addresses, held sectors, the transport's cookies. The
 * housekeeping for that is done when a connection is made, before anybody can
 * have logged in. */
#define REST_AFTER_US 2000000u     /* the ticks go on so long: the world has gone round twice */
#define REST_MAX_US 3600000000ull  /* 32-bit times are compared over 24 days: that long before, all are renewed */

/* A link to another server of the network, or the connection of a handoff. */
static int is_server(const void *user) { return *(const uint32_t *)user != V2S_SESS_MAGIC; }

static int anybody(const v2srv *v)
{
    return v->nsess > v->nhello || v->draining || (v->fsd != NULL && fsd_connections(v->fsd) > 0) ||
           tp_endpoint_any(v->ep, is_server);
}

/* One that had logged in is closing. */
static int leaving(const v2srv *v)
{
    const v2s_sess *s;
    for (s = v->closing; s != NULL && s->hello; s = s->close_next)
        ;
    return s != NULL;
}

/* Something that only ticks deal with. */
static int left_to_do(const v2srv *v)
{
    return leaving(v) || v->vq.len > 0 || v->jobs > 0 || v->auth_inflight > 0 || v->metar_inflight > 0 ||
           v2s_voice_busy(v) || v2s_sbx_busy(v) || (v->demo != NULL && v->watchers > 0) ||
           (v->cfg.hooks.busy != NULL && v->cfg.hooks.busy(v->cfg.hooks.ud));
}

/* When the ticks are needed again although nobody comes. */
static uint64_t rest_until(const v2srv *v)
{
    uint64_t most = v->rested_us + REST_MAX_US, left_ms = REST_MAX_US / 1000u;
    left_ms = v2s_fp_purge_in(v, left_ms);
    left_ms = v2s_sbx_due_in(v, left_ms);
    left_ms = v2s_demo_due_in(v, left_ms);
    return v->now_us + left_ms * 1000u < most ? v->now_us + left_ms * 1000u : most;
}

static void no_rates(v2srv *v) { v->rx_pps = v->tx_pps = v->rx_bps = v->tx_bps = 0.0; }

static void rest_begin(v2srv *v)
{
    v->resting = 1;
    v->rested_us = v->now_us;
    v->rest_until_us = rest_until(v);
    v2s_tick_end(v);
    no_rates(v);
}

/* When it has something to do although it rests: at rest_until_us, or when the
 * one that has said nothing for the longest time has had its time, or is to be
 * closed whether it hears of that or not. */
static uint64_t rest_wait(const v2srv *v)
{
    uint64_t next = v->rest_until_us;
    if (v->quiet_head != NULL) {
        long long left = v->quiet_head->created_ms + (long long)v->cfg.login_timeout_ms + 1 - v2s_wall_ms(v);
        long long due = v2_time_diff(v->next_housekeep_ms, v->now_ms); /* rest_step looks no sooner */
        if (left < due)
            left = due;
        if (v->now_us + (uint64_t)(left > 0 ? left : 0) * 1000u < next)
            next = v->now_us + (uint64_t)(left > 0 ? left : 0) * 1000u;
    }
    if (v->closing != NULL && v->now_us + CLOSE_GRACE_MS * 1000u < next)
        next = v->now_us + CLOSE_GRACE_MS * 1000u;
    return next;
}

/* It rests, and was woken. */
static uint64_t rest_step(v2srv *v)
{
    if (v->nhello > 0 && v2_time_diff(v->now_ms, v->next_housekeep_ms) >= 0) {
        housekeep(v);
        no_rates(v);
        v->next_housekeep_ms = v->now_ms + 1000u;
    }
    v2s_close_pending(v);
    return rest_wait(v);
}

/* The next tick is not late, and none was left out. */
static void rest_end(v2srv *v)
{
    v->resting = 0;
    v->next_tick_us = v->now_us;
    v->next_housekeep_ms = v->now_ms;
    v->rate_ms = 0;
}

static void rest_look(v2srv *v)
{
    uint8_t empty = !anybody(v);
    if (empty != v->empty) {
        v->empty = empty;
        v2s_sbx_empty(v);
    }
    if (!empty || left_to_do(v)) {
        v->busy_us = v->now_us;
        if (v->resting)
            rest_end(v);
    } else if (v->resting) {
        v->rest_until_us = rest_until(v);
        if (v->now_us >= v->rest_until_us) {
            v->busy_us = v->now_us;
            rest_end(v);
        }
    } else if (v->now_us - v->busy_us >= REST_AFTER_US) {
        rest_begin(v);
    }
}

int v2srv_resting(const v2srv *v) { return v == NULL || v->resting; }

void v2srv_woke(v2srv *v, long long now_us)
{
    if (v == NULL || v->cfg.external || (uint64_t)now_us < v->now_us)
        return;
    v->now_us = (uint64_t)now_us;
    v->now_ms = v2s_now_ms(v);
}

void v2srv_watchers(v2srv *v, size_t n)
{
    if (v != NULL)
        v->watchers = n;
}

/* ---- running -------------------------------------------------------------------------------- */

static uint64_t run_due(v2srv *v, uint64_t now)
{
    uint64_t tick_us = 1000000u / (v->cfg.tick_hz ? v->cfg.tick_hz : 30u);
    uint64_t next;
    v->now_us = now;
    v->now_ms = v2s_now_ms(v);
    if (v->cfg.rest) {
        rest_look(v);
        if (v->resting)
            return rest_step(v);
    }
    v2s_voice_step(v, now);
    if (now >= v->next_tick_us) {
        v2s_tick(v);
        v->next_tick_us += tick_us;
        if (v->next_tick_us <= now) { /* behind: skip, never burst */
            v->st.ticks_skipped += (now - v->next_tick_us) / tick_us + 1u;
            v->next_tick_us = now + tick_us;
        }
    }
    if (v2_time_diff(v->now_ms, v->next_housekeep_ms) >= 0) {
        housekeep(v);
        v->next_housekeep_ms = v->now_ms + 1000u;
    }
    v2s_close_pending(v);
    next = v2s_voice_next(v);
    if (next > v->next_tick_us)
        next = v->next_tick_us;
    return next;
}

void v2srv_service(v2srv *v)
{
    if (v == NULL || v->drv == NULL)
        return;
    tp_driver_service(v->drv);
    (void)run_due(v, (uint64_t)loop_time_us(v->l));
    tp_driver_flush(v->drv);
}

int v2srv_timeout_ms(const v2srv *v, int max_ms)
{
    uint64_t now, next;
    int t, d;
    if (v == NULL || v->drv == NULL)
        return max_ms;
    now = (uint64_t)loop_time_us(v->l);
    v2s_voice_idle(v, now);
    next = v2s_voice_next(v);
    if (next > v->next_tick_us)
        next = v->next_tick_us;
    if (v->resting)
        next = rest_wait(v);
    t = next <= now ? 0 : (int)((next - now + 999u) / 1000u);
    d = tp_driver_wait_ms(v->drv, now, v->resting ? max_ms : 1000);
    if (d < t)
        t = d;
    if (v->closing != NULL && !v->resting && t > 50)
        t = 50;
    t = t < max_ms ? t : max_ms;
    return workers_wait_ms(v->hsw, (long long)(now / 1000u), t); /* loop_now_ms */
}

void v2srv_threads_tick(v2srv *v, long long now_ms, unsigned busy_pct)
{
    unsigned had;
    if (v == NULL)
        return;
    workers_tick(v->hsw, now_ms);
    had = fj_helpers(v->pool);
    fj_tick(v->pool, now_ms, busy_pct);
    if (fj_helpers(v->pool) != had)
        v2s_snap_threads(v);
}

void v2srv_threads_rest(v2srv *v)
{
    if (v == NULL)
        return;
    workers_rest(v->hsw);
    if (fj_helpers(v->pool) > 0) {
        fj_rest(v->pool);
        v2s_snap_threads(v);
    }
}

uint64_t v2srv_poll(v2srv *v, uint64_t now) { return run_due(v, now); }

tp_endpoint *v2srv_endpoint(v2srv *v) { return v->ep; }
const char *v2srv_join_link(const v2srv *v) { return v->join; }
uint16_t v2srv_port(const v2srv *v) { return v->port; }

/* ---- start / stop ---------------------------------------------------------------------------- */

int v2srv_split_listen(const char *s, char *host, size_t cap, uint16_t *port)
{
    size_t n = strlen(s), hn;
    const char *after = s + n; /* the host: ":port", or nothing */
    int p = (int)V2SRV_DEFAULT_PORT;
    udp_addr six;
    if (s[0] == '[') {
        const char *end = strchr(s, ']');
        if (end == NULL || end == s + 1)
            return -1;
        after = end + 1;
        hn = (size_t)(end - ++s);
    } else {
        /* Two colons and no brackets: an IPv6 address, without a port. */
        if (udp_addr_parse(&six, s, 0) != 0 && strchr(s, ':') != NULL)
            after = strchr(s, ':');
        hn = (size_t)(after - s);
    }
    if (*after != '\0' && (*after != ':' || slice_to_int(slice_cstr(after + 1), 0, 65535, &p) != 0))
        return -1;
    if (hn >= cap)
        return -1;
    memcpy(host, s, hn);
    host[hn] = '\0';
    if (hn == 0)
        v2s_strcpy(host, cap, "::"); /* and IPv4 */
    *port = (uint16_t)p;
    return 0;
}

static void transport_random(void *ud, void *out, size_t n)
{
    (void)ud;
    (void)crypto_random(out, n);
}

v2srv *v2srv_start(const v2srv_config *cfg, loop *l, workers *w, fsd_server *fsd)
{
    v2srv *v = calloc(1, sizeof *v);
    tp_config tc;
    world_config wc;
    char host[256];
    uint16_t port = V2SRV_DEFAULT_PORT;
    unsigned hs_n = 0; /* handshake threads */
    static const char label[] = "openfsd-v2 resume token key";
    if (v == NULL)
        return NULL;
    v->cfg = *cfg;
    if (v->cfg.tick_hz == 0)
        v->cfg.tick_hz = 30;
    v->st.tick_period_s = 1.0 / (double)v->cfg.tick_hz;
    metric_hist_init(&v->st.tick_time, METRIC_BUCKETS_TICK, METRIC_BUCKETS_TICK_N);
    if (v->cfg.pass_ms == 0)
        v->cfg.pass_ms = 1000;
    v->l = l;
    v->w = w;
    v->fsd = fsd;
    v->gate = v->cfg.auth_gate;
    if (v->gate == NULL && (v->gate = v->own_gate = jobgate_new(w, v->cfg.auth_concurrency, v->cfg.auth_queue)) == NULL) {
        free(v);
        return NULL;
    }
    v->guard = v->cfg.guard;
    if (v->guard == NULL && (v->guard = v->own_guard = pwg_new_random()) == NULL) {
        jobgate_free(v->own_gate);
        free(v);
        return NULL;
    }
    pwg_set_lane(v->guard, PWG_LANE_V2, v->cfg.login_burst, (double)v->cfg.login_burst);
    v->sock.fd = SOCK_INVALID;
    buf_init(&v->mb, V2_MSG_MAX + 64u);
    buf_init(&v->lb, FSD_MAX_LINE + 64u);
    buf_init(&v->vb, FSD_MAX_LINE + 64u);
    buf_init(&v->hb, V2_MSG_MAX + 64u);
    buf_init(&v->vq, V2S_VIRTUAL_QUEUE);
    hmac_sha256(v->cfg.key.priv, sizeof v->cfg.key.priv, label, sizeof label - 1u, v->resume_key);
    v->now_us = v2s_clock_us(v);
    if (v->cfg.net_epoch) /* to the microsecond: whole seconds would move network time at every restart */
        v->net_off_us = (int64_t)(v->cfg.unix_ms ? v2s_unix_ms(v) * 1000 : loop_unix_us()) - (int64_t)v2s_clock_us(v);
    v->now_ms = v2s_now_ms(v);
    v->next_tick_us = v->now_us;
    v->next_pass_ms = v->now_ms;
    v->next_housekeep_ms = v->now_ms + 1000u;
    v->busy_us = v->now_us;

    if (v->cfg.db == NULL) {
        v->own_db = store_open(":memory:");
        if (v->own_db == NULL) {
            v2srv_stop(v);
            return NULL;
        }
    }
    world_config_default(&wc);
    wc.pilot_range_cm = (uint32_t)(v->cfg.pilot_range_nm * (double)V2_NM_CM);
    wc.max_range_cm = (uint32_t)(v->cfg.max_vis_range_nm * (double)V2_NM_CM);
    v->wd = world_new(&wc);
    if (v->wd == NULL || v2s_snap_init(v) != 0 || v2s_p2p_init(v) != 0 || v2s_voice_init(v) != 0) {
        v2srv_stop(v);
        return NULL;
    }

    tp_config_default(&tc);
    tc.static_key = v->cfg.key;
    tc.accept_incoming = 1;
    tc.hidden = v->cfg.hidden;
    tc.on_event = on_event;
    tc.on_accept = on_accept;
    tc.on_voice = v2s_voice_on(v) ? v2s_voice_frame : NULL;
    tc.admit = v2s_admit;
    tc.known = v2s_known;
    tc.ud = v;
    if (v->cfg.hs_threads != 0 && !v->cfg.external) {
        unsigned cpus = thread_cpu_count();
        hs_n = v->cfg.hs_threads > 0 ? (unsigned)v->cfg.hs_threads : cpus < 2 ? 0u : cpus / 2u > 4u ? 4u : cpus / 2u;
    }
    /* Auto: 500 a second per handshake thread (each takes about 2,000),
     * 500 on the loop thread. */
    tc.handshakes_per_s = v->cfg.handshakes_per_s >= 0 ? v->cfg.handshakes_per_s : 500.0 * (hs_n ? hs_n : 1u);
    if (v->cfg.keepalive_ms)
        tc.keepalive_us = (uint64_t)v->cfg.keepalive_ms * 1000u;
    tc.handshakes_burst = tc.handshakes_per_s; /* a second's worth */
    if (!per_ip_on(v))
        tc.handshake_rate = 0.0; /* no per-address limit */
    else if (tc.handshake_burst < 2.0 * (double)v->cfg.max_per_ip)
        tc.handshake_burst = 2.0 * (double)v->cfg.max_per_ip; /* everybody there comes back at once */
    /* Half-open connections, and those without a LOGIN: what two seconds of
     * handshakes make. Both are over after a round trip, unless somebody wants
     * to fill the server; then the oldest goes, and it is 2 s old. */
    if (v->cfg.login_burst == 0 || tc.handshakes_per_s <= 0.0 || tc.handshakes_per_s > 32768.0)
        tc.max_half_open = 1u << 16;
    else if (2.0 * tc.handshakes_per_s > (double)tc.max_half_open)
        tc.max_half_open = (size_t)(2.0 * tc.handshakes_per_s);
    v->quiet_max = tc.max_half_open;
    if (v->cfg.max_conns)
        tc.max_conns = v->cfg.max_conns;
    else if (v->cfg.max_sessions) /* silent ones keep nobody out */
        tc.max_conns = v->cfg.max_sessions + v->cfg.max_sessions / 8u + 64u + tc.max_half_open + v->quiet_max;
    else
        tc.max_conns = 1u << 20;
    tc.random = v->cfg.random ? v->cfg.random : transport_random;
    tc.random_ud = v->cfg.random_ud;
    tc.time_offset_us = v->net_off_us;
    v->ep = tp_endpoint_new(&tc, v->now_us);
    if (v->ep == NULL) {
        log_error(TE(server_v2_log_no_endpoint));
        v2srv_stop(v);
        return NULL;
    }
    if (!v->cfg.external) {
        if (v2srv_split_listen(v->cfg.listen ? v->cfg.listen : ":6810", host, sizeof host, &port) != 0) {
            log_error(TE(server_v2_log_bad_listen_address), v->cfg.listen);
            v2srv_stop(v);
            return NULL;
        }
        unsigned nrx = 1, i;
        int snd;
        udp_sock extra[RX_SOCKETS_MAX];
        if (v->cfg.rx_sockets > 1 || (v->cfg.rx_sockets < 0 && thread_cpu_count() >= 4u))
            nrx = v->cfg.rx_sockets > 1 ? (unsigned)v->cfg.rx_sockets : thread_cpu_count() / 2u;
        if (v->cfg.rx_sockets < 0 && nrx > fj_max(v->pool) + 1u)
            nrx = fj_max(v->pool) + 1u; /* so many can read at the same time */
        if (nrx > RX_SOCKETS_MAX)
            nrx = RX_SOCKETS_MAX;
        if (!udp_reuseport_balances() || v->pool == NULL)
            nrx = 1;
        if (udp_open(&v->sock, host, port, nrx > 1 ? UDP_REUSEPORT | UDP_ANSWER_FROM : UDP_ANSWER_FROM) != 0) {
            v2srv_stop(v);
            return NULL;
        }
        /* Room for a few hundred ms of datagrams per socket while a tick or
         * pass holds the loop: the kernel counts a small datagram as a few
         * KiB, so 16 MiB is a few thousand. Kernel memory is used only while
         * datagrams wait; capped by net.core.rmem_max unless privileged. */
        snd = v2s_voice_on(v) ? V2SRV_SNDBUF : 0;
        (void)udp_set_buffers(&v->sock, V2SRV_RCVBUF, snd, NULL, NULL);
        snd = udp_send_buffer(&v->sock);
        if (v2s_voice_on(v) && snd >= 0 && snd < V2SRV_SNDBUF_LOW)
            log_warn(TE(server_v2_log_voice_send_buffer), snd / 1024, V2SRV_SNDBUF);
        for (i = 1; i < nrx; i++) {
            if (udp_open(&extra[i - 1u], host, udp_local_port(&v->sock), UDP_REUSEPORT | UDP_ANSWER_FROM) != 0)
                break;
            (void)udp_set_buffers(&extra[i - 1u], V2SRV_RCVBUF, v2s_voice_on(v) ? V2SRV_SNDBUF : 0, NULL, NULL);
        }
        nrx = i;
        v->port = udp_local_port(&v->sock);
        v->drv = tp_driver_new(l, v->sock, v->ep);
        if (v->drv == NULL) {
            udp_close(&v->sock);
            v2srv_stop(v);
            return NULL;
        }
        v->sock = *tp_driver_socket(v->drv);
        if (nrx > 1 && tp_driver_shard_rx(v->drv, v->pool, extra, nrx - 1u) == 0)
            v->rx_sockets = nrx;
        else
            v->rx_sockets = 1;
        if (hs_n > 0)
            v->hsw = workers_start(l, hs_n);
        if (v->hsw != NULL) {
            /* A few tens of ms of key work queued at most; past that, new
             * INITIALs are shed and their clients retry. */
            tp_driver_offload(v->drv, v->hsw, 128u * hs_n);
        }
    } else {
        v2s_strcpy(host, sizeof host, "127.0.0.1");
        port = V2SRV_DEFAULT_PORT;
        if (v->cfg.listen)
            (void)v2srv_split_listen(v->cfg.listen, host, sizeof host, &port);
        v->port = port;
    }
    {
        char jh[256];
        if (v->cfg.join_host && *v->cfg.join_host)
            v2s_strcpy(jh, sizeof jh, v->cfg.join_host);
        else if (strcmp(host, "0.0.0.0") != 0 && strcmp(host, "::") != 0)
            v2s_strcpy(jh, sizeof jh, host);
        else if (udp_guess_local_ip(jh, sizeof jh) != 0)
            v2s_strcpy(jh, sizeof jh, "127.0.0.1");
        if (v->cfg.join_no_port && v->port != JOINLINK_PORT) {
            udp_addr literal;
            if (udp_addr_parse(&literal, jh, 0) == 0) {
                log_warn(TE(server_v2_log_link_keeps_port), jh, (unsigned)v->port);
                v->cfg.join_no_port = 0;
            } else {
                log_info(TE(server_v2_log_link_record), SRV_SERVICE, jh, (unsigned)v->port, jh);
            }
        }
        if (joinlink_format(v->join, sizeof v->join, jh, v->cfg.join_no_port ? 0 : v->port, v->cfg.key.pub) < 0)
            v->join[0] = '\0';
    }
    if (v2s_voice_start(v) != 0) {
        log_error(TE(server_v2_log_no_voice));
        v2srv_stop(v);
        return NULL;
    }
    v2s_bridge_init(v);
    v2s_sectors_load(v);
    v2s_killed_load(v);
    if (v2s_demo_start(v) != 0) {
        log_error(TE(server_v2_log_no_demo));
        v2srv_stop(v);
        return NULL;
    }
    if (v2s_sbx_start(v) != 0) {
        log_error(TE(server_v2_log_no_sweatbox));
        v2srv_stop(v);
        return NULL;
    }
    log_info(TE(server_v2_log_listening), (unsigned)v->port, v->cfg.edge_id, fj_max(v->pool) + 1u,
             v->hsw != NULL ? hs_n : 0u, v->rx_sockets);
    return v;
}

void v2s_wake(v2srv *v)
{
    if (!v->resting)
        return;
    v->now_us = v2s_clock_us(v);
    v->now_ms = v2s_now_ms(v);
    rest_end(v);
}

void v2srv_drain(v2srv *v, text_ref text)
{
    v2s_sess *s;
    if (v == NULL || v->draining)
        return;
    v2s_wake(v);
    if (v->away == V2_AWAY_STAYS)
        v2s_sbx_drain(v); /* its sessions are put away, and stand still */
    /* else it still does what it is told (v2s_sbx_listen), and v2srv_stop puts them away */
    v->draining = 1;
    for (s = v->all; s; s = s->all_next) {
        if (s->state == VS_ONLINE && text && !s->away) {
            v2_msg m;
            v2_msg_init(&m, V2_MSG_SERVER_NOTICE);
            m.u.notice.kind = V2_NOTICE_MAINTENANCE;
            m.u.notice.text = slice_cstr(text_get(s->lang, text));
            (void)v2s_send(s, &m);
        }
    }
}

void v2srv_stop(v2srv *v)
{
    v2s_sess *s, *next;
    if (v == NULL)
        return;
    v->stopping = 1;
    v2s_sbx_drain(v); /* after stopping: its jobs run here now, the workers may be gone */
    /* Password checks that never reached a worker: done() unrun. */
    pwg_cancel(v->guard, v);
    jobgate_cancel(v->gate, v, 1);
    /* Handshakes still out finish first (refused: we are stopping). */
    if (v->hsw != NULL) {
        workers_stop(v->hsw);
        v->hsw = NULL;
        if (v->drv)
            tp_driver_offload(v->drv, NULL, 0);
    }
    for (s = v->all; s; s = next) {
        next = s->all_next;
        /* Sessions are held for resume: they may come back after a restart. */
        v2s_close(s, V2_UNBIND_TIMEOUT, TE(server_v2_log_closed_stopping));
    }
    v2s_sbx_free(v);
    v2s_close_pending(v);
    log_each_end(&v->online_log, 0, 1, say_logins);
    /* Sessions still waiting for a credential check are freed by its done(). */
    v2s_demo_free(v);
    v2s_bridge_stop(v);
    v2s_voice_free(v);
    if (v->drv) {
        /* Clients that hear this come back at once, not after 3 s of silence. */
        (void)tp_driver_goodbye(v->drv, GOODBYE_MS);
        tp_driver_free(v->drv);
    } else if (v->sock.fd != SOCK_INVALID)
        udp_close(&v->sock);
    tp_endpoint_free(v->ep);
    v2s_snap_free(v);
    v2s_p2p_free(v);
    world_free(v->wd);
    v2s_idmap_free(&v->ids);
    {
        size_t i;
        for (i = 0; i < v->fsdc.cap; i++)
            if (v->fsdc.k[i] > 1u)
                free(v->fsdc.v[i]);
        v2s_idmap_free(&v->fsdc);
    }
    if (v->own_db)
        store_close(v->own_db);
    free(v->sectors);
    free(v->nonces);
    free(v->killed);
    free(v->accounts);
    free(v->addrs);
    free(v->nonce_ix);
    free(v->addr_ix);
    free(v->list);
    free(v->slist);
    free(v->sbuilt);
    free(v->names);
    buf_free(&v->mb);
    buf_free(&v->lb);
    buf_free(&v->vb);
    buf_free(&v->hb);
    buf_free(&v->vq);
    free(v->edge_list);
    v2s_plane_ids_forget(v);
    crypto_wipe_mem(v->resume_key, sizeof v->resume_key);
    jobgate_free(v->own_gate);
    pwg_free(v->own_guard);
    free(v);
}

/* ---- web ------------------------------------------------------------------------------------- */

void v2srv_each(v2srv *v, v2srv_each_fn fn, void *ctx)
{
    v2srv_each_local(v, fn, ctx);
    if (v->cfg.hooks.each != NULL)
        v->cfg.hooks.each(v->cfg.hooks.ud, fn, ctx);
}

void v2srv_each_local(v2srv *v, v2srv_each_fn fn, void *ctx)
{
    v2s_sess *s;
    for (s = v->all; s; s = s->all_next) {
        v2srv_session_view sv;
        const v2_motion *m;
        if (s->state != VS_ONLINE)
            continue;
        memset(&sv, 0, sizeof sv);
        sv.id = s->id;
        sv.label = s->label;
        sv.cid = s->cid;
        sv.rating = s->rating;
        sv.role = s->role;
        m = s->slot != WORLD_NONE ? world_latest(v->wd, s->slot) : NULL;
        if (m != NULL) {
            sv.lat = (double)m->lat * 360.0 / 4294967296.0 - 90.0;
            sv.lon = (double)(int32_t)m->lon * 360.0 / 4294967296.0;
            sv.altitude_ft = (int)((double)m->alt / 30.48);
            sv.heading = (int)((double)m->hdg * 360.0 / 65536.0);
            sv.groundspeed_kt = (int)(sqrt((double)m->vn * (double)m->vn + (double)m->ve * (double)m->ve) / 51.444);
            sv.has_pos = 1;
        }
        sv.edge = v->cfg.edge_id;
        sv.ip = s->ip;
        fn(ctx, &sv);
    }
}

int v2srv_kick(v2srv *v, unsigned long long id, const char *reason)
{
    v2s_sess *s = v2s_find(v, (uint64_t)id);
    v2_msg m;
    if (s == NULL || s->state != VS_ONLINE)
        return v->cfg.hooks.kick != NULL ? v->cfg.hooks.kick(v->cfg.hooks.ud, (uint64_t)id, reason) : -1;
    v2_msg_init(&m, V2_MSG_KILL);
    m.u.kill.target = s->id;
    m.u.kill.reason = slice_cstr(reason ? reason : "");
    v2s_say_kill(s, &m);
    v->st.kicks++;
    v2s_close(s, V2_UNBIND_KILLED, TE(server_v2_log_closed_kicked));
    return 0;
}

void v2srv_get_stats(v2srv *v, v2srv_stats *out)
{
    tp_endpoint_stats es;
    v2s_sess *s;
    *out = v->st;
    out->sessions = v->nonline;
    out->demo_pilots = v->ndemo_up;
    out->virtual_sessions = v->nvirtual;
    out->pilots = out->controllers = out->observers = 0;
    for (s = v->all; s; s = s->all_next) {
        if (s->state != VS_ONLINE || s->virt != NULL)
            continue;
        if (s->role == V2_ROLE_PILOT)
            out->pilots++;
        else if (s->role == V2_ROLE_ATC)
            out->controllers++;
        else
            out->observers++;
    }
    tp_endpoint_get_stats(v->ep, &es);
    out->connections = es.conns;
    out->rx_packets = es.rx_packets;
    out->tx_packets = es.tx_packets;
    out->rx_bytes = es.rx_bytes;
    out->tx_bytes = es.tx_bytes;
    out->rx_pps = v->rx_pps;
    out->tx_pps = v->tx_pps;
    out->rx_bytes_per_s = v->rx_bps;
    out->tx_bytes_per_s = v->tx_bps;
    out->build_threads = fj_helpers(v->pool) + 1u;
    out->build_threads_max = fj_max(v->pool) + 1u;
    v2s_p2p_stats(v, out);
    if (v->hsw != NULL) {
        workers_stats ws;
        workers_get_stats(v->hsw, &ws);
        out->hs_threads = ws.threads;
        out->hs_threads_max = ws.max;
    }
    out->rx_sockets = v->rx_sockets;
    out->hs_pending = es.hs_pending;
    out->hs_shed = es.rx_shed;
    out->hs_address_rate = es.rx_rate_limited;
    out->hs_refused = es.rx_refused;
    out->half_open_ended = es.half_open_ended;
    out->rx_conn_limited = es.rx_conn_limited;
    out->hs_no_key = es.rx_no_key;
    out->hs_bad_cookie = es.rx_bad_cookie;
    out->hs_replies_dropped = es.stateless_dropped;
    out->max_sessions = v->cfg.max_sessions;
    if (v->drv) {
        tp_driver_stats ds;
        tp_driver_get_stats(v->drv, &ds);
        out->rx_busy = ds.rx_busy;
        out->rx_kernel_drops = ds.rx_kernel_drops;
        out->rx_queued = ds.rx_queued;
    }
    v2s_voice_stats(v, out);
}

void v2srv_stats_scraped(v2srv *v)
{
    v->st.tick_ms_max = 0;
    v2s_voice_scraped(v);
}

/* ---- the control plane (src/ctl) ------------------------------------------------------------- */

struct world *v2srv_world(v2srv *v) { return v->wd; }
const v2srv_config *v2srv_cfg(const v2srv *v) { return &v->cfg; }
uint64_t v2srv_now_us(const v2srv *v) { return v->now_us; }
int64_t v2srv_net_offset_us(const v2srv *v) { return v->net_off_us; }
int v2srv_draining(const v2srv *v) { return v->draining; }

int v2srv_has_session(v2srv *v, uint64_t id)
{
    v2s_sess *s = v2s_find(v, id);
    return s != NULL && s->state == VS_ONLINE;
}

int v2srv_moved(v2srv *v, uint64_t id)
{
    v2s_sess *s = v2s_find(v, id);
    if (s == NULL || s->state != VS_ONLINE)
        return -1;
    log_info(TE(server_v2_log_resumed_other_edge), s->label, (unsigned long long)s->id);
    v2s_close(s, V2_UNBIND_TIMEOUT, TE(server_v2_log_closed_other_server));
    return 0;
}

int v2srv_atc_of(v2srv *v, uint64_t id, uint8_t *facility, uint32_t *range_nm, uint8_t *nfreq, uint32_t *freq_khz)
{
    v2s_sess *s = v2s_find(v, id);
    if (s == NULL || s->role == V2_ROLE_PILOT || (s->facility == 0 && s->range_nm == 0 && s->nfreq == 0))
        return 0;
    *facility = s->facility;
    *range_nm = s->range_nm;
    *nfreq = s->nfreq;
    memcpy(freq_khz, s->freq_khz, sizeof s->freq_khz);
    return 1;
}

void v2srv_open(v2srv *v, slice killed)
{
    v2s_sess *s;
    v->cfg.hold = 0;
    v->sbx_due = 1; /* with the next tick: v2srv_sessions_take may follow */
    if (v2s_killed_read(v, killed, 0) == 0)
        return;
    v2s_killed_save(v);
    for (s = v->all; s; s = s->all_next) /* closing only marks them */
        if (v2s_listens(s) && v2s_was_killed(v, s->id))
            (void)v2srv_kick(v, s->id, "");
}

void v2srv_save(v2srv *v) { v2s_sbx_put_away(v); }
int v2srv_saving(const v2srv *v) { return v2s_sbx_putting_away(v); }

uint32_t v2srv_fell_silent(const v2srv *v) { return v != NULL ? v->fell_silent : 0; }

size_t v2srv_clients(const v2srv *v)
{
    const v2s_sess *s;
    size_t n = 0;
    for (s = v->all; s; s = s->all_next)
        n += s->state == VS_ONLINE && s->conn != NULL;
    return n;
}

void v2srv_set_edge_list(v2srv *v, const uint8_t *msg, size_t n)
{
    v2s_sess *s;
    uint8_t *copy = NULL;
    if (msg != NULL && n > 0) {
        copy = malloc(n);
        if (copy == NULL)
            return;
        memcpy(copy, msg, n);
    }
    free(v->edge_list);
    v->edge_list = copy;
    v->edge_list_len = copy ? n : 0;
    if (copy == NULL)
        return;
    for (s = v->all; s; s = s->all_next)
        if (v2s_online(s))
            (void)send_raw(s, copy, n);
}
