/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The adapter session (see core.h). */
#include "adapter/core.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "adapter/alias.h"
#include "adapter/sbxlink.h"
#include "adapter/track.h"
#include "core/buf.h"
#include "core/log.h"
#include "crypto/crypto.h"
#include "text/adapter.h"

#define TICK_US 50000u
#define ANSWER_US 30000000u      /* no answer to the login by then: UNREACHABLE */
#define ANSWER_BUSY_US 60000000u /* the server is there but busy: this much more */
#define SWEEP_US 8000000u        /* after a reconnect, who was not bound again has left. Of a server that was
                                    restarted some know at once, others after 3 s of silence */
#define OWN_REFRESH_US 1000000u  /* the own state goes through the filter at least this often */
#define OWN_STALE_US 2000000u    /* a frame older than this says where, no longer how fast */
#define OWN_GONE_US 15000000u    /* no frames for this long: the aircraft stands still */
#define OWN_FIRST_US 300000u     /* the first frame waits this long for others that tell its speed */
#define SEARCH_US 5000000u
/* A message about someone without a callsign waits this long for it: a server
 * of an earlier build says it only once they come into view. It binds
 * newcomers in rounds of a second: their position is read when the next one
 * starts, and each receiver has its turn during that one. */
#define NAME_US 2200000u
#define MAX_SEARCH 4u
#define MAX_WAIT 64u
#define MAX_MOVED 256u
#define SEND_TRIES 200u          /* ticks a message waits for room in the send buffer */
#define ALIAS_HOLD_MS 60000u
#define ALIAS_KNOWN_MS 600000u
/* The server allows 20 messages a second and bursts of 100, and one search a
 * second in bursts of 5; stay below. Thousandths of a message. */
#define MSG_RATE 18u
#define MSG_BURST 80000u
#define FIND_RATE 900u
#define FIND_BURST 4000u

enum { S_IDLE, S_CONNECTING, S_ONLINE, S_RECONNECTING };

/* What the core keeps with each aircraft of the client core's view. */
typedef struct {
    hub_peer *p;             /* NULL while held, or without a name */
    v2_atc_config atc;
    int have_atc;
} arec;

typedef struct {
    int used;
    uint32_t qid;
    uint64_t t;
    char name[ALIAS_NAME_MAX + 1];
} search;

typedef struct {
    uint8_t *bytes;          /* the encoded message */
    size_t n;
    uint64_t from, t;
} waiting;

typedef struct {
    uint64_t t;
    uint32_t have, rate, burst;
} bucket;

struct acore {
    acore_config cfg;
    hub *h;
    char network[300], client_name[V2_LABEL_MAX + 64];
    char p2p_group[V2_P2P_GROUP_MAX + 1];
    char language[V2_LANGUAGE_MAX + 1u]; /* cfg.language; "": the adapter said none */
    uint8_t dev[64];
    int have_dev;
    uint64_t now;
    int state;
    unsigned gen;
    /* the login */
    int role;
    uint32_t cid;
    char callsign[ALIAS_NAME_MAX + 1];
    uint8_t salt[16], check[32];  /* the password's */
    int device_login;
    uint64_t asked_at, answer_by;
    unsigned long long busy_seen;
    /* the session */
    v2c *c, *dying;
    uint64_t dying_at;
    uint64_t own_id;
    aliases al;
    uint64_t sweep_at;            /* 0: none due */
    int quiet_motd;
    int error;                    /* of the fatal ERROR the server sent */
    char error_text[257];
    uint8_t *own_fp;              /* encoded FLIGHT_PLAN, for a client that comes back */
    size_t own_fp_n;
    struct { uint64_t from, to; } moved[MAX_MOVED];
    unsigned nmoved;
    /* messages */
    hub_cmd *out, *out_last;
    search find[MAX_SEARCH];
    uint32_t next_qid;
    bucket msgs, finds;
    waiting wait[MAX_WAIT];
    unsigned nwait;
    int unnamed;                  /* name_known had to pass */
    conv_in_t in;
    /* the own aircraft or position */
    track trk;
    uint64_t frame_at;            /* the newest frame came then; 0: none since oa_connect */
    int snap, stood;
    int fresh;                    /* nothing sent yet: 1, 2 while the speed of the first frame is not known */
    oa_controller ctl;
    int have_ctl, ctl_unsent, nvis;
    uint64_t own_next;
    sbxlink *sbx;                 /* the sweatbox of this session; NULL: the client has no window for it */
    /* hold */
    int hold;
    uint64_t hold_until;
    uint64_t next_tick, next_expire;
    oa_status st;
};

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = src ? strlen(src) : 0u;
    if (n >= cap)
        n = cap - 1u;
    if (n)
        memcpy(dst, src, n);
    dst[n] = '\0';
}

static uint32_t ms_of(const acore *a) { return (uint32_t)(a->now / 1000u); }

static void rnd(acore *a, void *out, size_t n)
{
    if (a->cfg.random)
        a->cfg.random(a->cfg.random_ud, out, n);
    else if (crypto_random(out, n) != 0)
        memset(out, 0, n);
}

static long long unix_s(acore *a) { return a->cfg.unix_s ? a->cfg.unix_s(a->cfg.ud) : (long long)time(NULL); }

/* ---- pacing ------------------------------------------------------------------- */

static void bucket_init(bucket *b, uint64_t now, uint32_t rate, uint32_t burst)
{
    b->t = now;
    b->have = b->burst = burst;
    b->rate = rate;
}

static int bucket_take(bucket *b, uint64_t now)
{
    uint64_t ms = now > b->t ? (now - b->t) / 1000u : 0u, v;
    if (ms > 0) {
        v = b->have + (ms > 100000u ? 100000u : ms) * b->rate;
        b->have = v > b->burst ? b->burst : (uint32_t)v;
        b->t += ms * 1000u;
    }
    if (b->have < 1000u)
        return 0;
    b->have -= 1000u;
    return 1;
}

/* ---- the client core's life ------------------------------------------------------ */

static void free_rec(void *ctx, v2c_aircraft *ac)
{
    (void)ctx;
    free(ac->user);
    ac->user = NULL;
}

static void free_v2c(acore *a, v2c *c)
{
    if (a->cfg.v2c_freeing)
        a->cfg.v2c_freeing(a->cfg.ud, c);
    v2c_each(c, free_rec, NULL); /* it drops the view without events */
    v2c_free(c);
}

/* Log off (the server forgets the session) and let it linger. */
static void stop_v2(acore *a)
{
    if (a->c == NULL)
        return;
    if (a->cfg.resume_save)
        a->cfg.resume_save(a->cfg.ud, a->role, a->callsign, NULL);
    sbxlink_free(a->sbx);
    a->sbx = NULL;
    v2c_stop(a->c, a->now);
    if (a->dying != NULL)
        free_v2c(a, a->dying);
    a->dying = a->c;
    a->dying_at = a->now + ACORE_LINGER_US;
    a->c = NULL;
}

/* ---- names and ids ------------------------------------------------------------------ */

static arec *rec_of(v2c_aircraft *ac) { return ac->user; }

static hub_peer *peer_of(acore *a, uint64_t sid)
{
    v2c_aircraft *ac = a->c && sid != 0 ? v2c_find_session(a->c, sid) : NULL;
    return ac != NULL && rec_of(ac) != NULL ? rec_of(ac)->p : NULL;
}

static uint64_t id_of(void *ud, uint64_t sid)
{
    acore *a = ud;
    const hub_peer *p = peer_of(a, sid);
    return p != NULL ? p->info.session : sid;
}

/* The callsign, or NULL. Of someone out of view the server's word counts: it
 * says it before each message, and it may be a new one. */
static const char *known(acore *a, uint64_t sid)
{
    const alias *al = alias_find(&a->al, sid);
    const char *label = NULL;
    uint8_t kind = 0;
    if (a->c != NULL && sid != a->own_id && (al == NULL || al->state != LA_VIEW))
        label = v2c_callsign(a->c, sid, &kind);
    if (label != NULL)
        (void)alias_learn(&a->al, sid, slice_cstr(label), kind, ms_of(a));
    return alias_name(&a->al, sid);
}

static const char *name_of(void *ud, uint64_t sid)
{
    acore *a = ud;
    const char *n;
    if (sid == 0)
        return "SERVER";
    n = known(a, sid);
    if (n == NULL) /* a server of an earlier build */
        n = alias_stranger(&a->al, sid, ms_of(a));
    return n != NULL ? n : "UNKNOWN";
}

/* Someone new just after a reconnect may be a peer who has another session
 * now. That shows when the server binds them again (returning), and until
 * then the callsign seems to be taken: by themselves. */
static const char *name_known(void *ud, uint64_t sid)
{
    acore *a = ud;
    const char *n = sid == 0 ? "SERVER" : known(a, sid);
    const alias *al = a->sweep_at != 0 ? alias_find(&a->al, sid) : NULL;
    if (n == NULL || (al != NULL && !al->seen))
        a->unnamed = 1;
    return n != NULL ? n : "";
}

/* A session the client knows as `from` is now `to`. */
static void moved_add(acore *a, uint64_t from, uint64_t to)
{
    unsigned i, n = a->nmoved < MAX_MOVED ? a->nmoved : MAX_MOVED;
    for (i = 0; i < n; i++)
        if (a->moved[i].to == from)
            a->moved[i].to = to;
    a->moved[a->nmoved % MAX_MOVED].from = from;
    a->moved[a->nmoved % MAX_MOVED].to = to;
    a->nmoved++;
}

static uint64_t sid_of_id(acore *a, uint64_t id)
{
    const hub_peer *p = hub_peer_by_id(a->h, id);
    unsigned i, n = a->nmoved < MAX_MOVED ? a->nmoved : MAX_MOVED;
    if (p != NULL)
        return p->sid;
    for (i = 0; i < n; i++)
        if (a->moved[i].from == id)
            return a->moved[i].to;
    return id;
}

/* ---- events to the client -------------------------------------------------------------- */

/* A message is delivered at once under the callsign its sender keeps. While
 * that is not known it waits a moment, and each sender's later ones with it. */
static int ready(acore *a, const v2_msg *m, uint64_t waited)
{
    conv_names n = {NULL, id_of, name_known};
    n.ud = a;
    a->unnamed = 0;
    return !conv_in(&a->in, m, &n) || !a->unnamed || waited >= NAME_US;
}

static void give(acore *a, const v2_msg *m)
{
    conv_names n = {NULL, id_of, name_of};
    n.ud = a;
    if (!conv_in(&a->in, m, &n))
        return;
    a->st.messages_in++;
    hub_message(a->h, &a->in.m, NULL);
}

static void give_waiting(acore *a, unsigned i)
{
    waiting w = a->wait[i];
    v2_msg m;
    a->nwait--;
    memmove(&a->wait[i], &a->wait[i + 1u], (a->nwait - i) * sizeof w);
    if (v2_msg_decode(slice_make((const char *)w.bytes, w.n), &m) == V2_MSG_OK)
        give(a, &m);
    free(w.bytes);
}

static int waits(const acore *a, uint64_t from, unsigned before)
{
    unsigned i;
    for (i = 0; i < before; i++)
        if (a->wait[i].from == from)
            return 1;
    return 0;
}

/* Those that need not wait any longer; leaving: everything from this session. */
static void release_waiting(acore *a, uint64_t leaving)
{
    unsigned i = 0;
    while (i < a->nwait) {
        const waiting *w = &a->wait[i];
        v2_msg m;
        if (!waits(a, w->from, i) &&
            ((leaving != 0 && w->from == leaving) ||
             v2_msg_decode(slice_make((const char *)w->bytes, w->n), &m) != V2_MSG_OK || ready(a, &m, a->now - w->t)))
            give_waiting(a, i);
        else
            i++;
    }
}

static void deliver(acore *a, const v2_msg *m)
{
    uint64_t from = conv_sender(m);
    buf b;
    uint8_t *copy = NULL;
    if (!waits(a, from, a->nwait) && ready(a, m, 0)) {
        give(a, m);
        return;
    }
    buf_init(&b, V2_MSG_MAX);
    if (v2_msg_encode(&b, m) == V2_MSG_OK && !b.err && (copy = malloc(b.len)) != NULL)
        memcpy(copy, b.p, b.len);
    if (a->nwait == MAX_WAIT)
        give_waiting(a, 0);
    if (copy != NULL) {
        waiting *w = &a->wait[a->nwait++];
        w->bytes = copy;
        w->n = b.len;
        w->from = from;
        w->t = a->now;
    } else {
        give(a, m);
    }
    buf_free(&b);
}

static void deliver_error(acore *a, int code, int type, const char *name, const char *text)
{
    oa_msg m;
    memset(&m, 0, sizeof m);
    m.type = OA_MSG_ERROR;
    m.dest = OA_TO_PEER;
    m.code = code;
    m.op = type;
    m.from_name = "SERVER";
    m.name = name;
    m.text = text;
    hub_message(a->h, &m, NULL);
}

static void deliver_atc(acore *a, hub_peer *p, const v2_atc_config *cfg)
{
    v2_msg m;
    conv_names n;
    if (p->have_atc && p->atc.facility == cfg->facility && p->atc.range_nm == cfg->range_nm &&
        p->atc.nfreq == cfg->nfreq && memcmp(p->atc.freq_khz, cfg->freq_khz, sizeof cfg->freq_khz) == 0)
        return; /* the server repeats it after a reconnect */
    p->atc = *cfg;
    p->have_atc = 1;
    if (!p->shown)
        return;
    v2_msg_init(&m, V2_MSG_ATC_CONFIG);
    m.u.atc_config = *cfg;
    m.u.atc_config.from = p->sid;
    n.ud = a;
    n.id = id_of;
    n.name = name_of;
    if (conv_in(&a->in, &m, &n)) {
        a->st.messages_in++;
        hub_message(a->h, &a->in.m, p);
    }
}

static void show(acore *a, hub_peer *p)
{
    if (p->shown)
        return;
    hub_peer_show(a->h, p);
    p->next_pos = a->now + (uint64_t)a->cfg.position_ms * 1000u;
    if (p->have_atc) {
        v2_atc_config cfg = p->atc;
        p->have_atc = 0;
        deliver_atc(a, p, &cfg);
    }
}

/* p is gone from the client's traffic. */
static void leave(acore *a, hub_peer *p, int code)
{
    uint64_t sid = p->sid;
    release_waiting(a, sid);
    if (code == V2_UNBIND_OUT_OF_VIEW)
        alias_unbind(&a->al, sid, ms_of(a));
    else
        alias_gone(&a->al, sid, ms_of(a));
    hub_peer_drop(a->h, p, code);
}

/* ---- the view ------------------------------------------------------------------------------ */

/* Just back after a reconnect: is this someone who was there before? With the
 * same session, or (the server or the other client restarted) a new one of
 * the same account under the same callsign. */
static hub_peer *returning(acore *a, const v2c_aircraft *ac)
{
    hub_peer *p;
    for (p = hub_first(a->h); p != NULL; p = p->next)
        if (!p->bound && p->sid == ac->session)
            return p;
    if (a->sweep_at == 0)
        return NULL;
    for (p = hub_first(a->h); p != NULL; p = p->next)
        if (!p->bound && p->info.kind == ac->kind && p->info.cid == ac->cid && strcmp(p->info.label, ac->label) == 0 &&
            v2c_find_session(a->c, p->sid) == NULL) {
            alias_move(&a->al, p->sid, ac->session);
            moved_add(a, p->sid, ac->session);
            p->sid = ac->session;
            return p;
        }
    return NULL;
}

/* Someone's pressure altitude and the terrain below them. None is known of a
 * peer the server has just bound again after a reconnect: the old one stays
 * until it is, or until the server has had the time to say it. */
static void on_slow(acore *a, const v2c_aircraft *ac)
{
    hub_peer *p = ac->user != NULL ? ((const arec *)ac->user)->p : NULL;
    if (p != NULL && (ac->pdelta.known || a->sweep_at == 0))
        hub_peer_pressure(a->h, p, &ac->pdelta);
    if (p != NULL && (ac->ground.known || a->sweep_at == 0))
        hub_peer_ground(a->h, p, &ac->ground);
}

/* again: as hub_peer_state has it. */
static void on_state(acore *a, v2c_aircraft *ac, int again)
{
    hub_peer *p = rec_of(ac) ? rec_of(ac)->p : NULL;
    a->st.states_in++;
    if (p == NULL)
        return;
    on_slow(a, ac);
    if (hub_peer_state(a->h, p, &ac->m, ac->last_ms, again))
        hub_peer_position(a->h, p); /* a controller's place is new */
    show(a, p);
}

static void on_bind(acore *a, v2c_aircraft *ac)
{
    arec *r = rec_of(ac);
    const char *name = NULL;
    char old[ALIAS_NAME_MAX + 1];
    oa_peer info;
    if (r == NULL) {
        r = calloc(1, sizeof *r);
        if (r == NULL)
            return;
        ac->user = r;
    }
    if (a->hold || ac->session == a->own_id)
        return;
    if (r->p != NULL && r->p->sid != ac->session) { /* the handle is someone else's now */
        leave(a, r->p, V2_UNBIND_OUT_OF_VIEW);
        r->p = NULL;
        r->have_atc = 0;
    }
    if (r->p == NULL) {
        r->p = returning(a, ac);
        if (r->p != NULL)
            r->p->bound = 1;
    }
    if (alias_bind(&a->al, ac->session, slice_cstr(ac->label), ac->kind, ms_of(a), &name, old) == LA_FAIL) {
        log_warn(TE(adapter_log_no_callsign), ac->label, (unsigned long long)ac->session);
        return;
    }
    memset(&info, 0, sizeof info);
    info.session = r->p != NULL ? r->p->info.session : ac->session;
    info.cid = ac->cid;
    info.sim_type = ac->sim_type;
    info.kind = ac->kind;
    info.rating = ac->rating;
    info.verified = (ac->flags & V2_BIND_VERIFIED_ATC) != 0;
    copy_str(info.callsign, sizeof info.callsign, name);
    copy_str(info.label, sizeof info.label, ac->label);
    copy_str(info.aircraft, sizeof info.aircraft, ac->aircraft);
    copy_str(info.real_name, sizeof info.real_name, ac->real_name);
    if (r->p != NULL) {
        hub_peer_update(a->h, r->p, &info);
    } else {
        r->p = hub_peer_add(a->h, &info, ac->session);
        if (r->p == NULL)
            return;
    }
    if (ac->kind != V2_ROLE_PILOT)
        show(a, r->p);
    if (r->have_atc)
        deliver_atc(a, r->p, &r->atc);
    release_waiting(a, 0);
}

static void on_unbind(acore *a, v2c_aircraft *ac, int code)
{
    arec *r = rec_of(ac);
    hub_peer *p = r ? r->p : NULL;
    free(r);
    ac->user = NULL;
    if (p == NULL)
        return;
    if (a->state == S_RECONNECTING && p->shown)
        p->bound = 0; /* the server binds everyone again; the sweep decides */
    else
        leave(a, p, code);
}

static int all_bound(acore *a)
{
    const hub_peer *p;
    for (p = hub_first(a->h); p != NULL; p = p->next)
        if (!p->bound)
            return 0;
    return 1;
}

static void sweep(acore *a)
{
    hub_peer *p, *next;
    a->sweep_at = 0;
    a->quiet_motd = 0;
    for (p = hub_first(a->h); p != NULL; p = next) {
        next = p->next;
        if (!p->bound)
            leave(a, p, V2_UNBIND_OUT_OF_VIEW);
    }
}

/* ---- the own aircraft or position -------------------------------------------------------- */

static int flies(const acore *a) { return a->role == OA_PILOT || (a->role == OA_OBSERVER && !a->have_ctl); }

static void own_state(acore *a, const v2_motion *m)
{
    a->own_next = a->now + OWN_REFRESH_US;
    if (a->c != NULL && v2c_set_own(a->c, m, a->now) == 1)
        a->st.states_out++;
}

/* The aircraft stands where it was: a paused simulator. */
static void stand_still(acore *a, uint32_t net)
{
    if (!a->stood) {
        track_carry(&a->trk.truth, net, &a->trk.truth);
        a->trk.truth.kind = V2_MODEL_STATIC;
        a->trk.truth.flags |= V2_MF_PAUSED;
        v2_motion_canon(&a->trk.truth);
        a->stood = 1;
        a->snap = 1;
    }
}

static void own_refresh(acore *a)
{
    v2_motion m;
    uint32_t net;
    if (a->c == NULL || !v2c_online(a->c) || !v2c_time_valid(a->c))
        return;
    a->own_next = a->now + OWN_REFRESH_US;
    net = v2c_network_ms(a->c, a->now);
    if (flies(a)) {
        if (!a->trk.have)
            return;
        if (a->hold || a->now - a->frame_at > OWN_GONE_US)
            stand_still(a, net);
        track_carry(&a->trk.truth, net, &m);
        if (a->snap && !a->stood) {
            m.flags |= V2_MF_TELEPORT;
            a->snap = 0;
        }
        if (!a->stood)
            a->fresh = 0;
        own_state(a, &m);
    } else if (a->have_ctl) {
        track_still(a->ctl.lat[0], a->ctl.lon[0], &m);
        if (a->snap)
            m.flags |= V2_MF_TELEPORT;
        a->snap = 0;
        own_state(a, &m);
    }
}

static void own_frame(acore *a)
{
    oa_own o;
    v2_motion m;
    uint64_t t;
    /* Until it can be sent, the newest frame waits in the hub. */
    if (a->hold || !flies(a) || a->state != S_ONLINE || !v2c_online(a->c) || !v2c_time_valid(a->c) ||
        !hub_take_own(a->h, a->gen, &o, &t))
        return;
    if (t < a->asked_at && a->asked_at - t > OWN_STALE_US)
        return; /* long before oa_connect, and the simulator gave no other: who knows where it is now */
    if (a->now > t && a->now - t > OWN_STALE_US) {
        o.have_velocity = 1;
        o.vn = o.ve = o.vu = o.pitch_rate = o.bank_rate = o.yaw_rate = 0.0;
        t = a->now;
    }
    if (track_feed(&a->trk, &o, t, v2c_network_ms(a->c, t), &m) != 0)
        return;
    a->frame_at = t;
    a->stood = 0;
    v2c_set_pressure_delta(a->c, o.have_pressure_alt ? o.pressure_alt_ft - o.alt_ft : 0.0, a->now);
    v2c_set_ground(a->c, o.have_ground, o.ground_alt_ft, o.alt_ft, a->now);
    if (a->fresh && !a->trk.moving_known) { /* parked or flying? the next frames tell */
        if (a->fresh == 1)
            a->own_next = a->now + OWN_FIRST_US;
        a->fresh = 2;
        return;
    }
    if (a->snap)
        m.flags |= V2_MF_TELEPORT;
    a->fresh = a->snap = 0;
    if (a->now >= t + 2000u) { /* taken late: where it is by now */
        uint8_t tele = m.flags & V2_MF_TELEPORT;
        track_carry(&m, v2c_network_ms(a->c, a->now), &m);
        m.flags |= tele;
    }
    own_state(a, &m);
}

static int send_controller(acore *a)
{
    v2_msg m;
    uint32_t i;
    v2_msg_init(&m, V2_MSG_ATC_CONFIG);
    m.u.atc_config.facility = (uint8_t)a->ctl.facility;
    m.u.atc_config.range_nm = a->ctl.range_nm;
    m.u.atc_config.nfreq = (uint8_t)a->ctl.nfreq;
    for (i = 0; i < a->ctl.nfreq; i++)
        m.u.atc_config.freq_khz[i] = a->ctl.freq_khz[i];
    if (v2c_send(a->c, &m) != 0)
        return -1;
    (void)bucket_take(&a->msgs, a->now);
    /* Further centres; one that is no longer there moves to the position. */
    for (i = 1; i < 4u; i++) {
        uint32_t k = i < a->ctl.ncentres ? i : 0u;
        if (k == 0 && (int)i > a->nvis)
            continue;
        v2_msg_init(&m, V2_MSG_VIS_CENTER);
        m.u.vis_center.index = (uint8_t)(i - 1u);
        m.u.vis_center.lat_e7 = (int32_t)(a->ctl.lat[k] * 1e7);
        m.u.vis_center.lon_e7 = (int32_t)((a->ctl.lon[k] > 180.0    ? a->ctl.lon[k] - 360.0
                                           : a->ctl.lon[k] < -180.0 ? a->ctl.lon[k] + 360.0
                                                                    : a->ctl.lon[k]) *
                                          1e7);
        if (v2c_send(a->c, &m) != 0)
            return -1;
        (void)bucket_take(&a->msgs, a->now);
    }
    a->nvis = (int)a->ctl.ncentres - 1;
    return 0;
}

static void own_controller(acore *a)
{
    oa_controller c;
    if ((a->state != S_IDLE || a->hold) && hub_take_controller(a->h, a->gen, &c)) {
        if (a->have_ctl && (c.lat[0] != a->ctl.lat[0] || c.lon[0] != a->ctl.lon[0]))
            a->snap = 1;
        if (a->have_ctl && memcmp(&c, &a->ctl, sizeof c) == 0)
            return;
        a->ctl = c;
        a->have_ctl = 1;
        a->ctl_unsent = 1;
        if (!flies(a))
            a->own_next = a->now;
    }
    if (a->ctl_unsent && a->role != OA_PILOT && a->have_ctl && a->c != NULL && v2c_online(a->c) &&
        send_controller(a) == 0)
        a->ctl_unsent = 0;
}

/* ---- messages out --------------------------------------------------------------------------- */

static void out_clear(acore *a)
{
    while (a->out != NULL) {
        hub_cmd *c = a->out;
        a->out = c->next;
        hub_cmd_free(a->h, c);
    }
    a->out_last = NULL;
    memset(a->find, 0, sizeof a->find);
}

static search *find_by_name(acore *a, const char *name)
{
    size_t i;
    for (i = 0; i < MAX_SEARCH; i++)
        if (a->find[i].used && strcmp(a->find[i].name, name) == 0)
            return &a->find[i];
    return NULL;
}

/* The session r names: 1, or 0 while the server is asked for it. */
static int resolve(acore *a, const conv_ref *r, uint64_t *sid)
{
    size_t i;
    v2_msg m;
    *sid = 0;
    if (!r->used)
        return 1;
    if (r->id != 0) {
        *sid = sid_of_id(a, r->id);
        return 1;
    }
    if (alias_session(&a->al, slice_cstr(r->name), sid) == 0)
        return 1;
    if (find_by_name(a, r->name) != NULL)
        return 0;
    for (i = 0; i < MAX_SEARCH && a->find[i].used; i++) {
    }
    if (i == MAX_SEARCH || !bucket_take(&a->finds, a->now))
        return 0;
    v2_msg_init(&m, V2_MSG_LABEL_SEARCH);
    m.u.search.query_id = ++a->next_qid;
    m.u.search.label = slice_cstr(r->name);
    m.u.search.max = 4;
    if (v2c_send(a->c, &m) == 0) {
        a->find[i].used = 1;
        a->find[i].qid = a->next_qid;
        a->find[i].t = a->now;
        memcpy(a->find[i].name, r->name, sizeof a->find[i].name);
    }
    return 0;
}

/* Nobody has that callsign: every message to them comes back. */
static void unknown(acore *a, const char *name)
{
    hub_cmd **at = &a->out, *last = NULL;
    while (*at != NULL) {
        hub_cmd *c = *at;
        if ((c->to.used && c->to.id == 0 && strcmp(c->to.name, name) == 0) ||
            (c->target.used && c->target.id == 0 && strcmp(c->target.name, name) == 0)) {
            *at = c->next;
            deliver_error(a, V2_EC_NO_SUCH_SESSION, c->msg_type, name, T(adapter_message_no_such_callsign));
            hub_cmd_free(a->h, c);
        } else {
            last = c;
            at = &c->next;
        }
    }
    a->out_last = last;
}

static void on_label_result(acore *a, const v2_label_result *r)
{
    size_t i;
    for (i = 0; i < MAX_SEARCH; i++)
        if (a->find[i].used && a->find[i].qid == r->query_id)
            break;
    if (i == MAX_SEARCH)
        return;
    a->find[i].used = 0;
    if (r->count > 0) {
        /* Nearest first: clients have one of each callsign, so the nearest one
         * with the label is the one they mean. */
        uint64_t sid;
        (void)alias_learn(&a->al, r->c[0].session, r->c[0].label, r->c[0].kind, ms_of(a));
        if (alias_session(&a->al, slice_cstr(a->find[i].name), &sid) == 0)
            return;
    }
    unknown(a, a->find[i].name);
}

static void send_waiting(acore *a)
{
    hub_cmd **at = &a->out, *last = NULL;
    size_t i;
    for (i = 0; i < MAX_SEARCH; i++)
        if (a->find[i].used && a->now - a->find[i].t >= SEARCH_US) {
            a->find[i].used = 0;
            unknown(a, a->find[i].name);
        }
    if (a->out == NULL || a->state != S_ONLINE || !v2c_online(a->c))
        return;
    if (a->sweep_at != 0 && !all_bound(a))
        return; /* just back: whom the client means may have a new session */
    while (*at != NULL) {
        hub_cmd *c = *at;
        uint64_t to, target;
        v2_msg m;
        int to_ok = resolve(a, &c->to, &to), target_ok = resolve(a, &c->target, &target);
        if (!to_ok || !target_ok) { /* others need not wait for it */
            last = c;
            at = &c->next;
            continue;
        }
        if (!bucket_take(&a->msgs, a->now))
            return;
        if (v2_msg_decode(slice_make((const char *)c->bytes, c->n), &m) == V2_MSG_OK) {
            if (m.type == V2_MSG_FLIGHT_PLAN && m.u.fp.op == V2_FP_FILE)
                target = a->own_id;
            conv_set_refs(&m, to, target);
            if (m.type == V2_MSG_VOICE_MUTE && !v2c_voice_on(a->c)) { /* it had, before the reconnect */
                *at = c->next;
                if (a->out_last == c)
                    a->out_last = last;
                deliver_error(a, V2_EC_UNKNOWN_MESSAGE, c->msg_type, "", T(adapter_voice_none));
                hub_cmd_free(a->h, c);
                continue;
            }
            if (v2c_send(a->c, &m) != 0 && ++c->tries < SEND_TRIES)
                return; /* the send buffer is full: later */
            a->st.messages_out++;
        }
        *at = c->next;
        if (a->out_last == c)
            a->out_last = last;
        hub_cmd_free(a->h, c);
    }
}

/* ---- the session ---------------------------------------------------------------------------- */

/* Forget the session (not a held one's client core). */
static void reset(acore *a)
{
    unsigned i;
    out_clear(a);
    for (i = 0; i < a->nwait; i++)
        free(a->wait[i].bytes);
    a->nwait = 0;
    a->nmoved = 0;
    a->sweep_at = 0;
    a->quiet_motd = 0;
    a->error = 0;
    a->error_text[0] = '\0';
    alias_free(&a->al);
    alias_init(&a->al, ALIAS_HOLD_MS, ALIAS_KNOWN_MS);
}

/* The own aircraft and position are the last login's: another one starts
 * without. (Its flight plan went with its session, drop_plan.) */
static void forget_own(acore *a)
{
    track_init(&a->trk);
    a->frame_at = 0;
    a->snap = a->stood = 0;
    a->fresh = 1;
    memset(&a->ctl, 0, sizeof a->ctl);
    a->have_ctl = a->ctl_unsent = a->nvis = 0;
}

static void forget_peer(void *ctx, v2c_aircraft *ac)
{
    (void)ctx;
    if (rec_of(ac) != NULL)
        rec_of(ac)->p = NULL;
}

static void drop_plan(acore *a)
{
    free(a->own_fp);
    a->own_fp = NULL;
    a->own_fp_n = 0;
}

/* The client's session is over; keep: the network's goes on (a hold). */
static void end_session(acore *a, int code, int error, const char *why, int keep)
{
    char text[sizeof a->error_text]; /* why may be a->error_text */
    copy_str(text, sizeof text, why);
    log_info(TE(adapter_log_offline), a->callsign, text[0] ? text : TE(adapter_log_logged_off));
    if (a->c != NULL)
        v2c_each(a->c, forget_peer, NULL);
    a->state = S_IDLE;
    reset(a);
    if (!keep) {
        stop_v2(a);
        drop_plan(a);
        crypto_wipe_mem(a->check, sizeof a->check);
    }
    hub_end(a->h, a->gen, code, error, text);
}

static void end_hold(acore *a, const char *why)
{
    log_info(TE(adapter_log_held_end), a->callsign, why);
    a->hold = 0;
    hub_set_holding(a->h, 0);
    stop_v2(a);
    drop_plan(a);
    crypto_wipe_mem(a->check, sizeof a->check);
}

static void start_hold(acore *a)
{
    log_info(TE(adapter_log_held), a->callsign, (unsigned)((a->cfg.hold_ms + 999u) / 1000u));
    end_session(a, OA_OFF_REQUESTED, 0, "", 1);
    a->hold = 1;
    a->hold_until = a->now + (uint64_t)a->cfg.hold_ms * 1000u;
    hub_set_holding(a->h, 1);
    own_refresh(a); /* stands still from now on */
}

static void go_online(acore *a, int again)
{
    a->state = S_ONLINE;
    hub_session(a->h, OA_EV_ONLINE, again ? OA_ONLINE_AGAIN : 0, a->own_id, "");
    /* A restarted server knows neither the controller nor the aircraft. */
    a->ctl_unsent = 1;
    a->own_next = a->now;
}

static void rebind(void *ctx, v2c_aircraft *ac)
{
    acore *a = ctx;
    on_bind(a, ac);
    if (rec_of(ac) != NULL && rec_of(ac)->p != NULL && ac->have_state)
        on_state(a, ac, 0);
}

static void send_own_plan(acore *a)
{
    v2_msg m;
    if (a->own_fp == NULL || v2_msg_decode(slice_make((const char *)a->own_fp, a->own_fp_n), &m) != V2_MSG_OK)
        return;
    m.u.fp.op = V2_FP_RESULT;
    m.u.fp.from = 0;
    m.u.fp.to.kind = V2_DEST_SESSION;
    m.u.fp.to.session = m.u.fp.subject = a->own_id;
    deliver(a, &m);
}

/* The client is back within the hold: it sees what a fresh login shows. */
static void reattach(acore *a)
{
    log_info(TE(adapter_log_held_again), a->callsign);
    a->hold = 0;
    hub_set_holding(a->h, 0);
    a->state = S_CONNECTING;
    /* Until the simulator says where the aircraft is now, it stands where the
     * others saw it; nothing is derived across the gap. */
    a->trk.n = a->trk.at = 0;
    a->frame_at = 0;
    a->snap = a->fresh = 1;
    if (!v2c_online(a->c))
        return; /* ONLINE when the connection is back */
    alias_set_own(&a->al, a->callsign, a->own_id);
    go_online(a, 0);
    if (a->sbx != NULL)
        sbxlink_again(a->sbx);
    v2c_each(a->c, rebind, a);
    send_own_plan(a);
}

static void on_v2(void *ud, v2c *c, const v2c_event *ev);

/* ---- voice (voice.c) ---- */

static void on_voice(void *ud, v2c *c, const v2_voice_down *d, uint64_t now)
{
    acore *a = ud;
    if (c == a->c && !a->hold)
        avoice_packet(a->cfg.voice, d, now);
}

static void voice_out(void *ud, const tp_addr *to, const uint8_t *p, size_t n)
{
    acore *a = ud;
    if (a->cfg.voice_out != NULL)
        a->cfg.voice_out(a->cfg.voice_out_ud, to, p, n);
}

/* Who is heard, under the callsign their messages have. Most are out of view:
 * the server has said the name before VOICE_TALK. */
static int talker_is(void *ud, uint64_t sid, oa_peer *out)
{
    acore *a = ud;
    const hub_peer *p = peer_of(a, sid);
    const char *name = known(a, sid), *label;
    const alias *al = a->sweep_at != 0 ? alias_find(&a->al, sid) : NULL;
    uint8_t kind = 0;
    if (name == NULL || (al != NULL && !al->seen))
        return 0; /* as name_known */
    memset(out, 0, sizeof *out);
    if (p != NULL) {
        *out = p->info;
        return 1;
    }
    out->session = sid;
    copy_str(out->callsign, sizeof out->callsign, name);
    label = v2c_callsign(a->c, sid, &kind);
    copy_str(out->label, sizeof out->label, label != NULL ? label : name);
    out->kind = kind;
    return 1;
}

static uint64_t poll_voice(acore *a)
{
    avoice_session s;
    if (a->cfg.voice == NULL)
        return UINT64_MAX;
    memset(&s, 0, sizeof s);
    s.c = a->c;
    s.up = !a->hold && a->c != NULL && (a->state == S_ONLINE || a->state == S_RECONNECTING);
    s.online = s.up && a->state == S_ONLINE && v2c_online(a->c);
    s.cid = a->cid;
    s.who = talker_is;
    s.ud = a;
    return avoice_poll(a->cfg.voice, &s, a->now);
}

static int jwt_shaped(const char *s, size_t n)
{
    size_t i, dots = 0;
    for (i = 0; i < n; i++) {
        char ch = s[i];
        if (ch == '.')
            dots++;
        else if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' ||
                   ch == '_'))
            return 0;
    }
    return dots == 2;
}

/* The session of a previous run that crashed, if this is its login. */
static void try_saved(acore *a, const hub_login *l)
{
    astate_resume x;
    uint8_t chk[32];
    int same;
    if (a->cfg.resume_load == NULL || !a->cfg.resume_load(a->cfg.ud, a->role, a->callsign, &x))
        return;
    astate_resume_check(x.salt, l->password, l->password_n, chk);
    same = crypto_ct_equal(chk, x.check, sizeof chk);
    crypto_wipe_mem(chk, sizeof chk);
    if (same && x.r.cid == a->cid && x.r.role == a->role && strcmp(x.r.label, a->callsign) == 0 &&
        v2c_resume_set(a->c, &x.r, unix_s(a)) == 0)
        log_info(TE(adapter_log_previous_run), a->callsign);
    crypto_wipe_mem(&x, sizeof x);
}

static uint64_t sbx_id(void *ud, uint64_t sid) { return id_of(ud, sid); }
static uint64_t sbx_sid(void *ud, uint64_t id) { return sid_of_id(ud, id); }
static long long sbx_unix(void *ud) { return unix_s(ud); }
static int sbx_may_send(void *ud)
{
    acore *a = ud;
    return bucket_take(&a->msgs, a->now);
}

/* The sweatbox of a new session, if the client shows it. */
static void start_sbx(acore *a, v2c_config *cc)
{
    sbxlink_config c = {sbx_id, sbx_sid, sbx_may_send, sbx_unix, NULL};
    c.ud = a;
    a->sbx = hub_sbx_wanted(a->h) ? sbxlink_new(&c, a->h) : NULL;
    if (a->sbx != NULL)
        cc->caps |= V2_CAP_SWEATBOX;
}

static int start_v2(acore *a, const hub_login *l)
{
    v2c_config cc;
    int registered = a->have_dev && a->cfg.dev_registered && a->cfg.dev_registered(a->cfg.ud, a->network, l->cid);
    v2c_config_defaults(&cc);
    memcpy(cc.servers, a->cfg.servers, sizeof cc.servers);
    cc.nservers = a->cfg.nservers;
    memcpy(cc.homes, a->cfg.homes, sizeof cc.homes);
    cc.nhomes = a->cfg.nhomes;
    cc.role = (uint8_t)l->role;
    cc.cid = l->cid;
    cc.auth = jwt_shaped(l->password, l->password_n) ? V2_AUTH_TOKEN : V2_AUTH_PASSWORD;
    cc.secret = l->password;
    cc.label = l->callsign;
    cc.real_name = l->real_name;
    cc.rating = (uint8_t)l->rating;
    cc.sim_type = l->sim_type;
    cc.client_name = a->client_name;
    cc.language = a->language;
    cc.language_chosen = a->cfg.language_chosen;
    cc.tp = a->cfg.tp;
    cc.random = a->cfg.random;
    cc.random_ud = a->cfg.random_ud;
    cc.on_event = on_v2;
    cc.ud = a;
    cc.p2p_mode = (uint8_t)(a->cfg.p2p > 0 ? a->cfg.p2p : V2_P2P_OFF);
    cc.p2p_group = a->p2p_group;
    if (a->have_dev) {
        cc.device_secret = a->dev;
        cc.device_name = a->client_name;
        cc.device_login = registered || l->password_n == 0;
        cc.device_register = !cc.device_login;
    }
    if (a->cfg.voice != NULL) {
        cc.on_voice = on_voice;
        cc.voice_out = voice_out;
    }
    start_sbx(a, &cc);
    a->c = v2c_new(&cc, a->now);
    if (a->c == NULL) {
        sbxlink_free(a->sbx);
        a->sbx = NULL;
        return -1;
    }
    if (a->cfg.voice != NULL)
        avoice_attach(a->cfg.voice, a->c);
    if (a->cfg.v2c_created && a->cfg.v2c_created(a->cfg.ud, a->c) != 0)
        return -1;
    try_saved(a, l);
    return v2c_start(a->c, a->now);
}

static void do_connect(acore *a, const hub_cmd *cmd)
{
    const hub_login *l = cmd->login;
    uint8_t chk[32];
    int same;
    if (a->state != S_IDLE) /* cannot be: a disconnect comes first */
        end_session(a, OA_OFF_ERROR, 0, T(adapter_offline_logged_in_again), 0);
    a->gen = cmd->gen;
    hub_session(a->h, OA_EV_CONNECTING, 0, 0, "");
    a->asked_at = a->now;
    a->answer_by = a->now + ANSWER_US;
    if (a->hold) {
        astate_resume_check(a->salt, l->password, l->password_n, chk);
        same = crypto_ct_equal(chk, a->check, sizeof chk) && l->cid == a->cid && l->role == a->role &&
               strcmp(l->callsign, a->callsign) == 0;
        crypto_wipe_mem(chk, sizeof chk);
        if (same) {
            reattach(a);
            return;
        }
        end_hold(a, TE(adapter_log_another_login));
    }
    reset(a);
    a->role = l->role;
    a->cid = l->cid;
    a->own_id = 0;
    a->device_login = 0;
    a->busy_seen = 0;
    forget_own(a);
    memcpy(a->callsign, l->callsign, sizeof a->callsign);
    rnd(a, a->salt, sizeof a->salt);
    astate_resume_check(a->salt, l->password, l->password_n, a->check);
    a->state = S_CONNECTING;
    if (l->password_n == 0 && !a->have_dev) {
        end_session(a, OA_OFF_REFUSED, V2_EC_AUTH_FAILED, T(adapter_offline_no_password), 0);
        return;
    }
    log_info(TE(adapter_log_connecting), a->callsign);
    if (start_v2(a, l) != 0)
        end_session(a, OA_OFF_ERROR, 0, T(adapter_offline_cannot_start), 0);
}

static void keep_own_plan(acore *a, const v2_msg *m)
{
    buf b;
    if (m->u.fp.subject != a->own_id)
        return;
    buf_init(&b, V2_MSG_MAX);
    if (v2_msg_encode(&b, m) == V2_MSG_OK && !b.err) {
        uint8_t *n = malloc(b.len);
        if (n != NULL) {
            memcpy(n, b.p, b.len);
            free(a->own_fp);
            a->own_fp = n;
            a->own_fp_n = b.len;
        }
    }
    buf_free(&b);
}

static void on_message(acore *a, const v2_msg *m)
{
    if (a->sbx != NULL && sbxlink_message(a->sbx, m, a->now))
        return;
    switch (m->type) {
    case V2_MSG_DEVICE_KEY_RESULT:
        if (m->u.device_key_result.result == V2_EC_OK && a->cfg.dev_remember)
            a->cfg.dev_remember(a->cfg.ud, a->network, a->cid, 1);
        else if (m->u.device_key_result.result == V2_EC_SERVER_FULL)
            log_info(TE(adapter_log_no_more_keys));
        return;
    case V2_MSG_LABEL_RESULT:
        if (!a->hold)
            on_label_result(a, &m->u.result);
        return;
    case V2_MSG_ATC_CONFIG: {
        v2c_aircraft *ac = v2c_find_session(a->c, m->u.atc_config.from);
        if (ac == NULL || rec_of(ac) == NULL)
            return;
        rec_of(ac)->atc = m->u.atc_config;
        rec_of(ac)->have_atc = 1;
        if (rec_of(ac)->p != NULL)
            deliver_atc(a, rec_of(ac)->p, &m->u.atc_config);
        return;
    }
    case V2_MSG_ERROR:
        if (m->u.error.flags & V2_ERROR_FATAL) { /* OFFLINE follows, and says it */
            size_t n = m->u.error.message.n < sizeof a->error_text - 1u ? m->u.error.message.n
                                                                        : sizeof a->error_text - 1u;
            a->error = m->u.error.code;
            memcpy(a->error_text, m->u.error.message.p, n);
            a->error_text[n] = '\0';
            return;
        }
        break;
    case V2_MSG_FLIGHT_PLAN: keep_own_plan(a, m); break;
    case V2_MSG_SERVER_NOTICE:
        if (a->quiet_motd && m->u.notice.kind == V2_NOTICE_MOTD)
            return; /* back after a reconnect: the client has it */
        break;
    default: break;
    }
    if (!a->hold && a->state != S_IDLE)
        deliver(a, m);
}

static void save_resume(acore *a)
{
    astate_resume x;
    if (a->cfg.resume_save == NULL || v2c_resume_get(a->c, a->now, unix_s(a), &x.r) != 0)
        return;
    memcpy(x.salt, a->salt, sizeof x.salt);
    memcpy(x.check, a->check, sizeof x.check);
    a->cfg.resume_save(a->cfg.ud, a->role, a->callsign, &x);
    crypto_wipe_mem(&x, sizeof x);
}

/* The network ended the session. */
static void ended(acore *a, int code, int error, const char *text)
{
    if (a->hold)
        end_hold(a, text);
    else
        end_session(a, code, error, text, 0);
}

static void on_online(acore *a, const v2c_event *ev)
{
    uint64_t was = a->own_id;
    a->own_id = ev->session;
    if (ev->code != V2_AUTH_RESUME)
        a->device_login = ev->code == V2_AUTH_DEVICE;
    a->st.resumes += (uint64_t)ev->resumed;
    if (a->sbx != NULL)
        sbxlink_online(a->sbx, a->c, v2c_server_caps(a->c), a->now, ev->quiet);
    if (a->hold) {
        own_refresh(a);
        return;
    }
    if (ev->quiet && a->state == S_ONLINE && was == a->own_id) {
        /* The server was started again, or moved: nobody hears of it. */
        memset(a->find, 0, sizeof a->find); /* asked on the old connection: ask again */
        a->ctl_unsent = 1;                  /* it may not know the controller, or where the aircraft is */
        a->own_next = a->now;
        log_info(TE(adapter_log_resumed), a->callsign, (unsigned long long)a->own_id);
        return;
    }
    if (was != 0 && was != a->own_id)
        moved_add(a, was, a->own_id);
    if (!ev->resumed)
        alias_forget_away(&a->al);
    alias_set_own(&a->al, a->callsign, a->own_id);
    if (ev->resumed)
        log_info(TE(adapter_log_resumed), a->callsign, (unsigned long long)a->own_id);
    else
        log_info(TE(adapter_log_online), a->callsign, (unsigned long long)a->own_id);
    if (a->state == S_RECONNECTING) {
        a->sweep_at = a->now + SWEEP_US;
        a->quiet_motd = 1;
        memset(a->find, 0, sizeof a->find); /* asked on the old connection: ask again */
        go_online(a, 1);
    } else {
        go_online(a, 0);
    }
}

/* When the newest datagram came. */
static void heard(acore *a)
{
    tp_conn_stats cs;
    if (a->state != S_ONLINE)
        return;
    if (v2c_quiet(a->c)) /* it said that it is away for a moment: everybody flies on */
        hub_heard(a->h, a->now);
    else if (v2c_online(a->c) && v2c_conn_stats(a->c, &cs) == 0)
        hub_heard(a->h, cs.last_rx_us);
}

static void lost(acore *a, const char *why)
{
    if (a->state != S_ONLINE)
        return;
    hub_lost(a->h);
    log_info(TE(adapter_log_lost), a->callsign, why);
    a->state = S_RECONNECTING;
    a->st.reconnects++;
    hub_session(a->h, OA_EV_RECONNECTING, 0, a->own_id, why);
}

/* The account's language counts before the computer's, not before one that
 * the user chose for this program. */
static void on_language(acore *a, const v2c *c)
{
    const char *tag = v2c_account_language(c);
    text_lang l = tag != NULL ? text_lang_find(tag) : -1;
    if (a->language[0] == '\0' || a->cfg.language_chosen)
        return;
    if (l < 0)
        l = text_lang_ok(text_lang_find(a->language));
    if (l == text_lang_now)
        return;
    text_lang_set(l);
    hub_language(a->h, text_langs[l].tag);
}

static void on_v2(void *ud, v2c *c, const v2c_event *ev)
{
    acore *a = ud;
    const char *text = ev->text != NULL ? ev->text : "";
    if (c != a->c) { /* logged off, on its way out */
        if (ev->type == V2C_EV_UNBIND)
            free_rec(NULL, ev->ac);
        return;
    }
    switch (ev->type) {
    case V2C_EV_ONLINE: on_online(a, ev); break;
    case V2C_EV_LOGIN_FAILED:
        if (a->have_dev && a->cfg.dev_remember && ev->code == V2_EC_AUTH_FAILED)
            a->cfg.dev_remember(a->cfg.ud, a->network, a->cid, 0);
        ended(a, OA_OFF_REFUSED, ev->code, text[0] ? text : T(adapter_offline_login_refused));
        break;
    case V2C_EV_DEVICE_REFUSED:
        log_info(TE(adapter_log_unknown_key), a->callsign);
        if (a->cfg.dev_remember)
            a->cfg.dev_remember(a->cfg.ud, a->network, a->cid, 0);
        v2c_set_device(c, a->dev, a->client_name, 0, 1);
        break;
    case V2C_EV_MESSAGE: on_message(a, ev->msg); break;
    case V2C_EV_BIND: on_bind(a, ev->ac); break;
    case V2C_EV_UNBIND: on_unbind(a, ev->ac, ev->code); break;
    case V2C_EV_STATE:
        heard(a);
        on_state(a, ev->ac, ev->code == 1);
        break;
    case V2C_EV_OFFLINE:
        if (a->sbx != NULL)
            sbxlink_offline(a->sbx);
        if (ev->code)
            lost(a, text[0] ? text : T(adapter_offline_connection_lost));
        else
            ended(a, OA_OFF_ERROR, a->error,
                  a->error_text[0] ? a->error_text : text[0] ? text : T(adapter_offline_server_closed));
        break;
    case V2C_EV_FAILOVER:
        if (a->sbx != NULL)
            sbxlink_offline(a->sbx);
        lost(a, T(adapter_offline_changing_servers));
        break;
    case V2C_EV_KILLED: ended(a, OA_OFF_KILLED, 0, text[0] ? text : T(adapter_offline_supervisor)); break;
    case V2C_EV_TOKEN: save_resume(a); break;
    case V2C_EV_PRESSURE_DELTA: on_slow(a, ev->ac); break;
    case V2C_EV_TIME:
        hub_clock(a->h, v2c_clock_of(c), ev->code);
        a->trk.truth.t0 += (uint32_t)ev->code;
        break;
    case V2C_EV_GROUND: /* said, so also when it is none */
        if (ev->ac->user != NULL && ((const arec *)ev->ac->user)->p != NULL)
            hub_peer_ground(a->h, ((const arec *)ev->ac->user)->p, &ev->ac->ground);
        break;
    case V2C_EV_TALK:
        if (a->cfg.voice != NULL && !a->hold)
            avoice_talk(a->cfg.voice, &ev->msg->u.voice_talk, a->now);
        break;
    case V2C_EV_LANGUAGE: on_language(a, c); break;
    case V2C_EV_VOICE: /* the next poll asks for it */
    case V2C_EV_DEMAND:
    case V2C_EV_PEER: break;
    }
}

/* ---- running ------------------------------------------------------------------------------------ */

static void calls(acore *a)
{
    hub_cmd *c = hub_take(a->h), *next;
    for (; c != NULL; c = next) {
        next = c->next;
        c->next = NULL;
        switch (c->type) {
        case HUB_CONNECT: do_connect(a, c); break;
        case HUB_DISCONNECT:
            if (a->state != S_IDLE && c->gen == a->gen)
                end_session(a, OA_OFF_REQUESTED, 0, "", 0);
            else if (c->gen == 0 && a->hold)
                end_hold(a, TE(adapter_log_logged_off));
            break;
        case HUB_ABANDON:
            if (a->state == S_IDLE || c->gen != a->gen)
                break;
            if (a->state == S_CONNECTING || a->cfg.hold_ms == 0)
                end_session(a, OA_OFF_REQUESTED, 0, "", 0);
            else
                start_hold(a);
            break;
        case HUB_SEND:
            if (a->state != S_IDLE && c->gen == a->gen) {
                if (a->out_last != NULL)
                    a->out_last->next = c;
                else
                    a->out = c;
                a->out_last = c;
                c = NULL;
            }
            break;
        case HUB_SBX_COMMAND:
        case HUB_SBX_PUT:
        case HUB_SBX_GET:
        case HUB_SBX_CANCEL:
            sbxlink_call(a->state != S_IDLE && c->gen == a->gen ? a->sbx : NULL, a->h, c, unix_s(a));
            c = NULL;
            break;
        default: break;
        }
        hub_cmd_free(a->h, c);
    }
}

static void check_answer(acore *a)
{
    v2c_stats vs;
    if (a->state != S_CONNECTING)
        return;
    v2c_get_stats(a->c, &vs);
    if (vs.busy_retries != a->busy_seen) {
        a->busy_seen = vs.busy_retries;
        a->answer_by = a->now + ANSWER_BUSY_US;
    }
    if (a->now >= a->answer_by)
        end_session(a, OA_OFF_UNREACHABLE, 0, T(adapter_offline_no_answer), 0);
}

static void publish(acore *a)
{
    const hub_peer *p;
    tp_conn_stats cs;
    v2c_stats vs;
    oa_status st = a->st;
    st.peers = 0;
    for (p = hub_first(a->h); p != NULL; p = p->next)
        st.peers += (uint32_t)p->shown;
    st.peers_direct = 0;
    if (a->c != NULL) {
        v2c_peer_info pi[64];
        size_t i, n = v2c_peers(a->c, pi, 64);
        for (i = 0; i < n && i < 64u; i++)
            st.peers_direct += pi[i].path == V2_PATH_DIRECT;
        if (v2c_conn_stats(a->c, &cs) == 0)
            st.rtt_ms = (uint32_t)((cs.srtt_us + 500u) / 1000u);
        st.demand_hz = (float)v2c_demand(a->c)->ceiling_mhz / 1000.0f;
        v2c_get_stats(a->c, &vs);
        st.device_login = a->device_login;
        if (a->cfg.voice != NULL) {
            v2c_voice_info vi;
            v2c_voice_get(a->c, &vi);
            if (vi.offered >= 0)
                hub_set_offered(a->h, vi.offered);
        }
    }
    hub_set_status(a->h, &st);
}

/* Every TICK_US. */
static void tick(acore *a)
{
    hub_peer *p, *next;
    if (a->state != S_IDLE)
        for (p = hub_first(a->h); p != NULL; p = next) {
            next = p->next;
            if (!p->shown && p->have_state && v2c_time_valid(a->c))
                show(a, p);
            if (a->cfg.position_ms > 0 && p->shown && p->have_state && p->info.kind == OA_PILOT &&
                a->now >= p->next_pos) {
                hub_peer_position(a->h, p);
                p->next_pos += (uint64_t)a->cfg.position_ms * 1000u;
                if (p->next_pos <= a->now)
                    p->next_pos = a->now + (uint64_t)a->cfg.position_ms * 1000u;
            }
        }
    release_waiting(a, 0);
    if (a->now >= a->next_expire) {
        a->next_expire = a->now + 5000000u;
        alias_expire(&a->al, ms_of(a));
    }
    publish(a);
}

uint64_t acore_poll(acore *a, uint64_t now)
{
    uint64_t next, voice;
    a->now = now;
    if (a->c != NULL)
        heard(a);
    calls(a);
    if (a->c != NULL)
        (void)v2c_poll(a->c, now);
    if (a->dying != NULL) {
        (void)v2c_poll(a->dying, now);
        if (now >= a->dying_at) {
            free_v2c(a, a->dying);
            a->dying = NULL;
        }
    }
    check_answer(a);
    if (a->hold && now >= a->hold_until)
        end_hold(a, TE(adapter_log_nobody_came_back));
    own_frame(a);
    own_controller(a);
    if (now >= a->own_next)
        own_refresh(a);
    if (a->sweep_at != 0 && now >= a->sweep_at && a->state == S_ONLINE)
        sweep(a);
    send_waiting(a);
    voice = poll_voice(a);
    if (a->sbx != NULL)
        sbxlink_poll(a->sbx, a->c, now, now >= a->next_tick && !a->hold && a->state >= S_ONLINE);
    if (now >= a->next_tick) {
        a->next_tick = now + TICK_US;
        tick(a);
    }
    next = a->c == NULL && a->dying == NULL ? now + 1000000u : a->next_tick;
    return voice < next ? voice : next;
}

/* ---- lifecycle ------------------------------------------------------------------------------------- */

acore *acore_new(const acore_config *cfg, hub *h, uint64_t now)
{
    acore *a = calloc(1, sizeof *a);
    if (a == NULL)
        return NULL;
    a->cfg = *cfg;
    a->h = h;
    a->now = now;
    copy_str(a->network, sizeof a->network, cfg->network);
    conv_clean(a->client_name, 33, cfg->client_name && cfg->client_name[0] ? cfg->client_name : "openfsd-adapter");
    copy_str(a->p2p_group, sizeof a->p2p_group, cfg->p2p_group);
    copy_str(a->language, sizeof a->language, cfg->language);
    if (cfg->device_secret != NULL) {
        memcpy(a->dev, cfg->device_secret, sizeof a->dev);
        a->have_dev = 1;
    }
    a->cfg.network = a->cfg.client_name = a->cfg.p2p_group = a->cfg.language = NULL;
    a->cfg.device_secret = NULL;
    alias_init(&a->al, ALIAS_HOLD_MS, ALIAS_KNOWN_MS);
    track_init(&a->trk);
    bucket_init(&a->msgs, now, MSG_RATE, MSG_BURST);
    bucket_init(&a->finds, now, FIND_RATE, FIND_BURST);
    return a;
}

void acore_logoff(acore *a, uint64_t now)
{
    a->now = now;
    if (a->hold)
        end_hold(a, TE(adapter_log_logged_off));
    if (a->state != S_IDLE)
        end_session(a, OA_OFF_REQUESTED, 0, "", 0);
}

void acore_free(acore *a)
{
    if (a == NULL)
        return;
    sbxlink_free(a->sbx);
    if (a->c != NULL)
        free_v2c(a, a->c);
    if (a->dying != NULL)
        free_v2c(a, a->dying);
    reset(a);
    alias_free(&a->al);
    drop_plan(a);
    crypto_wipe_mem(a, sizeof *a);
    free(a);
}

v2c *acore_v2c(acore *a) { return a->c; }
