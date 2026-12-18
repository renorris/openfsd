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
#include "crypto/crypto.h"
#include "atc/demo.h"
#include "net/fs.h"
#include "proto/fsd.h"
#include "transport/driver.h"
#include "v2/fsdmap.h"
#include "v2/fsdmotion.h"

/* A callsign whose session left is free again at once: the displays key
 * targets by track id, so a pilot who reconnects (a new session) shows
 * under its own callsign beside its coasting track, and re-correlates
 * with it. */
#define ALIAS_HOLD_MS 0u
#define DYING_US 2000000ull        /* a logged-off v2 session is kept this long to send LOGOFF */
#define OWN_REFRESH_US 1000000ull  /* the position goes through the sender filter this often */
#define MAX_FILE (64u << 20)

/* The display modules (nas_view_hooks, internal.h). */
static const nas_view_hooks *const VIEWS[] = {&nas_shared_view, &nas_stars_view, &nas_eram_view, &nas_tower_view,
                                              &nas_strips_view, NULL};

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

int nas_read_file(const char *path, buf *out)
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
            char id[NAS_ID_MAX + 1], path[1024], rel[64];
            size_t k = 0;
            while (*s == ',' || *s == ' ')
                s++;
            while (*s && *s != ',' && *s != ' ' && k < NAS_ID_MAX)
                id[k++] = *s++;
            id[k] = '\0';
            if (k == 0)
                break;
            nas_cat(rel, sizeof rel, "ARTCCs/", id, ".json", (const char *)NULL);
            if (!nas_sync_has(e, rel))
                continue;
            nas_cat(path, sizeof path, e->data_dir, "/", rel, (const char *)NULL);
            buf_reset(&b);
            if (nas_read_file(path, &b) != 0) {
                nas_cat(err, cap, "cannot read ", path, (const char *)NULL);
                rc = -1;
            } else {
                long long mt = 0;
                rc = add_artcc(e, b.p, b.len, err, cap);
                if (rc == 0 && ((mt = nas_sync_time(e, rel)) > 0 || fs_mtime(path, &mt) == 0))
                    e->artcc[e->nartcc - 1u].doc_mtime = mt;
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
    if (e->data_dir != NULL && nas_sync_has(e, "NavData.dat")) {
        nas_cat(path, sizeof path, e->data_dir, "/NavData.dat", (const char *)NULL);
        if (nas_read_file(path, &e->nav_bytes) == 0) {
            if (((mt = nas_sync_time(e, "NavData.dat")) > 0 || fs_mtime(path, &mt) == 0) && mt > 1577836800LL)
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

/* Aircraft types: the data directory's documents, else the built-in table. */
static int load_acdata(nas *e)
{
    static const char *const FILES[2] = {"AircraftCwt.json", "AircraftSpecs.json"};
    int i, any = 0;
    buf b;
    buf_init(&b, 64u << 20);
    for (i = 0; i < 2 && e->data_dir != NULL; i++) {
        char path[1024];
        nas_cat(path, sizeof path, e->data_dir, "/", FILES[i], (const char *)NULL);
        buf_reset(&b);
        if (!nas_sync_has(e, FILES[i]) || nas_read_file(path, &b) != 0 || b.err)
            continue;
        if ((i == 0 ? nas_acdata_load_cwt(&e->ac, b.p, b.len) : nas_acdata_load_specs(&e->ac, b.p, b.len)) != 0)
            log_warn("nas: %s: not a list of aircraft types", path);
        else
            any = 1;
    }
    buf_free(&b);
    if (any)
        return 0;
    e->ac_builtin = 1;
    return nas_acdata_builtin(&e->ac);
}

int nas_load_data(nas *e, const char *artccs, char *err, size_t cap)
{
    const char *keep = e->cfg.artccs;
    int rc;
    if (e->data_dir == NULL && e->cfg.cache_dir != NULL) {
        size_t n = strlen(e->cfg.cache_dir);
        if ((e->data_dir = malloc(n + 1u)) == NULL)
            return -1;
        memcpy(e->data_dir, e->cfg.cache_dir, n + 1u);
        e->cfg.data_dir = e->data_dir;
    }
    e->cfg.artccs = artccs;
    rc = load_data(e, err, cap) != 0 || load_navdata(e, err, cap) != 0 || load_acdata(e) != 0 ? -1 : 0;
    e->cfg.artccs = keep;
    if (rc != 0)
        nas_unload_data(e);
    return rc;
}

/* The data changed under a running engine (the server's facility data, a
 * newer copy fetched): read it again and keep the session on it, its
 * ARTCC, facility and positions found again by id. If the session's
 * position is no longer there the engine stays on the data it has until
 * the session ends (*later set), so a controller is never moved. */
int nas_reload_data(nas *e, const char *artccs, int *later, char *err, size_t cap)
{
    nas_artcc *old_a = e->artcc;
    size_t old_n = e->nartcc, i;
    nas_navdata old_nav = e->nav;
    nas_acdata old_ac = e->ac;
    buf old_bytes = e->nav_bytes;
    int old_builtin = e->ac_builtin;
    long long old_serial = e->nav_serial;
    const nas_artcc *sa = e->artcc_i >= 0 ? &old_a[e->artcc_i] : NULL;
    const nas_artcc *na = NULL;
    *later = 0;
    e->artcc = NULL;
    e->nartcc = 0;
    memset(&e->nav, 0, sizeof e->nav);
    memset(&e->ac, 0, sizeof e->ac);
    memset(&e->nav_bytes, 0, sizeof e->nav_bytes);
    e->ac_builtin = 0;
    if (nas_load_data(e, artccs, err, cap) != 0)
        goto restore;
    if (sa != NULL) {
        for (i = 0; i < e->nartcc && na == NULL; i++)
            if (strcmp(e->artcc[i].id, sa->id) == 0)
                na = &e->artcc[i];
        if (na == NULL || (e->fac_i >= 0 && nas_artcc_facility(na, sa->fac[e->fac_i].id) < 0) ||
            (e->pos != NULL && nas_artcc_position(na, e->pos->id) == NULL))
            goto keep;
        for (i = 0; i < NAS_SEC_MAX; i++)
            if (e->sec[i].pos != NULL && nas_artcc_position(na, e->sec[i].pos->id) == NULL)
                goto keep;
        if (e->fac_i >= 0)
            e->fac_i = nas_artcc_facility(na, sa->fac[e->fac_i].id);
        if (e->pos != NULL)
            e->pos = nas_artcc_position(na, e->pos->id);
        for (i = 0; i < NAS_SEC_MAX; i++)
            if (e->sec[i].pos != NULL)
                e->sec[i].pos = nas_artcc_position(na, e->sec[i].pos->id);
        e->artcc_i = (int)(na - e->artcc);
    }
    for (i = 0; i < old_n; i++)
        nas_artcc_free(&old_a[i]);
    free(old_a);
    nas_navdata_free(&old_nav);
    nas_acdata_free(&old_ac);
    buf_free(&old_bytes);
    nas_tower_forget_geometry(e);
    if (e->state == NAS_S_ONLINE && e->pos != NULL) {
        nas_session_position(e, e->pos); /* centres, range and frequencies */
        nas_pos_publish(e, 0);
        nas_pos_changed(e);
    }
    return 0;
keep:
    nas_unload_data(e);
    *later = 1;
restore:
    e->artcc = old_a;
    e->nartcc = old_n;
    e->nav = old_nav;
    e->ac = old_ac;
    e->nav_bytes = old_bytes;
    e->ac_builtin = old_builtin;
    e->nav_serial = old_serial;
    return *later ? 0 : -1;
}

void nas_unload_data(nas *e)
{
    size_t i;
    for (i = 0; i < e->nartcc; i++)
        nas_artcc_free(&e->artcc[i]);
    free(e->artcc);
    e->artcc = NULL;
    e->nartcc = 0;
    nas_navdata_free(&e->nav);
    memset(&e->nav, 0, sizeof e->nav);
    nas_acdata_free(&e->ac);
    memset(&e->ac, 0, sizeof e->ac);
    e->ac_builtin = 0;
    buf_free(&e->nav_bytes);
    memset(&e->nav_bytes, 0, sizeof e->nav_bytes);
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

/* ---- flight plans ---------------------------------------------------------------------- */

static void on_plan(nas *e, const v2_msg *m)
{
    v2c_aircraft *a = nas_plan_on_msg(e, m);
    if (a != NULL)
        EACH_VIEW(plan, e, a);
}

void nas_plan_views(nas *e, v2c_aircraft *a)
{
    if (ac_of(a) != NULL)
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
    t->beacon_by = k->beacon_by;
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
    if (old_code != t->beacon || before.beacon_by != t->beacon_by)
        nas_plan_refresh(e, a);
    EACH_VIEW(track, e, a, &before);
    /* A track owned on a secondary position and lost: off its list (after
     * the displays saw which position had it). */
    if (before.owner == e->self && t->owner != e->self && e->self != 0)
        nas_sec_took(e, NULL, a->session);
}

/* How a track shows changed without the track changing (whose position
 * owns it): the displays show it again. */
void nas_track_refresh(nas *e, v2c_aircraft *a)
{
    nas_ac *x = ac_of(a);
    nas_track same;
    if (x == NULL)
        return;
    same = x->trk;
    EACH_VIEW(track, e, a, &same);
}

typedef struct {
    nas *e;
    uint64_t s;
} owner_ctx;

static void owner_one(void *ctx, v2c_aircraft *a)
{
    owner_ctx *k = ctx;
    nas_ac *x = ac_of(a);
    uint8_t i;
    int hit;
    if (x == NULL || !x->have_track)
        return;
    hit = x->trk.owner == k->s || x->trk.handoff_to == k->s;
    for (i = 0; i < x->trk.npo && !hit; i++)
        hit = x->trk.po[i].from == k->s || x->trk.po[i].to == k->s;
    if (hit)
        nas_track_refresh(k->e, a);
}

void nas_owner_changed(nas *e, uint64_t session)
{
    owner_ctx k;
    if (e->c == NULL || session == 0)
        return;
    k.e = e;
    k.s = session;
    v2c_each(e->c, owner_one, &k);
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
        x->session = a->session;
        nas_hex64(x->id, a->session);
        x->trk.beacon = V2_CODE_NONE;
    }
    r = lnk_alias_bind(&e->al, a->session, slice_make(a->label, strlen(a->label)), a->kind, nas_net_ms(e), &name, old);
    if (r == LA_FAIL || name == NULL)
        return;
    copy_str(x->name, sizeof x->name, name);
    (void)old;
    if (a->kind == V2_ROLE_PILOT)
        nas_plan_bind(e, a);
    else
        nas_pos_changed(e);
    EACH_VIEW(bind, e, a);
}

static void on_unbind(nas *e, v2c_aircraft *a)
{
    nas_ac *x = ac_of(a);
    if (x == NULL)
        return;
    EACH_VIEW(unbind, e, a);
    if (x->name[0]) {
        if (a->kind == V2_ROLE_PILOT) {
            nas_plan_unbind(e, a);
        } else {
            e->pl.leaving = a->session;
            nas_pos_changed(e);
            e->pl.leaving = 0;
        }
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
    /* lifting off or landing may change the plan's status */
    if (x->fp != NULL && x->status[0] && x->sh.seen &&
        x->sh.airborne != (uint8_t)(a->have_state && !(a->m.flags & V2_MF_ON_GROUND)))
        nas_plan_refresh(e, a);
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
    char text[1100], signed_as[NAS_NAME_MAX + NAS_ID_MAX + 8];
    const char *from, *by;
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
        /* a controller of the network's NAS family by its radio name */
        by = nas_sender_name(e, t->from, 1, signed_as, sizeof signed_as);
        b = nas_call(c, "ReceiveRadioMessage", 1);
        nas_put_radio_message(b, by ? by : from, hz, n, text);
        nas_call_send(c);
        return;
    }
    case V2_DEST_ATC_CHAT:
    case V2_DEST_ALL_ATC:
        /* by facility and position name */
        by = nas_sender_name(e, t->from, 0, signed_as, sizeof signed_as);
        if (by != NULL)
            from = by;
        b = nas_call(c, "ReceiveAtcMessage", 1);
        break;
    case V2_DEST_SUPERVISORS: b = nas_call(c, "ReceiveWallopMessage", 1); break;
    case V2_DEST_ALL: b = nas_call(c, "ReceiveBroadcastMessage", 1); break;
    case V2_DEST_NAS: b = nas_call(c, "ReceiveVnasBroadcastMessage", 1); break;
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

/* v with `places` decimals ("-6.27010"). */
static void fixed_text(char *out, size_t cap, double v, int places)
{
    long long scale = 1, iv;
    char ip[24], fp[24];
    int i;
    for (i = 0; i < places; i++)
        scale *= 10;
    iv = (long long)(v * (double)scale + (v < 0 ? -0.5 : 0.5));
    (void)nas_dec(ip, sizeof ip, (iv < 0 ? -iv : iv) / scale, 0);
    (void)nas_dec(fp, sizeof fp, (iv < 0 ? -iv : iv) % scale, places);
    nas_cat(out, cap, iv < 0 ? "-" : "", ip, places > 0 ? "." : "", places > 0 ? fp : "", (const char *)NULL);
}

/* An ATIS station tells controllers its new letter (FSD NEWATIS and
 * NEWINFO): to the client as a "***" message from the station, which it
 * shows in its main tab as an ATIS update, for the airports of the
 * session's ARTCC. */
static void atis_notice(nas *e, const v2_query *q)
{
    const nas_artcc *a = cur_artcc(e);
    const char *from = name_of(e, q->from);
    const nas_airport *ap;
    char apt[16], text[300];
    size_t n = strlen(from), k, i, at = 0;
    if (a == NULL || q->argc == 0 || n <= 5 || strcmp(from + n - 5, "_ATIS") != 0 || !nas_can_call(e->owner))
        return;
    for (k = 0; k < n && from[k] != '_' && k < sizeof apt - 1u; k++)
        apt[k] = from[k];
    apt[k] = '\0';
    ap = nas_navdata_airport(&e->nav, apt);
    if (nas_artcc_facility(a, apt) < 0 && (ap == NULL || strcmp(ap->artcc, a->id) != 0))
        return;
    memcpy(text, "***", 4);
    at = 3;
    for (i = 0; i < q->argc; i++) {
        slice v = q->argv[i];
        while (v.n > 0 && v.p[0] == ' ')
            v = slice_drop(v, 1);
        while (v.n > 0 && v.p[v.n - 1u] == ' ')
            v.n--;
        if (v.n == 0 || at + 1u + v.n >= sizeof text)
            continue;
        text[at++] = ' ';
        memcpy(text + at, v.p, v.n);
        at += v.n;
    }
    text[at] = '\0';
    if (at == 3)
        return;
    nas_put_text_message(nas_call(e->owner, "ReceivePrivateMessage", 1), from, text);
    nas_call_send(e->owner);
}

/* Queries aimed at this controller: answered from the session (the client
 * has no other way to answer them). */
static void on_query(nas *e, const v2_query *q)
{
    v2_msg r;
    char tmp[16];
    if (q->from == 0 || e->state != NAS_S_ONLINE)
        return;
    if (q->kind == V2_Q_NEWATIS || q->kind == V2_Q_NEWINFO) {
        atis_notice(e, q);
        return;
    }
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
    } else if (q->kind == V2_Q_CAPS) {
        r.u.query.argc = 4;
        r.u.query.argv[0] = slice_cstr("VERSION=1");
        r.u.query.argv[1] = slice_cstr("ATCINFO=1");
        r.u.query.argv[2] = slice_cstr("SECPOS=1");
        r.u.query.argv[3] = slice_cstr("MODELDESC=1");
    } else if (q->kind == V2_Q_INFO) {
        /* who and where: the client, the account, the position's view */
        char inf[300], cid[16], lat[24], lon[24];
        const nas_artcc *a = cur_artcc(e);
        nas_geo ctr;
        int range = 0;
        ctr.lat = ctr.lon = 0.0;
        if (a != NULL && e->pos != NULL)
            nas_position_view(a, e->pos, &ctr, &range);
        (void)nas_dec(cid, sizeof cid, (long long)e->login_cid, 0);
        fixed_text(lat, sizeof lat, ctr.lat, 5);
        fixed_text(lon, sizeof lon, ctr.lon, 5);
        nas_cat(inf, sizeof inf, e->client_name[0] ? e->client_name : "openfsd-nas", " CID=", cid, " (",
                e->real_name, ") POS=", e->pos ? e->pos->id : "", " LT=", lat, " LO=", lon, (const char *)NULL);
        r.u.query.argc = 1;
        r.u.query.argv[0] = slice_cstr(inf);
        (void)nas_send(e, &r);
        return;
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

static void dedup_result(nas *e, const v2_label_result *res);

/* A lookup's callsign was found (session) or not (0): do what it was for. */
static void lookup_act(nas *e, nas_wait *w, uint64_t session)
{
    char msg[80];
    v2_msg m;
    if (session == 0) {
        if (w->act == L_REALNAME && w->conn != NULL && w->inv[0] && nas_hub_open(w->conn->h)) {
            mp_nil(nas_hub_begin_result(w->conn->h, slice_cstr(w->inv)));
            nas_hub_send(w->conn->h);
        } else {
            nas_cat(msg, sizeof msg, w->callsign, " is not connected.", (const char *)NULL);
            nas_server_error(e, msg);
        }
        nas_wait_free(w);
        return;
    }
    switch (w->act) {
    case L_TEXT:
        if (e->c != NULL && v2c_text_to(e->c, session, w->msg) == 0)
            e->st.texts_out++;
        break;
    case L_KILL:
        v2_msg_init(&m, V2_MSG_KILL);
        m.u.kill.target = session;
        m.u.kill.reason = slice_cstr(w->msg ? w->msg : "");
        (void)nas_send(e, &m);
        break;
    case L_ATIS:
    case L_REALNAME:
    case L_INFO:
    case L_VERSION:
        v2_msg_init(&m, V2_MSG_QUERY);
        m.u.query.to.kind = V2_DEST_SESSION;
        m.u.query.to.session = session;
        m.u.query.kind = w->act == L_ATIS ? V2_Q_ATIS : w->act == L_REALNAME ? V2_Q_REALNAME : V2_Q_INFO;
        if (w->act == L_VERSION) {
            /* the server holds what each client said it is */
            m.u.query.to.kind = V2_DEST_SERVER;
            m.u.query.to.session = 0;
            m.u.query.kind = V2_Q_VERSION;
            m.u.query.target = session;
        }
        if (nas_send(e, &m) != 0 || w->act == L_ATIS)
            break;
        /* wait for the answer */
        w->kind = W_REPLY;
        w->session = session;
        w->deadline_ms = nas_wall_ms(e) + 10000;
        return;
    default: break;
    }
    nas_wait_free(w);
}

static void on_label_result(nas *e, const v2_label_result *res)
{
    size_t i, k;
    if (e->dedup_k >= 0 && res->query_id == e->dedup_q) {
        dedup_result(e, res);
        return;
    }
    for (i = 0; i < NAS_MAX_WAIT; i++) {
        nas_wait *w = &e->w[i];
        uint64_t s = 0;
        if (w->kind != W_LOOKUP || w->id != res->query_id)
            continue;
        for (k = 0; k < res->count && s == 0; k++)
            if (res->c[k].session != e->self) {
                s = res->c[k].session;
                (void)lnk_alias_learn(&e->al, s, res->c[k].label, res->c[k].kind, nas_net_ms(e));
            }
        lookup_act(e, w, s);
        return;
    }
}

int nas_lookup(nas *e, nas_conn *c, slice inv, const char *method, const char *callsign, int act, const char *text)
{
    uint64_t session = 0;
    nas_wait *w;
    v2_msg m;
    if (e->state != NAS_S_ONLINE || !v2_label_valid(slice_cstr(callsign)))
        return -1;
    w = nas_wait_new(e, W_LOOKUP);
    if (w == NULL)
        return -1;
    w->act = act;
    w->conn = c;
    copy_slice(w->inv, sizeof w->inv, inv);
    copy_str(w->method, sizeof w->method, method ? method : "");
    copy_str(w->callsign, sizeof w->callsign, callsign);
    if (text != NULL) {
        size_t n = strlen(text);
        if ((w->msg = malloc(n + 1u)) == NULL) {
            nas_wait_free(w);
            return -1;
        }
        memcpy(w->msg, text, n + 1u);
    }
    if (lnk_alias_session(&e->al, slice_cstr(callsign), &session) == 0 && session != e->self) {
        lookup_act(e, w, session); /* in view */
        return 0;
    }
    /* Not in view: found by its callsign, network-wide. */
    w->id = ++e->next_req;
    v2_msg_init(&m, V2_MSG_LABEL_SEARCH);
    m.u.search.query_id = w->id;
    m.u.search.label = slice_cstr(callsign);
    m.u.search.max = 2;
    if (nas_send(e, &m) != 0) {
        nas_wait_free(w);
        return -1;
    }
    return 0;
}

/* The answer to a query this session made. */
static void on_reply(nas *e, const v2_query *q)
{
    size_t i;
    uint64_t about = q->kind == V2_Q_VERSION ? q->target : q->from;
    for (i = 0; i < NAS_MAX_WAIT; i++) {
        nas_wait *w = &e->w[i];
        char text[1200], arg[1025], ver[64];
        if (w->kind != W_REPLY || w->session != about ||
            (w->act == L_REALNAME) != (q->kind == V2_Q_REALNAME) || (w->act == L_INFO) != (q->kind == V2_Q_INFO) ||
            (w->act == L_VERSION) != (q->kind == V2_Q_VERSION))
            continue;
        copy_slice(arg, sizeof arg, q->argc > 0 ? q->argv[0] : slice_cstr(""));
        if (w->act == L_REALNAME) {
            if (w->conn != NULL && w->inv[0] && nas_hub_open(w->conn->h)) {
                mp_str(nas_hub_begin_result(w->conn->h, slice_cstr(w->inv)), arg[0] ? arg : NULL);
                nas_hub_send(w->conn->h);
            }
        } else if (w->act == L_INFO) {
            nas_cat(text, sizeof text, "Client information for ", w->callsign, ": ", arg, (const char *)NULL);
            nas_server_message(e, text);
        } else {
            copy_slice(ver, sizeof ver, q->argc > 1 ? q->argv[1] : slice_cstr(""));
            nas_cat(text, sizeof text, w->callsign, " is using ", arg[0] ? arg : "an unknown client",
                    ver[0] ? " " : "", ver, ".", (const char *)NULL);
            nas_server_message(e, text);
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
        nas_pos_changed(e);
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
    case V2_MSG_REPLY: on_reply(e, &m->u.query); break;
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
        nas_stars_metar(e, m->u.metar.station, text);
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
        if (m->u.error.ref_type == V2_MSG_FACILITY_DATA && m->u.error.code == V2_EC_NOT_AUTHORIZED &&
            strcmp(e->role, "Observer") == 0) {
            /* an older server: observers keep no record there (others see
             * this one only in view) */
            e->ps.no_write = 1;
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

void nas_v2c_release(nas *e, v2c *c)
{
    if (c == NULL)
        return;
    if (e->cfg.v2c_freeing)
        e->cfg.v2c_freeing(e->cfg.ud, c);
    v2c_free(c);
}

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
    nas_stars_reset(e);
    nas_eram_reset(e);
    nas_tower_reset(e);
    nas_frec_reset(e);
    nas_pos_reset(e);
    nas_plan_reset(e);
    e->link_down = 0;
    e->dedup_k = -1;
    e->self = 0;
    lnk_alias_free(&e->al);
    lnk_alias_init(&e->al, ALIAS_HOLD_MS, 600000u);
    for (i = 0; i < NAS_MAX_WAIT; i++)
        if (e->w[i].kind == W_CODE || e->w[i].kind == W_LOOKUP || e->w[i].kind == W_REPLY)
            wait_done(e, &e->w[i], "The session ended.");
    e->owner = NULL;
    nas_sync_session_ended(e); /* facility data that changed under the session */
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
    nas_pos_withdraw(e);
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
        uint32_t list[2 + NAS_SEC_MAX + NAS_MAX_FREQS];
        size_t n = 0;
        list[n++] = e->pos->freq_hz;
        if (e->old_freq_hz)
            list[n++] = e->old_freq_hz; /* the position left by a change */
        for (i = 0; i < NAS_SEC_MAX; i++)
            if (e->sec[i].pos != NULL && e->sec[i].active)
                list[n++] = e->sec[i].pos->freq_hz;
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
    {
        /* "2.18.3": the version others are told is 2.18 */
        const char *v = d->client_version, *dot = strchr(v, '.');
        int maj = 0, min = 0;
        if (dot != NULL && slice_to_int(slice_make(v, (size_t)(dot - v)), 0, 65535, &maj) == 0) {
            const char *end = strchr(dot + 1, '.');
            size_t n = end ? (size_t)(end - dot - 1) : strlen(dot + 1);
            if (slice_to_int(slice_make(dot + 1, n), 0, 65535, &min) != 0)
                min = 0;
            cc.ver_major = (uint16_t)maj;
            cc.ver_minor = (uint16_t)min;
        }
    }
    cc.caps = V2_CAP_ATC_TRACKS | V2_CAP_FACILITY_DATA | V2_CAP_NAS | V2_CAP_POSITION;
    copy_str(e->client_name, sizeof e->client_name, cc.client_name);
    e->login_cid = cid;
    copy_str(e->base_callsign, sizeof e->base_callsign, e->callsign);
    cc.tp = e->cfg.tp;
    cc.random = e->cfg.random;
    cc.random_ud = e->cfg.random_ud;
    cc.on_event = on_v2;
    cc.ud = e;
    lnk_alias_free(&e->al);
    lnk_alias_init(&e->al, ALIAS_HOLD_MS, 600000u);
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
    nas_pos_publish(e, 0);
    nas_pos_changed(e);
    session_changed(e);
}

void nas_session_frequencies(nas *e) { (void)send_atc_config(e); }

void nas_session_position(nas *e, const nas_pos *p)
{
    e->pos = p;
    e->fac_i = p->fac;
    (void)send_atc_config(e);
    send_own(e, 1);
    session_changed(e);
}

static void link_state(nas *e, int up)
{
    buf *b;
    if (e->link_down == !up)
        return;
    e->link_down = !up;
    if (!can_call(e->owner))
        return;
    b = nas_call(e->owner, "HandleFsdConnectionStateChanged", 1);
    mp_bool(b, up);
    nas_call_send(e->owner);
}

/* Plans filed before login can be in the centre's working set even
 * when their aircraft never enter this display's traffic range. */
static void sync_facility(nas *e)
{
    v2_msg m;
    nas_frec_sync(e, 1);
    if (v2c_server_caps(e->c) & V2_CAP_FACILITY_DATA) {
        v2_msg_init(&m, V2_MSG_FLIGHT_PLAN_QUERY);
        m.u.fp_query.subject = 0;
        if (nas_send(e, &m) != 0)
            log_warn("nas: failed to request existing flight plans");
    }
}

/* Online under a callsign nobody else uses: tell the client. */
static void finish_online(nas *e)
{
    nas_conn *c = e->owner;
    const nas_artcc *a = cur_artcc(e);
    buf *b;
    e->dedup_k = -1;
    e->st.sessions++;
    log_info("nas: %s online (session %016llx)", e->callsign, (unsigned long long)e->self);
    (void)send_atc_config(e);
    send_own(e, 1);
    if (c != NULL && e->start_inv[0] && nas_hub_open(c->h)) {
        b = nas_hub_begin_result(c->h, slice_cstr(e->start_inv));
        nas_put_session_info(b, e->session_id, a->id, a->fac[e->fac_i].id, e->pos, e->role, e->callsign, 0);
        nas_hub_send(c->h);
    }
    e->start_inv[0] = '\0';
    sync_facility(e);
    nas_pos_publish(e, 1);
    session_changed(e);
}

#define DEDUP_US 5000000u /* a callsign check that gets no answer: go on */
#define DEDUP_MAX 9

/* Is the callsign being checked in use by another session? */
static int dedup_search(nas *e)
{
    v2_msg m;
    e->dedup_q = ++e->next_req;
    e->dedup_until = nas_now(e) + DEDUP_US;
    v2_msg_init(&m, V2_MSG_LABEL_SEARCH);
    m.u.search.query_id = e->dedup_q;
    m.u.search.label = slice_cstr(e->dedup_cs);
    m.u.search.max = 2;
    return nas_send(e, &m);
}

static void dedup_take(nas *e)
{
    if (strcmp(e->dedup_cs, e->callsign) != 0) {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_LABEL_SET);
        m.u.label_set.label = slice_cstr(e->dedup_cs);
        if (nas_send(e, &m) == 0) {
            log_info("nas: %s is in use: this session is %s", e->callsign, e->dedup_cs);
            copy_str(e->callsign, sizeof e->callsign, e->dedup_cs);
            lnk_alias_set_own(&e->al, e->callsign, e->self);
        }
    }
    finish_online(e);
}

static void dedup_result(nas *e, const v2_label_result *res)
{
    uint8_t i;
    int taken = 0;
    for (i = 0; i < res->count; i++)
        taken |= res->c[i].session != e->self;
    if (!taken) {
        dedup_take(e);
        return;
    }
    /* BOS_CTR is taken: BOS_1_CTR, BOS_2_CTR ... */
    while (++e->dedup_k <= DEDUP_MAX) {
        if (nas_callsign_alt(e->base_callsign, e->dedup_k, e->dedup_cs, sizeof e->dedup_cs) == 0 &&
            fsd_callsign_valid(slice_cstr(e->dedup_cs)) && dedup_search(e) == 0)
            return;
    }
    {
        nas_conn *o = e->owner;
        log_info("nas: %s: every alternative callsign is in use", e->base_callsign);
        if (o != NULL && e->start_inv[0] && nas_hub_open(o->h))
            nas_fail(o, slice_cstr(e->start_inv), "StartSession", "Every callsign of this position is in use.");
        nas_session_end(e, "callsign in use");
    }
}

static void online(nas *e, const v2c_event *ev)
{
    nas_hex64(e->session_id, ev->session);
    lnk_alias_set_own(&e->al, e->callsign, ev->session);
    e->self = ev->session;
    if (e->state == NAS_S_ONLINE) {
        /* back after a drop: the server may have lost the configuration */
        e->have_atc_sent = 0;
        if (e->dedup_k >= 0) {
            (void)dedup_search(e);
            return;
        }
        (void)send_atc_config(e);
        send_own(e, 1);
        sync_facility(e);
        nas_pos_publish(e, 1);
        link_state(e, 1);
        return;
    }
    e->state = NAS_S_ONLINE;
    /* The callsign must be the session's alone: check it first. */
    e->dedup_k = 0;
    copy_str(e->dedup_cs, sizeof e->dedup_cs, e->callsign);
    if (dedup_search(e) != 0)
        finish_online(e);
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
    case V2C_EV_UNBIND:
        e->unbind_why = ev->code;
        on_unbind(e, ev->ac);
        e->unbind_why = 0;
        break;
    case V2C_EV_STATE: on_state(e, ev->ac); break;
    case V2C_EV_FAILOVER:
        if (e->state == NAS_S_ONLINE && e->dedup_k < 0)
            link_state(e, 0);
        break;
    case V2C_EV_OFFLINE:
        if (ev->code) {
            link_state(e, 0); /* the core reconnects and resumes */
            break;
        }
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
    if (e->state != NAS_S_ONLINE || !v2_text_valid(slice_cstr(text)))
        return -1;
    return nas_lookup(e, NULL, slice_cstr(""), NULL, callsign, L_TEXT, text);
}

/* A bank's codes as request ranges; discrete only: no code ending in 00. */
void nas_bank_ranges(v2_code_request *q, uint16_t first, uint16_t last, int discrete)
{
    nas_code_range r[V2_MAX_CODE_RANGES];
    size_t n = nas_code_bank_ranges(r, 0, V2_MAX_CODE_RANGES, first, last, discrete), i;
    for (i = 0; i < n && q->nranges < V2_MAX_CODE_RANGES; i++) {
        q->r[q->nranges].first = r[i].first;
        q->r[q->nranges].last = r[i].last;
        q->nranges++;
    }
}

static int same_apt(void *ud, const char *x, const char *y) { return nas_same_airport(ud, x, y); }

/* The code banks a request draws from: a
 * terminal position's own facility's banks that fit the flight (type by its
 * rules, subset by the position's TCP; discrete codes only); else the
 * ARTCC's, internal when the flight stays in the ARTCC and external when it
 * leaves, primary before secondary before tertiary. */
static void code_banks(nas *e, const nas_artcc *a, uint64_t target, v2_code_request *q)
{
    v2c_aircraft *ac = e->c != NULL ? v2c_find_session(e->c, target) : NULL;
    const nas_ac *x = ac != NULL ? (const nas_ac *)ac->user : NULL;
    int sf = e->pos != NULL ? nas_artcc_stars_facility(a, e->pos->fac) : -1, vfr = 0;
    const nas_tcp *tcp = e->pos != NULL && e->pos->has_stars ? nas_artcc_tcp(a, e->pos->tcp) : NULL;
    char dest[16] = "";
    size_t i;
    if (x != NULL && x->fp != NULL) {
        v2_msg m;
        if (v2_msg_decode(slice_make((const char *)x->fp, x->fp_len), &m) == V2_MSG_OK) {
            vfr = m.u.fp.plan.rules.n > 0 && (m.u.fp.plan.rules.p[0] == 'V' || m.u.fp.plan.rules.p[0] == 'v');
            copy_slice(dest, sizeof dest, m.u.fp.plan.dest);
        }
    }
    if (sf >= 0 && e->pos->has_stars)
        for (i = 0; i < a->nbank; i++) {
            const nas_bank *b = &a->bank[i];
            if (b->eram || b->fac != sf || (b->type == NAS_BANK_IFR && vfr) || (b->type == NAS_BANK_VFR && !vfr) ||
                (b->subset >= 0 && (tcp == NULL || tcp->subset != b->subset)))
                continue;
            nas_bank_ranges(q, b->first, b->last, 1);
        }
    if (q->nranges > 0)
        return;
    {
        nas_code_range r[V2_MAX_CODE_RANGES];
        size_t n = nas_artcc_code_ranges(a, nas_artcc_internal_dest(a, dest, same_apt, e), r, V2_MAX_CODE_RANGES);
        for (i = 0; i < n; i++) {
            q->r[i].first = r[i].first;
            q->r[i].last = r[i].last;
        }
        q->nranges = (uint8_t)n;
    }
}

int nas_code_request(nas *e, nas_conn *c, uint64_t target, slice inv, const char *method)
{
    const nas_artcc *a = cur_artcc(e);
    nas_wait *w;
    v2_msg m;
    if (a == NULL || e->state != NAS_S_ONLINE)
        return -1;
    v2_msg_init(&m, V2_MSG_CODE_REQUEST);
    m.u.code_request.target = target;
    code_banks(e, a, target, &m.u.code_request);
    if (m.u.code_request.nranges == 0) {
        m.u.code_request.r[0].first = 00101; /* no bank for it in the data: a general range */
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
    const nas_plan *kp = NULL;
    const uint8_t *old_msg = NULL;
    size_t old_len = 0;
    uint64_t subject = 0;
    nas_fp_scratch s;
    char rules[5] = "";
    v2_msg m;
    if (x != NULL && a->kind != V2_ROLE_PILOT) {
        nas_cat(err, cap, "That callsign is a controller.", (const char *)NULL);
        return -1;
    }
    if (x != NULL) {
        subject = a->session;
        old_msg = x->fp;
        old_len = x->fp_len;
    } else if ((kp = nas_plan_by_label(e, ed->aircraft_id)) != NULL) {
        /* out of view, or not connected: the plan the network has for it */
        subject = kp->subject;
        old_msg = kp->msg;
        old_len = kp->len;
    } else if (!v2_label_valid(slice_cstr(ed->aircraft_id))) {
        nas_cat(err, cap, "Invalid aircraft id.", (const char *)NULL);
        return -1;
    }
    if (old_msg != NULL) {
        v2_msg old;
        if (v2_msg_decode(slice_make((const char *)old_msg, old_len), &old) == V2_MSG_OK)
            copy_slice(rules, sizeof rules, old.u.fp.plan.rules);
    }
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
    m.u.fp.op = V2_FP_AMEND;
    m.u.fp.to.kind = V2_DEST_SERVER;
    m.u.fp.subject = subject;
    /* By callsign when the network has no plan for it: kept until that
     * aircraft connects, and attached to it then. */
    m.u.fp.label = slice_cstr(ed->aircraft_id);
    if (nas_plan_from_edit(ed, rules, &s, &m.u.fp.plan) != 0 || v2_msg_check(&m, NULL) != V2_MSG_OK) {
        nas_cat(err, cap, "Invalid flight plan.", (const char *)NULL);
        return -1;
    }
    if (nas_send(e, &m) != 0) {
        nas_cat(err, cap, "Not connected.", (const char *)NULL);
        return -1;
    }
    e->st.amendments++;
    if (subject == 0)
        return 0; /* the server tells every controller (this one too) */
    /* The server tells every other controller; this one keeps its copy. */
    m.u.fp.from = v2c_session(e->c);
    on_plan(e, &m);
    /* A code typed into the plan is the track's assigned code. */
    if (ed->has_beacon && x != NULL && (!x->have_track || x->trk.beacon != ed->beacon)) {
        char code[5];
        (void)nas_dec(code, sizeof code, nas_code_decimal(ed->beacon), 4);
        (void)nas_send_atc_data(e, V2_ATC_BEACON, a->session, code);
    }
    return 0;
}

int nas_plan_patch(nas *e, const char *label, const nas_plan_fields *pp)
{
    v2c_aircraft *a = nas_find_name(e, label);
    nas_ac *x = ac_of(a);
    const nas_plan *kp = NULL;
    const uint8_t *old_msg = NULL;
    size_t old_len = 0;
    uint64_t subject = 0;
    v2_msg m;
    if (x != NULL && a->kind != V2_ROLE_PILOT)
        return -1;
    if (x != NULL) {
        subject = a->session;
        old_msg = x->fp;
        old_len = x->fp_len;
    } else if ((kp = nas_plan_by_label(e, label)) != NULL) {
        subject = kp->subject;
        old_msg = kp->msg;
        old_len = kp->len;
    }
    if (old_msg != NULL) {
        if (v2_msg_decode(slice_make((const char *)old_msg, old_len), &m) != V2_MSG_OK)
            return -1;
    } else {
        if (!pp->create || !v2_label_valid(slice_cstr(label)))
            return -1;
        v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
        m.u.fp.plan.rules = slice_cstr("V");
    }
    m.u.fp.op = V2_FP_AMEND;
    m.u.fp.from = 0;
    m.u.fp.revision = 0;
    m.u.fp.to.kind = V2_DEST_SERVER;
    m.u.fp.subject = subject;
    m.u.fp.label = slice_cstr(x != NULL ? a->label : label);
    if (pp->alt)
        m.u.fp.plan.alt = slice_cstr(pp->alt);
    if (pp->aircraft)
        m.u.fp.plan.aircraft = slice_cstr(pp->aircraft);
    if (pp->rules)
        m.u.fp.plan.rules = slice_cstr(pp->rules);
    if (pp->dep)
        m.u.fp.plan.dep = slice_cstr(pp->dep);
    if (pp->dest)
        m.u.fp.plan.dest = slice_cstr(pp->dest);
    if (pp->route)
        m.u.fp.plan.route = slice_cstr(pp->route);
    if (pp->tas)
        m.u.fp.plan.tas = slice_cstr(pp->tas);
    if (pp->remarks)
        m.u.fp.plan.remarks = slice_cstr(pp->remarks);
    if (v2_msg_check(&m, NULL) != V2_MSG_OK || nas_send(e, &m) != 0)
        return -1;
    e->st.amendments++;
    if (subject == 0)
        return 0; /* the server tells every controller (this one too) */
    m.u.fp.from = v2c_session(e->c);
    on_plan(e, &m);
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
    m.u.fp.label = slice_cstr(a->label);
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
    {
        unsigned char key[20];
        if (crypto_random(key, sizeof key) != 0) {
            nas_cat(err, cap, "could not generate a browser key", (const char *)NULL);
            free(e);
            return NULL;
        }
        hex_encode(key, sizeof key, e->browser_key);
        crypto_wipe_mem(key, sizeof key);
    }
    e->cfg = *cfg;
    e->l = l;
    e->artcc_i = e->fac_i = -1;
    e->dedup_k = -1;
    lnk_alias_init(&e->al, ALIAS_HOLD_MS, 600000u);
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
    if (cfg->data_dir == NULL && cfg->cache_dir != NULL) {
        /* the server's facility data, copied here first */
        e->cfg.artccs = cfg->artccs;
        if (nas_sync_start(e, err, cap) != 0) {
            nas_free(e);
            return NULL;
        }
    } else if (nas_load_data(e, cfg->artccs, err, cap) != 0) {
        nas_free(e);
        return NULL;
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
    nas_stars_reset(e);
    if (loop_add(l, e->udp.fd, LOOP_READ, on_udp, e) != 0) {
        nas_cat(err, cap, "cannot watch the UDP socket", (const char *)NULL);
        nas_free(e);
        return NULL;
    }
    e->last_tick_ms = nas_wall_ms(e);
    if (e->nartcc > 0)
        log_info("nas: serving %s on http://%s:%d (UDP %d)", e->artcc[0].id, e->host, e->port, e->udp_port);
    else
        log_info("nas: on http://%s:%d (UDP %d), copying the facility data from the server", e->host, e->port,
                 e->udp_port);
    return e;
}

void nas_free(nas *e)
{
    size_t i;
    if (e == NULL)
        return;
    if (e->c != NULL)
        nas_session_end(e, "shutting down");
    nas_sync_free(e);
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
    nas_unload_data(e);
    free(e->data_dir);
    nas_tower_free(e);
    nas_frec_reset(e);
    lnk_alias_free(&e->al);
    crypto_wipe_mem(e->browser_key, sizeof e->browser_key);
    crypto_wipe_mem(e->tok, sizeof e->tok);
    crypto_wipe_mem(e->neg, sizeof e->neg);
    free(e);
}

const char *nas_browser_key(const nas *e) { return e->browser_key; }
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
            if ((e->w[i].kind == W_CODE || e->w[i].kind == W_LOOKUP || e->w[i].kind == W_REPLY) &&
                now > e->w[i].deadline_ms) {
                if (e->w[i].act == L_REALNAME && e->w[i].conn != NULL && e->w[i].inv[0] &&
                    nas_hub_open(e->w[i].conn->h)) {
                    mp_nil(nas_hub_begin_result(e->w[i].conn->h, slice_cstr(e->w[i].inv)));
                    nas_hub_send(e->w[i].conn->h);
                    nas_wait_free(&e->w[i]);
                } else {
                    wait_done(e, &e->w[i], e->w[i].kind == W_CODE ? "The network did not answer." : NULL);
                }
            }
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
    if (e->sync != NULL)
        next = nas_sync_poll(e, now);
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
        if (e->state == NAS_S_ONLINE && e->dedup_k < 0 && now >= e->next_own)
            send_own(e, 0);
        if (e->c != NULL) {
            t = v2c_poll(e->c, now);
            if (t < next)
                next = t;
            if (e->state == NAS_S_ONLINE && e->dedup_k < 0 && e->next_own < next)
                next = e->next_own;
            if (e->state == NAS_S_ONLINE && e->dedup_k >= 0) {
                if (now >= e->dedup_until)
                    dedup_take(e); /* no answer: keep what was being checked */
                else if (e->dedup_until < next)
                    next = e->dedup_until;
            }
            if (e->state == NAS_S_ONLINE && e->dedup_k < 0) {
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
