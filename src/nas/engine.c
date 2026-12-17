/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The nas engine (nas.h): lifecycle, the v2 session and what it sees. */
#include "nas/internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/log.h"
#include "crypto/aead.h"
#include "nas/demo.h"
#include "net/fs.h"
#include "proto/fsd.h"
#include "transport/driver.h"
#include "v2/fsdmap.h"
#include "v2/fsdmotion.h"

#define DYING_US 2000000ull        /* a logged-off v2 session is kept this long to send LOGOFF */
#define OWN_REFRESH_US 1000000ull  /* the position goes through the sender filter this often */
#define MAX_FILE (64u << 20)

/* The display modules (nas_view_hooks, internal.h). */
static const nas_view_hooks *const VIEWS[] = {&nas_stars_view, &nas_eram_view, &nas_tower_view, &nas_strips_view,
                                              NULL};

#define EACH_VIEW(fn, ...)                                                                                             \
    do {                                                                                                               \
        size_t vi_;                                                                                                    \
        for (vi_ = 0; VIEWS[vi_] != NULL; vi_++)                                                                       \
            if (VIEWS[vi_]->fn)                                                                                        \
                VIEWS[vi_]->fn(__VA_ARGS__);                                                                           \
    } while (0)

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = src ? strlen(src) : 0;
    if (n >= cap)
        n = cap - 1u;
    if (n)
        memcpy(dst, src, n);
    dst[n] = '\0';
}

static void copy_slice(char *dst, size_t cap, slice v)
{
    size_t n = v.n < cap - 1u ? v.n : cap - 1u;
    if (n)
        memcpy(dst, v.p, n);
    dst[n] = '\0';
}

void nas_config_defaults(nas_config *c)
{
    memset(c, 0, sizeof *c);
    c->listen = "127.0.0.1:0";
}

/* ---- clocks ------------------------------------------------------------------------ */

uint64_t nas_now(nas *e)
{
    e->now = e->cfg.clock ? e->cfg.clock(e->cfg.ud) : tp_driver_now();
    return e->now;
}

long long nas_unix_s(nas *e) { return e->cfg.unix_s ? e->cfg.unix_s(e->cfg.ud) : (long long)time(NULL); }
long long nas_wall_ms(nas *e)
{
    (void)e;
    return loop_now_ms();
}
uint32_t nas_net_ms(nas *e) { return e->c ? v2c_network_ms(e->c, nas_now(e)) : 0u; }

/* ---- facility data ------------------------------------------------------------------ */

static int read_file(const char *path, buf *out)
{
    FILE *f = fopen(path, "rb");
    char tmp[65536];
    size_t k;
    if (f == NULL)
        return -1;
    while ((k = fread(tmp, 1, sizeof tmp, f)) > 0) {
        buf_put(out, tmp, k);
        if (out->err || out->len > MAX_FILE) {
            fclose(f);
            return -1;
        }
    }
    fclose(f);
    return 0;
}

static int add_artcc(nas *e, const char *doc, size_t n, char *err, size_t cap)
{
    nas_artcc *a = realloc(e->artcc, (e->nartcc + 1u) * sizeof *a);
    if (a == NULL)
        return -1;
    e->artcc = a;
    if (nas_artcc_parse(&e->artcc[e->nartcc], doc, n, err, cap) != 0)
        return -1;
    e->nartcc++;
    return 0;
}

static int load_data(nas *e, char *err, size_t cap)
{
    buf b;
    int rc = 0;
    buf_init(&b, MAX_FILE + 1u);
    if (e->cfg.data_dir == NULL) {
        nas_demo_artcc(&b);
        rc = b.err ? -1 : add_artcc(e, b.p, b.len, err, cap);
        buf_free(&b);
        return rc;
    }
    {
        const char *s = e->cfg.artccs ? e->cfg.artccs : "";
        while (*s && rc == 0) {
            char id[NAS_ID_MAX + 1], path[1024];
            size_t k = 0;
            while (*s == ',' || *s == ' ')
                s++;
            while (*s && *s != ',' && *s != ' ' && k < NAS_ID_MAX)
                id[k++] = *s++;
            id[k] = '\0';
            if (k == 0)
                break;
            nas_cat(path, sizeof path, e->data_dir, "/ARTCCs/", id, ".json", (const char *)NULL);
            buf_reset(&b);
            if (read_file(path, &b) != 0) {
                nas_cat(err, cap, "cannot read ", path, (const char *)NULL);
                rc = -1;
            } else {
                rc = add_artcc(e, b.p, b.len, err, cap);
            }
        }
    }
    buf_free(&b);
    if (rc == 0 && e->nartcc == 0) {
        nas_cat(err, cap, "no ARTCCs to serve", (const char *)NULL);
        rc = -1;
    }
    return rc;
}

/* NavData.dat: the data directory's, else the built-in one. Its serial is
 * the file's age (seconds since 2020), so a newer file reaches clients
 * that have an older one; the built-in data is serial 1. */
static int load_navdata(nas *e, char *err, size_t cap)
{
    char path[1024], why[160];
    long long mt = 0;
    buf_init(&e->nav_bytes, 256u << 20);
    e->nav_serial = 1;
    if (e->data_dir != NULL) {
        nas_cat(path, sizeof path, e->data_dir, "/NavData.dat", (const char *)NULL);
        if (read_file(path, &e->nav_bytes) == 0) {
            if (fs_mtime(path, &mt) == 0 && mt > 1577836800LL)
                e->nav_serial = mt - 1577836800LL;
        } else {
            buf_reset(&e->nav_bytes);
        }
    }
    if (e->nav_bytes.len == 0)
        nas_demo_navdata(&e->nav_bytes);
    if (e->nav_bytes.err ||
        nas_navdata_parse(&e->nav, (const uint8_t *)e->nav_bytes.p, e->nav_bytes.len, why, sizeof why) != 0) {
        nas_cat(err, cap, "NavData.dat: ", e->nav_bytes.err ? "too large" : why, (const char *)NULL);
        return -1;
    }
    return 0;
}

/* ---- calls to the client -------------------------------------------------------------- */

buf *nas_call(nas_conn *c, const char *target, uint32_t nargs)
{
    c->e->st.calls_out++;
    return nas_hub_begin_call(c->h, target, nargs);
}

void nas_call_send(nas_conn *c) { nas_hub_send(c->h); }

int nas_can_call(const nas_conn *c) { return c != NULL && c->configured && nas_hub_open(c->h); }
static int can_call(const nas_conn *c) { return nas_can_call(c); }

static void session_changed(nas *e) { EACH_VIEW(session, e); }

void nas_server_message(nas *e, const char *text)
{
    if (!can_call(e->owner))
        return;
    mp_str(nas_call(e->owner, "ReceiveServerMessage", 1), text);
    nas_call_send(e->owner);
}

void nas_server_error(nas *e, const char *text)
{
    if (!can_call(e->owner))
        return;
    mp_str(nas_call(e->owner, "ReceiveServerError", 1), text);
    nas_call_send(e->owner);
}

void nas_fail(nas_conn *c, slice inv, const char *method, const char *text)
{
    /* The client shows what follows "HubException: ". */
    char msg[600];
    nas_cat(msg, sizeof msg, "An unexpected error occurred invoking '", method, "' on the server. HubException: ", text,
            (const char *)NULL);
    nas_hub_complete_error(c->h, inv, msg);
}

/* ---- requests waiting for answers ------------------------------------------------------- */

nas_wait *nas_wait_new(nas *e, int kind)
{
    size_t i;
    for (i = 0; i < NAS_MAX_WAIT; i++)
        if (e->w[i].kind == 0) {
            nas_wait *w = &e->w[i];
            memset(w, 0, sizeof *w);
            w->kind = kind;
            w->deadline_ms = nas_wall_ms(e) + 10000;
            buf_init(&w->text, 64u << 10);
            return w;
        }
    return NULL;
}

void nas_wait_free(nas_wait *w)
{
    buf_free(&w->text);
    free(w->msg);
    memset(w, 0, sizeof *w);
}

static void wait_done(nas *e, nas_wait *w, const char *error)
{
    if (w->conn != NULL && w->inv[0] && nas_hub_open(w->conn->h)) {
        if (error)
            nas_fail(w->conn, slice_cstr(w->inv), w->method, error);
        else
            nas_hub_complete_void(w->conn->h, slice_cstr(w->inv));
    }
    (void)e;
    nas_wait_free(w);
}

/* ---- the session's view -------------------------------------------------------------------- */

static nas_ac *ac_of(const v2c_aircraft *a) { return a ? (nas_ac *)a->user : NULL; }

static const nas_artcc *cur_artcc(const nas *e) { return e->artcc_i >= 0 ? &e->artcc[e->artcc_i] : NULL; }

typedef struct {
    const char *name;
    v2c_aircraft *found;
} find_ctx;

static void find_one(void *ctx, v2c_aircraft *a)
{
    find_ctx *f = ctx;
    nas_ac *x = ac_of(a);
    if (f->found == NULL && x != NULL && strcmp(x->name, f->name) == 0)
        f->found = a;
}

v2c_aircraft *nas_find_name(nas *e, const char *callsign)
{
    find_ctx f;
    if (e->c == NULL)
        return NULL;
    f.name = callsign;
    f.found = NULL;
    v2c_each(e->c, find_one, &f);
    return f.found;
}

typedef struct {
    const char *id;
    v2c_aircraft *found;
} find_id_ctx;

static void find_id_one(void *ctx, v2c_aircraft *a)
{
    find_id_ctx *f = ctx;
    nas_ac *x = ac_of(a);
    if (f->found == NULL && x != NULL && strcmp(x->id, f->id) == 0)
        f->found = a;
}

v2c_aircraft *nas_find_id(nas *e, const char *id)
{
    find_id_ctx f;
    if (e->c == NULL || id == NULL || id[0] == '\0')
        return NULL;
    f.id = id;
    f.found = NULL;
    v2c_each(e->c, find_id_one, &f);
    return f.found;
}

static const char *kind_role(uint8_t kind, uint8_t rating, const char *cs)
{
    size_t n = strlen(cs);
    if (kind == V2_ROLE_OBSERVER || rating <= 1 || (n > 4 && strcmp(cs + n - 4, "_OBS") == 0))
        return "Observer";
    return "Controller";
}

static const char *pos_type(const nas_artcc *a, const nas_pos *p)
{
    if (p == NULL)
        return "Other";
    switch (a->fac[p->fac].type) {
    case NAS_FAC_ARTCC: return "Artcc";
    case NAS_FAC_ATCT: return "Atct";
    default: return "Tracon";
    }
}

/* The open position of a facility position (shared by our own and others'). */
typedef struct {
    nas_open_pos o;
    char handoff[24];
} open_scratch;

static void fill_position(const nas_artcc *a, const nas_pos *p, open_scratch *s)
{
    nas_open_pos *o = &s->o;
    if (p == NULL)
        return;
    o->facility_id = a->fac[p->fac].id;
    o->facility_name = a->fac[p->fac].name;
    o->type = pos_type(a, p);
    o->name = p->name;
    o->radio_name = p->radio_name[0] ? p->radio_name : NULL;
    o->position_id = p->id;
    if (p->has_stars) {
        const nas_tcp *t = nas_artcc_tcp(a, p->tcp);
        int sf = nas_artcc_stars_facility(a, p->fac);
        o->radar_facility_id = sf >= 0 ? a->fac[sf].id : NULL;
        if (t != NULL) {
            o->has_subset = 1;
            o->subset = t->subset;
            o->sector_id = t->sector;
            nas_tcp_text(t, s->handoff);
            o->handoff = s->handoff;
        }
    } else if (p->has_eram) {
        o->radar_facility_id = a->fac[0].id;
        o->sector_id = p->eram_sector;
        nas_cat(s->handoff, sizeof s->handoff, a->nas_id, p->eram_sector, (const char *)NULL);
        o->handoff = s->handoff;
    }
}

static void put_own_position(nas *e, buf *b)
{
    open_scratch s;
    uint32_t f = e->pos ? e->pos->freq_hz : 0u;
    memset(&s, 0, sizeof s);
    s.o.id = e->session_id;
    s.o.callsign = e->callsign;
    s.o.freq_hz = f;
    s.o.active = e->active;
    s.o.primary = 1;
    s.o.role = e->role;
    s.o.real_name = e->real_name;
    fill_position(cur_artcc(e), e->pos, &s);
    nas_put_open_position(b, &s.o);
}

static void put_other_position(nas *e, v2c_aircraft *a, buf *b)
{
    nas_ac *x = ac_of(a);
    const nas_artcc *ar = cur_artcc(e);
    uint32_t f = x->have_atc && x->nfreq > 0 && x->freq_khz[0] != 199998u ? x->freq_khz[0] * 1000u : 0u;
    const nas_pos *p = ar ? nas_artcc_by_callsign(ar, a->label, f) : NULL;
    open_scratch s;
    memset(&s, 0, sizeof s);
    s.o.id = x->id;
    s.o.callsign = x->name;
    s.o.freq_hz = f;
    s.o.active = x->have_atc && x->facility > 0 && f != 0;
    s.o.primary = 1;
    s.o.role = kind_role(a->kind, a->rating, a->label);
    s.o.real_name = a->real_name;
    s.o.name = x->name;
    fill_position(ar, p, &s);
    nas_put_open_position(b, &s.o);
}

typedef struct {
    nas *e;
    buf *b;
    uint32_t n;
    int count;
} walk_ctx;

static void count_atc(void *ctx, v2c_aircraft *a)
{
    walk_ctx *w = ctx;
    if (a->kind != V2_ROLE_PILOT && ac_of(a) != NULL)
        w->n++;
}

static void put_atc(void *ctx, v2c_aircraft *a)
{
    walk_ctx *w = ctx;
    if (a->kind != V2_ROLE_PILOT && ac_of(a) != NULL)
        put_other_position(w->e, a, w->b);
}

void nas_push_open_positions(nas *e, nas_conn *c, const nas_topic *t)
{
    walk_ctx w;
    buf *b;
    if (!can_call(c) || e->state != NAS_S_ONLINE || c != e->owner)
        return;
    memset(&w, 0, sizeof w);
    w.e = e;
    v2c_each(e->c, count_atc, &w);
    b = nas_call(c, "ReceiveOpenPositions", 2);
    nas_topic_put(b, t);
    mp_array(b, w.n + 1u);
    put_own_position(e, b);
    w.b = b;
    v2c_each(e->c, put_atc, &w);
    nas_call_send(c);
}

/* One change to every subscription of a category: an upsert (a: someone
 * in view; NULL with own: our own) or a delete (id). */
static void push_open_change(nas *e, v2c_aircraft *a, int own, const char *deleted)
{
    nas_conn *c = e->owner;
    size_t i;
    if (!can_call(c) || e->state != NAS_S_ONLINE)
        return;
    for (i = 0; i < c->nsubs; i++) {
        buf *b;
        if (strcmp(c->subs[i].category, "OpenPositions") != 0)
            continue;
        b = nas_call(c, deleted ? "DeleteOpenPositions" : "ReceiveOpenPositions", 2);
        nas_topic_put(b, &c->subs[i]);
        mp_array(b, 1);
        if (deleted)
            mp_str(b, deleted);
        else if (own)
            put_own_position(e, b);
        else
            put_other_position(e, a, b);
        nas_call_send(c);
    }
}

/* ---- flight plans ---------------------------------------------------------------------- */

static const char *plan_status(const v2c_aircraft *a)
{
    return a->have_state && !(a->m.flags & V2_MF_ON_GROUND) ? "Active" : "Proposed";
}

static void put_plan(nas *e, v2c_aircraft *a, buf *b)
{
    nas_ac *x = ac_of(a);
    v2_msg m;
    nas_fp f;
    char alt[17], dep[9], dest[9], alt_apt[9], equip[65], pid[16];
    const v2_plan *p;
    memset(&f, 0, sizeof f);
    if (v2_msg_decode(slice_make((const char *)x->fp, x->fp_len), &m) != V2_MSG_OK)
        return;
    p = &m.u.fp.plan;
    copy_slice(alt, sizeof alt, p->alt);
    copy_slice(dep, sizeof dep, p->dep);
    copy_slice(dest, sizeof dest, p->dest);
    copy_slice(alt_apt, sizeof alt_apt, p->alternate);
    copy_slice(equip, sizeof equip, p->aircraft);
    (void)nas_dec(pid, sizeof pid, (long long)a->cid, 0);
    f.aircraft_id = x->name;
    f.cid = x->ecid;
    f.status = plan_status(a);
    if (x->have_track && x->trk.beacon <= 07777u) {
        f.has_beacon = 1;
        f.beacon = x->trk.beacon;
    }
    f.equipment = equip;
    f.speed = nas_int_of(p->tas);
    f.altitude = alt;
    f.dep = dep;
    f.dest = dest;
    f.alternate = alt_apt;
    f.route = p->route;
    f.remarks = p->remarks;
    f.etd = nas_int_of(p->dep_time);
    f.atd = nas_int_of(p->act_dep_time);
    f.hrs = nas_int_of(p->hrs_enroute);
    f.mins = nas_int_of(p->min_enroute);
    f.fuel_hrs = nas_int_of(p->hrs_fuel);
    f.fuel_mins = nas_int_of(p->min_fuel);
    f.pilot_name = a->real_name[0] ? a->real_name : NULL;
    f.pilot_id = a->cid ? pid : NULL;
    f.received_s = x->fp_at;
    nas_tdls_plan(e, a->session, &f);
    nas_put_flight_plan(b, &f);
    copy_str(x->status, sizeof x->status, f.status);
}

static void count_plans(void *ctx, v2c_aircraft *a)
{
    walk_ctx *w = ctx;
    nas_ac *x = ac_of(a);
    if (x != NULL && x->fp != NULL)
        w->n++;
}

static void put_plans(void *ctx, v2c_aircraft *a)
{
    walk_ctx *w = ctx;
    nas_ac *x = ac_of(a);
    if (x != NULL && x->fp != NULL)
        put_plan(w->e, a, w->b);
}

void nas_push_flight_plans(nas *e, nas_conn *c, const nas_topic *t)
{
    walk_ctx w;
    buf *b;
    if (!can_call(c) || e->state != NAS_S_ONLINE || c != e->owner)
        return;
    memset(&w, 0, sizeof w);
    w.e = e;
    v2c_each(e->c, count_plans, &w);
    b = nas_call(c, "ReceiveFlightPlans", 2);
    nas_topic_put(b, t);
    mp_array(b, w.n);
    w.b = b;
    v2c_each(e->c, put_plans, &w);
    nas_call_send(c);
}

static void push_plan_change(nas *e, v2c_aircraft *a, const char *deleted)
{
    nas_conn *c = e->owner;
    size_t i;
    if (!can_call(c) || e->state != NAS_S_ONLINE)
        return;
    for (i = 0; i < c->nsubs; i++) {
        buf *b;
        if (strcmp(c->subs[i].category, "FlightPlans") != 0)
            continue;
        b = nas_call(c, deleted ? "DeleteFlightPlans" : "ReceiveFlightPlans", 2);
        nas_topic_put(b, &c->subs[i]);
        mp_array(b, 1);
        if (deleted)
            mp_str(b, deleted);
        else
            put_plan(e, a, b);
        nas_call_send(c);
    }
}

void nas_push_plan(nas *e, v2c_aircraft *a)
{
    if (a != NULL && ac_of(a) != NULL && ac_of(a)->fp != NULL)
        push_plan_change(e, a, NULL);
}

/* A computer id for a new plan: two digits and a letter or digit, unique
 * among the plans in view. */
typedef struct {
    const char *want;
    int used;
} ecid_ctx;

static void ecid_used(void *ctx, v2c_aircraft *a)
{
    ecid_ctx *k = ctx;
    nas_ac *x = ac_of(a);
    if (x != NULL && strcmp(x->ecid, k->want) == 0)
        k->used = 1;
}

static void assign_ecid(nas *e, v2c_aircraft *a)
{
    static const char ALNUM[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    nas_ac *x = ac_of(a);
    unsigned start = (unsigned)((a->session * 0x9E3779B97F4A7C15ull) >> 40) % 3600u, tries;
    for (tries = 0; tries < 3600u; tries++) {
        unsigned v = (start + tries) % 3600u;
        char want[4];
        ecid_ctx k;
        want[0] = (char)('0' + v / 360u);
        want[1] = (char)('0' + v / 36u % 10u);
        want[2] = ALNUM[v % 36u];
        want[3] = '\0';
        k.want = want;
        k.used = 0;
        v2c_each(e->c, ecid_used, &k);
        if (!k.used) {
            memcpy(x->ecid, want, sizeof want);
            return;
        }
    }
}

static void on_plan(nas *e, const v2_msg *m)
{
    v2c_aircraft *a = e->c ? v2c_find_session(e->c, m->u.fp.subject) : NULL;
    nas_ac *x = ac_of(a);
    buf b;
    uint8_t *copy;
    if (x == NULL)
        return; /* out of view: asked for again when it comes into view */
    buf_init(&b, V2_MSG_MAX);
    if (v2_msg_encode(&b, m) != V2_MSG_OK || b.err) {
        buf_free(&b);
        return;
    }
    copy = malloc(b.len);
    if (copy == NULL) {
        buf_free(&b);
        return;
    }
    memcpy(copy, b.p, b.len);
    free(x->fp);
    x->fp = copy;
    x->fp_len = b.len;
    x->fp_at = nas_unix_s(e);
    buf_free(&b);
    if (x->ecid[0] == '\0')
        assign_ecid(e, a);
    push_plan_change(e, a, NULL);
    EACH_VIEW(plan, e, a);
}

/* ---- tracks ------------------------------------------------------------------------------ */

static void on_track(nas *e, const v2_track *k)
{
    v2c_aircraft *a = e->c ? v2c_find_session(e->c, k->target) : NULL;
    nas_ac *x = ac_of(a);
    nas_track before, *t;
    uint16_t old_code;
    if (x == NULL)
        return;
    if (x->have_track && k->revision < x->trk.revision && !(k->flags & V2_TRACK_SNAPSHOT))
        return;
    before = x->trk;
    old_code = x->have_track ? x->trk.beacon : V2_CODE_NONE;
    t = &x->trk;
    memset(t, 0, sizeof *t);
    t->revision = k->revision;
    t->writer = k->writer;
    t->owner = k->owner;
    t->handoff_to = k->handoff_to;
    copy_slice(t->owner_label, sizeof t->owner_label, k->owner_label);
    t->temp_alt = k->temp_alt;
    t->final_alt = k->final_alt;
    t->beacon = k->beacon;
    copy_slice(t->voice, sizeof t->voice, k->voice);
    copy_slice(t->scratchpad, sizeof t->scratchpad, k->scratchpad);
    copy_slice(t->scratchpad2, sizeof t->scratchpad2, k->scratchpad2);
    copy_slice(t->global_data, sizeof t->global_data, k->global_data);
    t->npo = k->npo <= V2_MAX_POINTOUTS ? k->npo : (uint8_t)V2_MAX_POINTOUTS;
    memcpy(t->po, k->po, sizeof t->po);
    x->have_track = 1;
    /* An empty track is deleted: the next one for the target starts its
     * revisions again. */
    if (t->owner == 0 && t->handoff_to == 0 && t->temp_alt == 0 && t->final_alt == 0 && t->beacon == V2_CODE_NONE &&
        !t->voice[0] && !t->scratchpad[0] && !t->scratchpad2[0] && !t->global_data[0] && t->npo == 0)
        t->revision = 0;
    /* The assigned code belongs to the flight plan the client shows. */
    if (x->fp != NULL && old_code != t->beacon)
        push_plan_change(e, a, NULL);
    EACH_VIEW(track, e, a, &before);
}

/* ---- binds -------------------------------------------------------------------------------- */

static void on_bind(nas *e, v2c_aircraft *a)
{
    nas_ac *x = ac_of(a);
    const char *name = NULL;
    char old[LNK_NAME_MAX + 1];
    int r;
    old[0] = '\0';
    if (x == NULL) {
        x = calloc(1, sizeof *x);
        if (x == NULL)
            return;
        a->user = x;
        nas_hex64(x->id, a->session);
        x->trk.beacon = V2_CODE_NONE;
    }
    r = lnk_alias_bind(&e->al, a->session, slice_make(a->label, strlen(a->label)), a->kind, nas_net_ms(e), &name, old);
    if (r == LA_FAIL || name == NULL)
        return;
    if (r == LA_RENAMED && x->name[0]) {
        if (a->kind != V2_ROLE_PILOT)
            push_open_change(e, a, 0, x->id);
        if (x->fp)
            push_plan_change(e, a, x->name);
    }
    copy_str(x->name, sizeof x->name, name);
    if (a->kind == V2_ROLE_PILOT) {
        if (r == LA_NEW) {
            v2_msg m;
            v2_msg_init(&m, V2_MSG_FLIGHT_PLAN_QUERY);
            m.u.fp_query.subject = a->session;
            (void)nas_send(e, &m);
        } else if (x->fp) {
            push_plan_change(e, a, NULL);
        }
    } else {
        push_open_change(e, a, 0, NULL);
    }
    EACH_VIEW(bind, e, a);
}

static void on_unbind(nas *e, v2c_aircraft *a)
{
    nas_ac *x = ac_of(a);
    if (x == NULL)
        return;
    EACH_VIEW(unbind, e, a);
    if (x->name[0]) {
        if (a->kind != V2_ROLE_PILOT)
            push_open_change(e, a, 0, x->id);
        if (x->fp)
            push_plan_change(e, a, x->name);
    }
    lnk_alias_unbind(&e->al, a->session, nas_net_ms(e));
    free(x->fp);
    free(x);
    a->user = NULL;
}

static void on_state(nas *e, v2c_aircraft *a)
{
    nas_ac *x = ac_of(a);
    if (x == NULL)
        return;
    if (x->fp != NULL && x->status[0] && strcmp(x->status, plan_status(a)) != 0)
        push_plan_change(e, a, NULL);
    EACH_VIEW(state, e, a);
}

static void free_one(void *ctx, v2c_aircraft *a)
{
    nas_ac *x = ac_of(a);
    (void)ctx;
    if (x != NULL) {
        free(x->fp);
        free(x);
        a->user = NULL;
    }
}

/* ---- text ---------------------------------------------------------------------------------- */

static const char *name_of(nas *e, uint64_t session)
{
    const char *n = lnk_alias_name(&e->al, session);
    if (n == NULL)
        n = lnk_alias_stranger(&e->al, session, nas_net_ms(e));
    return n ? n : "UNKNOWN";
}

static void on_text(nas *e, const v2_text *t)
{
    nas_conn *c = e->owner;
    char text[1100];
    const char *from;
    buf *b;
    if (!can_call(c))
        return;
    copy_slice(text, sizeof text, t->text);
    e->st.texts_in++;
    if (t->from == 0) {
        nas_server_message(e, text);
        return;
    }
    from = name_of(e, t->from);
    switch (t->to.kind) {
    case V2_DEST_SESSION:
        b = nas_call(c, "ReceivePrivateMessage", 1);
        nas_put_text_message(b, from, text);
        nas_call_send(c);
        return;
    case V2_DEST_FREQUENCY: {
        /* One line per frequency the client listens on. */
        uint32_t hz[V2_MAX_FREQS];
        size_t n = 0, i, k;
        for (i = 0; i < t->to.nfreq && i < V2_MAX_FREQS; i++)
            for (k = 0; k < e->nrx; k++)
                if (e->rx[k] / 1000u == t->to.freq_khz[i]) {
                    hz[n++] = e->rx[k];
                    break;
                }
        if (n == 0)
            return;
        b = nas_call(c, "ReceiveRadioMessage", 1);
        nas_put_radio_message(b, from, hz, n, text);
        nas_call_send(c);
        return;
    }
    case V2_DEST_ATC_CHAT:
    case V2_DEST_ALL_ATC: b = nas_call(c, "ReceiveAtcMessage", 1); break;
    case V2_DEST_SUPERVISORS: b = nas_call(c, "ReceiveWallopMessage", 1); break;
    case V2_DEST_ALL: b = nas_call(c, "ReceiveBroadcastMessage", 1); break;
    default: return;
    }
    nas_put_text_message(b, from, text);
    nas_call_send(c);
}

/* Controller info: the answer to a request is one private line per text
 * part, from the controller that sent it. */
static void on_atis(nas *e, const v2_atis *t)
{
    nas_conn *c = e->owner;
    char text[1100];
    buf *b;
    if (!can_call(c) || (t->part != V2_ATIS_TEXT && t->part != V2_ATIS_LETTER))
        return;
    if (t->part == V2_ATIS_LETTER) {
        char letter[8];
        copy_slice(letter, sizeof letter, t->value);
        nas_cat(text, sizeof text, "ATIS ", letter, (const char *)NULL);
    } else {
        copy_slice(text, sizeof text, t->value);
    }
    b = nas_call(c, "ReceivePrivateMessage", 1);
    nas_put_text_message(b, name_of(e, t->from), text);
    nas_call_send(c);
}

/* Queries aimed at this controller: answered from the session (the client
 * has no other way to answer them). */
static void on_query(nas *e, const v2_query *q)
{
    v2_msg r;
    char tmp[16];
    if (q->from == 0 || e->state != NAS_S_ONLINE)
        return;
    if (q->kind == V2_Q_ATIS) {
        const char *s = e->info;
        unsigned lines = 0;
        while (*s) {
            const char *eol = strpbrk(s, "\r\n");
            size_t n = eol ? (size_t)(eol - s) : strlen(s);
            if (n > 0) {
                v2_msg_init(&r, V2_MSG_ATIS);
                r.u.atis.to = q->from;
                r.u.atis.part = V2_ATIS_TEXT;
                r.u.atis.value = slice_make(s, n);
                if (nas_send(e, &r) == 0)
                    lines++;
            }
            s += n;
            while (*s == '\r' || *s == '\n')
                s++;
        }
        v2_msg_init(&r, V2_MSG_ATIS);
        r.u.atis.to = q->from;
        r.u.atis.part = V2_ATIS_END;
        (void)nas_dec(tmp, sizeof tmp, (long long)lines, 0);
        r.u.atis.value = slice_cstr(tmp);
        (void)nas_send(e, &r);
        return;
    }
    v2_msg_init(&r, V2_MSG_REPLY);
    r.u.query.to.kind = V2_DEST_SESSION;
    r.u.query.to.session = q->from;
    r.u.query.kind = q->kind;
    if (q->kind == V2_Q_REALNAME) {
        (void)nas_dec(tmp, sizeof tmp, e->rating, 0);
        r.u.query.argc = 3;
        r.u.query.argv[0] = slice_cstr(e->real_name);
        r.u.query.argv[1] = slice_cstr("");
        r.u.query.argv[2] = slice_cstr(tmp);
    } else if (q->kind == V2_Q_COM1 && e->pos != NULL && e->pos->freq_hz >= 100000000u) {
        char mhz[8], khz[8];
        (void)nas_dec(mhz, sizeof mhz, (long long)(e->pos->freq_hz / 1000000u), 0);
        (void)nas_dec(khz, sizeof khz, (long long)(e->pos->freq_hz / 1000u % 1000u), 3);
        nas_cat(tmp, sizeof tmp, mhz, ".", khz, (const char *)NULL);
        r.u.query.argc = 1;
        r.u.query.argv[0] = slice_cstr(tmp);
    } else {
        return;
    }
    (void)nas_send(e, &r);
}

static void on_label_result(nas *e, const v2_label_result *res)
{
    size_t i;
    for (i = 0; i < NAS_MAX_WAIT; i++) {
        nas_wait *w = &e->w[i];
        if (w->kind != W_TEXT || w->id != res->query_id)
            continue;
        if (res->count == 0) {
            char msg[64];
            nas_cat(msg, sizeof msg, w->stations[0], " is not connected.", (const char *)NULL);
            nas_server_error(e, msg);
        } else {
            (void)lnk_alias_learn(&e->al, res->c[0].session, res->c[0].label, res->c[0].kind, nas_net_ms(e));
            if (e->c != NULL && v2c_text_to(e->c, res->c[0].session, w->msg) == 0)
                e->st.texts_out++;
        }
        nas_wait_free(w);
        return;
    }
}

static void on_code_result(nas *e, const v2_code_result *r)
{
    size_t i;
    for (i = 0; i < NAS_MAX_WAIT; i++) {
        nas_wait *w = &e->w[i];
        if (w->kind != W_CODE || w->id != r->req_id)
            continue;
        wait_done(e, w, r->code == V2_CODE_NONE ? "No beacon codes available." : NULL);
        return;
    }
}

static void on_atc_config(nas *e, const v2_atc_config *k)
{
    v2c_aircraft *a = e->c ? v2c_find_session(e->c, k->from) : NULL;
    nas_ac *x = ac_of(a);
    if (x == NULL)
        return;
    x->have_atc = 1;
    x->facility = k->facility;
    x->nfreq = k->nfreq;
    memcpy(x->freq_khz, k->freq_khz, sizeof x->freq_khz);
    if (a->kind != V2_ROLE_PILOT)
        push_open_change(e, a, 0, NULL);
}

static void on_message(nas *e, const v2_msg *m)
{
    switch (m->type) {
    case V2_MSG_TEXT: on_text(e, &m->u.text); break;
    case V2_MSG_FLIGHT_PLAN: on_plan(e, m); break;
    case V2_MSG_TRACK: on_track(e, &m->u.track); break;
    case V2_MSG_ATC_CONFIG: on_atc_config(e, &m->u.atc_config); break;
    case V2_MSG_CODE_RESULT: on_code_result(e, &m->u.code_result); break;
    case V2_MSG_ATIS: on_atis(e, &m->u.atis); break;
    case V2_MSG_QUERY: on_query(e, &m->u.query); break;
    case V2_MSG_LABEL_RESULT: on_label_result(e, &m->u.result); break;
    case V2_MSG_FACILITY_DATA: nas_frec_on_msg(e, &m->u.facdata); break;
    case V2_MSG_ATC_DATA:
        /* a strip pushed to us (FSD #PC ST, DP) */
        if ((m->u.atc_data.op == V2_ATC_STRIP || m->u.atc_data.op == V2_ATC_PUSH_DEP) && m->u.atc_data.to.kind == V2_DEST_SESSION && e->self != 0 &&
            m->u.atc_data.to.session == e->self && m->u.atc_data.from != e->self)
            nas_strips_pushed(e, m->u.atc_data.target);
        break;
    case V2_MSG_METAR: {
        char text[1100];
        copy_slice(text, sizeof text, m->u.metar.text);
        nas_metar_answer(e, m->u.metar.station, text, strlen(text));
        break;
    }
    case V2_MSG_SERVER_NOTICE: {
        char text[1100];
        copy_slice(text, sizeof text, m->u.notice.text);
        nas_server_message(e, text);
        break;
    }
    case V2_MSG_ERROR: {
        char text[600];
        if (m->u.error.code == V2_EC_NO_FLIGHT_PLAN && m->u.error.ref_type == V2_MSG_FLIGHT_PLAN_QUERY)
            break; /* asked at bind: no plan yet */
        if (m->u.error.code == V2_EC_NO_WEATHER && m->u.error.ref_type == V2_MSG_METAR_REQUEST) {
            nas_metar_answer(e, m->u.error.param, NULL, 0);
            break;
        }
        if (m->u.error.ref_type == V2_MSG_FACILITY_DATA) {
            nas_frec_refused(e); /* not the client's doing: get back in step */
            break;
        }
        copy_slice(text, sizeof text, m->u.error.message);
        nas_server_error(e, text[0] ? text : "The server refused a request.");
        break;
    }
    default: break;
    }
    EACH_VIEW(message, e, m);
}

/* ---- the session ------------------------------------------------------------------------- */

static void free_v2c(nas *e, v2c *c)
{
    if (c == NULL)
        return;
    v2c_each(c, free_one, NULL);
    if (e->cfg.v2c_freeing)
        e->cfg.v2c_freeing(e->cfg.ud, c);
    v2c_free(c);
}

static void reset_session(nas *e)
{
    size_t i;
    e->state = NAS_S_NONE;
    e->active = 0;
    e->start_inv[0] = '\0';
    e->pos = NULL;
    e->artcc_i = e->fac_i = -1;
    e->callsign[0] = '\0';
    e->have_atc_sent = 0;
    e->ntx = e->nrx = 0;
    crypto_wipe_mem(e->info, sizeof e->info);
    e->stars.next_scan = 0;
    e->stars.consol_sent = 0;
    e->stars.nauto = 0;
    nas_eram_reset(e);
    nas_tower_reset(e);
    nas_frec_reset(e);
    e->self = 0;
    lnk_alias_free(&e->al);
    lnk_alias_init(&e->al, 60000u, 600000u);
    for (i = 0; i < NAS_MAX_WAIT; i++)
        if (e->w[i].kind == W_CODE || e->w[i].kind == W_TEXT)
            wait_done(e, &e->w[i], "The session ended.");
    e->owner = NULL;
}

static void stop_v2(nas *e)
{
    if (e->c == NULL)
        return;
    if (e->dying != NULL)
        free_v2c(e, e->dying);
    v2c_stop(e->c, nas_now(e));
    v2c_each(e->c, free_one, NULL);
    e->dying = e->c;
    e->dying_at = e->now + DYING_US;
    e->c = NULL;
}

void nas_session_end(nas *e, const char *why)
{
    if (e->c == NULL && e->state == NAS_S_NONE)
        return;
    log_info("nas: %s: session ended (%s)", e->callsign[0] ? e->callsign : "-", why);
    stop_v2(e);
    reset_session(e);
}

static void on_v2(void *ud, v2c *c, const v2c_event *ev);

static int send_atc_config(nas *e)
{
    const nas_artcc *a = cur_artcc(e);
    v2_msg m;
    nas_geo ctr;
    int range = 100, fac;
    size_t i, k;
    if (e->c == NULL || e->pos == NULL || a == NULL)
        return -1;
    nas_position_view(a, e->pos, &ctr, &range);
    v2_msg_init(&m, V2_MSG_ATC_CONFIG);
    fac = strcmp(e->role, "Observer") == 0 || !e->active ? 0 : nas_facility_code(a, e->pos, e->callsign);
    if (!fsd_facility_allowed(e->rating, fac))
        fac = 0;
    m.u.atc_config.facility = (uint8_t)fac;
    m.u.atc_config.range_nm = (uint32_t)range;
    if (fac > 0) {
        /* The primary frequency first, then the others it transmits on. */
        uint32_t list[1 + NAS_MAX_FREQS];
        size_t n = 0;
        list[n++] = e->pos->freq_hz;
        for (i = 0; i < e->ntx; i++)
            list[n++] = e->tx[i];
        for (i = 0; i < n && m.u.atc_config.nfreq < V2_MAX_FREQS; i++) {
            uint32_t khz = list[i] / 1000u;
            int dup = 0;
            if (khz == 0 || khz > V2_MAX_FREQ_KHZ)
                continue;
            for (k = 0; k < m.u.atc_config.nfreq; k++)
                dup |= m.u.atc_config.freq_khz[k] == khz;
            if (!dup)
                m.u.atc_config.freq_khz[m.u.atc_config.nfreq++] = khz;
        }
    }
    if (e->have_atc_sent && memcmp(&m.u.atc_config, &e->atc_sent, sizeof e->atc_sent) == 0)
        return 0;
    if (nas_send(e, &m) != 0)
        return -1;
    e->atc_sent = m.u.atc_config;
    e->have_atc_sent = 1;
    return 0;
}

/* The controller's position for the v2 view: where the position looks
 * from, as a controller's static state, plus the ARTCC's other visibility
 * centres for a centre position. */
static void send_own(nas *e, int with_centres)
{
    const nas_artcc *a = cur_artcc(e);
    v2_fsd_position p;
    v2_motion m;
    nas_geo ctr;
    int range;
    if (e->c == NULL || e->pos == NULL || a == NULL || !v2c_online(e->c))
        return;
    nas_position_view(a, e->pos, &ctr, &range);
    memset(&p, 0, sizeof p);
    memset(&m, 0, sizeof m);
    p.kind = V2_POS_ATC;
    p.lat_e7 = (int32_t)(ctr.lat * 1e7 + (ctr.lat < 0 ? -0.5 : 0.5));
    p.lon_e7 = (int32_t)(ctr.lon * 1e7 + (ctr.lon < 0 ? -0.5 : 0.5));
    if (v2_motion_from_fsd(&p, nas_net_ms(e), &m) == 0)
        (void)v2c_set_own(e->c, &m, nas_now(e));
    e->next_own = e->now + OWN_REFRESH_US;
    if (with_centres && a->fac[e->pos->fac].type == NAS_FAC_ARTCC) {
        size_t i;
        for (i = 1; i < a->nvis && i < 16u; i++) {
            v2_msg v;
            v2_msg_init(&v, V2_MSG_VIS_CENTER);
            v.u.vis_center.index = (uint8_t)i;
            v.u.vis_center.lat_e7 = (int32_t)(a->vis[i].lat * 1e7);
            v.u.vis_center.lon_e7 = (int32_t)(a->vis[i].lon * 1e7);
            (void)nas_send(e, &v);
        }
    }
}

int nas_session_start(nas *e, nas_conn *c, const nas_start_dto *d, slice inv, char *err, size_t cap)
{
    v2c_config cc;
    const nas_artcc *a = NULL;
    const nas_pos *p;
    size_t i;
    int fi;
    uint32_t cid = e->cfg.login_cid ? e->cfg.login_cid : c->cid;
    const char *secret = e->cfg.login_cid ? (e->cfg.login_secret ? e->cfg.login_secret : "") : c->secret;
    if (e->c != NULL || e->state != NAS_S_NONE) {
        nas_cat(err, cap, "A session is already running.", (const char *)NULL);
        return -1;
    }
    for (i = 0; i < e->nartcc; i++)
        if (strcmp(e->artcc[i].id, d->artcc) == 0)
            a = &e->artcc[i];
    if (a == NULL) {
        nas_cat(err, cap, "Unknown ARTCC ", d->artcc, ".", (const char *)NULL);
        return -1;
    }
    fi = nas_artcc_facility(a, d->facility);
    p = nas_artcc_position(a, d->position);
    if (fi < 0 || p == NULL) {
        nas_cat(err, cap, "Unknown facility or position.", (const char *)NULL);
        return -1;
    }
    if (cid == 0) {
        nas_cat(err, cap, "Not signed in.", (const char *)NULL);
        return -1;
    }
    e->artcc_i = (int)(a - e->artcc);
    e->fac_i = fi;
    e->pos = p;
    copy_str(e->role, sizeof e->role, d->role[0] ? d->role : "Controller");
    e->rating = nas_rating_of(d->rating);
    if (e->rating == 0)
        e->rating = 1;
    if (e->rating == 1)
        copy_str(e->role, sizeof e->role, "Observer");
    copy_str(e->real_name, sizeof e->real_name, e->cfg.login_name ? e->cfg.login_name : d->real_name);
    copy_str(e->info, sizeof e->info, d->info);
    if (strcmp(e->role, "Observer") == 0) {
        /* Observers keep the position's prefix: EIDW_TWR -> EIDW_OBS. */
        const char *us = strchr(p->callsign, '_');
        size_t n = us ? (size_t)(us - p->callsign) : strlen(p->callsign);
        if (n > LNK_NAME_MAX - 4u)
            n = LNK_NAME_MAX - 4u;
        memcpy(e->callsign, p->callsign, n);
        memcpy(e->callsign + n, "_OBS", 5);
    } else {
        copy_str(e->callsign, sizeof e->callsign, p->callsign);
    }
    if (!fsd_callsign_valid(slice_cstr(e->callsign))) {
        nas_cat(err, cap, "Callsign ", e->callsign, " cannot be used on this network.", (const char *)NULL);
        reset_session(e);
        return -1;
    }
    v2c_config_defaults(&cc);
    memcpy(cc.servers, e->cfg.servers, sizeof cc.servers);
    cc.nservers = e->cfg.nservers;
    cc.role = strcmp(e->role, "Observer") == 0 ? V2_ROLE_OBSERVER : V2_ROLE_ATC;
    cc.cid = cid;
    cc.secret = secret;
    cc.label = e->callsign;
    cc.real_name = e->real_name;
    cc.rating = (uint8_t)e->rating;
    cc.client_name = d->client_name[0] ? d->client_name : "openfsd-nas";
    cc.caps = V2_CAP_ATC_TRACKS | V2_CAP_FACILITY_DATA;
    cc.tp = e->cfg.tp;
    cc.random = e->cfg.random;
    cc.random_ud = e->cfg.random_ud;
    cc.on_event = on_v2;
    cc.ud = e;
    lnk_alias_free(&e->al);
    lnk_alias_init(&e->al, 60000u, 600000u);
    lnk_alias_set_own(&e->al, e->callsign, 0);
    e->c = v2c_new(&cc, nas_now(e));
    if (e->c == NULL) {
        nas_cat(err, cap, "Out of memory.", (const char *)NULL);
        reset_session(e);
        return -1;
    }
    if (e->cfg.v2c_created)
        e->cfg.v2c_created(e->cfg.ud, e->c);
    if (v2c_start(e->c, nas_now(e)) != 0) {
        free_v2c(e, e->c);
        e->c = NULL;
        nas_cat(err, cap, "No server to connect to.", (const char *)NULL);
        reset_session(e);
        return -1;
    }
    e->owner = c;
    e->state = NAS_S_LOGIN;
    copy_slice(e->start_inv, sizeof e->start_inv, inv);
    log_info("nas: %s: logging in (position %s)", e->callsign, p->id);
    return 0;
}

void nas_session_activate(nas *e, int on)
{
    e->active = on;
    (void)send_atc_config(e);
    push_open_change(e, NULL, 1, NULL);
    session_changed(e);
}

void nas_session_frequencies(nas *e) { (void)send_atc_config(e); }

void nas_session_position(nas *e, const nas_pos *p)
{
    e->pos = p;
    e->fac_i = p->fac;
    (void)send_atc_config(e);
    send_own(e, 1);
    push_open_change(e, NULL, 1, NULL);
    session_changed(e);
}

static void online(nas *e, const v2c_event *ev)
{
    nas_conn *c = e->owner;
    const nas_artcc *a = cur_artcc(e);
    buf *b;
    nas_hex64(e->session_id, ev->session);
    lnk_alias_set_own(&e->al, e->callsign, ev->session);
    e->self = ev->session;
    if (e->state == NAS_S_ONLINE) {
        /* back after a drop: the server may have lost the configuration */
        e->have_atc_sent = 0;
        (void)send_atc_config(e);
        send_own(e, 1);
        nas_frec_sync(e, 1);
        return;
    }
    e->state = NAS_S_ONLINE;
    e->st.sessions++;
    log_info("nas: %s online (session %016llx)", e->callsign, (unsigned long long)ev->session);
    (void)send_atc_config(e);
    send_own(e, 1);
    if (c != NULL && e->start_inv[0] && nas_hub_open(c->h)) {
        b = nas_hub_begin_result(c->h, slice_cstr(e->start_inv));
        nas_put_session_info(b, e->session_id, a->id, a->fac[e->fac_i].id, e->pos, e->role, e->callsign, 0);
        nas_hub_send(c->h);
    }
    e->start_inv[0] = '\0';
    nas_frec_sync(e, 1);
    session_changed(e);
}

static void on_v2(void *ud, v2c *c, const v2c_event *ev)
{
    nas *e = ud;
    if (c != e->c)
        return; /* a logged-off session on its way out */
    switch (ev->type) {
    case V2C_EV_ONLINE: online(e, ev); break;
    case V2C_EV_LOGIN_FAILED: {
        char msg[300];
        nas_conn *o = e->owner;
        e->st.logins_failed++;
        nas_cat(msg, sizeof msg, ev->text && ev->text[0] ? ev->text : "Login refused.", (const char *)NULL);
        log_info("nas: %s: login refused (%d): %s", e->callsign, ev->code, msg);
        if (o != NULL && e->start_inv[0] && nas_hub_open(o->h))
            nas_fail(o, slice_cstr(e->start_inv), "StartSession", msg);
        stop_v2(e);
        reset_session(e);
        break;
    }
    case V2C_EV_MESSAGE: on_message(e, ev->msg); break;
    case V2C_EV_BIND: on_bind(e, ev->ac); break;
    case V2C_EV_UNBIND: on_unbind(e, ev->ac); break;
    case V2C_EV_STATE: on_state(e, ev->ac); break;
    case V2C_EV_OFFLINE:
        if (ev->code)
            break; /* the core reconnects and resumes */
        if (e->owner != NULL && can_call(e->owner)) {
            buf *b = nas_call(e->owner, "HandleSessionEnded", 2);
            mp_str(b, ev->text && ev->text[0] ? ev->text : "Connection to the network lost.");
            mp_bool(b, 1);
            nas_call_send(e->owner);
        }
        if (e->owner != NULL && e->start_inv[0] && nas_hub_open(e->owner->h))
            nas_fail(e->owner, slice_cstr(e->start_inv), "StartSession", "The network cannot be reached.");
        stop_v2(e);
        reset_session(e);
        break;
    case V2C_EV_KILLED:
        if (e->owner != NULL && can_call(e->owner)) {
            buf *b = nas_call(e->owner, "HandleSessionEnded", 2);
            mp_str(b, ev->text && ev->text[0] ? ev->text : "Removed from the network.");
            mp_bool(b, 1);
            nas_call_send(e->owner);
        }
        stop_v2(e);
        reset_session(e);
        break;
    default: break;
    }
}

/* ---- out to the network ------------------------------------------------------------------- */

int nas_send(nas *e, v2_msg *m)
{
    if (e->c == NULL || e->state != NAS_S_ONLINE)
        return -1;
    return v2c_send(e->c, m);
}

int nas_send_atc_data(nas *e, uint8_t op, uint64_t target, const char *arg)
{
    return nas_send_atc_data_to(e, op, 0, target, arg);
}

int nas_send_atc_data_to(nas *e, uint8_t op, uint64_t to, uint64_t target, const char *arg)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_ATC_DATA);
    if (to != 0) {
        m.u.atc_data.to.kind = V2_DEST_SESSION;
        m.u.atc_data.to.session = to;
    } else {
        m.u.atc_data.to.kind = V2_DEST_ATC_NEARBY;
    }
    m.u.atc_data.op = op;
    m.u.atc_data.target = target;
    if (arg != NULL) {
        m.u.atc_data.argc = 1;
        m.u.atc_data.argv[0] = slice_cstr(arg);
    }
    return nas_send(e, &m);
}

int nas_send_handoff(nas *e, uint8_t op, uint64_t to, uint64_t target)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_HANDOFF);
    m.u.handoff.op = op;
    m.u.handoff.to = to;
    m.u.handoff.target = target;
    return nas_send(e, &m);
}

int nas_send_pointout(nas *e, uint64_t to, uint64_t target)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_POINTOUT);
    m.u.pointout.to = to;
    m.u.pointout.target = target;
    return nas_send(e, &m);
}

int nas_send_text(nas *e, const v2_dest *to, const char *text)
{
    v2_msg m;
    if (!v2_text_valid(slice_cstr(text)))
        return -1;
    v2_msg_init(&m, V2_MSG_TEXT);
    m.u.text.to = *to;
    m.u.text.text = slice_cstr(text);
    if (nas_send(e, &m) != 0)
        return -1;
    e->st.texts_out++;
    return 0;
}

int nas_send_private(nas *e, const char *callsign, const char *text)
{
    uint64_t session = 0;
    v2_dest d;
    nas_wait *w;
    v2_msg m;
    size_t n;
    if (e->state != NAS_S_ONLINE || !v2_text_valid(slice_cstr(text)))
        return -1;
    if (lnk_alias_session(&e->al, slice_cstr(callsign), &session) == 0 && session != v2c_session(e->c)) {
        memset(&d, 0, sizeof d);
        d.kind = V2_DEST_SESSION;
        d.session = session;
        return nas_send_text(e, &d, text);
    }
    if (!v2_label_valid(slice_cstr(callsign)))
        return -1;
    /* Not in view: find it by label, then send. */
    w = nas_wait_new(e, W_TEXT);
    if (w == NULL)
        return -1;
    n = strlen(text);
    w->msg = malloc(n + 1u);
    if (w->msg == NULL) {
        nas_wait_free(w);
        return -1;
    }
    memcpy(w->msg, text, n + 1u);
    copy_str(w->stations[0], sizeof w->stations[0], callsign);
    w->id = ++e->next_req;
    v2_msg_init(&m, V2_MSG_LABEL_SEARCH);
    m.u.search.query_id = w->id;
    m.u.search.label = slice_cstr(callsign);
    m.u.search.max = 1;
    if (nas_send(e, &m) != 0) {
        nas_wait_free(w);
        return -1;
    }
    return 0;
}

int nas_code_request(nas *e, nas_conn *c, uint64_t target, slice inv, const char *method)
{
    const nas_artcc *a = cur_artcc(e);
    int sf = a && e->pos ? nas_artcc_stars_facility(a, e->pos->fac) : -1;
    nas_wait *w;
    v2_msg m;
    size_t i;
    if (a == NULL || e->state != NAS_S_ONLINE)
        return -1;
    v2_msg_init(&m, V2_MSG_CODE_REQUEST);
    m.u.code_request.target = target;
    /* The terminal facility's banks for its positions, else the ARTCC's. */
    for (i = 0; i < a->nbank && m.u.code_request.nranges < V2_MAX_CODE_RANGES; i++)
        if ((sf >= 0 && a->bank[i].fac == sf) || (sf < 0 && a->bank[i].eram)) {
            m.u.code_request.r[m.u.code_request.nranges].first = a->bank[i].first;
            m.u.code_request.r[m.u.code_request.nranges].last = a->bank[i].last;
            m.u.code_request.nranges++;
        }
    for (i = 0; i < a->nbank && m.u.code_request.nranges == 0 && i < V2_MAX_CODE_RANGES; i++) {
        m.u.code_request.r[m.u.code_request.nranges].first = a->bank[i].first;
        m.u.code_request.r[m.u.code_request.nranges].last = a->bank[i].last;
        m.u.code_request.nranges++;
    }
    if (m.u.code_request.nranges == 0) {
        m.u.code_request.r[0].first = 00101; /* no banks in the data: a general range */
        m.u.code_request.r[0].last = 07677;
        m.u.code_request.nranges = 1;
    }
    w = nas_wait_new(e, W_CODE);
    if (w == NULL)
        return -1;
    w->id = ++e->next_req;
    w->conn = c;
    copy_slice(w->inv, sizeof w->inv, inv);
    copy_str(w->method, sizeof w->method, method);
    m.u.code_request.req_id = w->id;
    if (nas_send(e, &m) != 0) {
        nas_wait_free(w);
        return -1;
    }
    return 0;
}

int nas_amend_plan(nas *e, const nas_fp_edit *ed, char *err, size_t cap)
{
    v2c_aircraft *a = nas_find_name(e, ed->aircraft_id);
    nas_ac *x = ac_of(a);
    nas_fp_scratch s;
    char rules[5] = "";
    v2_msg m;
    if (x == NULL || a->kind != V2_ROLE_PILOT) {
        nas_cat(err, cap, "Aircraft not found.", (const char *)NULL);
        return -1;
    }
    if (x->fp != NULL) {
        v2_msg old;
        if (v2_msg_decode(slice_make((const char *)x->fp, x->fp_len), &old) == V2_MSG_OK)
            copy_slice(rules, sizeof rules, old.u.fp.plan.rules);
    }
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
    m.u.fp.op = V2_FP_AMEND;
    m.u.fp.to.kind = V2_DEST_SERVER;
    m.u.fp.subject = a->session;
    if (nas_plan_from_edit(ed, rules, &s, &m.u.fp.plan) != 0 || v2_msg_check(&m, NULL) != V2_MSG_OK) {
        nas_cat(err, cap, "Invalid flight plan.", (const char *)NULL);
        return -1;
    }
    if (nas_send(e, &m) != 0) {
        nas_cat(err, cap, "Not connected.", (const char *)NULL);
        return -1;
    }
    e->st.amendments++;
    /* The server tells every other controller; this one keeps its copy. */
    m.u.fp.from = v2c_session(e->c);
    on_plan(e, &m);
    /* A code typed into the plan is the track's assigned code. */
    if (ed->has_beacon && (!x->have_track || x->trk.beacon != ed->beacon)) {
        char code[5];
        (void)nas_dec(code, sizeof code, nas_code_decimal(ed->beacon), 4);
        (void)nas_send_atc_data(e, V2_ATC_BEACON, a->session, code);
    }
    return 0;
}

int nas_amend_altitude(nas *e, v2c_aircraft *a, const char *alt)
{
    nas_ac *x = ac_of(a);
    v2_msg m;
    nas_alt pa;
    if (x == NULL || x->fp == NULL || v2_msg_decode(slice_make((const char *)x->fp, x->fp_len), &m) != V2_MSG_OK)
        return -1;
    nas_alt_parse(alt, &pa);
    m.u.fp.op = V2_FP_AMEND;
    m.u.fp.from = 0; /* the copy came from its filer */
    m.u.fp.revision = 0;
    m.u.fp.to.kind = V2_DEST_SERVER;
    m.u.fp.subject = a->session;
    m.u.fp.plan.alt = slice_cstr(alt);
    if (pa.vfr || pa.otp)
        m.u.fp.plan.rules = slice_cstr("V");
    else if (slice_eq_cstr(m.u.fp.plan.rules, "V"))
        m.u.fp.plan.rules = slice_cstr("I");
    if (v2_msg_check(&m, NULL) != V2_MSG_OK || nas_send(e, &m) != 0)
        return -1;
    e->st.amendments++;
    m.u.fp.from = v2c_session(e->c);
    on_plan(e, &m);
    return 0;
}

/* ---- the UDP side channel ------------------------------------------------------------------ */

static void on_udp(loop *l, sock_t s, unsigned events, void *ud)
{
    nas *e = ud;
    uint8_t data[1500];
    udp_msg m;
    int k;
    (void)l;
    (void)s;
    (void)events;
    for (;;) {
        mp_reader r;
        uint32_t n, nb;
        int64_t key;
        m.buf = data;
        m.cap = sizeof data;
        m.len = 0;
        k = udp_recv_batch(&e->udp, &m, 1);
        if (k <= 0)
            return;
        mp_reader_init(&r, data, m.len);
        if (mp_read_array(&r, &n) != 0 || n != 2 || mp_read_int(&r, 0, 255, &key) != 0)
            continue;
        if (key == 1 && mp_read_array(&r, &nb) == 0 && nb >= 1) {
            /* RegisterConnection: the hub connection's id. */
            char id[64];
            size_t i;
            if (mp_read_cstr(&r, id, sizeof id) != 0)
                continue;
            for (i = 0; i < e->nconn; i++) {
                nas_conn *c = e->conn[i];
                if (strcmp(c->conn_id, id) == 0) {
                    static const uint8_t ACK[3] = {0x92, 0x02, 0x90};
                    udp_msg o;
                    if (!c->udp_ok)
                        e->st.udp_registered++;
                    c->udp_ok = 1;
                    c->udp = m.addr;
                    o.buf = (uint8_t *)(uintptr_t)ACK;
                    o.cap = o.len = sizeof ACK;
                    o.addr = m.addr;
                    o.seg = 0;
                    (void)udp_send_batch(&e->udp, &o, 1);
                    break;
                }
            }
        }
        /* KeepAlive (0) and anything else: nothing to do */
    }
}

/* ---- lifecycle ------------------------------------------------------------------------------ */

static int loopback_host(const char *listen, char *host, size_t cap, int *port)
{
    const char *colon = strrchr(listen, ':');
    size_t n;
    int p = 0;
    if (colon == NULL)
        return -1;
    n = (size_t)(colon - listen);
    if (n == 0 || n >= cap || slice_to_int(slice_cstr(colon + 1), 0, 65535, &p) != 0)
        return -1;
    memcpy(host, listen, n);
    host[n] = '\0';
    if (strncmp(host, "127.", 4) != 0)
        return -1;
    *port = p;
    return 0;
}

nas *nas_new(const nas_config *cfg, loop *l, char *err, size_t cap)
{
    nas *e = calloc(1, sizeof *e);
    http_config hc;
    int port = 0;
    char tmp[64];
    if (cap > 0)
        err[0] = '\0';
    if (e == NULL)
        return NULL;
    e->cfg = *cfg;
    e->l = l;
    e->artcc_i = e->fac_i = -1;
    lnk_alias_init(&e->al, 60000u, 600000u);
    if (loopback_host(cfg->listen ? cfg->listen : "127.0.0.1:0", e->host, sizeof e->host, &port) != 0) {
        nas_cat(err, cap, "the listener must be a loopback IPv4 address and port", (const char *)NULL);
        nas_free(e);
        return NULL;
    }
    if (cfg->data_dir != NULL) {
        size_t n = strlen(cfg->data_dir);
        e->data_dir = malloc(n + 1u);
        if (e->data_dir == NULL) {
            nas_free(e);
            return NULL;
        }
        memcpy(e->data_dir, cfg->data_dir, n + 1u);
    }
    e->cfg.data_dir = e->data_dir;
    e->cfg.artccs = NULL; /* read once below */
    {
        nas_config keep = e->cfg;
        e->cfg.artccs = cfg->artccs;
        if (load_data(e, err, cap) != 0 || load_navdata(e, err, cap) != 0) {
            nas_free(e);
            return NULL;
        }
        e->cfg = keep;
    }
    http_config_defaults(&hc);
    {
        char ps[8];
        (void)nas_dec(ps, sizeof ps, port, 0);
        nas_cat(tmp, sizeof tmp, e->host, ":", ps, (const char *)NULL);
    }
    hc.listen_addr = tmp;
    hc.max_body = 1u << 20;
    hc.handler = nas_http_handler;
    hc.ctx = e;
    hc.handler_timeout_ms = 0;
    e->http = http_start(&hc, l, &e->port);
    if (e->http == NULL) {
        nas_cat(err, cap, "cannot listen on ", tmp, (const char *)NULL);
        nas_free(e);
        return NULL;
    }
    /* Any port: the client learns it from the hub (GetServerConfiguration). */
    if (udp_open(&e->udp, e->host, 0, 0) != 0) {
        nas_cat(err, cap, "cannot open the UDP socket", (const char *)NULL);
        nas_free(e);
        return NULL;
    }
    e->udp_on = 1;
    e->udp_port = udp_local_port(&e->udp);
    if (loop_add(l, e->udp.fd, LOOP_READ, on_udp, e) != 0) {
        nas_cat(err, cap, "cannot watch the UDP socket", (const char *)NULL);
        nas_free(e);
        return NULL;
    }
    e->last_tick_ms = nas_wall_ms(e);
    log_info("nas: serving %s on http://%s:%d (UDP %d)", e->artcc[0].id, e->host, e->port, e->udp_port);
    return e;
}

void nas_free(nas *e)
{
    size_t i;
    if (e == NULL)
        return;
    if (e->c != NULL)
        nas_session_end(e, "shutting down");
    for (i = 0; i < NAS_MAX_WAIT; i++)
        if (e->w[i].kind != 0) {
            if (e->w[i].kind == W_METAR && e->w[i].r != NULL)
                http_respond(e->w[i].r, 200, "text/plain", NULL, "", 0);
            nas_wait_free(&e->w[i]);
        }
    for (i = 0; i < e->nconn; i++) {
        nas_hub_free(e->conn[i]->h);
        crypto_wipe_mem(e->conn[i], sizeof *e->conn[i]);
        free(e->conn[i]);
    }
    free_v2c(e, e->dying);
    if (e->udp_on) {
        loop_remove(e->l, e->udp.fd);
        udp_close(&e->udp);
    }
    if (e->http)
        http_stop(e->http);
    for (i = 0; i < e->nartcc; i++)
        nas_artcc_free(&e->artcc[i]);
    free(e->artcc);
    free(e->data_dir);
    nas_navdata_free(&e->nav);
    buf_free(&e->nav_bytes);
    nas_tower_free(e);
    nas_frec_reset(e);
    lnk_alias_free(&e->al);
    crypto_wipe_mem(e->tok, sizeof e->tok);
    crypto_wipe_mem(e->neg, sizeof e->neg);
    free(e);
}

int nas_http_port(const nas *e) { return e->port; }
int nas_udp_port(const nas *e) { return e->udp_port; }
v2c *nas_v2c(nas *e) { return e->c; }
int nas_online(const nas *e) { return e->state == NAS_S_ONLINE; }
const char *nas_callsign(const nas *e) { return e->callsign; }
void nas_get_stats(const nas *e, nas_stats *out) { *out = e->st; }

void nas_service(nas *e)
{
    long long now = nas_wall_ms(e);
    size_t i = 0;
    http_flush(e->http);
    if (now - e->last_tick_ms >= 1000) {
        e->last_tick_ms = now;
        http_tick(e->http);
        nas_metar_expire(e, now);
        if (e->c != NULL)
            lnk_alias_expire(&e->al, nas_net_ms(e));
        for (i = 0; i < NAS_MAX_WAIT; i++)
            if ((e->w[i].kind == W_CODE || e->w[i].kind == W_TEXT) && now > e->w[i].deadline_ms)
                wait_done(e, &e->w[i], "The network did not answer.");
    }
    for (i = 0; i < e->nconn; i++)
        nas_hub_tick(e->conn[i]->h, now);
    for (i = 0; i < e->nconn;) {
        nas_conn *c = e->conn[i];
        if (!nas_hub_dead(c->h)) {
            i++;
            continue;
        }
        if (e->owner == c)
            nas_session_end(e, "the client disconnected");
        {
            size_t k;
            for (k = 0; k < NAS_MAX_WAIT; k++)
                if (e->w[k].conn == c)
                    e->w[k].conn = NULL;
        }
        nas_hub_free(c->h);
        crypto_wipe_mem(c, sizeof *c);
        free(c);
        e->conn[i] = e->conn[--e->nconn];
    }
}

uint64_t nas_poll(nas *e, uint64_t now)
{
    uint64_t next = UINT64_MAX, t;
    e->now = now;
    if (e->dying != NULL) {
        if (now >= e->dying_at) {
            free_v2c(e, e->dying);
            e->dying = NULL;
        } else {
            t = v2c_poll(e->dying, now);
            next = t < e->dying_at ? t : e->dying_at;
        }
    }
    if (e->c != NULL) {
        if (e->state == NAS_S_ONLINE && now >= e->next_own)
            send_own(e, 0);
        if (e->c != NULL) {
            t = v2c_poll(e->c, now);
            if (t < next)
                next = t;
            if (e->state == NAS_S_ONLINE && e->next_own < next)
                next = e->next_own;
            if (e->state == NAS_S_ONLINE) {
                size_t i;
                if ((t = nas_frec_poll(e, now)) < next)
                    next = t;
                for (i = 0; VIEWS[i] != NULL; i++)
                    if (VIEWS[i]->poll && (t = VIEWS[i]->poll(e, now)) < next)
                        next = t;
            }
        }
    }
    return next;
}
