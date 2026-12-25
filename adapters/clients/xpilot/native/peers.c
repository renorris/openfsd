/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Everyone in view. The client's own logic creates, matches, stores and removes its aircraft and
 * controllers: it is told of a new one by a position, asks what it is, and gets its answers here. Its aircraft
 * move by follow.c, thirty times a second near the user. */
#include "xp.h"
#include "follow.h"
#include "ground.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PEERS_MAX = 4096, ANSWERS = 1024, CLOCK_MS = 33 };
enum { TYPE_ASK = 2, TYPE_ASK_MORE = 4 }; /* questions for a type: before the aircraft is shown, and in all */

typedef struct {
    peer p;
    int present;          /* the network has it */
    int asked, configured, placed; /* the client: wants answers; has its configuration; saw a place */
    int answered, started; /* it was given a type, if only an unknown one; the plug-in has it and is told how it moves */
    double clear;         /* until then the client may still have an aircraft of this name: wait */
    double slow_due, fast_due, type_due, atc_due;
    int type_tries;
    int lights, config, flaps, engines, on_ground; /* as told */
    double lat, lon;      /* controllers */
    follow f;
    f_ground g;
    oa_pose pose;
    int posed, still;
    double posed_at, watch_due;
    int remodel;          /* its type came after it was shown as an unknown one */
    double began;         /* when it was told how it moves for the first time */
} rec;

static rec **recs;
static size_t nrecs, caprecs;
static struct { int what; char name[24]; } answers[ANSWERS];
static size_t an_head, an_count;
static int an_posted;

const peer *peer_id(uint64_t id)
{
    size_t i;
    for (i = 0; i < nrecs; i++)
        if (recs[i]->p.id == id)
            return &recs[i]->p;
    return NULL;
}
static rec *rec_name(const char *name)
{
    size_t i;
    for (i = 0; i < nrecs; i++)
        if (_stricmp(recs[i]->p.name, name) == 0)
            return recs[i];
    return NULL;
}
const peer *peer_name(const char *name)
{
    rec *r = rec_name(name);
    return r != NULL ? &r->p : NULL;
}
static rec *rec_id(uint64_t id)
{
    size_t i;
    for (i = 0; i < nrecs; i++)
        if (recs[i]->p.id == id)
            return recs[i];
    return NULL;
}

/* The client sorts controllers by how their name ends, so EIDW_TWR_2 has to be EIDW_2_TWR for it. */
static void client_name(const oa_peer *o, char *out, size_t cap)
{
    const char *last = strrchr(o->callsign, '_'), *mid;
    (void)snprintf(out, cap, "%s", o->callsign);
    if (o->kind == OA_PILOT || last == NULL || last[1] == 0 || strspn(last + 1, "0123456789") != strlen(last + 1))
        return;
    for (mid = last - 1; mid > o->callsign && *mid != '_'; mid--)
        ;
    if (*mid != '_' || strcmp(o->callsign, o->label) == 0)
        return;
    (void)snprintf(out, cap, "%.*s%s%.*s", (int)(mid - o->callsign), o->callsign, last, (int)(last - mid), mid);
    if (rec_name(out) != NULL)
        (void)snprintf(out, cap, "%s", o->callsign);
}
static void fill(rec *r, const oa_peer *o)
{
    size_t n = strcspn(o->callsign, "0123456789");
    r->p.id = o->session;
    r->p.kind = o->kind;
    (void)snprintf(r->p.real_name, sizeof r->p.real_name, "%s", o->real_name);
    if (o->aircraft[0])
        (void)snprintf(r->p.type, sizeof r->p.type, "%s", o->aircraft);
    if (n == 3 && o->callsign[3] != 0 && strspn(o->callsign, "ABCDEFGHIJKLMNOPQRSTUVWXYZ") == 3)
        (void)snprintf(r->p.airline, sizeof r->p.airline, "%.3s", o->callsign);
}

/* ---- to the client -------------------------------------------------------- */

static void deleted(void (*f)(void *, pdu_text *), const char *name)
{
    pdu_text t;
    memset(&t, 0, sizeof t);
    t.b.from = qs(name);
    f(g_nm, &t);
}
/* Out of the client's list even when the plug-in had never heard of the aircraft and so confirms nothing. */
static void forget(const char *name)
{
    qstr s = qs(name);
    void *args[2];
    args[0] = NULL;
    args[1] = &s;
    f_xa_meta(AT(g_nm, NM_SIM, void *), 0, SIG_XA_REMOVED, args);
    qs_free(&s);
}
static void slow(rec *r, const oa_pose *o)
{
    pdu_pilot_pos p;
    memset(&p, 0, sizeof p);
    p.b.from = qs(r->p.name);
    p.squawk = o->squawk;
    p.mode_c = o->xpdr != OA_XPDR_STANDBY;
    p.ident = o->xpdr == OA_XPDR_IDENT;
    p.rating = 1;
    p.lat = o->lat;
    p.lon = o->lon;
    p.true_alt = (int32_t)lround(o->alt_ft);
    p.pressure_alt = (int32_t)lround(o->pressure_alt_ft);
    p.gs = (int32_t)lround(o->gs_kt);
    p.pitch = o->pitch;
    p.heading = o->heading;
    p.bank = o->bank;
    f_nm_pilot_pos(g_nm, &p);
}
/* alt_ft, vu: as ground.c lets the plug-in have them. first: the plug-in may not have drawn it yet. */
static void fast(rec *r, const oa_pose *o, double alt_ft, double vu, double now, double next, int first)
{
    pdu_fast_pos p;
    f_pose x;
    f_vel v;
    int still = fabs(o->vn) + fabs(o->ve) + fabs(o->vu) < 0.02 &&
                fabs(o->pitch_rate) + fabs(o->bank_rate) + fabs(o->yaw_rate) < 0.02;
    x.lat = o->lat; x.lon = o->lon; x.alt_ft = alt_ft;
    x.pitch = o->pitch; x.bank = o->bank; x.heading = o->heading;
    x.vn = o->vn; x.ve = o->ve; x.vu = vu;
    x.pitch_rate = o->pitch_rate; x.bank_rate = o->bank_rate; x.yaw_rate = o->yaw_rate;
    if (first) {
        f_pose p0 = x;
        follow_start(&r->f, now, next, g_frame, &p0, &x, &v);
    } else {
        /* The plug-in takes an update between two frames and draws the first one a whole frame's way on. */
        follow_shift(&x, -g_frame / 2);
        follow_step(&r->f, now, next, &x, &v);
    }
    memset(&p, 0, sizeof p);
    p.b.from = qs(r->p.name);
    p.lat = x.lat;
    p.lon = x.lon;
    p.alt_true = x.alt_ft;
    /* The plug-in knows the ground here itself (ground.h). */
    p.alt_agl = r->g.agl;
    p.pitch = x.pitch;
    p.heading = x.heading;
    p.bank = x.bank;
    p.vlon = v.vx;
    p.valt = v.vy;
    p.vlat = v.vz;
    p.vpitch = -v.rp;
    p.vheading = v.ry;
    p.vbank = -v.rr;
    f_nm_fast_pos(g_nm, &p);
    r->still = still;
}
static void config(rec *r, const oa_pose *o)
{
    char j[640];
    int n, i;
#define B(x) ((x) ? "true" : "false")
    n = snprintf(j, sizeof j,
                 "{\"config\":{\"is_full_data\":true,\"on_ground\":%s,\"gear_down\":%s,\"flaps_pct\":%d,\"spoilers_out\":%s,"
                 "\"lights\":{\"strobe_on\":%s,\"landing_on\":%s,\"taxi_on\":%s,\"beacon_on\":%s,\"nav_on\":%s},\"engines\":{",
                 B(r->g.down), B(o->config & OA_CFG_GEAR_DOWN), (int)o->flaps, B(o->config & OA_CFG_SPOILERS),
                 B(o->lights & OA_LIGHT_STROBE), B(o->lights & OA_LIGHT_LANDING), B(o->lights & OA_LIGHT_TAXI),
                 B(o->lights & OA_LIGHT_BEACON), B(o->lights & OA_LIGHT_NAV));
    for (i = 0; i < 4 && n > 0 && (size_t)n < sizeof j; i++) {
        int on = o->engines >> i & 1;
        if (i > 0 && !on)
            continue; /* how many it has is not known: the first one, and those that run */
        n += snprintf(j + n, sizeof j - (size_t)n, "%s\"%d\":{\"on\":%s,\"is_reversing\":%s}", i > 0 ? "," : "", i + 1,
                      B(on), B(on && (o->config & OA_CFG_REVERSERS)));
    }
#undef B
    if (n < 0 || (size_t)n + 4 > sizeof j)
        return;
    (void)snprintf(j + n, sizeof j - (size_t)n, "}}}");
    to_client_config(r->p.name, j);
    r->configured = 1;
    r->lights = o->lights;
    r->config = o->config;
    r->flaps = o->flaps;
    r->engines = o->engines;
    r->on_ground = r->g.down;
}
static void type_known(rec *r)
{
    pdu_plane p;
    memset(&p, 0, sizeof p);
    p.b.from = qs(r->p.name);
    p.b.to = qs(g_callsign);
    p.equipment = qs(r->p.type[0] ? r->p.type : "ZZZZ");
    p.airline = qs(r->p.airline);
    f_nm_pi_resp(g_nm, &p);
    r->answered = 1;
}
static void atc(rec *r, double now)
{
    pdu_atc_pos p;
    int32_t f[8];
    uint32_t i;
    memset(&p, 0, sizeof p);
    for (i = 0; i < r->p.nfreq && i < 8; i++)
        f[i] = (int32_t)r->p.freq[i];
    p.b.from = qs(r->p.name);
    ql_init(&p.freqs, f, i);
    p.facility = r->p.facility;
    p.range = 100;
    p.rating = 1;
    p.lat = r->lat;
    p.lon = r->lon;
    f_nm_atc_pos(g_nm, &p);
    r->atc_due = now + 30; /* it drops a controller it has not heard of for a minute */
}

static void ground(rec *r, double now, double *alt_ft, double *vu)
{
    const oa_pose *o = &r->pose;
    *alt_ft = o->alt_ft;
    *vu = o->vu;
    (void)ground_step(&r->g, now, r->p.type, o->on_ground, o->have_ground, o->alt_ft - o->ground_alt_ft, o->gs_kt, alt_ft, vu);
}
/* The client has just told the plug-in to make the aircraft, at the place where it first heard of it. The motion goes
 * out in the same moment: the plug-in takes both before the same frame, and the newer place is where it starts. */
static void begin(rec *r)
{
    double now = clock_s(), alt, vu;
    oa_pose o;
    if (oa_pose_now(oan_session(), r->p.id, &o) == 0) {
        r->pose = o;
        r->posed_at = now;
    }
    ground(r, now, &alt, &vu);
    fast(r, &r->pose, alt, vu, now, CLOCK_MS / 1000.0, 1);
    r->started = 1;
    r->began = now;
    r->fast_due = 0;
}

/* ---- the client's questions ----------------------------------------------- */

static void answers_run(void *arg)
{
    size_t left = an_count;
    (void)arg;
    an_posted = 0;
    while (left-- > 0 && an_count > 0) {
        int what = answers[an_head].what;
        char name[24];
        rec *r;
        memcpy(name, answers[an_head].name, sizeof name);
        an_head = (an_head + 1) % ANSWERS;
        an_count--;
        r = rec_name(name);
        if (r == NULL || !r->present || g_nm == NULL || (g_state != ST_ONLINE && g_state != ST_RECONNECTING))
            continue;
        switch (what) {
        case ANS_VALID:
            if (r->p.kind == OA_ATC && r->p.facility > 0)
                to_client_reply("SERVER", CQ_VALID_ATC, "Y", r->p.name);
            break;
        case ANS_CAPS: /* its first question about an aircraft that is new to it */
            r->started = r->configured = r->answered = 0;
            to_client_reply(r->p.name, CQ_CAPS, "ACCONFIG=1", NULL);
            break;
        case ANS_NAME: to_client_reply(r->p.name, CQ_NAME, r->p.real_name, NULL); break;
        case ANS_CONFIG:
            if (r->p.kind == OA_PILOT && r->posed)
                config(r, &r->pose);
            break;
        case ANS_TYPE:
            r->asked = 1;
            if (r->placed)
                type_known(r);
            break;
        }
        if (r->placed && r->answered && r->configured && !r->started)
            begin(r); /* with both answers it was made just now */
    }
}
void answer(int what, const char *name)
{
    size_t at = (an_head + an_count) % ANSWERS;
    if (an_count == ANSWERS || name[0] == 0)
        return;
    answers[at].what = what;
    (void)snprintf(answers[at].name, sizeof answers[at].name, "%s", name);
    an_count++;
    if (!an_posted && oan_post(answers_run, NULL) == 0)
        an_posted = 1;
}

/* ---- who is there --------------------------------------------------------- */

static void drop(size_t i)
{
    free(recs[i]);
    recs[i] = recs[--nrecs];
}
static void leave(rec *r)
{
    if (r->p.kind == OA_PILOT) {
        if (r->placed)
            deleted(f_nm_del_pilot, r->p.name);
    } else if (r->p.nfreq > 0)
        deleted(f_nm_del_atc, r->p.name);
    r->present = 0;
    r->clear = clock_s() + 0.4;
}
/* A new aircraft in its place: it jumped, and must not glide there; or its type came late, and the plug-in never
 * changes the model of one. */
static void anew(rec *r, double now)
{
    deleted(f_nm_del_pilot, r->p.name);
    r->clear = now + 0.4;
    r->placed = r->asked = r->configured = r->answered = r->started = 0;
    if (r->type_tries < TYPE_ASK) /* who did not say its type before is not waited for again */
        r->type_tries = 0;
    r->type_due = 0;
    r->remodel = 0;
}
static void appear(const oa_peer *o) /* observers too: they may write */
{
    rec *r;
    if (nrecs == caprecs) {
        size_t cap = caprecs ? caprecs * 2 : 64;
        rec **p = cap > PEERS_MAX ? NULL : realloc(recs, cap * sizeof *recs);
        if (p == NULL) {
            oan_log("no room for %s", o->callsign);
            return;
        }
        recs = p;
        caprecs = cap;
    }
    r = calloc(1, sizeof *r);
    if (r == NULL)
        return;
    client_name(o, r->p.name, sizeof r->p.name);
    fill(r, o);
    r->present = 1;
    recs[nrecs++] = r;
}
static int still_clearing(const char *name, double now)
{
    size_t i;
    for (i = 0; i < nrecs; i++)
        if (!recs[i]->present && recs[i]->placed && now < recs[i]->clear + 1 && _stricmp(recs[i]->p.name, name) == 0)
            return 1;
    return 0;
}
void peers_event(const oa_event *ev)
{
    rec *r = rec_id(ev->peer.session);
    if (g_nm == NULL || (g_state != ST_ONLINE && g_state != ST_RECONNECTING))
        return;
    switch (ev->type) {
    case OA_EV_PEER_APPEAR:
        if (r == NULL)
            appear(&ev->peer);
        return;
    case OA_EV_PEER_LEAVE:
        if (r != NULL)
            leave(r);
        return;
    case OA_EV_PEER_RENAMED: /* another name is another aircraft for the client */
        if (r != NULL) {
            oa_msg m;
            memset(&m, 0, sizeof m);
            m.from = r->p.id;
            m.facility = r->p.facility;
            m.nfreq = r->p.nfreq;
            memcpy(m.freq_khz, r->p.freq, sizeof m.freq_khz);
            leave(r);
            r->p.id = 0;
            appear(&ev->peer);
            if (m.nfreq > 0)
                peers_atc_config(&m);
        }
        return;
    case OA_EV_PEER_CHANGED:
        if (r != NULL) {
            char was[24], name[128];
            memcpy(was, r->p.type, sizeof was);
            memcpy(name, r->p.real_name, sizeof name);
            fill(r, &ev->peer);
            if (r->p.kind == OA_PILOT && r->placed && !was[0] && r->p.type[0])
                r->remodel = 1;
            else if (r->asked && r->p.kind == OA_PILOT && strcmp(was, r->p.type) != 0)
                type_known(r);
            if (r->p.kind == OA_ATC && r->p.nfreq > 0 && strcmp(name, r->p.real_name) != 0 && r->p.real_name[0])
                to_client_reply(r->p.name, CQ_NAME, r->p.real_name, NULL);
        }
        return;
    case OA_EV_POSITION: /* a controller moved */
        if (r != NULL && r->p.kind != OA_PILOT) {
            r->lat = ev->pose.lat;
            r->lon = ev->pose.lon;
            r->atc_due = 0;
        }
        return;
    default: return;
    }
}
void peers_atc_config(const oa_msg *m)
{
    rec *r = rec_id(m->from);
    uint32_t i;
    if (r == NULL || r->p.kind == OA_PILOT)
        return;
    if (r->p.nfreq > 0 && m->nfreq == 0)
        deleted(f_nm_del_atc, r->p.name);
    r->p.facility = m->facility;
    r->p.nfreq = m->nfreq > 8 ? 8 : m->nfreq;
    for (i = 0; i < r->p.nfreq; i++)
        r->p.freq[i] = m->freq_khz[i];
    r->atc_due = 0;
}
void peers_plane_info(uint64_t id, const char *type, const char *airline)
{
    rec *r = rec_id(id);
    int late;
    if (r == NULL || r->p.kind != OA_PILOT || type[0] == 0)
        return;
    late = r->placed && !r->p.type[0];
    (void)snprintf(r->p.type, sizeof r->p.type, "%s", type);
    if (airline[0])
        (void)snprintf(r->p.airline, sizeof r->p.airline, "%s", airline);
    if (late)
        r->remodel = 1;
    else if (r->asked)
        type_known(r);
}
void peers_reset(void)
{
    while (nrecs > 0)
        drop(nrecs - 1);
    an_count = 0;
}

/* ---- the clock ------------------------------------------------------------ */

static double distance_nm(const oa_pose *o)
{
    double dx, dy;
    if (g_own.size == 0)
        return 0;
    dy = o->lat - g_own.lat;
    dx = o->lon - g_own.lon;
    if (dx > 180)
        dx -= 360;
    if (dx < -180)
        dx += 360;
    dx *= cos(o->lat * 0.017453292519943295);
    return 60 * sqrt(dx * dx + dy * dy);
}
static int g_near, g_near_next; /* aircraft at the full rate */
/* A pose may not move further than its speed takes it, unless it says so (teleported). Only logged: hiding it here
 * would hide the fault. */
static void watch(rec *r, const oa_pose *o, double now)
{
    double dt = now - r->posed_at, m = 111194.93, n, e, u, v, off;
    r->posed_at = now;
    if (!r->posed || o->teleported || dt <= 0 || dt > 1)
        return;
    n = (o->lat - r->pose.lat) * m - r->pose.vn * dt;
    e = o->lon - r->pose.lon;
    e = (e > 180 ? e - 360 : e < -180 ? e + 360 : e) * m * cos(o->lat * 0.017453292519943295) - r->pose.ve * dt;
    u = (o->alt_ft - r->pose.alt_ft) * 0.3048 - r->pose.vu * dt;
    v = sqrt(r->pose.vn * r->pose.vn + r->pose.ve * r->pose.ve + r->pose.vu * r->pose.vu);
    off = sqrt(n * n + e * e + u * u);
    if (off > 5 + 0.5 * v * dt && now >= r->watch_due) {
        r->watch_due = now + 0.1; /* a jump and its way back are both seen */
        oan_log("a jump: %s is %.1f m from where %.0f m/s takes it in %.0f ms (north %.1f, east %.1f, up %.1f)", r->p.name, off, v,
                dt * 1000, n, e, u);
    }
}
/* The plug-in makes an aircraft where the client first heard of it, however long ago that was. So the client hears of
 * it when it can be made at once. Its type comes with the first question, or it is not waited for: after 3 s it is
 * shown as an unknown one, because traffic that is missing is worse. Asked twice more, it may still say it. */
static void type_ask(rec *r, double now)
{
    oa_msg m;
    if (r->p.type[0] || r->type_tries >= TYPE_ASK_MORE || now < r->type_due)
        return;
    memset(&m, 0, sizeof m);
    m.size = sizeof m;
    m.type = OA_MSG_PLANE_REQUEST;
    m.dest = OA_TO_PEER;
    m.to = r->p.id;
    (void)oa_send(oan_session(), &m);
    r->type_tries++;
    r->type_due = now + (r->type_tries <= TYPE_ASK ? 1.5 : 5);
}
static int type_ready(rec *r, double now)
{
    if (r->p.type[0] || (r->type_tries >= TYPE_ASK && now >= r->type_due))
        return 1;
    type_ask(r, now);
    return 0;
}
static void pilot(rec *r, double now)
{
    oa_pose o;
    double d, every, alt, vu;
    int moved;
    if (oa_pose_now(oan_session(), r->p.id, &o) == 0) {
        if (o.teleported && r->placed && r->posed) { /* it must not glide there: a new aircraft in its place */
            anew(r, now);
        }
        watch(r, &o, now);
        r->pose = o;
        r->posed = 1;
    } else if (!r->posed)
        return;
    if (!r->placed) {
        if (!type_ready(r, now) || now < r->clear || still_clearing(r->p.name, now))
            return;
        if (r->clear > 0)
            forget(r->p.name);
        r->clear = 0;
        r->g.early = r->g.down = 0;
        r->g.more = r->g.back = 0;
        r->g.agl = 1000;
        ground(r, now, &alt, &vu); /* it is on the ground from the first frame on, if it is */
        r->placed = 1;
        r->slow_due = now + 5;
        slow(r, &r->pose); /* it is new to the client, which now asks about it; then it begins to move */
        return;
    }
    ground(r, now, &alt, &vu);
    if (now >= r->slow_due) { /* the client and the plug-in drop what they do not hear of */
        slow(r, &r->pose);
        r->slow_due = now + 5;
    }
    if (!r->started)
        return;
    type_ask(r, now);
    if (r->configured && (r->lights != r->pose.lights || r->config != r->pose.config || r->flaps != r->pose.flaps ||
                          r->engines != r->pose.engines || r->on_ground != r->g.down))
        config(r, &r->pose);
    d = distance_nm(&r->pose);
    if (d < 5)
        g_near_next++;
    moved = fabs(r->pose.vn) + fabs(r->pose.ve) + fabs(r->pose.vu) >= 0.02 ||
            fabs(r->pose.pitch_rate) + fabs(r->pose.bank_rate) + fabs(r->pose.yaw_rate) >= 0.02;
    if (r->remodel && (d > 5 || !moved)) { /* it is gone for half a second: not while it flies in front of the user */
        anew(r, now);
        return;
    }
    every = d < 5 ? (g_near <= 40 ? 0 : 0.1) : d < 20 ? 0.1 : 0.3;
    if (!moved && r->still)
        every = 1;
    if (now >= r->fast_due || (moved && r->still)) {
        fast(r, &r->pose, alt, vu, now, every > 0 ? every : CLOCK_MS / 1000.0, now < r->began + g_frame);
        r->fast_due = now + every - CLOCK_MS / 2000.0;
    }
}

static HANDLE g_thread, g_stop;
static volatile LONG g_pending;
static void tick(void *arg)
{
    double now = clock_s();
    size_t i;
    (void)arg;
    InterlockedExchange(&g_pending, 0);
    if (g_nm == NULL || (g_state != ST_ONLINE && g_state != ST_RECONNECTING))
        return;
    own_tick(now);
    in_tick(now);
    g_near_next = 0;
    for (i = 0; i < nrecs; i++) {
        rec *r = recs[i];
        if (!r->present) {
            if (now >= r->clear) {
                if (r->placed) /* nobody of the same name was placed since: they wait for this */
                    forget(r->p.name);
                drop(i--);
            }
        } else if (r->p.kind == OA_PILOT)
            pilot(r, now);
        else if (r->p.nfreq > 0 && now >= r->atc_due)
            atc(r, now);
        if (g_state == ST_OFFLINE)
            return; /* the client disconnected in the middle of it: the list is gone */
    }
    g_near = g_near_next;
}
static DWORD WINAPI clock_thread(void *arg)
{
    HANDLE stop = arg, w[2];
    LARGE_INTEGER due;
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 2
#endif
    HANDLE t = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (t == NULL)
        t = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);
    if (t == NULL)
        return 0;
    due.QuadPart = -10000 * CLOCK_MS;
    SetWaitableTimer(t, &due, CLOCK_MS, NULL, NULL, FALSE);
    w[0] = stop;
    w[1] = t;
    while (WaitForMultipleObjects(2, w, FALSE, INFINITE) == WAIT_OBJECT_0 + 1)
        if (InterlockedExchange(&g_pending, 1) == 0 && oan_post(tick, NULL) != 0)
            InterlockedExchange(&g_pending, 0);
    CloseHandle(t);
    CloseHandle(stop);
    return 0;
}
void peers_start(void)
{
    HANDLE theirs;
    if (g_thread != NULL)
        return;
    g_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (g_stop == NULL || !DuplicateHandle(GetCurrentProcess(), g_stop, GetCurrentProcess(), &theirs, 0, FALSE, DUPLICATE_SAME_ACCESS))
        return;
    g_thread = CreateThread(NULL, 0, clock_thread, theirs, 0, NULL);
}
void peers_stop(void)
{
    if (g_thread == NULL)
        return;
    SetEvent(g_stop);
    CloseHandle(g_stop);
    CloseHandle(g_thread);
    g_thread = g_stop = NULL;
}
