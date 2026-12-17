/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The link core (see core.h). */
#include "link/core.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/buf.h"
#include "core/log.h"
#include "crypto/crypto.h"
#include "link/alias.h"
#include "link/lmotion.h"
#include "proto/build.h"
#include "proto/fsd.h"
#include "v2/fsdmap.h"

#define IN_LIMIT (FSD_MAX_LINE * 4u)   /* as the FSD server */
#define HELD_LIMIT (256u * 1024u)      /* lines kept while logging in or reconnecting */
#define TICK_US 50000ull               /* position synthesis granularity */
#define SLOW_MS 5000u                  /* @ / #SL / #ST / % for every aircraft in view */
#define OWN_REFRESH_MS 1000u           /* the own truth goes through the filter at least this often */
#define SWEEP_MS 5000u                 /* after a resume, who was not bound again has left */
#define SEARCH_MS 5000u                /* a label search unanswered this long: $ER 007 */
#define MAX_PENDING 16
#define DYING_US 2000000ull            /* a logged-off v2 session is kept this long to send LOGOFF */
#define NM_CM 185200u

enum { F_NONE, F_IDENT, F_ADD, F_LOGIN, F_ONLINE, F_CLOSED };

typedef struct {
    uint32_t next_slow, next_fast;
    lnk_atc atc;
    uint8_t have_atc, sent_any;
    uint16_t beacon; /* assigned code from its shared track (V2_CODE_NONE: none) */
} lnk_peer;

typedef struct {
    uint32_t qid;
    uint32_t t;
    char name[LNK_NAME_MAX + 1];
    char *line;
    size_t n;
} pending;

struct lnk {
    lnk_config cfg;
    char network[300];
    char server_version[65];
    uint8_t dev_secret[64];
    int have_dev;
    char dev_name[33];
    int state;
    uint64_t now;
    /* the client */
    char challenge[17];
    char callsign[LNK_NAME_MAX + 1];
    int cid, rating, rev, sim_type, is_atc, got_ident;
    char real_name[65];
    char client_name[33];
    uint16_t client_id;
    char client_chal[65];
    vatsim_auth vauth;
    int has_vauth;
    buf in, held, out, vb;
    /* the v2 side */
    v2c *c;
    v2c *dying;
    uint64_t dying_at;
    int reconnecting;
    uint32_t sweep_at;
    int replay_at_sweep;
    int have_demand;
    int sf;
    lnk_aliases al;
    lnk_up up;
    uint32_t own_refresh;
    v2_atc_config atc_sent;
    int have_atc_sent;
    pending pend[MAX_PENDING];
    uint32_t next_qid;
    uint32_t next_expire;
    uint64_t next_tick;
    lnk_stats st;
    /* the own flight plan (encoded FLIGHT_PLAN), replayed on reattach */
    uint8_t *own_fp;
    size_t own_fp_len;
    /* resume after a restart of the link */
    lnk_resume saved;
    int have_saved;
    uint8_t pw_salt[16], pw_check[32];
    int have_check;
    /* hold: the FSD client left, the session waits for it */
    int hold;
    uint64_t hold_until;
    int hold_cid, hold_atc;
    char hold_cs[LNK_NAME_MAX + 1];
    v2_motion frozen;        /* the own aircraft, stopped where it was */
    int frozen_on;
    uint32_t frozen_next;
    int snap_next;           /* the first position after a reattach snaps (TELEPORT) */
};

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
    memcpy(dst, v.p, n);
    dst[n] = '\0';
}

void lnk_config_defaults(lnk_config *c)
{
    memset(c, 0, sizeof *c);
    c->p2p = -1;
    c->server_version = "openfsd";
}

static uint32_t net_ms(lnk *l)
{
    if (l->c)
        return v2c_network_ms(l->c, l->now);
    return (uint32_t)(l->now / 1000u);
}

/* ---- output to the FSD client ----------------------------------------------------- */

static void flush_out(lnk *l)
{
    if (l->out.len > 0 && !l->out.err && l->cfg.to_client)
        l->cfg.to_client(l->cfg.ud, l->out.p, l->out.len);
    buf_reset(&l->out);
}

static void count_lines(lnk *l, const buf *b)
{
    size_t i;
    for (i = 0; i < b->len; i++)
        l->st.lines_out += b->p[i] == '\n';
}

static void send_buf(lnk *l)
{
    count_lines(l, &l->out);
    flush_out(l);
}

static slice self_cs(lnk *l) { return l->callsign[0] ? slice_cstr(l->callsign) : slice_cstr("unknown"); }

static void send_error(lnk *l, int code, const char *param, const char *msg)
{
    buf_reset(&l->out);
    fsd_build_error(&l->out, self_cs(l), code, slice_cstr(param), slice_cstr(msg));
    l->st.errors_out++;
    send_buf(l);
}

static void free_peer(void *ctx, v2c_aircraft *a)
{
    (void)ctx;
    free(a->user);
    a->user = NULL;
}

/* v2c_free drops the view without UNBIND events: free our per-aircraft
 * state first. */
static void free_v2c(lnk *l, v2c *c)
{
    if (l->cfg.v2c_freeing)
        l->cfg.v2c_freeing(l->cfg.ud, c);
    v2c_each(c, free_peer, NULL);
    v2c_free(c);
}

static void stop_v2(lnk *l, int logoff)
{
    if (l->c == NULL)
        return;
    if (logoff) {
        v2c_stop(l->c, l->now);
        if (l->cfg.resume_save)
            l->cfg.resume_save(l->cfg.ud, NULL); /* the session ends: its token is void */
    }
    if (l->dying != NULL)
        free_v2c(l, l->dying);
    l->dying = l->c;
    l->dying_at = l->now + DYING_US;
    l->c = NULL;
}

/* The FSD side only: what a held session keeps is left alone. */
static void reset_fsd(lnk *l)
{
    size_t i;
    l->state = F_NONE;
    l->callsign[0] = '\0';
    l->cid = l->rating = l->rev = l->sim_type = l->is_atc = l->got_ident = 0;
    l->real_name[0] = l->client_name[0] = l->client_chal[0] = '\0';
    l->has_vauth = 0;
    buf_reset(&l->in);
    buf_reset(&l->held);
    for (i = 0; i < MAX_PENDING; i++) {
        free(l->pend[i].line);
        memset(&l->pend[i], 0, sizeof l->pend[i]);
    }
}

/* The v2 side: the session's view, aliases, own motion and plan. */
static void reset_v2side(lnk *l)
{
    l->hold = 0;
    l->frozen_on = 0;
    l->snap_next = 0;
    free(l->own_fp);
    l->own_fp = NULL;
    l->own_fp_len = 0;
    crypto_wipe_mem(l->pw_check, sizeof l->pw_check);
    l->have_check = 0;
    l->reconnecting = 0;
    l->replay_at_sweep = 0;
    l->sweep_at = 0;
    l->have_demand = 0;
    l->sf = 0;
    l->have_atc_sent = 0;
    lnk_alias_free(&l->al);
    lnk_alias_init(&l->al, l->cfg.alias_hold_ms ? l->cfg.alias_hold_ms : 60000u,
                   l->cfg.alias_known_ms ? l->cfg.alias_known_ms : 600000u);
    lnk_up_init(&l->up);
}

static void reset_client(lnk *l)
{
    reset_fsd(l);
    reset_v2side(l);
}

/* End the FSD connection (after what was queued for it). */
static void close_client(lnk *l, const char *why)
{
    if (l->state == F_NONE || l->state == F_CLOSED)
        return;
    flush_out(l);
    if (!l->hold)
        stop_v2(l, 1); /* (a client that fails its login leaves a held session alone) */
    l->state = F_CLOSED;
    log_info("link: %s disconnected: %s", l->callsign[0] ? l->callsign : "client", why);
    if (l->cfg.close_client)
        l->cfg.close_client(l->cfg.ud, why);
}

static void fsd_fail(lnk *l, int code, const char *msg)
{
    send_error(l, code, "", msg);
    close_client(l, msg);
}

/* ---- the resolver (aliases) --------------------------------------------------------- */

static int r_to_session(void *user, slice callsign, uint64_t *session)
{
    lnk *l = user;
    return lnk_alias_session(&l->al, callsign, session);
}

static int r_to_callsign(void *user, uint64_t session, char *out, size_t cap)
{
    lnk *l = user;
    const char *n = lnk_alias_name(&l->al, session);
    size_t k;
    if (n == NULL && session != 0) {
        n = lnk_alias_stranger(&l->al, session, net_ms(l));
        l->st.aliases++;
    }
    if (n == NULL || (k = strlen(n)) > cap)
        return -1;
    memcpy(out, n, k);
    return (int)k;
}

static void map_init(lnk *l, v2_fsdmap *m)
{
    v2_resolver r;
    r.user = l;
    r.to_session = r_to_session;
    r.to_callsign = r_to_callsign;
    r.self = l->c ? v2c_session(l->c) : 0;
    v2_fsdmap_init(m, &r, &l->vb);
}

/* ---- lifecycle -------------------------------------------------------------------- */

lnk *lnk_new(const lnk_config *cfg)
{
    lnk *l = calloc(1, sizeof *l);
    if (l == NULL)
        return NULL;
    l->cfg = *cfg;
    copy_str(l->network, sizeof l->network, cfg->network ? cfg->network : "");
    copy_str(l->server_version, sizeof l->server_version, cfg->server_version ? cfg->server_version : "openfsd");
    if (cfg->device_secret) {
        memcpy(l->dev_secret, cfg->device_secret, sizeof l->dev_secret);
        l->have_dev = 1;
    }
    copy_str(l->dev_name, sizeof l->dev_name, cfg->device_name ? cfg->device_name : "openfsd link");
    l->cfg.network = NULL;
    l->cfg.server_version = NULL;
    l->cfg.device_secret = NULL;
    l->cfg.device_name = NULL;
    if (cfg->resume != NULL) {
        l->saved = *cfg->resume;
        l->have_saved = 1;
    }
    l->cfg.resume = NULL;
    buf_init(&l->in, IN_LIMIT);
    buf_init(&l->held, HELD_LIMIT);
    buf_init(&l->out, FSD_MAX_LINE * 2u + 64u);
    buf_init(&l->vb, FSD_MAX_LINE + 64u);
    lnk_alias_init(&l->al, 60000u, 600000u);
    reset_client(l);
    return l;
}

void lnk_free(lnk *l)
{
    if (l == NULL)
        return;
    if (l->c)
        free_v2c(l, l->c);
    if (l->dying)
        free_v2c(l, l->dying);
    reset_client(l);
    lnk_alias_free(&l->al);
    buf_free(&l->in);
    buf_free(&l->held);
    buf_free(&l->out);
    buf_free(&l->vb);
    crypto_wipe_mem(l->dev_secret, sizeof l->dev_secret);
    crypto_wipe_mem(&l->saved, sizeof l->saved);
    free(l);
}

v2c *lnk_v2c(lnk *l) { return l->c; }
int lnk_client_connected(const lnk *l) { return l->state != F_NONE && l->state != F_CLOSED; }
int lnk_online(const lnk *l) { return l->state == F_ONLINE && l->c != NULL && v2c_online(l->c); }
int lnk_holding(const lnk *l) { return l->hold; }
const char *lnk_callsign(const lnk *l) { return l->callsign[0] || !l->hold ? l->callsign : l->hold_cs; }
void lnk_get_stats(const lnk *l, lnk_stats *out) { *out = l->st; }
const char *lnk_name_of(lnk *l, uint64_t session) { return lnk_alias_name(&l->al, session); }

void lnk_client_open(lnk *l, uint64_t now)
{
    unsigned char rnd[8];
    l->now = now;
    if (l->hold) {
        reset_fsd(l); /* the held session waits for this client's login */
    } else {
        if (l->c)
            stop_v2(l, 1);
        reset_client(l);
    }
    l->state = F_IDENT;
    /* $DI with a random challenge, exactly as the FSD server sends it. */
    if (l->cfg.random)
        l->cfg.random(l->cfg.random_ud, rnd, sizeof rnd);
    else if (crypto_random(rnd, sizeof rnd) != 0)
        memset(rnd, 0, sizeof rnd);
    hex_encode(rnd, sizeof rnd, l->challenge);
    l->challenge[16] = '\0';
    buf_reset(&l->out);
    fsd_build_server_ident(&l->out, slice_cstr(l->server_version), slice_make(l->challenge, 16));
    send_buf(l);
}

static void start_hold(lnk *l);

void lnk_client_close(lnk *l, uint64_t now)
{
    l->now = now;
    if (l->state == F_NONE)
        return;
    if (l->hold) {
        /* A client that came and went without logging in: the session
         * still waits for its own. */
        reset_fsd(l);
        return;
    }
    if (l->state == F_ONLINE && l->c != NULL && l->cfg.hold_ms > 0) {
        start_hold(l);
        return;
    }
    if (l->state != F_CLOSED)
        log_info("link: %s closed the connection", l->callsign[0] ? l->callsign : "client");
    stop_v2(l, 1);
    reset_client(l);
}

void lnk_logoff(lnk *l, uint64_t now)
{
    l->now = now;
    if (l->c != NULL)
        log_info("link: %s logging off", lnk_callsign(l)[0] ? lnk_callsign(l) : "client");
    stop_v2(l, 1);
    reset_client(l);
}

/* ---- the v2 session ---------------------------------------------------------------- */

static void on_v2(void *ud, v2c *c, const v2c_event *ev);

static int jwt_shaped(slice s)
{
    size_t i, dots = 0;
    for (i = 0; i < s.n; i++) {
        char ch = s.p[i];
        if (ch == '.')
            dots++;
        else if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' ||
                   ch == '_'))
            return 0;
    }
    return dots == 2;
}

static long long unix_s(lnk *l)
{
    return l->cfg.unix_s ? l->cfg.unix_s(l->cfg.ud) : (long long)time(NULL);
}

/* The current token, saved for a restart of the link (cfg.resume_save). */
static void save_resume(lnk *l)
{
    lnk_resume x;
    if (l->cfg.resume_save == NULL || l->c == NULL || !l->have_check)
        return;
    if (v2c_resume_get(l->c, l->now, unix_s(l), &x.r) != 0)
        return;
    memcpy(x.salt, l->pw_salt, sizeof x.salt);
    memcpy(x.check, l->pw_check, sizeof x.check);
    l->cfg.resume_save(l->cfg.ud, &x);
    crypto_wipe_mem(&x, sizeof x);
}

static int start_v2(lnk *l, slice secret)
{
    v2c_config cc;
    char sec[2048];
    int registered;
    v2c_config_defaults(&cc);
    memcpy(cc.servers, l->cfg.servers, sizeof cc.servers);
    cc.nservers = l->cfg.nservers;
    cc.role = l->is_atc ? V2_ROLE_ATC : V2_ROLE_PILOT;
    cc.cid = (uint32_t)l->cid;
    cc.auth = jwt_shaped(secret) ? V2_AUTH_TOKEN : V2_AUTH_PASSWORD;
    copy_slice(sec, sizeof sec, secret);
    cc.secret = sec;
    cc.label = l->callsign;
    cc.real_name = l->real_name;
    cc.rating = (uint8_t)(l->rating > 0 ? l->rating : 0);
    cc.sim_type = (uint32_t)(l->sim_type > 0 ? l->sim_type : 0);
    cc.fsd_rev = (uint32_t)l->rev;
    cc.client_name = l->client_name[0] ? l->client_name : "openfsd-link";
    /* Controllers learn the shared track of an aircraft entering view
     * (TRACK snapshots, replayed below as the FSD lines that built it). */
    cc.caps = l->is_atc ? V2_CAP_ATC_TRACKS : 0u;
    cc.tp = l->cfg.tp;
    cc.random = l->cfg.random;
    cc.random_ud = l->cfg.random_ud;
    cc.on_event = on_v2;
    cc.ud = l;
    /* Peer to peer runs in the client core (docs/p2p.md): it sends the
     * choice at every login and carries the direct links. */
    cc.p2p_mode = (uint8_t)(l->cfg.p2p > 0 ? l->cfg.p2p : V2_P2P_OFF);
    cc.p2p_group = l->cfg.p2p_group;
    registered = l->have_dev && l->cfg.dev_registered && l->cfg.dev_registered(l->cfg.ud, l->network, cc.cid);
    if (l->have_dev) {
        cc.device_secret = l->dev_secret;
        cc.device_name = l->dev_name;
        cc.device_login = registered;
        cc.device_register = !registered;
    }
    l->c = v2c_new(&cc, l->now);
    if (l->c != NULL && l->cfg.resume_save != NULL) {
        /* What the resume file keeps instead of the password: a check that
         * only the same password passes. */
        if (l->cfg.random)
            l->cfg.random(l->cfg.random_ud, l->pw_salt, sizeof l->pw_salt);
        else
            (void)crypto_random(l->pw_salt, sizeof l->pw_salt);
        lnk_resume_check(l->pw_salt, secret.p, secret.n, l->pw_check);
        l->have_check = 1;
    }
    if (l->c != NULL && l->have_saved) {
        /* The session of the previous run (the link restarted): resumed if
         * it is this account, callsign and password, and still valid. */
        uint8_t chk[32];
        int same;
        lnk_resume_check(l->saved.salt, secret.p, secret.n, chk);
        same = crypto_ct_equal(chk, l->saved.check, sizeof chk);
        crypto_wipe_mem(chk, sizeof chk);
        if (same && l->saved.r.cid == cc.cid && l->saved.r.role == cc.role && strcmp(l->saved.r.label, l->callsign) == 0 &&
            v2c_resume_set(l->c, &l->saved.r, unix_s(l)) == 0)
            log_info("link: %s: resuming the session of the previous run", l->callsign);
        crypto_wipe_mem(&l->saved, sizeof l->saved);
        l->have_saved = 0;
    }
    crypto_wipe_mem(sec, sizeof sec);
    if (l->c == NULL)
        return -1;
    if (l->cfg.v2c_created)
        l->cfg.v2c_created(l->cfg.ud, l->c);
    if (v2c_start(l->c, l->now) != 0)
        return -1;
    return 0;
}

/* ---- client lines --------------------------------------------------------------------- */

static void copy_name(char *dst, size_t cap, slice v)
{
    size_t i, n = 0;
    for (i = 0; i < v.n && n < cap - 1u; i++) {
        unsigned char c = (unsigned char)v.p[i];
        if (c >= 0x20 && c != 0x7f)
            dst[n++] = (char)c;
    }
    dst[n] = '\0';
}

static void handle_ident(lnk *l, const fsd_packet *p)
{
    uint64_t id;
    if (p->type != FSD_CLIENT_IDENT) {
        fsd_fail(l, FSD_ERR_SYNTAX, "Expected client identification");
        return;
    }
    l->got_ident = 1;
    copy_name(l->client_name, sizeof l->client_name, fsd_field(p, 3));
    if (p->nf >= 9) {
        if (slice_to_u64(fsd_field(p, 2), 16, &id) != 0 || id > 0xffffu) {
            fsd_fail(l, FSD_ERR_SYNTAX, "Error parsing client ID");
            return;
        }
        l->client_id = (uint16_t)id;
        copy_slice(l->client_chal, sizeof l->client_chal, fsd_field(p, 8));
    }
    l->state = F_ADD;
}

static int reattach_ok(lnk *l, slice token);
static void reattach(lnk *l);
static void end_hold(lnk *l);

static void handle_add(lnk *l, const fsd_packet *p)
{
    slice cs, token;
    int ok;
    if (p->type == FSD_ADD_ATC) {
        ok = p->nf == 7 && slice_to_int(fsd_field(p, 3), 1, 2147483647, &l->cid) == 0 &&
             slice_to_int(fsd_field(p, 5), -1, 12, &l->rating) == 0 &&
             slice_to_int(fsd_field(p, 6), 0, 1000, &l->rev) == 0;
        token = fsd_field(p, 4);
        if (ok)
            copy_name(l->real_name, sizeof l->real_name, fsd_field(p, 2));
        l->is_atc = 1;
    } else if (p->type == FSD_ADD_PILOT) {
        ok = p->nf == 8 && slice_to_int(fsd_field(p, 2), 1, 2147483647, &l->cid) == 0 &&
             slice_to_int(fsd_field(p, 4), -1, 12, &l->rating) == 0 &&
             slice_to_int(fsd_field(p, 5), 0, 1000, &l->rev) == 0;
        if (ok && slice_to_int(fsd_field(p, 6), 0, 1000, &l->sim_type) != 0)
            l->sim_type = 0;
        token = fsd_field(p, 3);
        if (ok)
            copy_name(l->real_name, sizeof l->real_name, fsd_rest(p, 7));
    } else {
        fsd_fail(l, FSD_ERR_SYNTAX, "Expected add packet");
        return;
    }
    if (!ok) {
        fsd_fail(l, FSD_ERR_SYNTAX, "Invalid add packet");
        return;
    }
    if (l->rev != 9 && l->rev != FSD_PROTO_REV_CLASSIC && l->rev != FSD_PROTO_REV_VATSIM2022) {
        fsd_fail(l, FSD_ERR_INVALID_PROTOCOL_REVISION, "Invalid protocol revision");
        return;
    }
    cs = fsd_source(p);
    if (!fsd_callsign_valid(cs)) {
        fsd_fail(l, FSD_ERR_CALLSIGN_INVALID, "Callsign invalid");
        return;
    }
    copy_slice(l->callsign, sizeof l->callsign, cs);
    if (l->cfg.login_cid != 0) {
        /* the launcher's account, whatever the client typed */
        l->cid = (int)l->cfg.login_cid;
        token = slice_cstr(l->cfg.login_secret ? l->cfg.login_secret : "");
        if (l->cfg.login_name != NULL && l->cfg.login_name[0])
            copy_name(l->real_name, sizeof l->real_name, slice_cstr(l->cfg.login_name));
    }
    if (l->client_chal[0]) {
        if (vatsim_auth_init(&l->vauth, l->client_id, slice_cstr(l->client_chal)) == 0)
            l->has_vauth = 1;
        else
            log_warn("link: %s uses unknown client id 0x%04x; client auth unavailable", l->callsign,
                     (unsigned)l->client_id);
    }
    if ((token.n == 0 && l->cfg.login_cid == 0) || token.n >= 2048u) {
        fsd_fail(l, FSD_ERR_INVALID_LOGON, "Invalid CID/password");
        return;
    }
    if (l->hold && reattach_ok(l, token)) {
        reattach(l);
        return;
    }
    if (l->hold) {
        log_info("link: %s: another login; the held session of %s logs off", l->callsign, l->hold_cs);
        end_hold(l);
    }
    lnk_alias_set_own(&l->al, l->callsign, 0);
    l->state = F_LOGIN;
    if (start_v2(l, token) != 0)
        fsd_fail(l, FSD_ERR_SERVER_FULL, "Server unreachable");
}

static size_t min_fields(fsd_type t)
{
    switch (t) {
    case FSD_PILOT_POSITION: return 9;
    case FSD_FAST_POSITION:
    case FSD_SLOW_POSITION: return 13;
    case FSD_STOPPED_POSITION: return 7;
    case FSD_ATC_POSITION: return 7;
    case FSD_FLIGHT_PLAN: return 17;
    case FSD_FP_AMENDMENT: return 18;
    case FSD_PRO_CONTROLLER:
    case FSD_METAR_REQUEST: return 4;
    case FSD_DELETE_ATC:
    case FSD_DELETE_PILOT: return 1;
    default: return 3;
    }
}

static int send_msg(lnk *l, v2_msg *m)
{
    if (l->c == NULL || v2c_send(l->c, m) != 0)
        return -1;
    l->st.messages_out++;
    return 0;
}

static void own_state(lnk *l, const v2_motion *truth)
{
    if (l->c == NULL)
        return;
    if (v2c_set_own(l->c, truth, l->now) == 1)
        l->st.states_sent++;
    l->own_refresh = net_ms(l) + OWN_REFRESH_MS;
}

static int atc_config_changed(const v2_atc_config *a, const v2_atc_config *b)
{
    return a->facility != b->facility || a->range_nm != b->range_nm || a->nfreq != b->nfreq ||
           memcmp(a->freq_khz, b->freq_khz, sizeof a->freq_khz) != 0;
}

static void handle_position(lnk *l, const v2_fsd_result *r)
{
    v2_motion truth;
    l->st.positions_in++;
    if (r->pos.kind == V2_POS_ATC ? !l->is_atc : l->is_atc)
        return; /* as the FSD server: controllers do not fly, pilots have no scope */
    if (lnk_up_feed(&l->up, &r->pos, net_ms(l), &truth) != 0)
        return;
    if (l->snap_next) {
        truth.flags |= V2_MF_TELEPORT; /* back from a hold: receivers snap to it */
        l->snap_next = 0;
    }
    if (r->pos.kind == V2_POS_ATC) {
        v2_msg m;
        v2_fsd_atc_config(&r->pos, 0, &m);
        if (!l->have_atc_sent || atc_config_changed(&m.u.atc_config, &l->atc_sent)) {
            if (send_msg(l, &m) == 0) {
                l->atc_sent = m.u.atc_config;
                l->have_atc_sent = 1;
            }
        }
    }
    own_state(l, &truth);
}

static void hold_line(lnk *l, slice line)
{
    buf_put_slice(&l->held, line);
    buf_puts(&l->held, "\n");
    if (l->held.err) {
        buf_reset(&l->held);
        log_warn("link: %s: too much input while offline; dropped", l->callsign);
    }
}

static void search_label(lnk *l, slice name, slice line)
{
    size_t i;
    pending *p = NULL;
    v2_msg m;
    for (i = 0; i < MAX_PENDING; i++)
        if (l->pend[i].line == NULL) {
            p = &l->pend[i];
            break;
        }
    if (p == NULL || name.n > LNK_NAME_MAX || !v2_label_valid(name)) {
        send_error(l, FSD_ERR_NO_SUCH_CALLSIGN, "", "No such callsign");
        return;
    }
    p->line = malloc(line.n ? line.n : 1u);
    if (p->line == NULL)
        return;
    memcpy(p->line, line.p, line.n);
    p->n = line.n;
    p->qid = ++l->next_qid;
    p->t = net_ms(l);
    copy_slice(p->name, sizeof p->name, name);
    v2_msg_init(&m, V2_MSG_LABEL_SEARCH);
    m.u.search.query_id = p->qid;
    m.u.search.label = name;
    m.u.search.max = 4;
    l->st.searches++;
    if (send_msg(l, &m) != 0) {
        free(p->line);
        memset(p, 0, sizeof *p);
        send_error(l, FSD_ERR_NO_SUCH_CALLSIGN, "", "No such callsign");
    }
}

static void online_line(lnk *l, slice line, int retry);

/* The own flight plan, as last filed, amended or delivered (replayed to a
 * client that reattaches to a held session). */
static void keep_own_plan(lnk *l, const v2_msg *m)
{
    buf b;
    uint8_t *copy;
    buf_init(&b, V2_MSG_MAX + 64u);
    if (v2_msg_encode(&b, m) == V2_MSG_OK && !b.err && (copy = malloc(b.len ? b.len : 1u)) != NULL) {
        memcpy(copy, b.p, b.len);
        free(l->own_fp);
        l->own_fp = copy;
        l->own_fp_len = b.len;
    }
    buf_free(&b);
}

static void translate(lnk *l, slice line, int retry)
{
    v2_fsdmap map;
    v2_fsd_result r;
    int rc;
    map_init(l, &map);
    rc = v2_fsd_to_v2(&map, line, &r);
    switch (rc) {
    case V2_FSD_MSG:
        if (r.msg.type == V2_MSG_FLIGHT_PLAN && r.msg.u.fp.op == V2_FP_FILE)
            keep_own_plan(l, &r.msg);
        if (send_msg(l, &r.msg) != 0 && l->c != NULL && !v2c_online(l->c))
            hold_line(l, line); /* reconnecting: sent once the session is back */
        break;
    case V2_FSD_POSITION: handle_position(l, &r); break;
    case V2_FSD_LOCAL: break;
    case V2_FSD_UNRESOLVED:
        if (!retry && l->c != NULL && v2c_online(l->c))
            search_label(l, r.callsign, line); /* someone out of view: ask the server */
        else
            send_error(l, FSD_ERR_NO_SUCH_CALLSIGN, "", "No such callsign");
        break;
    default:
        if (r.fsd == FSD_PILOT_POSITION || r.fsd == FSD_FAST_POSITION || r.fsd == FSD_SLOW_POSITION ||
            r.fsd == FSD_STOPPED_POSITION || r.fsd == FSD_ATC_POSITION)
            send_error(l, FSD_ERR_SYNTAX, "", "Invalid latitude/longitude");
        else
            send_error(l, FSD_ERR_SYNTAX, "", "Invalid packet");
        break;
    }
}

static void online_line(lnk *l, slice line, int retry)
{
    fsd_packet p;
    slice src, to;
    if (fsd_parse(line, &p) != 0)
        return;
    if (p.type == FSD_UNKNOWN) {
        send_error(l, FSD_ERR_SYNTAX, "", "Unknown packet type");
        return;
    }
    src = fsd_source(&p);
    if (!slice_eq_cstr(src, l->callsign)) {
        send_error(l, FSD_ERR_SOURCE_INVALID, l->callsign, "Source invalid");
        return;
    }
    if (p.nf < min_fields(p.type)) {
        send_error(l, FSD_ERR_SYNTAX, "", "Minimum field count requirement not satisfied");
        return;
    }
    switch (p.type) {
    case FSD_ADD_ATC:
    case FSD_ADD_PILOT:
    case FSD_CLIENT_IDENT: send_error(l, FSD_ERR_ALREADY_REGISTERED, "", "Already registered"); return;
    case FSD_DELETE_ATC:
    case FSD_DELETE_PILOT: close_client(l, "client logoff"); return;
    case FSD_AUTH_CHALLENGE: {
        char resp[32];
        if (!l->has_vauth) {
            send_error(l, FSD_ERR_UNAUTHORIZED_SOFTWARE, "",
                      "Cannot reply to auth challenge since no initial challenge was received");
            return;
        }
        vatsim_auth_respond(&l->vauth, fsd_field(&p, 2), resp);
        buf_reset(&l->out);
        fsd_build_auth_response(&l->out, slice_cstr(l->callsign), slice_make(resp, 32));
        send_buf(l);
        return;
    }
    case FSD_AUTH_RESPONSE:
    case FSD_SEND_FAST:
    case FSD_CHANGE_SERVER: return;
    case FSD_PING:
    case FSD_PONG:
        to = fsd_field(&p, 1);
        if (slice_eq_cstr(to, "SERVER")) {
            if (p.type == FSD_PING) {
                buf_reset(&l->out);
                fsd_build_pong(&l->out, slice_cstr(l->callsign), fsd_rest(&p, 2));
                send_buf(l);
            }
            return;
        }
        break;
    case FSD_TEXT_MESSAGE:
        to = fsd_field(&p, 1);
        if (slice_eq_cstr(to, "SERVER") || slice_eq_cstr(to, "FP"))
            return; /* as the FSD server: dropped */
        break;
    default: break;
    }
    translate(l, line, retry);
}

static void client_line(lnk *l, slice line)
{
    fsd_packet p;
    l->st.lines_in++;
    if (line.n > 0 && line.p[line.n - 1] == '\0')
        line.n--;
    if (line.n == 0)
        return;
    if (memchr(line.p, '\r', line.n) != NULL || memchr(line.p, '\0', line.n) != NULL) {
        send_error(l, FSD_ERR_SYNTAX, "", "Invalid character in packet");
        return;
    }
    switch (l->state) {
    case F_IDENT:
        if (fsd_parse(line, &p) == 0)
            handle_ident(l, &p);
        break;
    case F_ADD:
        if (fsd_parse(line, &p) == 0)
            handle_add(l, &p);
        break;
    case F_LOGIN: hold_line(l, line); break;
    case F_ONLINE:
        if (l->c != NULL && (!v2c_online(l->c) || l->replay_at_sweep)) {
            fsd_type t = fsd_type_of(line);
            /* Reconnecting: positions keep the truth current, other lines
             * wait for the session. */
            if (t == FSD_PILOT_POSITION || t == FSD_FAST_POSITION || t == FSD_SLOW_POSITION ||
                t == FSD_STOPPED_POSITION || t == FSD_ATC_POSITION || t == FSD_AUTH_CHALLENGE || t == FSD_PING ||
                t == FSD_DELETE_PILOT || t == FSD_DELETE_ATC)
                online_line(l, line, 0);
            else
                hold_line(l, line);
            break;
        }
        online_line(l, line, 0);
        break;
    default: break;
    }
}

void lnk_client_input(lnk *l, const char *p, size_t n, uint64_t now)
{
    size_t off = 0;
    l->now = now;
    if (l->state == F_NONE || l->state == F_CLOSED)
        return;
    buf_put(&l->in, p, n);
    if (l->in.err) {
        fsd_fail(l, FSD_ERR_SYNTAX, "Line too long");
        return;
    }
    for (;;) {
        slice line;
        size_t used;
        int r;
        if (l->state == F_NONE || l->state == F_CLOSED)
            return;
        r = fsd_next_line(slice_make(l->in.p + off, l->in.len - off), &line, &used);
        if (r == 0)
            break;
        if (r < 0) {
            fsd_fail(l, FSD_ERR_SYNTAX, "Line too long");
            return;
        }
        off += used;
        client_line(l, line);
    }
    if (l->state != F_NONE)
        buf_consume(&l->in, off);
}

/* Lines that waited (login, reconnect) go now, in order. */
static void replay_held(lnk *l)
{
    buf tmp = l->held;
    size_t off = 0;
    buf_init(&l->held, HELD_LIMIT);
    while (off < tmp.len && l->state == F_ONLINE) {
        const char *nl = memchr(tmp.p + off, '\n', tmp.len - off);
        size_t k = nl ? (size_t)(nl - (tmp.p + off)) : tmp.len - off;
        if (l->c != NULL && !v2c_online(l->c)) {
            /* offline again: keep the rest */
            buf_put(&l->held, tmp.p + off, tmp.len - off);
            break;
        }
        online_line(l, slice_make(tmp.p + off, k), 0);
        off += k + 1u;
    }
    buf_free(&tmp);
}

/* ---- v2 -> FSD -------------------------------------------------------------------------- */

static void render(lnk *l, const v2_msg *m)
{
    v2_fsdmap map;
    v2_msg fp;
    int rc;
    map_init(l, &map);
    buf_reset(&l->out);
    if (m->type == V2_MSG_FLIGHT_PLAN && m->u.fp.op == V2_FP_RESULT) {
        /* The FSD server answers a plan request with $FP<cs>:*A: as when
         * relaying a filed plan. */
        fp = *m;
        fp.u.fp.to.kind = V2_DEST_ALL_ATC;
        m = &fp;
    }
    rc = v2_fsd_from_v2(&map, m, &l->out);
    if (rc == 1) {
        l->st.messages_in++;
        send_buf(l);
    } else {
        buf_reset(&l->out);
        if (rc < 0)
            log_debug("link: %s has no FSD form for %s: %s", l->callsign, v2_msg_name(m->type),
                      v2_fsd_result_name(rc));
    }
}

static void announce(lnk *l, const v2c_aircraft *a, const char *name, int add)
{
    buf_reset(&l->out);
    if (add) {
        if (a->kind == V2_ROLE_PILOT)
            fsd_build_add_pilot(&l->out, slice_cstr(name), (int)a->cid, a->rating, 101, (int)a->sim_type,
                                slice_cstr(a->real_name));
        else
            fsd_build_add_atc(&l->out, slice_cstr(name), slice_cstr(a->real_name), (int)a->cid, a->rating, 100);
    } else {
        fsd_build_delete(&l->out, a->kind != V2_ROLE_PILOT, slice_cstr(name), (int)a->cid);
    }
    send_buf(l);
}

static void on_bind(lnk *l, v2c_aircraft *a)
{
    const char *name = NULL;
    char old[LNK_NAME_MAX + 1];
    lnk_peer *pe = a->user;
    int rc;
    if (a->session == v2c_session(l->c))
        return; /* ourselves (never bound by the server, but be safe) */
    if (l->sweep_at != 0 && lnk_alias_find(&l->al, a->session) == NULL) {
        /* Just back after a reconnect that was not a resume (a server
         * restart): everyone has a new session id. Someone shown before
         * under this label, not bound again yet, is the same aircraft: it
         * keeps its name and the client sees nothing. */
        size_t i;
        for (i = 0; i < l->al.n; i++) {
            lnk_alias *e = &l->al.e[i];
            if (e->state == LA_VIEW && e->session != 0 && e->kind == a->kind && strcmp(e->label, a->label) == 0 &&
                v2c_find_session(l->c, e->session) == NULL) {
                e->session = a->session;
                break;
            }
        }
    }
    rc = lnk_alias_bind(&l->al, a->session, slice_cstr(a->label), a->kind, net_ms(l), &name, old);
    if (rc == LA_FAIL) {
        log_warn("link: %s: no name for %s (%016llx)", l->callsign, a->label, (unsigned long long)a->session);
        return;
    }
    if (strcmp(name, a->label) != 0 && rc != LA_SAME)
        l->st.aliases++;
    if (pe == NULL) {
        pe = calloc(1, sizeof *pe);
        if (pe == NULL)
            return;
        a->user = pe;
        pe->next_slow = net_ms(l);
        pe->beacon = V2_CODE_NONE;
    }
    if (rc == LA_RENAMED && old[0]) {
        buf_reset(&l->out);
        fsd_build_delete(&l->out, a->kind != V2_ROLE_PILOT, slice_cstr(old), (int)a->cid);
        send_buf(l);
    }
    if (rc == LA_NEW || rc == LA_RENAMED)
        announce(l, a, name, 1);
}

static void on_unbind(lnk *l, v2c_aircraft *a)
{
    const char *name = lnk_alias_name(&l->al, a->session);
    free(a->user);
    a->user = NULL;
    if (l->reconnecting)
        return; /* the server binds everyone again after the resume; the sweep decides */
    if (name != NULL && lnk_alias_find(&l->al, a->session) != NULL &&
        lnk_alias_find(&l->al, a->session)->state == LA_VIEW) {
        announce(l, a, name, 0);
        lnk_alias_unbind(&l->al, a->session, net_ms(l));
    }
}

/* After a resume: whoever was in view and was not bound again has left. */
static void sweep(lnk *l)
{
    size_t i;
    for (i = 0; i < l->al.n; i++) {
        lnk_alias *e = &l->al.e[i];
        if (e->state != LA_VIEW || e->session == 0 || (l->c && v2c_find_session(l->c, e->session) != NULL))
            continue;
        buf_reset(&l->out);
        fsd_build_delete(&l->out, e->kind != V2_ROLE_PILOT, slice_cstr(e->name), 0);
        send_buf(l);
        e->state = LA_KNOWN;
        e->since = net_ms(l);
    }
}

static void on_label_result(lnk *l, const v2_label_result *r)
{
    size_t i;
    for (i = 0; i < MAX_PENDING; i++) {
        pending *p = &l->pend[i];
        char *line;
        size_t n;
        if (p->line == NULL || p->qid != r->query_id)
            continue;
        line = p->line;
        n = p->n;
        p->line = NULL;
        if (r->count > 0) {
            /* Nearest first: FSD has one of each callsign, so the nearest
             * one with the label is the one the client means. */
            (void)lnk_alias_learn(&l->al, r->c[0].session, r->c[0].label, r->c[0].kind, net_ms(l));
            online_line(l, slice_make(line, n), 1);
        } else {
            send_error(l, FSD_ERR_NO_SUCH_CALLSIGN, "", "No such callsign");
        }
        free(line);
        return;
    }
}

/* An aircraft entered view with a shared track (TRACK flag SNAPSHOT): the
 * client hears what built it, as FSD controllers announce it live, so it
 * shows the tag a controller already online shows. Changes later arrive as
 * the ATC_DATA, HANDOFF or POINTOUT that made them; TRACKs for changes are
 * not replayed. */
static void replay_atc(lnk *l, uint64_t from, uint8_t op, uint64_t target, const char *arg)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_ATC_DATA);
    m.u.atc_data.from = from;
    m.u.atc_data.to.kind = V2_DEST_ATC_NEARBY;
    m.u.atc_data.op = op;
    m.u.atc_data.target = target;
    if (arg != NULL) {
        m.u.atc_data.argc = 1;
        m.u.atc_data.argv[0] = slice_cstr(arg);
    }
    render(l, &m);
}

/* Decimal text of v (out has room for 11). */
static const char *dec(char *out, uint32_t v)
{
    char t[11];
    size_t n = 0, i;
    do {
        t[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v != 0);
    for (i = 0; i < n; i++)
        out[i] = t[n - 1u - i];
    out[n] = '\0';
    return out;
}

static void replay_text(lnk *l, uint64_t from, uint8_t op, uint64_t target, slice v)
{
    char tmp[260];
    if (v.n == 0)
        return;
    copy_slice(tmp, sizeof tmp, v);
    replay_atc(l, from, op, target, tmp);
}

static void on_track(lnk *l, const v2_track *k)
{
    uint64_t self = l->c ? v2c_session(l->c) : 0;
    v2c_aircraft *ac = l->c ? v2c_find_session(l->c, k->target) : NULL;
    char tmp[16];
    uint8_t i;
    v2_msg m;
    if (ac == NULL)
        return;
    if (ac->user != NULL)
        ((lnk_peer *)ac->user)->beacon = k->beacon;
    if (!(k->flags & V2_TRACK_SNAPSHOT) || l->hold)
        return;
    l->st.tracks_replayed++;
    if (k->owner != 0 && k->owner != self) {
        if (lnk_alias_name(&l->al, k->owner) == NULL && k->owner_label.n > 0)
            (void)lnk_alias_learn(&l->al, k->owner, k->owner_label, V2_ROLE_ATC, net_ms(l));
        replay_atc(l, k->owner, V2_ATC_INIT_TRACK, k->target, NULL);
        if (k->temp_alt != 0)
            replay_atc(l, k->owner, V2_ATC_TEMP_ALT, k->target, dec(tmp, k->temp_alt));
        if (k->final_alt != 0)
            replay_atc(l, k->owner, V2_ATC_FINAL_ALT, k->target, dec(tmp, k->final_alt));
        if (k->beacon <= 07777u) {
            tmp[0] = (char)('0' + (k->beacon >> 9 & 7u));
            tmp[1] = (char)('0' + (k->beacon >> 6 & 7u));
            tmp[2] = (char)('0' + (k->beacon >> 3 & 7u));
            tmp[3] = (char)('0' + (k->beacon & 7u));
            tmp[4] = '\0';
            replay_atc(l, k->owner, V2_ATC_BEACON, k->target, tmp);
        }
        replay_text(l, k->owner, V2_ATC_SCRATCHPAD, k->target, k->scratchpad);
        replay_text(l, k->owner, V2_ATC_VOICE_TYPE, k->target, k->voice);
        replay_text(l, k->owner, V2_ATC_GLOBAL_DATA, k->target, k->global_data);
        if (k->handoff_to == self && self != 0) {
            v2_msg_init(&m, V2_MSG_HANDOFF);
            m.u.handoff.op = V2_HANDOFF_REQUEST;
            m.u.handoff.from = k->owner;
            m.u.handoff.to = self;
            m.u.handoff.target = k->target;
            render(l, &m);
        }
    }
    for (i = 0; i < k->npo && i < V2_MAX_POINTOUTS; i++) {
        if (k->po[i].to != self || k->po[i].status != V2_PO_PENDING)
            continue;
        v2_msg_init(&m, V2_MSG_POINTOUT);
        m.u.pointout.from = k->po[i].from;
        m.u.pointout.to = self;
        m.u.pointout.target = k->target;
        render(l, &m);
    }
}

/* After a plan request's answer the FSD server adds the code it knows for
 * the aircraft (0 if none): so does the link, from the shared track. */
static void plan_code(lnk *l, uint64_t subject)
{
    v2c_aircraft *ac = l->c ? v2c_find_session(l->c, subject) : NULL;
    const char *cs = lnk_alias_name(&l->al, subject);
    const lnk_peer *pe = ac ? ac->user : NULL;
    char code[5] = "0";
    if (cs == NULL)
        return;
    if (pe != NULL && pe->beacon <= 07777u) {
        code[0] = (char)('0' + (pe->beacon >> 9 & 7u));
        code[1] = (char)('0' + (pe->beacon >> 6 & 7u));
        code[2] = (char)('0' + (pe->beacon >> 3 & 7u));
        code[3] = (char)('0' + (pe->beacon & 7u));
        code[4] = '\0';
    }
    buf_reset(&l->out);
    fsd_build_beacon_code(&l->out, slice_cstr("server"), self_cs(l), slice_cstr(cs), slice_cstr(code));
    send_buf(l);
}

static void on_message(lnk *l, const v2_msg *m)
{
    switch (m->type) {
    case V2_MSG_LOGIN_RESULT:
    case V2_MSG_RESUME_TOKEN:
    case V2_MSG_EDGE_LIST:
    case V2_MSG_SERVER_INFO:
    case V2_MSG_LABEL_SET:
    case V2_MSG_SECTOR_RESULT:
    case V2_MSG_P2P_PREFS:
    case V2_MSG_PEER_TICKET:
    case V2_MSG_PEER_TICKET_REVOKE:
    case V2_MSG_RENDEZVOUS: return;
    case V2_MSG_DEVICE_KEY_RESULT:
        if (m->u.device_key_result.result == V2_EC_OK && l->cfg.dev_remember)
            l->cfg.dev_remember(l->cfg.ud, l->network, (uint32_t)(l->hold ? l->hold_cid : l->cid), 1);
        else if (m->u.device_key_result.result == V2_EC_SERVER_FULL)
            log_info("link: the server keeps no more device keys for this account; logging in with the password "
                     "(changing the password on the server retires the old keys)");
        return;
    case V2_MSG_LABEL_RESULT: on_label_result(l, &m->u.result); return;
    case V2_MSG_TRACK: on_track(l, &m->u.track); return;
    case V2_MSG_CODE_RESULT: return;
    case V2_MSG_FLIGHT_PLAN:
        if (l->c != NULL && m->u.fp.subject == v2c_session(l->c) &&
            (m->u.fp.op == V2_FP_AMEND || m->u.fp.op == V2_FP_RESULT))
            keep_own_plan(l, m);
        if (l->hold)
            return;
        render(l, m);
        if (m->u.fp.op == V2_FP_RESULT && l->is_atc)
            plan_code(l, m->u.fp.subject);
        return;
    case V2_MSG_ATC_CONFIG: {
        v2c_aircraft *a = l->c ? v2c_find_session(l->c, m->u.atc_config.from) : NULL;
        lnk_peer *pe = a ? a->user : NULL;
        size_t i;
        if (pe == NULL)
            return;
        pe->atc.facility = m->u.atc_config.facility;
        pe->atc.range_nm = (uint16_t)(m->u.atc_config.range_nm > 65535u ? 65535u : m->u.atc_config.range_nm);
        pe->atc.nfreq = m->u.atc_config.nfreq;
        for (i = 0; i < V2_MAX_FREQS; i++)
            pe->atc.freq_khz[i] = m->u.atc_config.freq_khz[i];
        pe->have_atc = 1;
        return;
    }
    case V2_MSG_ERROR:
        render(l, m);
        if (m->u.error.flags & V2_ERROR_FATAL)
            close_client(l, "fatal error from the server");
        return;
    default: render(l, m); return;
    }
}

static void update_sf(lnk *l)
{
    int want;
    if (l->is_atc || l->rev < FSD_PROTO_REV_VATSIM2022 || l->c == NULL)
        return;
    /* The server's demand replaces $SF: a ceiling above 1 Hz means someone
     * within 5 nm needs this aircraft's motion closely (tiers A-C). */
    want = l->have_demand && v2c_demand(l->c)->ceiling_mhz > 1000u;
    if (want == l->sf)
        return;
    l->sf = want;
    buf_reset(&l->out);
    fsd_build_send_fast(&l->out, slice_cstr(l->callsign), want);
    send_buf(l);
}

static void on_v2_held(lnk *l, v2c *c, const v2c_event *ev);

static void on_v2(void *ud, v2c *c, const v2c_event *ev)
{
    lnk *l = ud;
    if (c != l->c)
        return; /* a logged-off session on its way out */
    if (l->hold) {
        on_v2_held(l, c, ev);
        return;
    }
    switch (ev->type) {
    case V2C_EV_ONLINE:
        lnk_alias_set_own(&l->al, l->callsign, ev->session);
        if (ev->code == V2_AUTH_DEVICE)
            l->st.device_logins++;
        else if (ev->code == V2_AUTH_PASSWORD || ev->code == V2_AUTH_TOKEN)
            l->st.password_logins++;
        if (l->state == F_LOGIN) {
            l->state = F_ONLINE;
            l->st.resumes += (unsigned long long)ev->resumed;
            log_info("link: %s %s (session %016llx)", l->callsign, ev->resumed ? "resumed" : "online",
                     (unsigned long long)ev->session);
            replay_held(l);
        } else if (l->reconnecting) {
            l->st.resumes += (unsigned long long)ev->resumed;
            l->reconnecting = 0;
            l->sweep_at = net_ms(l) + SWEEP_MS;
            log_info("link: %s %s", l->callsign, ev->resumed ? "resumed" : "logged in again");
            /* A restarted server knows the session again but not the
             * controller's frequencies, facility and range; the client keeps
             * sending the same `%`, so send them on again now. */
            if (l->have_atc_sent) {
                v2_msg m;
                v2_msg_init(&m, V2_MSG_ATC_CONFIG);
                m.u.atc_config = l->atc_sent;
                if (send_msg(l, &m) != 0)
                    l->have_atc_sent = 0; /* sent with the next `%` */
            }
            /* What the client sent meanwhile goes once the others are back
             * too (after a server restart they resume one by one, or log in
             * again with new ids and are bound again). */
            l->replay_at_sweep = 1;
        }
        break;
    case V2C_EV_LOGIN_FAILED: {
        /* v2 codes 1-17 are the FSD codes; the rest as fsdmap maps them. */
        int code = ev->code >= 1 && ev->code <= 17                                           ? ev->code
                   : ev->code == V2_EC_RATE_LIMITED || ev->code == V2_EC_UNAVAILABLE ||
                           ev->code == V2_EC_INTERNAL                                        ? FSD_ERR_SERVER_FULL
                   : ev->code == V2_EC_RESUME_EXPIRED                                        ? FSD_ERR_INVALID_LOGON
                                                                                             : FSD_ERR_SYNTAX;
        send_error(l, code, "", ev->text ? ev->text : "Login failed");
        close_client(l, "login refused");
        break;
    }
    case V2C_EV_DEVICE_REFUSED:
        log_info("link: %s: the server does not know this device key; logging in with the password", l->callsign);
        if (l->cfg.dev_remember)
            l->cfg.dev_remember(l->cfg.ud, l->network, (uint32_t)l->cid, 0);
        v2c_set_device(c, l->dev_secret, l->dev_name, 0, 1);
        break;
    case V2C_EV_MESSAGE: on_message(l, ev->msg); break;
    case V2C_EV_BIND: on_bind(l, ev->ac); break;
    case V2C_EV_UNBIND: on_unbind(l, ev->ac); break;
    case V2C_EV_STATE: {
        lnk_peer *pe = ev->ac->user;
        if (pe != NULL && !pe->sent_any)
            pe->next_slow = net_ms(l); /* show it at once */
        break;
    }
    case V2C_EV_DEMAND:
        l->have_demand = 1;
        update_sf(l);
        break;
    case V2C_EV_OFFLINE:
        if (ev->code && l->state == F_LOGIN) {
            /* Not online yet: the server was busy (login refused
             * UNAVAILABLE) or the connection dropped mid-login. The core
             * tries again after a growing delay; the FSD client keeps
             * waiting for its login answer. */
            log_info("link: %s: login not answered (%s); trying again shortly", l->callsign,
                     ev->text && ev->text[0] ? ev->text : "server busy");
        } else if (ev->code) {
            if (!l->reconnecting)
                log_info("link: %s: connection lost, reconnecting", l->callsign);
            l->reconnecting = 1;
        } else if (l->state == F_ONLINE || l->state == F_LOGIN) {
            if (l->state == F_LOGIN)
                send_error(l, FSD_ERR_SERVER_FULL, "", "Server unreachable");
            close_client(l, ev->text && ev->text[0] ? ev->text : "connection lost");
        }
        break;
    case V2C_EV_FAILOVER: l->reconnecting = 1; break;
    case V2C_EV_TOKEN: save_resume(l); break;
    case V2C_EV_PEER:
        log_info("link: peer %016llx: %s", (unsigned long long)ev->session, ev->text ? ev->text : "");
        break;
    case V2C_EV_KILLED: {
        /* The victim gets the $!! before the connection closes, as from the
         * FSD server. */
        const char *from = NULL;
        if (ev->msg != NULL && ev->msg->u.kill.from != 0)
            from = lnk_alias_name(&l->al, ev->msg->u.kill.from);
        buf_reset(&l->out);
        buf_puts(&l->out, "$!!");
        buf_puts(&l->out, from ? from : "SERVER");
        buf_puts(&l->out, ":");
        buf_puts(&l->out, l->callsign);
        if (ev->text && ev->text[0]) {
            buf_puts(&l->out, ":");
            fsd_put_text(&l->out, slice_cstr(ev->text));
        }
        buf_puts(&l->out, "\r\n");
        send_buf(l);
        close_client(l, "killed");
        break;
    }
    }
}

/* ---- hold: the FSD client left, the session waits for it ------------------------------- */

/* Stop the own aircraft where receivers show it: the client's last truth
 * carried forward to now, as a paused simulator sends it (STATIC with
 * PAUSED). Without this, receivers would extrapolate the last model for up
 * to its 5-minute horizon (docs/protocol-v2-motion.md, Time). */
static void freeze_own(lnk *l)
{
    uint32_t ms = net_ms(l);
    if (!l->frozen_on || l->c == NULL || !v2c_online(l->c))
        return;
    l->frozen.t0 = ms;
    own_state(l, &l->frozen);
    l->frozen_next = ms + OWN_REFRESH_MS; /* again until the filter had a token for it */
}

static void start_hold(lnk *l)
{
    l->hold = 1;
    l->hold_until = l->now + (uint64_t)l->cfg.hold_ms * 1000u;
    l->hold_cid = l->cid;
    l->hold_atc = l->is_atc;
    copy_str(l->hold_cs, sizeof l->hold_cs, l->callsign);
    l->st.holds++;
    log_info("link: %s: the FSD client left; holding the session for %u s", l->hold_cs,
             (unsigned)((l->cfg.hold_ms + 999u) / 1000u));
    if (!l->is_atc && l->up.have) {
        lnk_up_now(&l->up, net_ms(l), &l->frozen);
        l->frozen.flags = (uint8_t)((l->frozen.flags | V2_MF_PAUSED) & ~V2_MF_TELEPORT);
        l->frozen_on = 1;
        freeze_own(l);
    }
    reset_fsd(l);
}

/* The held session logs off (the hold ran out, another login, the server
 * ended it). */
static void end_hold(lnk *l)
{
    stop_v2(l, 1);
    reset_v2side(l);
}

static int reattach_ok(lnk *l, slice token)
{
    /* The password is compared with what the session logged in with, in
     * constant time; nothing else is kept. */
    int pw = l->c != NULL && v2c_secret_equal(l->c, token.p, token.n);
    return pw && l->cid == l->hold_cid && l->is_atc == l->hold_atc && strcmp(l->callsign, l->hold_cs) == 0;
}

static void rebind_one(void *ctx, v2c_aircraft *a)
{
    lnk *l = ctx;
    lnk_peer *pe = a->user;
    if (pe != NULL) {
        pe->next_slow = net_ms(l);
        pe->sent_any = 0;
    }
    on_bind(l, a);
}

/* The client logged in again as the held session: it sees what a fresh
 * connect shows (everyone in view, positions, its plan). */
static void reattach(lnk *l)
{
    uint32_t ms = net_ms(l);
    l->hold = 0;
    l->frozen_on = 0;
    l->state = F_ONLINE;
    l->st.reattaches++;
    log_info("link: %s: the FSD client is back; the held session continues", l->callsign);
    /* Its next position starts afresh and snaps (receivers saw it frozen). */
    lnk_up_init(&l->up);
    l->snap_next = 1;
    lnk_alias_free(&l->al);
    lnk_alias_init(&l->al, l->cfg.alias_hold_ms ? l->cfg.alias_hold_ms : 60000u,
                   l->cfg.alias_known_ms ? l->cfg.alias_known_ms : 600000u);
    lnk_alias_set_own(&l->al, l->callsign, v2c_session(l->c));
    l->sweep_at = 0;
    l->replay_at_sweep = 0;
    v2c_each(l->c, rebind_one, l);
    if (l->own_fp != NULL) {
        v2_msg m;
        if (v2_msg_decode(slice_make((const char *)l->own_fp, l->own_fp_len), &m) == V2_MSG_OK &&
            m.type == V2_MSG_FLIGHT_PLAN) {
            m.u.fp.op = V2_FP_FILE;
            m.u.fp.from = m.u.fp.subject = v2c_session(l->c);
            m.u.fp.to.kind = V2_DEST_ALL_ATC;
            render(l, &m);
        }
    }
    l->sf = 0;
    update_sf(l);
    l->own_refresh = ms;
    l->next_tick = l->now;
}

/* v2 events while held: bookkeeping only, nothing reaches a client. */
static void on_v2_held(lnk *l, v2c *c, const v2c_event *ev)
{
    switch (ev->type) {
    case V2C_EV_ONLINE:
        if (l->reconnecting) {
            l->st.resumes += (unsigned long long)ev->resumed;
            l->reconnecting = 0;
        }
        freeze_own(l);
        break;
    case V2C_EV_OFFLINE:
        if (ev->code) {
            l->reconnecting = 1;
            break;
        }
        log_info("link: %s: the held session ended: %s", l->hold_cs, ev->text && ev->text[0] ? ev->text : "closed");
        end_hold(l);
        break;
    case V2C_EV_LOGIN_FAILED:
    case V2C_EV_KILLED:
        log_info("link: %s: the held session ended (%s)", l->hold_cs,
                 ev->type == V2C_EV_KILLED ? "killed" : "login refused");
        end_hold(l);
        break;
    case V2C_EV_FAILOVER: l->reconnecting = 1; break;
    case V2C_EV_TOKEN: save_resume(l); break;
    case V2C_EV_DEMAND: l->have_demand = 1; break;
    case V2C_EV_DEVICE_REFUSED:
        if (l->cfg.dev_remember)
            l->cfg.dev_remember(l->cfg.ud, l->network, (uint32_t)l->hold_cid, 0);
        v2c_set_device(c, l->dev_secret, l->dev_name, 0, 1);
        break;
    case V2C_EV_BIND:
        if (ev->ac->user == NULL)
            ev->ac->user = calloc(1, sizeof(lnk_peer));
        break;
    case V2C_EV_UNBIND:
        free(ev->ac->user);
        ev->ac->user = NULL;
        break;
    case V2C_EV_MESSAGE:
        switch (ev->msg->type) {
        case V2_MSG_FLIGHT_PLAN:
        case V2_MSG_ATC_CONFIG:
        case V2_MSG_DEVICE_KEY_RESULT: on_message(l, ev->msg); break;
        case V2_MSG_ERROR:
            if (ev->msg->u.error.flags & V2_ERROR_FATAL) {
                log_info("link: %s: the held session ended: fatal error from the server", l->hold_cs);
                end_hold(l);
            }
            break;
        default: break; /* nobody to show it to */
        }
        break;
    default: break;
    }
}

/* ---- positions to the client ---------------------------------------------------------- */

typedef struct {
    lnk *l;
    uint32_t now;
    v2_pose own;
    int have_own;
} synth_ctx;

/* ^ interval by distance (the FSD server's default tiers); 0 = none. */
static uint32_t fast_interval(uint32_t dist_cm)
{
    if (dist_cm <= 2u * NM_CM)
        return 200u;
    if (dist_cm <= 5u * NM_CM)
        return 400u;
    if (dist_cm <= 15u * NM_CM)
        return 1200u;
    return 0;
}

static void emit_pos(lnk *l, const v2c_aircraft *a, const char *name, int kind, uint32_t now, const lnk_atc *atc)
{
    buf_reset(&l->out);
    if (lnk_down_line(&l->out, slice_cstr(name), &a->m, now, kind, a->rating, atc) == 0) {
        l->st.positions_out++;
        send_buf(l);
    }
    buf_reset(&l->out);
}

static void synth_one(void *vctx, v2c_aircraft *a)
{
    synth_ctx *x = vctx;
    lnk *l = x->l;
    lnk_peer *pe = a->user;
    const char *name;
    int velocity = l->rev >= FSD_PROTO_REV_VATSIM2022;
    if (pe == NULL || !a->have_state || (name = lnk_alias_name(&l->al, a->session)) == NULL)
        return;
    if (a->kind != V2_ROLE_PILOT) {
        if (v2_time_diff(x->now, pe->next_slow) >= 0) {
            emit_pos(l, a, name, V2_POS_ATC, x->now, pe->have_atc ? &pe->atc : NULL);
            pe->next_slow = x->now + SLOW_MS;
            pe->sent_any = 1;
        }
        return;
    }
    if (v2_time_diff(x->now, pe->next_slow) >= 0) {
        /* What a pilot client sends every 5 s: @, and #SL or #ST. */
        emit_pos(l, a, name, V2_POS_PILOT, x->now, NULL);
        if (velocity)
            emit_pos(l, a, name, V2_POS_SLOW, x->now, NULL);
        pe->next_slow = x->now + SLOW_MS;
        pe->next_fast = x->now + 200u;
        pe->sent_any = 1;
        return;
    }
    if (velocity && x->have_own && v2_time_diff(x->now, pe->next_fast) >= 0) {
        v2_pose p;
        uint32_t iv;
        if (lnk_at_rest(&a->m, x->now)) {
            pe->next_fast = x->now + 1000u;
            return; /* parked: #ST every 5 s says it all */
        }
        v2_model(&a->m, x->now, &p);
        iv = fast_interval(v2_dist_cm(&x->own, &p, 0));
        if (iv == 0) {
            pe->next_fast = x->now + 1000u;
            return;
        }
        emit_pos(l, a, name, V2_POS_FAST, x->now, NULL);
        pe->next_fast = x->now + iv;
    }
}

static void synthesize(lnk *l)
{
    synth_ctx x;
    v2_motion own;
    x.l = l;
    x.now = net_ms(l);
    x.have_own = l->up.have;
    if (x.have_own) {
        lnk_up_now(&l->up, x.now, &own);
        v2_pose_of(&own, &x.own);
    }
    v2c_each(l->c, synth_one, &x);
}

uint64_t lnk_poll(lnk *l, uint64_t now)
{
    uint64_t next = UINT64_MAX, w;
    size_t i;
    l->now = now;
    if (l->dying != NULL) {
        (void)v2c_poll(l->dying, now);
        if (now >= l->dying_at) {
            free_v2c(l, l->dying);
            l->dying = NULL;
        } else {
            next = l->dying_at;
        }
    }
    if (l->c == NULL)
        return next;
    w = v2c_poll(l->c, now);
    if (w < next)
        next = w;
    if (l->hold) {
        if (now >= l->hold_until) {
            log_info("link: %s: the FSD client did not come back within the hold; logging off", l->hold_cs);
            end_hold(l);
            return l->dying != NULL && l->dying_at < next ? l->dying_at : next;
        }
        if (l->frozen_on && v2_time_diff(net_ms(l), l->frozen_next) >= 0)
            freeze_own(l);
        if (l->hold_until < next)
            next = l->hold_until;
        w = now + (uint64_t)OWN_REFRESH_MS * 1000u;
        if (l->frozen_on && w < next)
            next = w;
        return next;
    }
    if (l->state != F_ONLINE || l->c == NULL)
        return next;
    if (now >= l->next_tick) {
        uint32_t ms = net_ms(l);
        l->next_tick = now + TICK_US;
        if (v2c_online(l->c)) {
            synthesize(l);
            if (l->up.have && v2_time_diff(ms, l->own_refresh) >= 0) {
                v2_motion t;
                lnk_up_now(&l->up, ms, &t);
                own_state(l, &t);
            }
            if (l->sweep_at != 0 && v2_time_diff(ms, l->sweep_at) >= 0) {
                l->sweep_at = 0;
                sweep(l);
                if (l->replay_at_sweep) {
                    l->replay_at_sweep = 0;
                    replay_held(l);
                }
            }
        }
        for (i = 0; i < MAX_PENDING; i++)
            if (l->pend[i].line != NULL && v2_time_diff(ms, l->pend[i].t + SEARCH_MS) >= 0) {
                free(l->pend[i].line);
                memset(&l->pend[i], 0, sizeof l->pend[i]);
                send_error(l, FSD_ERR_NO_SUCH_CALLSIGN, "", "No such callsign");
            }
        if (v2_time_diff(ms, l->next_expire) >= 0) {
            lnk_alias_expire(&l->al, ms);
            l->next_expire = ms + 5000u;
        }
    }
    if (l->state == F_ONLINE && l->next_tick < next)
        next = l->next_tick;
    return next;
}
