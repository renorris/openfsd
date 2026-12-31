/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A restart, or a move to another machine, that nobody notices
 * (docs/protocol-v2.md, "A server that restarts or moves").
 *
 * Before it goes the server tells its clients (SERVER_AWAY). From then on
 * neither side sends anything on that connection but the client's answer: what
 * comes up is kept, here in v2s_sess.later. Then the sessions are written down
 * (v2srv_sessions_put) and the next server, on this machine or on another one,
 * has them from its first moment on (v2srv_sessions_take): online, without a
 * connection, for a while (cfg.held_ms). Others go on seeing them, and what is sent to
 * them waits. Their clients come with a resume token and take them over
 * (server.c, resume). */
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "v2srv/internal.h"
#include "v2srv/p2p.h"
#include "text/server.h"

#define LATER_MAX 65536u            /* bytes kept for one session */
#define LATER_ALL (16u << 20)       /* and for all of them */
#define SAVED_MAX 200000u           /* sessions in one file, far beyond any server */

/* ---- messages for later ---- */

/* What a person would miss. The rest is about the connection that ended, or
 * comes again by itself with the next one. */
static int worth_keeping(uint32_t type)
{
    switch (type) {
    case V2_MSG_SERVER_NOTICE:
    case V2_MSG_ERROR:
    case V2_MSG_LABEL_SET:
    case V2_MSG_LABEL_RESULT:
    case V2_MSG_TEXT:
    case V2_MSG_QUERY:
    case V2_MSG_REPLY:
    case V2_MSG_PLANE_INFO_REQUEST:
    case V2_MSG_PLANE_INFO:
    case V2_MSG_ATIS:
    case V2_MSG_SECTOR_RELEASE:
    case V2_MSG_SECTOR_RESULT:
    case V2_MSG_HANDOFF:
    case V2_MSG_POINTOUT:
    case V2_MSG_ATC_DATA:
    case V2_MSG_SQUAWK_ASSIGN:
    case V2_MSG_FLIGHT_PLAN:
    case V2_MSG_METAR:
    case V2_MSG_DEVICE_KEY_RESULT:
    case V2_MSG_SWEATBOX_REPLY: /* it waits for the answer to a command */
    case V2_MSG_TUNNEL: return 1;
    default: return 0;
    }
}

static void put_u(buf *b, uint64_t v, unsigned bytes)
{
    while (bytes > 0)
        buf_putc(b, (char)(uint8_t)(v >> (8u * --bytes)));
}

static uint64_t get_u(const uint8_t *p, unsigned bytes)
{
    uint64_t v = 0;
    while (bytes-- > 0)
        v = v << 8 | *p++;
    return v;
}

void v2s_later_drop(v2s_sess *s)
{
    s->srv->later_bytes -= s->later.len;
    buf_free(&s->later);
    memset(&s->later, 0, sizeof s->later);
}

/* One more: its length (4) and the message. 0 or -1. */
static int later_put(v2s_sess *s, const void *p, size_t n)
{
    v2srv *v = s->srv;
    size_t was = s->later.len;
    if (n == 0 || was + n + 4u > LATER_MAX || v->later_bytes + n + 4u > LATER_ALL)
        return -1;
    if (was == 0)
        buf_init(&s->later, 2u * LATER_MAX);
    put_u(&s->later, n, 4);
    buf_put(&s->later, p, n);
    if (s->later.err) {
        s->later.err = 0;
        s->later.len = was;
        return -1;
    }
    v->later_bytes += n + 4u;
    return 0;
}

/* The next one from *at on, or 0. */
static int later_next(const buf *b, size_t *at, slice *m)
{
    size_t n;
    if (b->len - *at < 4u)
        return 0;
    n = (size_t)get_u((const uint8_t *)b->p + *at, 4);
    if (n > b->len - *at - 4u)
        return 0;
    *m = slice_make(b->p + *at + 4u, n);
    *at += 4u + n;
    return 1;
}

int v2s_away(const v2s_sess *s) { return s->state == VS_ONLINE && (s->away || s->held_until != 0); }

int v2s_put_by(v2s_sess *s, const v2_msg *m)
{
    v2srv *v = s->srv;
    /* With a connection everything: it may yet turn out that the server stays. */
    if (s->conn == NULL && !worth_keeping(m->type))
        return 0;
    buf_reset(&v->hb);
    if (v2_msg_encode(&v->hb, m) != V2_MSG_OK || v->hb.err || later_put(s, v->hb.p, v->hb.len) != 0) {
        v->st.later_dropped++;
        return -1;
    }
    return 0;
}

/* It has a connection (again): what was kept goes out, in order. */
void v2s_later_send(v2s_sess *s)
{
    buf b = s->later;
    size_t at = 0;
    slice one;
    s->srv->later_bytes -= b.len;
    memset(&s->later, 0, sizeof s->later);
    while (s->state == VS_ONLINE && later_next(&b, &at, &one)) {
        v2_msg m;
        if (v2_msg_decode(one, &m) == V2_MSG_OK)
            (void)v2s_send(s, &m);
    }
    buf_free(&b);
}

void v2s_held_over(v2s_sess *s)
{
    if (s->held_until != 0)
        s->srv->nheld--;
    s->held_until = 0;
    s->away = s->away_ok = 0;
}

void v2s_hold_on(v2s_sess *s)
{
    if (s->held_until == 0)
        s->srv->nheld++;
    s->held_until = v2s_wall_ms(s->srv) + s->srv->cfg.held_ms;
}

/* ---- the server goes away ---- */

static void say_away(v2s_sess *s, int kind, unsigned quiet_s, unsigned keep_s)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_SERVER_AWAY);
    m.u.away.kind = (uint8_t)kind;
    m.u.away.quiet_s = (uint16_t)(quiet_s < 65535u ? quiet_s : 65535u);
    m.u.away.keep_s = (uint16_t)(keep_s < 65535u ? keep_s : 65535u);
    (void)v2s_send(s, &m);
}

void v2srv_away(v2srv *v, int kind, unsigned quiet_s, unsigned keep_s)
{
    v2s_sess *s;
    if (v == NULL || v->away == kind)
        return;
    v2s_wake(v);
    if (v->away == V2_AWAY_STAYS)
        v->away_ms = v2s_now_ms(v);
    v->away_keep_ms = keep_s * 1000u;
    if (kind == V2_AWAY_STAYS) {
        v->away = V2_AWAY_STAYS;
        for (s = v->all; s; s = s->all_next)
            if (s->away && s->conn == NULL) { /* it lost its connection meanwhile, and is waited for as before */
                s->away = s->away_ok = 0;
            } else if (s->away) {
                v2s_held_over(s); /* or it would be put by */
                say_away(s, kind, 0, 0);
                v2s_later_send(s);
            }
        return;
    }
    for (s = v->all; s; s = s->all_next) {
        if (!v2s_online(s) || s->away || !(s->client_caps & V2_CAP_AWAY))
            continue;
        v2s_send_token(s, keep_s);
        say_away(s, kind, quiet_s, keep_s);
        s->away = s->state == VS_ONLINE;
    }
    v->away = kind;
}

void v2s_on_away(v2s_sess *s)
{
    if (s->away)
        s->away_ok = 1;
}

/* It is thrown out, and hears so at once; or, if its client is still on its way
 * here, when that comes with its token (v2s_kill_told). Else that would log in
 * again by itself, as it does with a token that is too old. */
void v2s_say_kill(v2s_sess *s, const v2_msg *m)
{
    v2srv *v = s->srv;
    slice why = m->u.kill.reason;
    if (s->conn == NULL && s->held_until != 0) {
        size_t n = why.n < sizeof v->outs[0].why - 1u ? why.n : sizeof v->outs[0].why - 1u;
        unsigned i = v->nouts++ % (sizeof v->outs / sizeof v->outs[0]);
        while (n > 0 && n < why.n && ((uint8_t)why.p[n] & 0xc0u) == 0x80u)
            n--; /* not in the middle of a character */
        v->outs[i].id = s->id;
        memcpy(v->outs[i].why, why.p, n);
        v->outs[i].why[n] = '\0';
        return;
    }
    s->away = 0; /* what was put by for it does not matter any more */
    (void)v2s_send(s, m);
}

int v2s_kill_told(v2s_sess *s, uint64_t id)
{
    v2srv *v = s->srv;
    size_t i;
    v2_msg m;
    for (i = 0; i < sizeof v->outs / sizeof v->outs[0]; i++)
        if (id != 0 && v->outs[i].id == id) {
            v2_msg_init(&m, V2_MSG_KILL);
            m.u.kill.target = id;
            m.u.kill.reason = slice_cstr(v->outs[i].why);
            (void)v2s_send(s, &m);
            v2s_close(s, V2_UNBIND_LOGOFF, TE(server_v2_log_closed_kicked));
            return 1;
        }
    return 0;
}

int v2srv_away_kind(const v2srv *v) { return v != NULL ? v->away : V2_AWAY_STAYS; }

int v2srv_away_done(const v2srv *v)
{
    const v2s_sess *s;
    if (v == NULL)
        return 1;
    for (s = v->all; s; s = s->all_next)
        if (s->away && s->conn != NULL && s->state == VS_ONLINE &&
            (!s->away_ok || tp_conn_stream_pending(s->conn) > 0))
            return 0;
    return 1;
}

/* ---- the sessions, written down ---- */

/* A line of text, the time, for how long it is of use, and a record for each session: its length (4), then
 * fields of tag (1), length (4) and value. Whoever reads skips a tag it does
 * not know, so that either of two releases takes what the other wrote. Numbers
 * are big-endian. */
static const char saved_head[] = "openfsd sessions 1"; /* and its 0 */

enum {
    F_ID = 1, F_CID, F_RATING, F_MAX_RATING, F_EPOCH, F_ROLE, F_LABEL, F_SIM_TYPE, F_FSD_REV, F_REAL_NAME, F_CLIENT,
    F_PROTO, F_CAPS, F_AIRCRAFT, F_IP, F_IPKEY, F_LANG, F_ACCOUNT_LANG, F_ATC, F_VIS, F_MOTION, F_PDELTA, F_GROUND,
    F_DEVICE, F_LATER,
    /* The first of a record that is no session: one of the sweatbox
     * (sweatbox_lib.c); the id (8) and the callsign of one of its aircraft;
     * where an instructor is: id (8), session (4), airport (8), frequency (4) */
    F_TRAINING, F_PLANE, F_TRAINER
};

void v2s_f_num(buf *b, uint8_t tag, uint64_t v)
{
    if (v == 0)
        return;
    put_u(b, tag, 1);
    put_u(b, 8, 4);
    put_u(b, v, 8);
}

void v2s_f_bytes(buf *b, uint8_t tag, const void *p, size_t n)
{
    if (n == 0)
        return;
    put_u(b, tag, 1);
    put_u(b, n, 4);
    buf_put(b, p, n);
}

static void f_text(buf *b, uint8_t tag, const char *s) { v2s_f_bytes(b, tag, s, strlen(s)); }

/* What a motion is made of, in the order of the file. */
#define MOTION_LEN 65u
static void put_motion(buf *b, const v2_motion *m)
{
    put_u(b, F_MOTION, 1);
    put_u(b, MOTION_LEN, 4);
    put_u(b, m->t0, 4);
    put_u(b, m->seq, 2);
    put_u(b, m->kind, 1);
    put_u(b, m->flags, 1);
    put_u(b, m->lat, 4);
    put_u(b, m->lon, 4);
    put_u(b, (uint32_t)m->alt, 4);
    put_u(b, m->hdg, 2);
    put_u(b, (uint16_t)m->pitch, 2);
    put_u(b, (uint16_t)m->bank, 2);
    put_u(b, (uint32_t)m->vn, 4);
    put_u(b, (uint32_t)m->ve, 4);
    put_u(b, (uint32_t)m->vu, 4);
    put_u(b, (uint32_t)m->yaw_rate, 4);
    put_u(b, (uint32_t)m->acc_along, 4);
    put_u(b, (uint32_t)m->acc_vert, 4);
    put_u(b, (uint32_t)m->roll_rate, 4);
    put_u(b, (uint32_t)m->pitch_rate, 4);
    put_u(b, m->disc.lights, 1);
    put_u(b, m->disc.config, 1);
    put_u(b, m->disc.flaps, 1);
    put_u(b, m->disc.engines, 1);
    put_u(b, m->disc.xpdr_code, 2);
    put_u(b, m->disc.xpdr_mode, 1);
}

static int32_t get_i32(const uint8_t *p) { return (int32_t)(uint32_t)get_u(p, 4); }
static int16_t get_i16(const uint8_t *p) { return (int16_t)(uint16_t)get_u(p, 2); }

static void get_motion(const uint8_t *p, v2_motion *m)
{
    memset(m, 0, sizeof *m);
    m->t0 = (uint32_t)get_u(p, 4);
    m->seq = (uint16_t)get_u(p + 4, 2);
    m->kind = p[6];
    m->flags = p[7];
    m->lat = (uint32_t)get_u(p + 8, 4);
    m->lon = (uint32_t)get_u(p + 12, 4);
    m->alt = get_i32(p + 16);
    m->hdg = (uint16_t)get_u(p + 20, 2);
    m->pitch = get_i16(p + 22);
    m->bank = get_i16(p + 24);
    m->vn = get_i32(p + 26);
    m->ve = get_i32(p + 30);
    m->vu = get_i32(p + 34);
    m->yaw_rate = get_i32(p + 38);
    m->acc_along = get_i32(p + 42);
    m->acc_vert = get_i32(p + 46);
    m->roll_rate = get_i32(p + 50);
    m->pitch_rate = get_i32(p + 54);
    m->disc.lights = p[58];
    m->disc.config = p[59];
    m->disc.flaps = p[60];
    m->disc.engines = p[61];
    m->disc.xpdr_code = (uint16_t)get_u(p + 62, 2);
    m->disc.xpdr_mode = p[64];
}

static void put_session(v2srv *v, const v2s_sess *s, buf *b)
{
    const world_ent *e = s->slot != WORLD_NONE ? world_get(v->wd, s->slot) : NULL;
    const v2_motion *m = e != NULL ? world_latest(v->wd, s->slot) : NULL;
    uint8_t dev[32];
    size_t at = 0;
    slice one;
    unsigned i;
    v2s_f_num(b, F_ID, s->id);
    v2s_f_num(b, F_CID, (uint64_t)s->cid);
    v2s_f_num(b, F_RATING, (uint64_t)s->rating);
    v2s_f_num(b, F_MAX_RATING, (uint64_t)s->max_rating);
    v2s_f_num(b, F_EPOCH, s->epoch);
    v2s_f_num(b, F_ROLE, s->role);
    f_text(b, F_LABEL, s->label);
    v2s_f_num(b, F_SIM_TYPE, s->sim_type);
    v2s_f_num(b, F_FSD_REV, s->fsd_rev);
    f_text(b, F_REAL_NAME, s->real_name);
    f_text(b, F_CLIENT, s->client_name);
    v2s_f_num(b, F_PROTO, s->client_proto);
    v2s_f_num(b, F_CAPS, s->client_caps);
    f_text(b, F_AIRCRAFT, s->aircraft);
    f_text(b, F_IP, s->ip);
    f_text(b, F_IPKEY, s->ipkey);
    f_text(b, F_LANG, text_langs[text_lang_ok(s->lang)].tag);
    if (s->lang_known) { /* "" is an answer too */
        put_u(b, F_ACCOUNT_LANG, 1);
        put_u(b, strlen(s->account_lang), 4);
        buf_puts(b, s->account_lang);
    }
    if (s->role != V2_ROLE_PILOT && (s->facility != 0 || s->range_nm != 0 || s->nfreq != 0)) {
        put_u(b, F_ATC, 1);
        put_u(b, 6u + 4u * s->nfreq, 4);
        put_u(b, s->facility, 1);
        put_u(b, s->range_nm, 4);
        put_u(b, s->nfreq, 1);
        for (i = 0; i < s->nfreq; i++)
            put_u(b, s->freq_khz[i], 4);
    }
    if (e != NULL && e->nvis > 0) {
        put_u(b, F_VIS, 1);
        put_u(b, 8u * e->nvis, 4);
        for (i = 0; i < e->nvis; i++) {
            put_u(b, e->vis_lat[i], 4);
            put_u(b, e->vis_lon[i], 4);
        }
    }
    if (m != NULL)
        put_motion(b, m);
    if (e != NULL && e->slow.pdelta_ft != 0)
        v2s_f_num(b, F_PDELTA, (uint64_t)(uint32_t)e->slow.pdelta_ft);
    if (e != NULL && e->slow.ground_known) {
        put_u(b, F_GROUND, 1);
        put_u(b, 4, 4);
        put_u(b, (uint32_t)e->slow.ground_ft, 4);
    }
    if (v2s_p2p_device(s, dev))
        v2s_f_bytes(b, F_DEVICE, dev, sizeof dev);
    while (later_next(&s->later, &at, &one)) {
        v2_msg q;
        if (v2_msg_decode(one, &q) == V2_MSG_OK && worth_keeping(q.type))
            v2s_f_bytes(b, F_LATER, one.p, one.n);
    }
}

void v2srv_sessions_put(v2srv *v, buf *out)
{
    const v2s_sess *s;
    buf_put(out, saved_head, sizeof saved_head);
    put_u(out, (uint64_t)v2s_unix_ms(v), 8);
    put_u(out, v2s_now_ms(v), 4);
    put_u(out, v->away_keep_ms, 4);
    for (s = v->all; s; s = s->all_next) {
        size_t at = out->len, n;
        unsigned i;
        if (s->state != VS_ONLINE)
            continue;
        put_u(out, 0, 4);
        if (s->virt != NULL) {
            put_u(out, F_PLANE, 1);
            put_u(out, 8u + strlen(s->label), 4);
            put_u(out, s->id, 8);
            buf_puts(out, s->label);
        } else {
            put_session(v, s, out);
        }
        if (out->err)
            return;
        n = out->len - at - 4u;
        for (i = 0; i < 4; i++)
            out->p[at + i] = (char)(uint8_t)(n >> (24u - 8u * i));
    }
    v2s_sbx_put(v, out);
}

void v2s_training_record(buf *out, const buf *fields)
{
    put_u(out, 5u + fields->len, 4);
    v2s_f_bytes(out, F_TRAINING, fields->p, fields->len);
}

void v2s_trainer_record(buf *out, uint64_t id, uint32_t cur, const char at[8], uint32_t khz)
{
    put_u(out, 5u + 24u, 4);
    put_u(out, F_TRAINER, 1);
    put_u(out, 24, 4);
    put_u(out, id, 8);
    put_u(out, cur, 4);
    buf_put(out, at, 8);
    put_u(out, khz, 4);
}

/* ---- the ids of the sweatbox's aircraft ---- */

static void plane_known(v2srv *v, slice f)
{
    v2s_plane_id *n;
    if (f.n <= 8u || f.n - 8u > V2_LABEL_MAX)
        return;
    n = realloc(v->plane_ids, (v->nplane_ids + 1u) * sizeof *n);
    if (n == NULL)
        return;
    v->plane_ids = n;
    n += v->nplane_ids++;
    n->id = get_u((const uint8_t *)f.p, 8);
    memcpy(n->label, f.p + 8, f.n - 8u);
    n->label[f.n - 8u] = '\0';
}

uint64_t v2s_plane_id_of(v2srv *v, const char *label)
{
    size_t i;
    for (i = 0; i < v->nplane_ids; i++)
        if (strcmp(v->plane_ids[i].label, label) == 0) {
            uint64_t id = v->plane_ids[i].id;
            v->plane_ids[i] = v->plane_ids[--v->nplane_ids];
            return id > 1u && v2s_find(v, id) == NULL ? id : 0;
        }
    return 0;
}

void v2s_plane_ids_forget(v2srv *v)
{
    free(v->plane_ids);
    v->plane_ids = NULL;
    v->nplane_ids = 0;
}

/* The next field of a record. 0: there is none. */
int v2s_field(slice *r, uint8_t *tag, slice *f)
{
    size_t n;
    if (r->n < 5u)
        return 0;
    n = (size_t)get_u((const uint8_t *)r->p + 1, 4);
    if (n > r->n - 5u)
        return 0;
    *tag = (uint8_t)r->p[0];
    *f = slice_make(r->p + 5, n);
    r->p += 5u + n;
    r->n -= 5u + n;
    return 1;
}

static void set_text(char *dst, size_t cap, slice f)
{
    size_t n = f.n < cap - 1u ? f.n : cap - 1u;
    memcpy(dst, f.p, n);
    dst[n] = '\0';
}

typedef struct {
    v2_motion m;
    world_scope scope;
    uint32_t lat[WORLD_MAX_VIS], lon[WORLD_MAX_VIS];
    unsigned nvis;
    int32_t pdelta, ground;
    uint8_t have_m, have_ground, have_dev, dev[32];
} extras;

static void read_atc(v2srv *v, v2s_sess *s, const uint8_t *p, size_t n)
{
    unsigned i;
    if (n < 6u || p[5] > V2_MAX_FREQS || n < 6u + 4u * p[5])
        return;
    s->facility = p[0];
    s->range_nm = (uint32_t)get_u(p + 1, 4);
    if (s->range_nm > (uint32_t)v->cfg.max_vis_range_nm)
        s->range_nm = (uint32_t)v->cfg.max_vis_range_nm;
    s->nfreq = p[5];
    for (i = 0; i < s->nfreq; i++)
        s->freq_khz[i] = (uint32_t)get_u(p + 6u + 4u * i, 4);
}

/* late: how much the network's time here is ahead of the file's. */
static void read_session(v2srv *v, v2s_sess *s, slice r, extras *x, uint32_t late)
{
    uint8_t tag;
    slice f;
    while (v2s_field(&r, &tag, &f)) {
        const uint8_t *p = (const uint8_t *)f.p;
        uint64_t u = f.n == 8u ? get_u(p, 8) : 0;
        switch (tag) {
        case F_ID: s->id = u; break;
        case F_CID: s->cid = (int)(u & 0x7fffffffu); break;
        case F_RATING: s->rating = (int)(u & 0xffu); break;
        case F_MAX_RATING: s->max_rating = (int)(u & 0xffu); break;
        case F_EPOCH: s->epoch = (uint32_t)u; break;
        case F_ROLE: s->role = (uint8_t)u; break;
        case F_LABEL: set_text(s->label, sizeof s->label, f); break;
        case F_SIM_TYPE: s->sim_type = (uint32_t)u; break;
        case F_FSD_REV: s->fsd_rev = (uint32_t)u; break;
        case F_REAL_NAME: set_text(s->real_name, sizeof s->real_name, f); break;
        case F_CLIENT: set_text(s->client_name, sizeof s->client_name, f); break;
        case F_PROTO: s->client_proto = (uint32_t)u; break;
        case F_CAPS: s->client_caps = u; break;
        case F_AIRCRAFT: set_text(s->aircraft, sizeof s->aircraft, f); break;
        case F_IP: set_text(s->ip, sizeof s->ip, f); break;
        case F_IPKEY: set_text(s->ipkey, sizeof s->ipkey, f); break;
        case F_LANG: {
            char t[V2_LANGUAGE_MAX + 1u];
            set_text(t, sizeof t, f);
            s->lang = text_lang_find(t);
            if (s->lang < 0)
                s->lang = TEXT_ENGLISH;
            break;
        }
        case F_ACCOUNT_LANG:
            set_text(s->account_lang, sizeof s->account_lang, f);
            s->lang_known = 1;
            break;
        case F_ATC: read_atc(v, s, p, f.n); break;
        case F_VIS:
            for (x->nvis = 0; x->nvis < WORLD_MAX_VIS && 8u * (x->nvis + 1u) <= f.n; x->nvis++) {
                x->lat[x->nvis] = (uint32_t)get_u(p + 8u * x->nvis, 4);
                x->lon[x->nvis] = (uint32_t)get_u(p + 8u * x->nvis + 4u, 4);
            }
            break;
        case F_MOTION:
            if (f.n >= MOTION_LEN) {
                get_motion(p, &x->m);
                x->m.t0 += late;
                x->have_m = v2_motion_valid(&x->m) != 0;
            }
            break;
        case F_PDELTA: x->pdelta = (int32_t)(uint32_t)u; break;
        case F_GROUND:
            if (f.n >= 4u) {
                x->ground = get_i32(p);
                x->have_ground = 1;
            }
            break;
        case F_DEVICE:
            if (f.n == 32u) {
                memcpy(x->dev, p, 32);
                x->have_dev = 1;
            }
            break;
        case F_LATER: (void)later_put(s, f.p, f.n); break;
        default: break;
        }
    }
}

static int fit_to_hold(v2srv *v, const v2s_sess *s)
{
    return s->id > 1u && s->cid > 0 && s->role >= V2_ROLE_PILOT && s->role <= V2_ROLE_OBSERVER &&
           v2s_label_ok(slice_cstr(s->label)) && v2s_find(v, s->id) == NULL && !v2s_was_killed(v, s->id) &&
           !v2s_account_old(v, s->cid, s->epoch) && (v->cfg.max_sessions == 0 || v->nonline < v->cfg.max_sessions);
}

/* 1 if it is held now. */
static int hold_one(v2srv *v, slice r, uint32_t late)
{
    v2s_sess *s = calloc(1, sizeof *s);
    extras x;
    unsigned i;
    if (s == NULL)
        return 0;
    memset(&x, 0, sizeof x);
    s->magic = V2S_SESS_MAGIC;
    s->srv = v;
    s->slot = WORLD_NONE;
    s->lang_asked = -1;
    s->lang = TEXT_ENGLISH;
    read_session(v, s, r, &x, late);
    if (!fit_to_hold(v, s) || v2s_hold(s) != 0) {
        v2s_later_drop(s);
        free(s);
        return 0;
    }
    if (s->role != V2_ROLE_PILOT) {
        world_scope_default(&x.scope, s->facility, s->range_nm * V2_NM_CM);
        world_set_scope(v->wd, s->slot, &x.scope);
        for (i = 0; i < x.nvis; i++)
            world_set_vis(v->wd, s->slot, i, x.lat[i], x.lon[i]);
    }
    if (x.have_m)
        world_update(v->wd, s->slot, &x.m);
    if (x.pdelta != 0)
        v2s_pdelta_set(v, s->slot, &s->pd, x.pdelta);
    if (x.have_ground)
        v2s_ground_set(v, s->slot, 1, x.ground);
    if (x.have_dev)
        v2s_p2p_device_ok(s, x.dev);
    v2s_hold_on(s);
    return 1;
}

size_t v2srv_sessions_take(v2srv *v, slice saved, long long ago_ms)
{
    size_t head = sizeof saved_head, n = 0, seen = 0;
    uint64_t then_ms, now_ms;
    uint32_t late;
    if (v == NULL || saved.n < head + 16u || memcmp(saved.p, saved_head, head) != 0)
        return 0;
    v2s_wake(v);
    then_ms = get_u((const uint8_t *)saved.p + head, 8);
    now_ms = (uint64_t)v2s_unix_ms(v);
    if (ago_ms >= 0 && (now_ms < then_ms + (uint64_t)ago_ms || now_ms - then_ms > (uint64_t)ago_ms + 1000u))
        then_ms = now_ms - (uint64_t)ago_ms; /* the clocks of the two machines differ */
    /* What the network's time would be there now, and what it is here. */
    late = v2s_now_ms(v) - ((uint32_t)get_u((const uint8_t *)saved.p + head + 8, 4) + (uint32_t)(now_ms - then_ms));
    if (now_ms < then_ms || now_ms - then_ms > get_u((const uint8_t *)saved.p + head + 12, 4))
        return 0; /* their tokens are too old as well, or a clock jumped */
    saved.p += head + 16u;
    saved.n -= head + 16u;
    while (saved.n >= 4u && seen++ < SAVED_MAX) {
        size_t k = (size_t)get_u((const uint8_t *)saved.p, 4);
        if (k > saved.n - 4u)
            break;
        {
            slice r = slice_make(saved.p + 4, k), all = r, f = {0};
            uint8_t tag = 0;
            (void)v2s_field(&r, &tag, &f);
            if (tag == F_TRAINING)
                v2s_sbx_take(v, f, now_ms - then_ms);
            else if (tag == F_PLANE)
                plane_known(v, f);
            else if (tag == F_TRAINER)
                v2s_sbx_take_trainer(v, f);
            else
                n += (size_t)hold_one(v, all, late);
        }
        saved.p += 4u + k;
        saved.n -= 4u + k;
    }
    if (n > 0)
        log_info(TE(server_v2_log_held), (unsigned long)n, v->cfg.held_ms / 1000);
    return n;
}

void v2s_held_expire(v2srv *v, long long now)
{
    v2s_sess *s;
    if (v->nheld == 0)
        return;
    for (s = v->all; s; s = s->all_next)
        if (s->held_until != 0 && now >= s->held_until)
            v2s_close(s, V2_UNBIND_TIMEOUT, TE(server_v2_log_closed_timed_out));
}
