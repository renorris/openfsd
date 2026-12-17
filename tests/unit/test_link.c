/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The FSD link (src/link): aliases, motion derivation and synthesis, the
 * state file, the link core against the v2 server on the simulated network
 * (login, errors, device keys, duplicate labels, text to an alias, label
 * search, kills, resume across a server restart, a client that sends too
 * fast), and the fidelity comparison: scripted vPilot-, xPilot-, VRC- and
 * vatSys-like sessions replayed through link -> v2 server -> link and
 * through openfsd's FSD server directly, diffing what each client receives
 * (docs/link.md, "What each client sees"). */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#endif

#include "fsd_client.h"
#include "harness.h"
#include "sim.h"
#include "suites.h"

#include "app/keys.h"
#include "client/client.h"
#include "core/buf.h"
#include "core/log.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "link/alias.h"
#include "link/core.h"
#include "link/link.h"
#include "link/lmotion.h"
#include "link/state.h"
#include "proto/fsd.h"
#include "store/store.h"
#include "v2srv/v2srv.h"

#define SEC 1000000ull
#define MS 1000ull
#define MAXL 8

/* ---- aliases ----------------------------------------------------------------------------- */

static void test_alias(void)
{
    lnk_aliases t;
    const char *n = NULL;
    char old[LNK_NAME_MAX + 1], f[LNK_NAME_MAX + 1];
    uint64_t s = 0;
    T_CASE("link alias form");
    T_EQ_INT((int)lnk_alias_form("BAW123", 2, f), 8);
    T_EQ_STR(f, "BAW123_2");
    T_EQ_INT((int)lnk_alias_form("ABCDEFGHIJ", 2, f), 10);
    T_EQ_STR(f, "ABCDEFGH_2");
    T_EQ_INT((int)lnk_alias_form("ABCDEFGHIJ", 12, f), 10);
    T_EQ_STR(f, "ABCDEFG_12");
    T_EQ_INT((int)lnk_alias_form("BAW123", 1, f), 0);

    T_CASE("link alias bind and duplicates");
    lnk_alias_init(&t, 60000u, 600000u);
    lnk_alias_set_own(&t, "DLH1", 0x100);
    T_EQ_INT(lnk_alias_bind(&t, 0x200, slice_cstr("BAW123"), 1, 1000, &n, old), LA_NEW);
    T_EQ_STR(n, "BAW123");
    T_EQ_INT(lnk_alias_bind(&t, 0x300, slice_cstr("BAW123"), 1, 1000, &n, old), LA_NEW);
    T_EQ_STR(n, "BAW123_2");
    /* the own callsign is never given to someone else */
    T_EQ_INT(lnk_alias_bind(&t, 0x400, slice_cstr("DLH1"), 1, 1000, &n, old), LA_NEW);
    T_EQ_STR(n, "DLH1_2");
    T_EQ_INT(lnk_alias_bind(&t, 0x200, slice_cstr("BAW123"), 1, 2000, &n, old), LA_SAME);
    T_EQ_INT(lnk_alias_session(&t, slice_cstr("BAW123_2"), &s), 0);
    T_EQ_INT((int)s, 0x300);
    T_EQ_INT(lnk_alias_session(&t, slice_cstr("DLH1"), &s), 0);
    T_EQ_INT((int)s, 0x100);
    T_EQ_INT(lnk_alias_session(&t, slice_cstr("NOPE"), &s), -1);

    T_CASE("link alias stable while away, held before reuse");
    lnk_alias_unbind(&t, 0x200, 3000);
    /* a newcomer with the label cannot take BAW123 within the hold time */
    T_EQ_INT(lnk_alias_bind(&t, 0x500, slice_cstr("BAW123"), 1, 4000, &n, old), LA_NEW);
    T_EQ_STR(n, "BAW123_3");
    /* the one who left comes back: same name */
    T_EQ_INT(lnk_alias_bind(&t, 0x200, slice_cstr("BAW123"), 1, 5000, &n, old), LA_NEW);
    T_EQ_STR(n, "BAW123");
    lnk_alias_unbind(&t, 0x200, 6000);
    /* after the hold time a newcomer may take it; the old one gets another */
    T_EQ_INT(lnk_alias_bind(&t, 0x600, slice_cstr("BAW123"), 1, 6000 + 60000, &n, old), LA_NEW);
    T_EQ_STR(n, "BAW123");
    T_EQ_INT(lnk_alias_bind(&t, 0x200, slice_cstr("BAW123"), 1, 6000 + 61000, &n, old), LA_NEW);
    T_EQ_STR(n, "BAW123_4");

    T_CASE("link alias rename");
    T_EQ_INT(lnk_alias_bind(&t, 0x300, slice_cstr("EZY9"), 1, 70000, &n, old), LA_RENAMED);
    T_EQ_STR(n, "EZY9");
    T_EQ_STR(old, "BAW123_2");
    /* the old name is held for a while: not given to someone else at once */
    T_EQ_INT(lnk_alias_bind(&t, 0x700, slice_cstr("BAW123"), 1, 70001, &n, old), LA_NEW);
    T_ASSERT(strcmp(n, "BAW123_2") != 0);

    T_CASE("link alias strangers and expiry");
    n = lnk_alias_stranger(&t, 0xABCDEF1234ull, 80000);
    T_ASSERT(n != NULL);
    T_EQ_STR(n, "XDEF1234");
    T_ASSERT(fsd_callsign_valid(slice_cstr(n)));
    T_EQ_STR(lnk_alias_learn(&t, 0xABCDEF1234ull, slice_cstr("OTHER"), 1, 80000), "OTHER");
    lnk_alias_expire(&t, 80000 + 600000);
    T_ASSERT(lnk_alias_name(&t, 0xABCDEF1234ull) == NULL);
    T_ASSERT(lnk_alias_name(&t, 0x300) != NULL); /* in view: never expires */
    lnk_alias_free(&t);
}

/* ---- motion ------------------------------------------------------------------------------- */

static uint32_t pbh_of(int hdg_deg, int on_ground)
{
    return (uint32_t)(hdg_deg * 1024 / 360) << 2 | (uint32_t)(on_ground ? 2 : 0);
}

static void parse_pos(const char *line, v2_fsd_position *p)
{
    v2_fsdmap m;
    v2_fsd_result r;
    buf b;
    buf_init(&b, 4096);
    v2_fsdmap_init(&m, NULL, &b);
    T_EQ_INT(v2_fsd_to_v2(&m, slice_cstr(line), &r), V2_FSD_POSITION);
    *p = r.pos;
    buf_free(&b);
}

static int bhas(buf *b, const char *needle)
{
    size_t n = strlen(needle), i;
    for (i = 0; i + n <= b->len; i++)
        if (memcmp(b->p + i, needle, n) == 0)
            return 1;
    return 0;
}

static void test_lmotion(void)
{
    lnk_up u;
    v2_fsd_position p;
    v2_motion m;
    buf b;
    char line[256];
    T_CASE("link uplink: @ alone derives climb and turn");
    lnk_up_init(&u);
    snprintf(line, sizeof line, "@N:DLH1:1200:1:50.0000000:8.0000000:10000:250:%u:0", pbh_of(90, 0));
    parse_pos(line, &p);
    T_EQ_INT(lnk_up_feed(&u, &p, 1000, &m), 0);
    snprintf(line, sizeof line, "@N:DLH1:1200:1:50.0000000:8.0300000:10500:250:%u:0", pbh_of(100, 0));
    parse_pos(line, &p);
    T_EQ_INT(lnk_up_feed(&u, &p, 6000, &m), 0);
    /* 500 ft in 5 s: 30.48 m/s */
    T_ASSERT(m.vu > 2900 && m.vu < 3200);
    /* 10 degrees in 5 s: 2 deg/s to the right */
    T_ASSERT(m.yaw_rate > V2_RATE_PER_DEG(1) && m.yaw_rate < V2_RATE_PER_DEG(3));
    T_ASSERT(!(m.flags & V2_MF_TELEPORT));

    T_CASE("link uplink: a jump is a teleport");
    snprintf(line, sizeof line, "@N:DLH1:1200:1:52.0000000:8.0300000:10500:250:%u:0", pbh_of(100, 0));
    parse_pos(line, &p);
    T_EQ_INT(lnk_up_feed(&u, &p, 11000, &m), 0);
    T_ASSERT(m.flags & V2_MF_TELEPORT);

    T_CASE("link uplink: velocity packets win over @, accelerations derived");
    lnk_up_init(&u);
    parse_pos("^DLH1:50.0000000:8.0000000:1000.00:0.00:8:0.0000:0.0000:50.0000:0.0000:0.0000:0.0000:0.00", &p);
    T_EQ_INT(lnk_up_feed(&u, &p, 1000, &m), 0);
    T_ASSERT(m.flags & V2_MF_ON_GROUND);
    parse_pos("^DLH1:50.0010000:8.0000000:1000.00:0.00:8:0.0000:0.0000:52.0000:0.0000:0.0000:0.0000:0.00", &p);
    T_EQ_INT(lnk_up_feed(&u, &p, 1200, &m), 0);
    T_ASSERT(m.acc_along > 900 && m.acc_along < 1100); /* 2 m/s in 0.2 s */
    parse_pos("@N:DLH1:4321:1:50.0011000:8.0000000:1300:101:8:0", &p);
    T_EQ_INT(lnk_up_feed(&u, &p, 1300, &m), 0);
    T_EQ_INT(m.disc.xpdr_code, 04321);
    T_ASSERT(m.alt > 30400 && m.alt < 30600); /* 1000 ft from ^, not 1300 from @ */

    T_CASE("link downlink lines");
    memset(&m, 0, sizeof m);
    m.kind = V2_MODEL_LINEAR;
    m.lat = (uint32_t)((50.0 + 90.0) * 4294967296.0 / 360.0);
    m.lon = (uint32_t)(8.0 * 4294967296.0 / 360.0);
    m.alt = 304800;
    m.vn = 12860;
    m.disc.xpdr_code = 01234;
    m.disc.xpdr_mode = V2_XPDR_MODE_C;
    buf_init(&b, 1024);
    T_EQ_INT(lnk_down_line(&b, slice_cstr("BAW1"), &m, 0, V2_POS_PILOT, 1, NULL), 0);
    T_ASSERT(slice_has_prefix(buf_slice(&b), "@N:BAW1:1234:1:50.0000000:"));
    T_ASSERT(bhas(&b, ":10000:250:"));
    buf_reset(&b);
    T_EQ_INT(lnk_down_line(&b, slice_cstr("BAW1"), &m, 0, V2_POS_FAST, 1, NULL), 0);
    T_ASSERT(slice_has_prefix(buf_slice(&b), "^BAW1:50.0000000:"));
    T_ASSERT(bhas(&b, ":10000.00:10000.00:"));
    buf_reset(&b);
    m.vn = 0;
    m.kind = V2_MODEL_STATIC;
    m.flags = V2_MF_ON_GROUND;
    T_EQ_INT(lnk_down_line(&b, slice_cstr("BAW1"), &m, 0, V2_POS_SLOW, 1, NULL), 0);
    T_ASSERT(slice_has_prefix(buf_slice(&b), "#STBAW1:50.0000000:"));
    T_ASSERT(bhas(&b, ":10000.00:0.00:"));
    buf_reset(&b);
    T_EQ_INT(lnk_down_line(&b, slice_cstr("EDDF_TWR"), &m, 0, V2_POS_ATC, 5, NULL), 0);
    T_ASSERT(slice_has_prefix(buf_slice(&b), "%EDDF_TWR:99998:0:0:5:50.0000000:"));
    buf_free(&b);
}

/* ---- the state file --------------------------------------------------------------------- */

static void test_state(void)
{
    lnk_state s, r;
    uint8_t k1[64], k2[64];
    char dir[128];
    T_CASE("link state file and device key");
    snprintf(dir, sizeof dir, "build/test-link-state");
    (void)remove("build/test-link-state/link.conf");
    (void)remove("build/test-link-state/device.key");
    T_EQ_INT(lnk_state_load(&s, dir), 0);
    T_EQ_INT(s.p2p, LNK_P2P_UNSET);
    T_EQ_INT(lnk_state_device_registered(&s, "net", 1000), 0);
    s.p2p = V2_P2P_GROUP;
    T_EQ_INT(lnk_state_set_device(&s, "net", 1000, 1), 0);
    T_EQ_INT(lnk_state_set_device(&s, "net", 1001, 1), 0);
    T_EQ_INT(lnk_state_set_device(&s, "net", 1001, 0), 0);
    T_EQ_INT(lnk_state_save(&s), 0);
    T_EQ_INT(lnk_state_load(&r, dir), 0);
    T_EQ_INT(r.p2p, V2_P2P_GROUP);
    T_EQ_INT(lnk_state_device_registered(&r, "net", 1000), 1);
    T_EQ_INT(lnk_state_device_registered(&r, "net", 1001), 0);
    T_EQ_INT(lnk_state_device_registered(&r, "other", 1000), 0);
    T_EQ_INT(lnk_state_device_key(&r, k1), 0);
    T_EQ_INT(lnk_state_device_key(&r, k2), 0);
    T_ASSERT(memcmp(k1, k2, 64) == 0);
    T_EQ_INT(lnk_p2p_parse("nearby"), V2_P2P_NEARBY);
    T_EQ_INT(lnk_p2p_parse("on"), -1);
    (void)remove("build/test-link-state/link.conf");
    (void)remove("build/test-link-state/device.key");
    (void)remove(dir);
}

/* ---- the link on the simulated network ------------------------------------------------------ */

typedef struct lh lh;
typedef struct {
    lh *h;
    int idx;
    lnk *l;
    int64_t off;
    uint16_t port;
    buf rx;            /* everything the FSD client received */
    size_t seen;       /* rx consumed by expect() */
    int closed;
    char why[128];
    int use_dev;
    uint8_t dev[64];
    int dev_reg;       /* what the link remembers */
    lnk_config cfg;
    lnk_resume saved;  /* the resume state the link last saved */
    int saves, clears;
} lt;

struct lh {
    sim sm;
    sim_node *sn;
    v2srv *v;
    v2srv_config cfg;
    noise_keypair key;
    store *db;
    tp_addr saddr;
    lt t[MAXL];
    int nt;
    long long unix_ms;
    int p2p_set, p2p;  /* next lh_link: the stored P2P choice */
    const char *p2p_group;
    uint32_t hold_ms;          /* next lh_link: cfg.hold_ms */
    const lnk_resume *resume;  /* next lh_link: a saved token to resume with */
    int keep_resume;           /* next lh_link: save the token (cfg.resume_save) */
    uint32_t login_cid;        /* next lh_link: the launcher's account (cfg.login_*) */
    const char *login_secret, *login_name;
};

static void l_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    memset(out, 0, sizeof *out);
    if (len != 2 || memcmp(secret, "pw", 2) != 0 || cid < 1000 || cid > 1010)
        return;
    out->ok = 1;
    out->max_rating = cid == 1000 ? 12 : cid == 1002 ? 0 : 5;
}

static const char *l_motd(void *ctx)
{
    (void)ctx;
    return "Welcome\nSecond line";
}

static const char *l_admin_notice(void *ctx)
{
    (void)ctx;
    return "Administrators: openfsd v9.9.9 is available";
}

static uint64_t lh_clock(void *ud) { return ((lh *)ud)->sm.now; }
static long long lh_unix(void *ud)
{
    lh *h = ud;
    return h->unix_ms + (long long)(h->sm.now / 1000u);
}
static void lh_emit(void *ud, const tp_addr *to, const uint8_t *p, size_t n)
{
    lh *h = ud;
    sim_transmit(&h->sm, h->sn, to, p, n);
}
static uint64_t lh_pump(sim *s, sim_node *n, uint64_t now)
{
    lh *h = n->ud;
    (void)s;
    return h->v ? v2srv_poll(h->v, now) : UINT64_MAX;
}

static void lh_server(lh *h)
{
    h->cfg.clock = lh_clock;
    h->cfg.clock_ud = h;
    h->v = v2srv_start(&h->cfg, NULL, NULL, NULL);
    T_ASSERT(h->v != NULL);
    if (h->sn == NULL) {
        h->sn = sim_add(&h->sm, v2srv_endpoint(h->v), &h->saddr, 0);
        h->sn->pump = lh_pump;
        h->sn->ud = h;
    } else {
        h->sn->ep = v2srv_endpoint(h->v);
    }
}

static store *lh_store(void)
{
    store *db = store_open(":memory:");
    int i;
    T_ASSERT(db != NULL);
    for (i = 1000; i <= 1010; i++) {
        store_user u;
        memset(&u, 0, sizeof u);
        u.cid = i;
        snprintf(u.first_name, sizeof u.first_name, "User");
        snprintf(u.password_hash, sizeof u.password_hash, "x");
        u.network_rating = 5;
        T_EQ_INT(store_user_create(db, &u), 0);
    }
    return db;
}

static void lh_init(lh *h, uint64_t seed)
{
    uint8_t priv[32];
    size_t i;
    memset(h, 0, sizeof *h);
    sim_init(&h->sm, seed);
    for (i = 0; i < sizeof priv; i++)
        priv[i] = (uint8_t)(i * 5u + 3u);
    noise_keypair_from_private(&h->key, priv);
    h->saddr = sim_addr4(10, 0, 0, 1, 6810);
    h->db = lh_store();
    h->unix_ms = 1800000000000LL;
    v2srv_config_defaults(&h->cfg);
    h->cfg.external = 1;
    h->cfg.listen = "10.0.0.1:6810";
    h->cfg.key = h->key;
    h->cfg.auth = l_auth;
    h->cfg.motd = l_motd;
    h->cfg.admin_notice = l_admin_notice;
    h->cfg.emit = lh_emit;
    h->cfg.emit_ud = h;
    h->cfg.random = sim_random_cb;
    h->cfg.random_ud = &h->sm;
    h->cfg.build_threads = 2;
    h->cfg.db = h->db;
    h->cfg.unix_ms = lh_unix;
    h->cfg.unix_ud = h;
    lh_server(h);
}

static uint64_t lt_now(const lt *t) { return (uint64_t)((int64_t)t->h->sm.now + t->off); }

static void lt_to_client(void *ud, const char *p, size_t n)
{
    lt *t = ud;
    buf_put(&t->rx, p, n);
}

static void lt_close(void *ud, const char *why)
{
    lt *t = ud;
    size_t n = strlen(why) < sizeof t->why - 1u ? strlen(why) : sizeof t->why - 1u;
    t->closed++;
    memcpy(t->why, why, n);
    t->why[n] = '\0';
}

static uint64_t lt_pump(sim *s, sim_node *n, uint64_t now)
{
    lt *t = n->ud;
    (void)s;
    return t->l ? lnk_poll(t->l, now) : UINT64_MAX;
}

static void lt_created(void *ud, v2c *c)
{
    lt *t = ud;
    tp_addr a = sim_addr4(10, 0, 2, (uint8_t)(t->idx + 1), t->port++);
    sim_node *n = sim_add(&t->h->sm, v2c_endpoint(c), &a, t->off);
    n->pump = lt_pump;
    n->ud = t;
}

static void lt_freeing(void *ud, v2c *c)
{
    lt *t = ud;
    size_t i;
    for (i = 0; i < t->h->sm.nnodes; i++)
        if (t->h->sm.nodes[i].ep == v2c_endpoint(c))
            t->h->sm.nodes[i].ep = NULL;
}

static int lt_dev_registered(void *ud, const char *network, uint32_t cid)
{
    lt *t = ud;
    (void)network;
    (void)cid;
    return t->dev_reg;
}

static void lt_dev_remember(void *ud, const char *network, uint32_t cid, int registered)
{
    lt *t = ud;
    (void)network;
    (void)cid;
    t->dev_reg = registered;
}

static void lt_resume_save(void *ud, const lnk_resume *r)
{
    lt *t = ud;
    if (r == NULL) {
        memset(&t->saved, 0, sizeof t->saved);
        t->clears++;
        return;
    }
    t->saved = *r;
    t->saves++;
}

static long long lt_unix_s(void *ud)
{
    lt *t = ud;
    return (t->h->unix_ms + (long long)(t->h->sm.now / 1000u)) / 1000;
}

static lt *lh_link(lh *h, int use_dev)
{
    lt *t = &h->t[h->nt];
    size_t i;
    memset(t, 0, sizeof *t);
    t->h = h;
    t->idx = h->nt++;
    t->off = (int64_t)t->idx * 700001;
    t->port = 40000;
    buf_init(&t->rx, 16u << 20);
    lnk_config_defaults(&t->cfg);
    t->cfg.servers[0].addr = h->saddr;
    memcpy(t->cfg.servers[0].pub, h->key.pub, 32);
    t->cfg.nservers = 1;
    t->cfg.network = "testnet";
    t->cfg.server_version = "openfsd-test";
    t->cfg.to_client = lt_to_client;
    t->cfg.close_client = lt_close;
    t->cfg.ud = t;
    t->cfg.random = sim_random_cb;
    t->cfg.random_ud = &h->sm;
    t->cfg.v2c_created = lt_created;
    t->cfg.v2c_freeing = lt_freeing;
    t->use_dev = use_dev;
    if (use_dev) {
        uint8_t seed[32], pub[32];
        for (i = 0; i < 32; i++)
            seed[i] = (uint8_t)(i * 3u + (unsigned)t->idx + 1u);
        ed25519_keypair(pub, t->dev, seed);
        t->cfg.device_secret = t->dev;
        t->cfg.device_name = "test device";
        t->cfg.dev_registered = lt_dev_registered;
        t->cfg.dev_remember = lt_dev_remember;
    }
    if (h->p2p_set) {
        t->cfg.p2p = h->p2p;
        t->cfg.p2p_group = h->p2p_group;
    }
    t->cfg.hold_ms = h->hold_ms;
    t->cfg.resume = h->resume;
    t->cfg.unix_s = lt_unix_s;
    t->cfg.login_cid = h->login_cid;
    t->cfg.login_secret = h->login_secret;
    t->cfg.login_name = h->login_name;
    if (h->keep_resume)
        t->cfg.resume_save = lt_resume_save;
    t->l = lnk_new(&t->cfg);
    T_ASSERT(t->l != NULL);
    return t;
}

static void lh_free(lh *h)
{
    int i;
    size_t k;
    for (i = 0; i < h->nt; i++) {
        lnk_free(h->t[i].l);
        h->t[i].l = NULL;
        buf_free(&h->t[i].rx);
    }
    for (k = 0; k < h->sm.nnodes; k++)
        if (&h->sm.nodes[k] != h->sn)
            h->sm.nodes[k].ep = NULL;
    if (h->v) {
        h->sn->ep = NULL;
        v2srv_stop(h->v);
    }
    store_close(h->db);
    sim_free(&h->sm);
}

static void lh_run(lh *h, uint64_t us) { (void)sim_run(&h->sm, h->sm.now + us, NULL, NULL); }

static void lt_send(lt *t, const char *fmt, ...) OPENFSD_PRINTF(2, 3);
static void lt_send(lt *t, const char *fmt, ...)
{
    char line[1024];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(line, sizeof line - 2u, fmt, ap);
    va_end(ap);
    T_ASSERT(n > 0 && (size_t)n < sizeof line - 2u);
    line[n++] = '\r';
    line[n++] = '\n';
    lnk_client_input(t->l, line, (size_t)n, lt_now(t));
}

/* The FSD client connects and logs in (the add packet as the client sends it). */
static void lt_login(lt *t, const char *idline, const char *addline)
{
    lnk_client_open(t->l, lt_now(t));
    lt_send(t, "%s", idline);
    lt_send(t, "%s", addline);
}

/* Next received line starting with prefix (consumed with everything before
 * it); 0 if found. */
static int lt_expect(lt *t, const char *prefix, char *out, size_t cap)
{
    size_t i = t->seen, plen = strlen(prefix);
    while (i < t->rx.len) {
        const char *nl = memchr(t->rx.p + i, '\n', t->rx.len - i);
        size_t end = nl ? (size_t)(nl - t->rx.p) : t->rx.len;
        size_t len = end - i;
        if (len > 0 && t->rx.p[end - 1] == '\r')
            len--;
        if (len >= plen && memcmp(t->rx.p + i, prefix, plen) == 0) {
            if (out) {
                size_t k = len < cap - 1u ? len : cap - 1u;
                memcpy(out, t->rx.p + i, k);
                out[k] = '\0';
            }
            t->seen = end + 1u;
            return 0;
        }
        i = end + 1u;
    }
    return -1;
}

/* Lines starting with prefix in everything received since mark. */
static int lt_count(const lt *t, size_t mark, const char *prefix)
{
    size_t i = mark, plen = strlen(prefix);
    int n = 0;
    while (i < t->rx.len) {
        const char *nl = memchr(t->rx.p + i, '\n', t->rx.len - i);
        size_t end = nl ? (size_t)(nl - t->rx.p) : t->rx.len;
        if (end - i >= plen && memcmp(t->rx.p + i, prefix, plen) == 0)
            n++;
        i = end + 1u;
    }
    return n;
}

static void pilot_at(lt *t, const char *cs, double lat, double lon, int alt, int squawk)
{
    lt_send(t, "@N:%s:%04o:1:%.7f:%.7f:%d:0:%u:0", cs, squawk, lat, lon, alt, pbh_of(0, alt < 500));
}

static void test_link_login(void)
{
    lh h;
    lt *a, *bad, *badrev, *badcs, *noid;
    char line[512];
    T_CASE("link login: $DI, MOTD, ping, client auth");
    lh_init(&h, 11);
    a = lh_link(&h, 0);
    lt_login(a, "$IDDLH1:SERVER:de1e:vPilot:3:8:1003:99999:12345", "#APDLH1:SERVER:1003:pw:1:101:16:Test Pilot");
    T_EQ_INT(lt_expect(a, "$DISERVER:CLIENT:openfsd-test:", line, sizeof line), 0);
    T_EQ_INT((int)strlen(line), (int)strlen("$DISERVER:CLIENT:openfsd-test:") + 16);
    lh_run(&h, 3 * SEC);
    T_ASSERT(lnk_online(a->l));
    T_EQ_INT(lt_expect(a, "#TMserver:DLH1:Welcome", NULL, 0), 0);
    T_EQ_INT(lt_expect(a, "#TMserver:DLH1:Second line", NULL, 0), 0);
    lt_send(a, "$PIDLH1:SERVER:42");
    T_EQ_INT(lt_expect(a, "$POSERVER:DLH1:42", NULL, 0), 0);
    lt_send(a, "$ZCDLH1:SERVER:0123456789abcdef");
    T_EQ_INT(lt_expect(a, "$ZRSERVER:DLH1:", line, sizeof line), 0);
    T_EQ_INT((int)strlen(line), (int)strlen("$ZRSERVER:DLH1:") + 32);
    T_CASE("link online errors as the FSD server");
    lt_send(a, "#TMBAW1:EDDF_TWR:spoofed");
    T_EQ_INT(lt_expect(a, "$ERserver:DLH1:005:DLH1:Source invalid", NULL, 0), 0);
    lt_send(a, "@N:DLH1:1200");
    T_EQ_INT(lt_expect(a, "$ERserver:DLH1:004::Minimum field count requirement not satisfied", NULL, 0), 0);
    lt_send(a, "#APDLH1:SERVER:1003:pw:1:101:16:Test Pilot");
    T_EQ_INT(lt_expect(a, "$ERserver:DLH1:003::Already registered", NULL, 0), 0);
    lt_send(a, "#TMDLH1:NOBODY:hello");
    lh_run(&h, 7 * SEC);
    T_EQ_INT(lt_expect(a, "$ERserver:DLH1:007::No such callsign", NULL, 0), 0);
    lt_send(a, "XYDLH1:what");
    T_EQ_INT(lt_expect(a, "$ERserver:DLH1:004::Unknown packet type", NULL, 0), 0);

    T_CASE("link login refusals");
    bad = lh_link(&h, 0);
    lt_login(bad, "$IDDLH2:SERVER:de1e:vPilot:3:8:1004:12345", "#APDLH2:SERVER:1004:wrong:1:101:16:Test Pilot");
    badrev = lh_link(&h, 0);
    lt_login(badrev, "$IDDLH3:SERVER:de1e:vPilot:3:8:1004:12345", "#APDLH3:SERVER:1004:pw:1:42:16:Test Pilot");
    badcs = lh_link(&h, 0);
    lt_login(badcs, "$IDD:SERVER:de1e:vPilot:3:8:1004:12345", "#APD:SERVER:1004:pw:1:101:16:Test Pilot");
    noid = lh_link(&h, 0);
    lnk_client_open(noid->l, lt_now(noid));
    lt_send(noid, "#APDLH4:SERVER:1004:pw:1:101:16:Test Pilot");
    lh_run(&h, 5 * SEC);
    T_EQ_INT(lt_expect(bad, "$ERserver:DLH2:006::", NULL, 0), 0);
    T_EQ_INT(bad->closed, 1);
    T_EQ_INT(lt_expect(badrev, "$ERserver:unknown:010::Invalid protocol revision", NULL, 0), 0);
    T_EQ_INT(lt_expect(badcs, "$ERserver:unknown:002::Callsign invalid", NULL, 0), 0);
    T_EQ_INT(lt_expect(noid, "$ERserver:unknown:004::Expected client identification", NULL, 0), 0);
    T_EQ_INT(badrev->closed + badcs->closed + noid->closed, 3);

    T_CASE("link logoff ends the v2 session");
    lt_send(a, "#DPDLH1:1003");
    T_EQ_INT(a->closed, 1);
    lh_run(&h, 3 * SEC);
    {
        v2srv_stats st;
        v2srv_get_stats(h.v, &st);
        T_EQ_INT((long long)st.sessions, 0);
    }
    lh_free(&h);
}

/* A launcher's account: the link logs in with it, whatever the FSD client typed. */
static void test_link_login_as(void)
{
    lh h;
    lt *a, *empty, *wrong;
    T_CASE("link login as the launcher's account");
    lh_init(&h, 12);
    h.login_cid = 1005;
    h.login_secret = "pw";
    h.login_name = "Launcher Pilot";
    /* CID 777 and "typed" would be refused (l_auth takes 1000-1010 with "pw") */
    a = lh_link(&h, 0);
    lt_login(a, "$IDDLH5:SERVER:de1e:vPilot:3:8:777:12345", "#APDLH5:SERVER:777:typed:1:101:16:Typed Name");
    empty = lh_link(&h, 0);
    lt_login(empty, "$IDDLH6:SERVER:de1e:vPilot:3:8:777:12345", "#APDLH6:SERVER:777::1:101:16:Typed Name");
    lh_run(&h, 3 * SEC);
    T_ASSERT(lnk_online(a->l));
    T_ASSERT(lnk_online(empty->l)); /* no password typed in the client: the launcher's */
    T_EQ_INT(a->closed + empty->closed, 0);

    T_CASE("link login as a launcher's account it cannot log in with");
    h.login_secret = "not the password";
    wrong = lh_link(&h, 0);
    lt_login(wrong, "$IDDLH7:SERVER:de1e:vPilot:3:8:1005:12345", "#APDLH7:SERVER:1005:pw:1:101:16:Typed Name");
    lh_run(&h, 5 * SEC);
    T_ASSERT(!lnk_online(wrong->l)); /* the client's own (right) password is not used either */
    T_EQ_INT(lt_expect(wrong, "$ERserver:DLH7:006::", NULL, 0), 0);
    lh_free(&h);
}

/* Two links see each other; duplicates get aliases; text reaches an alias. */
static void test_link_alias_e2e(void)
{
    lh h;
    lt *a, *b, *c;
    char line[512];
    size_t mark;
    T_CASE("link duplicate labels in view get aliases");
    lh_init(&h, 12);
    a = lh_link(&h, 0);
    b = lh_link(&h, 0);
    c = lh_link(&h, 0);
    lt_login(a, "$IDDLH1:SERVER:de1e:vPilot:3:8:1003:12345", "#APDLH1:SERVER:1003:pw:1:101:16:Pilot A");
    lt_login(b, "$IDBAW123:SERVER:de1e:vPilot:3:8:1004:12345", "#APBAW123:SERVER:1004:pw:1:101:16:Pilot B");
    lt_login(c, "$IDBAW123:SERVER:de1e:xPilot:3:8:1005:12345", "#APBAW123:SERVER:1005:pw:1:101:16:Pilot C");
    lh_run(&h, 3 * SEC);
    T_ASSERT(lnk_online(a->l) && lnk_online(b->l) && lnk_online(c->l)); /* no "callsign in use" */
    pilot_at(a, "DLH1", 50.0, 8.0, 3000, 01200);
    pilot_at(b, "BAW123", 50.01, 8.0, 3000, 01201);
    pilot_at(c, "BAW123", 50.02, 8.0, 3000, 01202);
    lh_run(&h, 4 * SEC);
    T_EQ_INT(lt_expect(a, "#APBAW123:SERVER:", NULL, 0), 0);
    a->seen = 0;
    T_EQ_INT(lt_expect(a, "#APBAW123_2:SERVER:", NULL, 0), 0);
    /* each BAW123 sees itself as BAW123 and the other as BAW123_2 */
    T_EQ_INT(lt_expect(b, "#APBAW123_2:SERVER:", NULL, 0), 0);
    T_EQ_INT(lt_expect(c, "#APBAW123_2:SERVER:", NULL, 0), 0);
    T_EQ_INT(lt_count(b, 0, "#APBAW123:"), 0);
    lh_run(&h, 6 * SEC);
    T_ASSERT(lt_count(a, 0, "@N:BAW123:") >= 1);
    T_ASSERT(lt_count(a, 0, "@N:BAW123_2:") >= 1);

    T_CASE("link text to an alias reaches the right session");
    {
        const char *nb = lnk_name_of(a->l, v2c_session(lnk_v2c(b->l)));
        const char *nc = lnk_name_of(a->l, v2c_session(lnk_v2c(c->l)));
        T_ASSERT(nb != NULL && nc != NULL);
        lt_send(a, "#TMDLH1:%s:to c", nc);
        lt_send(a, "#TMDLH1:%s:to b", nb);
    }
    lh_run(&h, 1 * SEC);
    T_EQ_INT(lt_expect(c, "#TMDLH1:BAW123:to c", NULL, 0), 0);
    T_EQ_INT(lt_expect(b, "#TMDLH1:BAW123:to b", NULL, 0), 0);
    T_EQ_INT(lt_count(c, 0, "#TMDLH1:BAW123:to b"), 0);
    /* and the answer comes from the alias */
    lt_send(c, "#TMBAW123:DLH1:reply");
    lh_run(&h, 1 * SEC);
    T_EQ_INT(lt_expect(a, "#TM", line, sizeof line), 0);
    T_ASSERT(strcmp(line, "#TMBAW123:DLH1:reply") == 0 || strcmp(line, "#TMBAW123_2:DLH1:reply") == 0);
    T_EQ_STR(line + 3, lnk_name_of(a->l, v2c_session(lnk_v2c(c->l))) == NULL ? "" : line + 3);
    {
        char want[64];
        snprintf(want, sizeof want, "#TM%s:DLH1:reply", lnk_name_of(a->l, v2c_session(lnk_v2c(c->l))));
        T_EQ_STR(line, want);
    }

    T_CASE("link leaving view: #DP, name kept stable");
    mark = a->rx.len;
    lt_send(b, "#DPBAW123:1004");
    lh_run(&h, 3 * SEC);
    T_ASSERT(lt_count(a, mark, "#DPBAW123") >= 1);
    lh_free(&h);
}

static void test_link_devkey(void)
{
    lh h;
    lt *a;
    char line[256];
    T_CASE("link device key: password once, then the key");
    lh_init(&h, 13);
    a = lh_link(&h, 1);
    lt_login(a, "$IDDLH1:SERVER:de1e:vPilot:3:8:1003:12345", "#APDLH1:SERVER:1003:pw:1:101:16:Pilot A");
    lh_run(&h, 3 * SEC);
    T_ASSERT(lnk_online(a->l));
    T_EQ_INT(a->dev_reg, 1);
    {
        lnk_stats st;
        lnk_get_stats(a->l, &st);
        T_EQ_INT((int)st.password_logins, 1);
        T_EQ_INT((int)st.device_logins, 0);
    }
    lt_send(a, "#DPDLH1:1003");
    lh_run(&h, 3 * SEC);
    /* the FSD client sends its password again: the link logs in with the key */
    a->closed = 0;
    lt_login(a, "$IDDLH1:SERVER:de1e:vPilot:3:8:1003:12345", "#APDLH1:SERVER:1003:pw:1:101:16:Pilot A");
    lh_run(&h, 3 * SEC);
    T_ASSERT(lnk_online(a->l));
    {
        lnk_stats st;
        lnk_get_stats(a->l, &st);
        T_EQ_INT((int)st.device_logins, 1);
        T_EQ_INT((int)st.password_logins, 1);
    }
    T_CASE("link device key: wrong FSD password does not matter once the key is registered");
    lt_send(a, "#DPDLH1:1003");
    lh_run(&h, 3 * SEC);
    lt_login(a, "$IDDLH1:SERVER:de1e:vPilot:3:8:1003:12345", "#APDLH1:SERVER:1003:other:1:101:16:Pilot A");
    lh_run(&h, 3 * SEC);
    T_ASSERT(lnk_online(a->l));
    T_CASE("link device key: refused (credential change) -> password, then re-registered");
    lt_send(a, "#DPDLH1:1003");
    lh_run(&h, 3 * SEC);
    {
        store_user u;
        T_EQ_INT(store_user_get(h.db, 1003, &u), 0);
        u.token_epoch++;
        T_EQ_INT(store_user_update(h.db, &u), 0);
    }
    lt_login(a, "$IDDLH1:SERVER:de1e:vPilot:3:8:1003:12345", "#APDLH1:SERVER:1003:pw:1:101:16:Pilot A");
    lh_run(&h, 6 * SEC);
    T_ASSERT(lnk_online(a->l));
    T_EQ_INT(a->dev_reg, 1);
    {
        lnk_stats st;
        lnk_get_stats(a->l, &st);
        T_EQ_INT((int)st.password_logins, 2);
    }
    T_EQ_INT(lt_count(a, 0, "$ERserver:DLH1:006"), 0);
    (void)line;
    lh_free(&h);
}

/* vPilot/xPilot send ^ only after $SF 1: the link says so when someone close needs it. */
static void test_link_sendfast(void)
{
    lh h;
    lt *a, *b, *vs;
    size_t mark;
    int i;
    T_CASE("link $SF and synthesized fast positions");
    lh_init(&h, 14);
    a = lh_link(&h, 0);
    b = lh_link(&h, 0);
    vs = lh_link(&h, 0);
    lt_login(a, "$IDDLH1:SERVER:de1e:vPilot:3:8:1003:12345", "#APDLH1:SERVER:1003:pw:1:101:16:Pilot A");
    lt_login(b, "$IDBAW1:SERVER:de1e:xPilot:3:8:1004:12345", "#APBAW1:SERVER:1004:pw:1:101:16:Pilot B");
    lt_login(vs, "$IDEDDF_APP:SERVER:5fc3:vatSys:1:0:1005:12345", "#AAEDDF_APP:SERVER:Ctl:1005:pw:5:100");
    lh_run(&h, 3 * SEC);
    lt_send(vs, "%%EDDF_APP:19900:5:150:5:50.0:8.0:0");
    for (i = 0; i < 3; i++) {
        pilot_at(a, "DLH1", 50.0, 8.0, 3000, 01200);
        pilot_at(b, "BAW1", 50.01, 8.0, 3000, 01201);
        lh_run(&h, 5 * SEC);
    }
    T_EQ_INT(lt_expect(a, "$SFSERVER:DLH1:1", NULL, 0), 0);
    T_EQ_INT(lt_expect(b, "$SFSERVER:BAW1:1", NULL, 0), 0);
    T_EQ_INT(lt_count(vs, 0, "$SF"), 0);
    /* fast positions to the rev-101 pilot nearby, never to the rev-100 controller */
    mark = a->rx.len;
    for (i = 0; i < 50; i++) {
        lt_send(b, "^BAW1:%.7f:8.0000000:3000.00:3000.00:%u:0.0000:0.0000:60.0000:0.0000:0.0000:0.0000:0.00",
                50.01 + i * 0.0001, pbh_of(0, 0));
        lh_run(&h, 200 * MS);
    }
    T_ASSERT(lt_count(a, mark, "^BAW1:") >= 35);
    T_ASSERT(lt_count(a, mark, "^BAW1:") <= 55);
    T_ASSERT(lt_count(a, mark, "#SLBAW1:") >= 1);
    T_EQ_INT(lt_count(vs, 0, "^"), 0);
    T_EQ_INT(lt_count(vs, 0, "#SL"), 0);
    T_ASSERT(lt_count(vs, 0, "@N:BAW1:") >= 2);
    T_ASSERT(lt_count(a, 0, "%EDDF_APP:19900:5:150:5:") >= 1);

    T_CASE("link: a client that sends faster than allowed");
    mark = vs->rx.len;
    {
        lnk_stats st0, st1;
        lnk_get_stats(a->l, &st0);
        for (i = 0; i < 200; i++) { /* @ at 20 Hz for 10 s, straight and level */
            lt_send(a, "@N:DLH1:1200:1:%.7f:8.0000000:3000:250:%u:0", 50.0 + i * 0.00006, pbh_of(0, 0));
            lh_run(&h, 50 * MS);
        }
        lnk_get_stats(a->l, &st1);
        /* the filter sends on change: far fewer states than positions */
        T_ASSERT(st1.positions_in - st0.positions_in == 200);
        T_ASSERT(st1.states_sent - st0.states_sent < 120);
        T_EQ_INT(a->closed, 0);
    }
    /* the controller still sees one @ per 5 s */
    T_ASSERT(lt_count(vs, mark, "@N:DLH1:") >= 1 && lt_count(vs, mark, "@N:DLH1:") <= 3);
    lh_free(&h);
}

static void test_link_search_kill(void)
{
    lh h;
    lt *a, *far_c, *sup;
    char line[512];
    T_CASE("link: text to someone out of view (label search)");
    lh_init(&h, 15);
    a = lh_link(&h, 0);
    far_c = lh_link(&h, 0);
    sup = lh_link(&h, 0);
    lt_login(a, "$IDDLH1:SERVER:de1e:vPilot:3:8:1003:12345", "#APDLH1:SERVER:1003:pw:1:101:16:Pilot A");
    lt_login(far_c, "$IDQFA1:SERVER:de1e:vPilot:3:8:1004:12345", "#APQFA1:SERVER:1004:pw:1:101:16:Pilot F");
    lt_login(sup, "$IDSUP_X:SERVER:5fc3:VRC:1:0:1000:12345", "#AASUP_X:SERVER:Supervisor:1000:pw:11:100");
    lh_run(&h, 3 * SEC);
    T_CASE("update notice over v2: administrators only, after the MOTD");
    T_EQ_INT(lt_expect(sup, "#TMserver:SUP_X:Second line", NULL, 0), 0);
    T_EQ_INT(lt_expect(sup, "#TMserver:SUP_X:Administrators: openfsd v9.9.9 is available", NULL, 0), 0);
    T_EQ_INT(lt_count(a, 0, "#TMserver:DLH1:Administrators"), 0);
    T_CASE("link: text to someone out of view (label search), continued");
    pilot_at(a, "DLH1", 50.0, 8.0, 3000, 01200);
    pilot_at(far_c, "QFA1", -33.9, 151.2, 3000, 01200);
    lt_send(sup, "%%SUP_X:99998:11:300:11:20.0:100.0:0");
    lh_run(&h, 3 * SEC);
    T_EQ_INT(lt_count(a, 0, "#APQFA1"), 0);
    lt_send(a, "#TMDLH1:QFA1:hello down under");
    lh_run(&h, 2 * SEC);
    /* v2 has no lookup from session to label: a sender out of view shows
     * under a placeholder name (docs/link.md), and answers to it arrive */
    T_EQ_INT(lt_expect(far_c, "#TMX", line, sizeof line), 0);
    T_ASSERT(strstr(line, ":QFA1:hello down under") != NULL);
    {
        char ph[16];
        size_t k = (size_t)(strchr(line, ':') - line) - 3u;
        memcpy(ph, line + 3, k);
        ph[k] = '\0';
        lt_send(far_c, "#TMQFA1:%s:g'day", ph);
    }
    lh_run(&h, 2 * SEC);
    T_EQ_INT(lt_expect(a, "#TMQFA1:DLH1:g'day", NULL, 0), 0);
    /* addressing it by its callsign works too (a search finds it) */
    lt_send(far_c, "#TMQFA1:DLH1:by name");
    lh_run(&h, 2 * SEC);
    T_EQ_INT(lt_expect(a, "#TMQFA1:DLH1:by name", NULL, 0), 0);

    T_CASE("link: kill delivers $!! and closes");
    lt_send(sup, "$!!SUP_X:QFA1:bye now");
    lh_run(&h, 2 * SEC);
    T_EQ_INT(lt_expect(far_c, "$!!", line, sizeof line), 0);
    T_ASSERT(strstr(line, ":QFA1:bye now") != NULL);
    T_EQ_INT(far_c->closed, 1);
    lh_free(&h);
}

static void test_link_restart(int lose_state)
{
    lh h;
    lt *a, *b;
    size_t mark;
    int i;
    T_CASE(lose_state ? "link: server restart that loses sessions (new ids, no #DP/#AP churn)"
                      : "link: server restart mid-session (resume, no #DP/#AP churn)");
    lh_init(&h, 16u + (unsigned)lose_state);
    a = lh_link(&h, 0);
    b = lh_link(&h, 0);
    lt_login(a, "$IDDLH1:SERVER:de1e:vPilot:3:8:1003:12345", "#APDLH1:SERVER:1003:pw:1:101:16:Pilot A");
    lt_login(b, "$IDBAW1:SERVER:de1e:vPilot:3:8:1004:12345", "#APBAW1:SERVER:1004:pw:1:101:16:Pilot B");
    lh_run(&h, 3 * SEC);
    for (i = 0; i < 2; i++) {
        pilot_at(a, "DLH1", 50.0, 8.0, 3000, 01200);
        pilot_at(b, "BAW1", 50.01, 8.0, 3000, 01201);
        lh_run(&h, 5 * SEC);
    }
    T_EQ_INT(lt_count(a, 0, "#APBAW1:"), 1);
    mark = a->rx.len;
    h.sn->ep = NULL;
    v2srv_stop(h.v);
    h.v = NULL;
    lh_run(&h, 3 * SEC);
    lt_send(a, "#TMDLH1:BAW1:sent while offline");
    if (lose_state) {
        store_close(h.db);
        h.db = lh_store();
        h.cfg.db = h.db;
        h.unix_ms += 86400000LL; /* a day later: the resume tokens have expired */
    }
    lh_server(&h);
    for (i = 0; i < 8; i++) {
        pilot_at(a, "DLH1", 50.0, 8.0, 3000, 01200);
        pilot_at(b, "BAW1", 50.01, 8.0, 3000, 01201);
        lh_run(&h, 5 * SEC);
    }
    T_ASSERT(lnk_online(a->l) && lnk_online(b->l));
    T_EQ_INT(a->closed + b->closed, 0);
    T_EQ_INT(lt_count(a, mark, "#DPBAW1"), 0);
    T_EQ_INT(lt_count(a, mark, "#APBAW1"), 0);
    T_ASSERT(lt_count(a, mark, "@N:BAW1:") >= 4);
    T_EQ_INT(lt_count(b, 0, "#TMDLH1:BAW1:sent while offline"), 1);
    {
        lnk_stats st;
        lnk_get_stats(a->l, &st);
        T_EQ_INT((int)st.resumes, lose_state ? 0 : 1);
    }
    lh_free(&h);
}


/* A controller's frequency, facility and range (its ATC_CONFIG) must survive a
 * server restart: the restarted server knows the session again (resumed or
 * logged in anew) but not its configuration, and the controller keeps sending
 * the same `%`, which the link would otherwise not send on again. */
static void test_link_restart_atc(int lose_state)
{
    lh h;
    lt *a, *c;
    size_t mark;
    int i;
    T_CASE(lose_state ? "link: a controller's frequency after a server restart that loses sessions"
                      : "link: a controller's frequency after a server restart (resume)");
    lh_init(&h, 18u + (unsigned)lose_state);
    a = lh_link(&h, 0);
    c = lh_link(&h, 0);
    lt_login(a, "$IDDLH1:SERVER:de1e:vPilot:3:8:1003:12345", "#APDLH1:SERVER:1003:pw:1:101:16:Pilot A");
    lt_login(c, "$IDEDDF_APP:SERVER:de1e:VRC:3:8:1005:12345", "#AAEDDF_APP:SERVER:Ctl C:1005:pw:5:100");
    lh_run(&h, 3 * SEC);
    for (i = 0; i < 2; i++) {
        pilot_at(a, "DLH1", 50.0, 8.0, 3000, 01200);
        lt_send(c, "%%EDDF_APP:20000:5:150:5:50.0300000:8.5700000:0");
        lh_run(&h, 5 * SEC);
    }
    T_ASSERT(lt_count(a, 0, "%EDDF_APP:20000:5:150:") >= 1);
    h.sn->ep = NULL;
    v2srv_stop(h.v);
    h.v = NULL;
    lh_run(&h, 3 * SEC);
    if (lose_state) {
        store_close(h.db);
        h.db = lh_store();
        h.cfg.db = h.db;
        h.unix_ms += 86400000LL;
    }
    lh_server(&h);
    for (i = 0; i < 4; i++) { /* the reconnects */
        pilot_at(a, "DLH1", 50.0, 8.0, 3000, 01200);
        lt_send(c, "%%EDDF_APP:20000:5:150:5:50.0300000:8.5700000:0");
        lh_run(&h, 5 * SEC);
    }
    T_ASSERT(lnk_online(a->l) && lnk_online(c->l));
    mark = a->rx.len;
    for (i = 0; i < 4; i++) {
        pilot_at(a, "DLH1", 50.0, 8.0, 3000, 01200);
        lt_send(c, "%%EDDF_APP:20000:5:150:5:50.0300000:8.5700000:0");
        lh_run(&h, 5 * SEC);
    }
    T_ASSERT(lt_count(a, mark, "%EDDF_APP:20000:5:150:") >= 3);
    T_EQ_INT(lt_count(a, mark, "%EDDF_APP:99998:"), 0);
    lh_free(&h);
}

/* The latitude of the newest "@N:<cs>:" line t received from offset k on; -1 if none. */
static double lt_last_lat(const lt *t, size_t k, const char *cs)
{
    char prefix[32];
    size_t plen;
    double lat = -1.0;
    snprintf(prefix, sizeof prefix, "@N:%s:", cs);
    plen = strlen(prefix);
    while (k < t->rx.len) {
        const char *nl = memchr(t->rx.p + k, '\n', t->rx.len - k);
        size_t end = nl ? (size_t)(nl - t->rx.p) : t->rx.len;
        if (end - k > plen && memcmp(t->rx.p + k, prefix, plen) == 0) {
            char line[128]; /* rx is not NUL-terminated */
            size_t n = end - k - plen < sizeof line - 1u ? end - k - plen : sizeof line - 1u;
            double la;
            memcpy(line, t->rx.p + k + plen, n);
            line[n] = '\0';
            if (sscanf(line, "%*d:%*d:%lf", &la) == 1)
                lat = la;
        }
        k = end + 1u;
    }
    return lat;
}

/* Motion across a server restart (resume): the others keep seeing a moving
 * aircraft where it is. Network time is anchored at Unix time (net_epoch), as
 * on every real server, so it is days from the links' own clocks. The sender's
 * next position reaches its link while the new connection has no time sample
 * yet; the client core used to answer with the link's own clock then, so the
 * position was stamped days in the past and every model ran it to the
 * 5-minute horizon (20 nm ahead at 250 kt), until the server's jump check let
 * the truth back in about a minute later. */
static void test_link_restart_motion(void)
{
    lh h;
    lt *a, *b;
    int i, n = 0;
    double lat = 50.0, worst = 0.0;
    T_CASE("link: a moving aircraft stays where it is across a server restart (Unix-epoch network time)");
    lh_init(&h, 20u);
    h.sn->ep = NULL;
    v2srv_stop(h.v);
    h.cfg.net_epoch = 1;
    lh_server(&h);
    a = lh_link(&h, 0);
    b = lh_link(&h, 0);
    lt_login(a, "$IDDLH1:SERVER:de1e:vPilot:3:8:1003:12345", "#APDLH1:SERVER:1003:pw:1:101:16:Pilot A");
    lt_login(b, "$IDBAW1:SERVER:de1e:vPilot:3:8:1004:12345", "#APBAW1:SERVER:1004:pw:1:101:16:Pilot B");
    lh_run(&h, 3 * SEC);
    for (i = 0; i < 32; i++) { /* north at 250 kt: 0.00578 degrees each 5 s */
        size_t k = a->rx.len;
        double seen;
        pilot_at(a, "DLH1", 50.0, 8.1, 3000, 01200);
        lt_send(b, "@N:BAW1:1201:1:%.7f:8.0000000:5000:250:0:0", lat);
        lh_run(&h, 5 * SEC);
        seen = lt_last_lat(a, k, "BAW1");
        if (i > 15 && seen > 0) { /* from the first position after the restart on */
            double d = fabs(seen - lat) * 60.0;
            if (d > worst)
                worst = d;
            n++;
        }
        lat += 0.00578;
        if (i == 15) { /* kill -9 and start again 3 s later */
            h.sn->ep = NULL;
            v2srv_stop(h.v);
            h.v = NULL;
            lh_run(&h, 3 * SEC);
            lat += 0.00347;
            lh_server(&h);
        }
    }
    T_ASSERT(lnk_online(a->l) && lnk_online(b->l));
    T_ASSERT(n >= 14);
    if (worst >= 1.0)
        fprintf(stderr, "  worst error after the restart: %.2f nm\n", worst);
    T_ASSERT(worst < 1.0); /* the receiver's 5 s FSD cadence alone: up to 0.35 nm */
    lh_free(&h);
}

/* ---- the resume state (part of a restart of the link) ---------------------------------------- */

static void test_resume_file(void)
{
    lnk_resume x, y;
    char text[LNK_RESUME_MAX], back[LNK_RESUME_MAX];
    const char *path = "build/test-link-resume.state";
    size_t i, n = 0;
    int len;
    T_CASE("link resume state: format and parse");
    memset(&x, 0, sizeof x);
    for (i = 0; i < 40; i++)
        x.r.token[i] = (uint8_t)(i * 7u + 1u);
    x.r.len = 40;
    x.r.server.addr = sim_addr4(10, 0, 0, 1, 6810);
    for (i = 0; i < 32; i++)
        x.r.server.pub[i] = (uint8_t)(255u - i);
    x.r.session = 0x0001abcdef123456ull;
    x.r.cid = 1003;
    x.r.role = V2_ROLE_PILOT;
    memcpy(x.r.label, "DLH1", 5);
    x.r.expires = 1800000120;
    for (i = 0; i < 16; i++)
        x.salt[i] = (uint8_t)i;
    lnk_resume_check(x.salt, "pw", 2, x.check);
    len = lnk_resume_format(&x, text, sizeof text);
    T_ASSERT(len > 0);
    T_ASSERT(strstr(text, "openfsd-resume-v1\n") != NULL);
    T_ASSERT(strstr(text, "\nsession 0001abcdef123456\n") != NULL);
    T_ASSERT(strstr(text, "pw") == NULL);
    T_EQ_INT(lnk_resume_parse(text, (size_t)len, &y), 0);
    T_ASSERT(memcmp(&x, &y, sizeof x) == 0);
    T_CASE("link resume state: refused when malformed");
    T_EQ_INT(lnk_resume_parse("openfsd-resume-v2\n", 18, &y), -1);
    {
        /* each field missing in turn */
        static const char *const keys[] = {"server ", "session ", "cid ", "role ", "label ", "expires ", "check ",
                                           "token "};
        for (i = 0; i < sizeof keys / sizeof keys[0]; i++) {
            char cut[LNK_RESUME_MAX];
            const char *at = strstr(text, keys[i]), *nl = strchr(at, '\n');
            size_t a = (size_t)(at - text);
            memcpy(cut, text, a);
            memcpy(cut + a, nl + 1, strlen(nl + 1) + 1u);
            T_EQ_INT(lnk_resume_parse(cut, strlen(cut), &y), -1);
        }
    }
    T_CASE("link resume state: the file is owner-only, replaced, wiped and deleted");
    (void)keys_private_remove(path);
    T_EQ_INT(keys_private_read(path, back, sizeof back, &n), 1);
    T_EQ_INT(keys_private_write(path, text, (size_t)len), 0);
    T_EQ_INT(keys_private_write(path, text, (size_t)len), 0); /* replaces */
    T_EQ_INT(keys_private_read(path, back, sizeof back, &n), 0);
    T_EQ_INT((int)n, len);
    T_ASSERT(memcmp(back, text, n) == 0);
#ifndef _WIN32
    {
        struct stat st;
        T_EQ_INT(stat(path, &st), 0);
        T_EQ_INT((int)(st.st_mode & 0777), 0600);
        /* group or others able to read it: refused */
        T_EQ_INT(chmod(path, 0644), 0);
        T_EQ_INT(keys_private_read(path, back, sizeof back, &n), -1);
        T_EQ_INT(chmod(path, 0600), 0);
    }
#endif
    T_EQ_INT(keys_private_remove(path), 0);
    T_EQ_INT(keys_private_read(path, back, sizeof back, &n), 1);
    T_EQ_INT(keys_private_remove(path), 0); /* none: not an error */
}

/* A raw client core on the link harness's network. */
typedef struct {
    int online, resumed, tokens;
    uint64_t session;
} raw_ev;

static void raw_on_event(void *ud, v2c *c, const v2c_event *ev)
{
    raw_ev *r = ud;
    (void)c;
    if (ev->type == V2C_EV_ONLINE) {
        r->online++;
        r->resumed += ev->resumed;
        r->session = ev->session;
    } else if (ev->type == V2C_EV_TOKEN) {
        r->tokens++;
    }
}

static uint64_t raw_pump(sim *s, sim_node *n, uint64_t now)
{
    (void)s;
    return n->ud ? v2c_poll((v2c *)n->ud, now) : UINT64_MAX;
}

static v2c *raw_client(lh *h, raw_ev *r, uint16_t port, sim_node **node)
{
    v2c_config cc;
    v2c *c;
    tp_addr a = sim_addr4(10, 0, 3, 1, port);
    v2c_config_defaults(&cc);
    cc.servers[0].addr = h->saddr;
    memcpy(cc.servers[0].pub, h->key.pub, 32);
    cc.nservers = 1;
    cc.cid = 1006;
    cc.secret = "pw";
    cc.label = "RAW1";
    cc.on_event = raw_on_event;
    cc.ud = r;
    cc.random = sim_random_cb;
    cc.random_ud = &h->sm;
    c = v2c_new(&cc, h->sm.now);
    T_ASSERT(c != NULL);
    *node = sim_add(&h->sm, v2c_endpoint(c), &a, 0);
    (*node)->pump = raw_pump;
    (*node)->ud = c;
    return c;
}

/* The process dies: nothing more leaves its endpoint. */
static void raw_crash(sim_node *n, v2c *c)
{
    n->ep = NULL;
    n->ud = NULL;
    v2c_free(c);
}

static void test_client_resume(void)
{
    lh h;
    raw_ev r1, r2, r3;
    sim_node *n1, *n2, *n3;
    v2c *c1, *c2, *c3;
    v2c_resume tok, bad;
    long long unix_now;
    T_CASE("client core: the resume token survives a restart of its host");
    lh_init(&h, 41);
    memset(&r1, 0, sizeof r1);
    c1 = raw_client(&h, &r1, 41000, &n1);
    T_EQ_INT(v2c_resume_get(c1, h.sm.now, 0, &tok), -1); /* none before the login */
    T_EQ_INT(v2c_start(c1, h.sm.now), 0);
    lh_run(&h, 3 * SEC);
    T_EQ_INT(r1.online, 1);
    T_ASSERT(r1.tokens >= 1);
    unix_now = (h.unix_ms + (long long)(h.sm.now / 1000u)) / 1000;
    T_EQ_INT(v2c_resume_get(c1, h.sm.now, unix_now, &tok), 0);
    T_ASSERT(tok.len >= 16);
    T_ASSERT(tok.session == r1.session);
    T_ASSERT(memcmp(tok.server.pub, h.key.pub, 32) == 0);
    T_ASSERT(tok.expires >= unix_now + 100 && tok.expires <= unix_now + 300);
    T_EQ_STR(tok.label, "RAW1");
    T_ASSERT(v2c_secret_equal(c1, "pw", 2));
    T_ASSERT(!v2c_secret_equal(c1, "pX", 2));
    T_ASSERT(!v2c_secret_equal(c1, "pw2", 3));
    raw_crash(n1, c1);
    lh_run(&h, 5 * SEC);

    T_CASE("client core: refused tokens: expired, another account");
    memset(&r2, 0, sizeof r2);
    c2 = raw_client(&h, &r2, 41001, &n2);
    unix_now = (h.unix_ms + (long long)(h.sm.now / 1000u)) / 1000;
    bad = tok;
    bad.expires = unix_now;
    T_EQ_INT(v2c_resume_set(c2, &bad, unix_now), -1);
    bad = tok;
    bad.cid = 1007;
    T_EQ_INT(v2c_resume_set(c2, &bad, unix_now), -1);
    T_CASE("client core: a new process resumes the same session");
    T_EQ_INT(v2c_resume_set(c2, &tok, unix_now), 0);
    T_EQ_INT(v2c_start(c2, h.sm.now), 0);
    lh_run(&h, 3 * SEC);
    T_EQ_INT(r2.online, 1);
    T_EQ_INT(r2.resumed, 1);
    T_ASSERT(r2.session == tok.session);
    T_CASE("client core: a used token falls back to a normal login");
    memset(&r3, 0, sizeof r3);
    c3 = raw_client(&h, &r3, 41002, &n3);
    T_EQ_INT(v2c_resume_set(c3, &tok, unix_now), 0); /* the server refuses it: used */
    T_EQ_INT(v2c_start(c3, h.sm.now), 0);
    lh_run(&h, 5 * SEC);
    T_EQ_INT(r3.online, 1);
    T_EQ_INT(r3.resumed, 0);
    T_ASSERT(r3.session != tok.session);
    T_CASE("client core: no token after a logoff");
    v2c_stop(c2, h.sm.now);
    T_EQ_INT(v2c_resume_get(c2, h.sm.now, unix_now, &bad), -1);
    lh_run(&h, 1 * SEC);
    n2->ud = NULL;
    n2->ep = NULL;
    v2c_free(c2);
    n3->ud = NULL;
    n3->ep = NULL;
    v2c_free(c3);
    lh_free(&h);
}

static void test_link_resume(void)
{
    lh h;
    lt *a, *a2, *a3;
    lnk_resume saved;
    uint64_t sid;
    T_CASE("link: resume state saved while online");
    lh_init(&h, 43);
    h.keep_resume = 1;
    a = lh_link(&h, 0);
    lt_login(a, "$IDDLH1:SERVER:de1e:vPilot:3:8:1003:12345", "#APDLH1:SERVER:1003:pw:1:101:16:Pilot A");
    lh_run(&h, 3 * SEC);
    T_ASSERT(lnk_online(a->l));
    sid = v2c_session(lnk_v2c(a->l));
    T_ASSERT(a->saves >= 1);
    T_ASSERT(a->saved.r.session == sid);
    T_EQ_STR(a->saved.r.label, "DLH1");
    saved = a->saved;
    T_CASE("link: a restarted link resumes the session (same CID, callsign, password)");
    lnk_free(a->l); /* a crash: no logoff (the endpoint is gone before it could send one) */
    a->l = NULL;
    lh_run(&h, 3 * SEC);
    h.resume = &saved;
    a2 = lh_link(&h, 0);
    lt_login(a2, "$IDDLH1:SERVER:de1e:vPilot:3:8:1003:12345", "#APDLH1:SERVER:1003:pw:1:101:16:Pilot A");
    lh_run(&h, 3 * SEC);
    T_ASSERT(lnk_online(a2->l));
    T_ASSERT(v2c_session(lnk_v2c(a2->l)) == sid);
    {
        lnk_stats st;
        lnk_get_stats(a2->l, &st);
        T_EQ_INT((int)st.resumes, 1);
    }
    T_CASE("link: the saved state is not used with another password");
    saved = a2->saved; /* valid now: misused, it would take the session over without a password */
    h.resume = &saved;
    a3 = lh_link(&h, 0);
    lt_login(a3, "$IDDLH1:SERVER:de1e:vPilot:3:8:1003:12345", "#APDLH1:SERVER:1003:pX:1:101:16:Pilot A");
    lh_run(&h, 3 * SEC);
    T_EQ_INT(a3->closed, 1); /* a normal login with the wrong password: refused */
    T_ASSERT(lnk_online(a2->l));
    T_CASE("link: clean logoff forgets the resume state");
    lt_send(a2, "#DPDLH1:1003");
    T_EQ_INT(a2->clears, 1);
    h.resume = NULL;
    lh_free(&h);
}


/* ---- the hold: the FSD client goes, the session waits ------------------------------------------ */

/* Latitude of the last "@N:<cs>:" line received since mark; -1000 if none. */
static double last_lat(const lt *t, size_t mark, const char *cs)
{
    char prefix[32];
    size_t i = mark, plen;
    double lat = -1000.0;
    snprintf(prefix, sizeof prefix, "@N:%s:", cs);
    plen = strlen(prefix);
    while (i < t->rx.len) {
        const char *nl = memchr(t->rx.p + i, '\n', t->rx.len - i);
        size_t end = nl ? (size_t)(nl - t->rx.p) : t->rx.len;
        if (end - i > plen && memcmp(t->rx.p + i, prefix, plen) == 0) {
            /* @N:CS:SQK:RATING:LAT:... */
            const char *p = t->rx.p + i, *e = t->rx.p + end, *q;
            int k;
            double v;
            for (k = 0; k < 4 && p < e; k++) {
                q = memchr(p, ':', (size_t)(e - p));
                p = q ? q + 1 : e;
            }
            q = memchr(p, ':', (size_t)(e - p));
            if (k == 4 && q != NULL && slice_to_double(slice_make(p, (size_t)(q - p)), &v) == 0)
                lat = v;
        }
        i = end + 1u;
    }
    return lat;
}

static int srv_sessions(lh *h)
{
    v2srv_stats st;
    v2srv_get_stats(h->v, &st);
    return (int)st.sessions;
}

static const char HOLD_ID[] = "$IDDLH1:SERVER:de1e:vPilot:3:8:1003:12345";
static const char HOLD_AP[] = "#APDLH1:SERVER:1003:pw:1:101:16:Pilot A";

static void test_link_hold(void)
{
    lh h;
    lt *a, *b, *c;
    size_t mark, bmark;
    uint64_t sid;
    double lat0, lat1, lat2;
    int i;
    lnk_stats st;
    char line[512];
    T_CASE("link hold: the FSD client drops; the session stays and stops moving");
    lh_init(&h, 47);
    h.hold_ms = 60000;
    a = lh_link(&h, 0);
    b = lh_link(&h, 0);
    lt_login(a, HOLD_ID, HOLD_AP);
    lt_login(b, "$IDBAW1:SERVER:de1e:vPilot:3:8:1004:12345", "#APBAW1:SERVER:1004:pw:1:101:16:Pilot B");
    lh_run(&h, 3 * SEC);
    lt_send(a, "$FPDLH1:SERVER:I:B738/M:420:EDDF:1200:1200:FL350:EGLL:01:15:02:30:EDDK:+VFPS+/V/PBN/A1:ANEKI");
    /* DLH1 flies north at 432 kt (0.01 degrees in 5 s) */
    for (i = 0; i < 6; i++) {
        lt_send(a, "@N:DLH1:1200:1:%.7f:8.0000000:10000:432:%u:0", 50.0 + 0.01 * i, pbh_of(0, 0));
        pilot_at(b, "BAW1", 50.0, 8.1, 10000, 01201);
        lh_run(&h, 5 * SEC);
    }
    sid = v2c_session(lnk_v2c(a->l));
    T_ASSERT(sid != 0);
    T_EQ_INT(lt_count(b, 0, "#APDLH1:"), 1);
    lnk_client_close(a->l, lt_now(a));
    T_ASSERT(lnk_holding(a->l));
    T_EQ_STR(lnk_callsign(a->l), "DLH1");
    bmark = b->rx.len;
    for (i = 0; i < 2; i++) {
        pilot_at(b, "BAW1", 50.0, 8.1, 10000, 01201);
        lh_run(&h, 5 * SEC);
    }
    lat0 = last_lat(b, bmark, "DLH1");
    bmark = b->rx.len;
    for (i = 0; i < 4; i++) {
        pilot_at(b, "BAW1", 50.0, 8.1, 10000, 01201);
        lh_run(&h, 5 * SEC);
    }
    lat1 = last_lat(b, bmark, "DLH1");
    /* Last report 50.05 at 432 kt, 5 s before the drop: it stops near 50.06.
     * Flown on, it would be near 50.11 by now. */
    T_ASSERT(lat0 > 50.055 && lat0 < 50.065);
    T_ASSERT(lat1 > lat0 - 0.0005 && lat1 < lat0 + 0.0005);
    T_EQ_INT(lt_count(b, 0, "#DPDLH1"), 0);
    T_ASSERT(v2c_online(lnk_v2c(a->l)));

    T_CASE("link hold: the client logs in again and sees what a fresh connect shows");
    mark = a->rx.len;
    bmark = b->rx.len;
    lt_login(a, HOLD_ID, HOLD_AP);
    T_ASSERT(!lnk_holding(a->l));
    T_ASSERT(lnk_online(a->l));
    T_ASSERT(v2c_session(lnk_v2c(a->l)) == sid);
    T_EQ_INT(lt_count(a, mark, "#APBAW1:"), 1);
    T_EQ_INT(lt_count(a, mark, "$FPDLH1:"), 1);
    a->seen = mark;
    T_EQ_INT(lt_expect(a, "$FPDLH1:", line, sizeof line), 0);
    T_ASSERT(strstr(line, ":EGLL:") != NULL && strstr(line, "ANEKI") != NULL);
    for (i = 0; i < 2; i++) {
        pilot_at(a, "DLH1", 50.2, 8.0, 10000, 01200);
        pilot_at(b, "BAW1", 50.0, 8.1, 10000, 01201);
        lh_run(&h, 5 * SEC);
    }
    T_ASSERT(lt_count(a, mark, "@N:BAW1:") >= 1);
    lat2 = last_lat(b, bmark, "DLH1");
    T_ASSERT(lat2 > 50.19 && lat2 < 50.21); /* a jump receivers snap to */
    T_EQ_INT(lt_count(b, bmark, "#DPDLH1"), 0);
    T_EQ_INT(lt_count(b, bmark, "#APDLH1"), 0);
    lnk_get_stats(a->l, &st);
    T_EQ_INT((int)st.holds, 1);
    T_EQ_INT((int)st.reattaches, 1);

    T_CASE("link hold: a login with another password ends the held session");
    lnk_client_close(a->l, lt_now(a));
    T_ASSERT(lnk_holding(a->l));
    lt_login(a, HOLD_ID, "#APDLH1:SERVER:1003:pX:1:101:16:Pilot A");
    T_ASSERT(!lnk_holding(a->l));
    lh_run(&h, 3 * SEC);
    T_EQ_INT(a->closed, 1); /* the server refused the new login */
    T_EQ_INT(lt_count(b, bmark, "#DPDLH1"), 1);
    T_EQ_INT(srv_sessions(&h), 1);

    T_CASE("link hold: a clean logoff ends the session at once");
    c = lh_link(&h, 0);
    lt_login(c, "$IDDLH2:SERVER:de1e:vPilot:3:8:1005:12345", "#APDLH2:SERVER:1005:pw:1:101:16:Pilot C");
    lh_run(&h, 3 * SEC);
    T_EQ_INT(srv_sessions(&h), 2);
    lt_send(c, "#DPDLH2:1005");
    T_ASSERT(!lnk_holding(c->l));
    lh_run(&h, 2 * SEC);
    T_EQ_INT(srv_sessions(&h), 1);

    T_CASE("link hold: the session logs off when the hold runs out");
    lt_login(c, "$IDDLH2:SERVER:de1e:vPilot:3:8:1005:12345", "#APDLH2:SERVER:1005:pw:1:101:16:Pilot C");
    lh_run(&h, 3 * SEC);
    T_EQ_INT(srv_sessions(&h), 2);
    lnk_client_close(c->l, lt_now(c));
    lh_run(&h, 59 * SEC);
    T_ASSERT(lnk_holding(c->l));
    T_EQ_INT(srv_sessions(&h), 2);
    lh_run(&h, 3 * SEC);
    T_ASSERT(!lnk_holding(c->l));
    T_EQ_INT(srv_sessions(&h), 1);
    lh_free(&h);
}

/* The link's stored P2P choice reaches the client core: two FSD clients in
 * one group go direct, a third with another code does not. */
static int link_direct_peers(lt *t)
{
    v2c_peer_info pi[8];
    size_t i, n = v2c_peers(lnk_v2c(t->l), pi, 8);
    int d = 0;
    for (i = 0; i < n; i++)
        d += pi[i].path == V2_PATH_DIRECT;
    return d;
}

static void test_link_p2p(void)
{
    lh h;
    lt *a, *b, *c;
    size_t mark;
    int i;
    T_CASE("link: the stored P2P choice (my group) gives FSD clients direct peers");
    lh_init(&h, 23);
    h.p2p_set = 1;
    h.p2p = V2_P2P_GROUP;
    h.p2p_group = "wing1";
    a = lh_link(&h, 1);
    b = lh_link(&h, 1);
    h.p2p_group = "wing2";
    c = lh_link(&h, 1);
    lt_login(a, "$IDDLH1:SERVER:de1e:vPilot:3:8:1003:12345", "#APDLH1:SERVER:1003:pw:1:101:16:Pilot A");
    lt_login(b, "$IDBAW1:SERVER:de1e:vPilot:3:8:1004:12345", "#APBAW1:SERVER:1004:pw:1:101:16:Pilot B");
    lt_login(c, "$IDAFR1:SERVER:de1e:vPilot:3:8:1005:12345", "#APAFR1:SERVER:1005:pw:1:101:16:Pilot C");
    lh_run(&h, 3 * SEC);
    for (i = 0; i < 60; i++) {
        pilot_at(a, "DLH1", 50.0, 8.0 + 0.00001 * i, 3000, 01200);
        pilot_at(b, "BAW1", 50.01, 8.0, 3000, 01201);
        pilot_at(c, "AFR1", 50.005, 8.0, 3000, 01202);
        lh_run(&h, 200 * MS);
    }
    T_EQ_INT(link_direct_peers(a), 1);
    T_EQ_INT(link_direct_peers(b), 1);
    T_EQ_INT(link_direct_peers(c), 0);
    T_EQ_INT(v2c_p2p_mode(lnk_v2c(a->l)), V2_P2P_GROUP);
    mark = b->rx.len;
    for (i = 0; i < 60; i++) {
        pilot_at(a, "DLH1", 50.0, 8.001 + 0.0001 * i, 3000, 01200);
        pilot_at(b, "BAW1", 50.01, 8.0, 3000, 01201);
        lh_run(&h, 200 * MS);
    }
    {
        v2c_peer_info pi[4];
        T_EQ_INT((int)v2c_peers(lnk_v2c(b->l), pi, 4), 1);
        T_ASSERT(pi[0].states_rx >= 5); /* a's states arrive on the direct path */
    }
    T_ASSERT(lt_count(b, mark, "@N:DLH1:") >= 2); /* and reach the FSD client */
    T_ASSERT(lt_count(c, 0, "@N:DLH1:") >= 1);    /* c sees a through the server */
    lh_free(&h);
}

/* ---- fidelity: the same sessions through link + v2 and through the FSD server ------------ */

typedef struct {
    const char *cs;
    int cid;
    int atc;
    int rev;
    const char *id;
    const char *add;
} prof;

typedef struct {
    uint32_t t;   /* ms */
    int who;
    unsigned seq;
    char line[300];
} step;

typedef struct {
    step *s;
    size_t n, cap;
} script;

static void sc_add(script *sc, uint32_t t, int who, const char *fmt, ...) OPENFSD_PRINTF(4, 5);
static void sc_add(script *sc, uint32_t t, int who, const char *fmt, ...)
{
    va_list ap;
    step *st;
    if (sc->n == sc->cap) {
        sc->cap = sc->cap ? sc->cap * 2u : 256u;
        sc->s = realloc(sc->s, sc->cap * sizeof *sc->s);
        T_ASSERT(sc->s != NULL);
    }
    st = &sc->s[sc->n];
    st->t = t;
    st->who = who;
    st->seq = (unsigned)sc->n++;
    va_start(ap, fmt);
    (void)vsnprintf(st->line, sizeof st->line, fmt, ap);
    va_end(ap);
}

static int step_cmp(const void *a, const void *b)
{
    const step *x = a, *y = b;
    if (x->t != y->t)
        return x->t < y->t ? -1 : 1;
    return x->seq < y->seq ? -1 : x->seq > y->seq;
}

#define NP 4
static const prof PROFS[NP] = {
    {"DLH123", 1003, 0, 101, "$IDDLH123:SERVER:de1e:vPilot:3:8:1003:12345",
     "#APDLH123:SERVER:1003:pw:1:101:16:Pilot V"},
    {"BAW456", 1004, 0, 101, "$IDBAW456:SERVER:de1e:xPilot:2:0:1004:12345",
     "#APBAW456:SERVER:1004:pw:1:101:2:Pilot X"},
    {"EDDF_TWR", 1005, 1, 100, "$IDEDDF_TWR:SERVER:5fc3:VRC:1:4:1005:12345", "#AAEDDF_TWR:SERVER:Ctl R:1005:pw:5:100"},
    {"EDDF_APP", 1006, 1, 100, "$IDEDDF_APP:SERVER:5fc3:vatSys:1:0:1006:12345",
     "#AAEDDF_APP:SERVER:Ctl S:1006:pw:5:100"},
};

/* A pilot flying north along lon 8.55 from lat0 at gs (kt), from t0 to t1,
 * as the client sends it: @ every 5 s (+ #SL for rev 101), ^ every 200 ms
 * between fast0 and fast1; then parked (gs 0) with #ST. */
static void sc_pilot(script *sc, int who, uint32_t t0, uint32_t t1, double lat0, int gs, int squawk_change_at,
                     uint32_t fast0, uint32_t fast1)
{
    const prof *p = &PROFS[who];
    uint32_t t;
    double mps = gs * 0.514444;
    for (t = t0; t <= t1; t += 200) {
        double lat = lat0 + mps * (double)(t - t0) / 1000.0 / 1852.0 / 60.0;
        int sq = (squawk_change_at > 0 && t >= (uint32_t)squawk_change_at) ? 04321 : 02000;
        int moving = t + 10000u < t1;
        if (!moving)
            lat = lat0 + mps * (double)(t1 - 10000u - t0) / 1000.0 / 1852.0 / 60.0;
        if ((t - t0) % 5000u == 0) {
            sc_add(sc, t, who, "@N:%s:%04o:1:%.7f:8.5500000:3000:%d:%u:0", p->cs, sq, lat, moving ? gs : 0,
                   pbh_of(0, 0));
            if (p->rev >= 101) {
                if (moving)
                    sc_add(sc, t, who, "#SL%s:%.7f:8.5500000:3000.00:2900.00:%u:0.0000:0.0000:%.4f:0.0000:0.0000:0.0000:0.00",
                           p->cs, lat, pbh_of(0, 0), mps);
                else
                    sc_add(sc, t, who, "#ST%s:%.7f:8.5500000:3000.00:2900.00:%u:0.00", p->cs, lat, pbh_of(0, 0));
            }
        } else if (p->rev >= 101 && moving && t >= fast0 && t < fast1) {
            sc_add(sc, t, who, "^%s:%.7f:8.5500000:3000.00:2900.00:%u:0.0000:0.0000:%.4f:0.0000:0.0000:0.0000:0.00",
                   p->cs, lat, pbh_of(0, 0), mps);
        }
    }
}

static void build_script(script *sc)
{
    uint32_t t;
    int i;
    memset(sc, 0, sizeof *sc);
    for (i = 0; i < NP; i++) {
        sc_add(sc, (uint32_t)i * 50u, i, "%s", PROFS[i].id);
        sc_add(sc, (uint32_t)i * 50u + 10u, i, "%s", PROFS[i].add);
    }
    /* vatSys asks for its own ATC status once logged in */
    sc_add(sc, 1000, 3, "$CQEDDF_APP:SERVER:ATC:EDDF_APP");
    /* controllers: % every 5 s (VRC) and 15 s (vatSys) */
    for (t = 1500; t <= 60000; t += 5000)
        sc_add(sc, t, 2, "%%EDDF_TWR:19900:4:50:5:50.0333:8.5706:364");
    for (t = 1500; t <= 60000; t += 15000)
        sc_add(sc, t, 3, "%%EDDF_APP:20085:5:150:5:50.0333:8.5706:364");
    /* pilots near the airport (well within 2 nm of each other) */
    sc_pilot(sc, 0, 2000, 60000, 50.0300, 140, 30000, 4000, 60000);
    sc_pilot(sc, 1, 2100, 60100, 50.0320, 120, 0, 4000, 60000);
    /* flight plan, and the controller fetches it */
    sc_add(sc, 5000, 0,
           "$FPDLH123:SERVER:I:B738/M:420:EDDF:1200:1200:FL350:EGLL:01:15:02:30:EDDK:+VFPS+/V/PBN/A1:ANEKI Y163 NATOR");
    sc_add(sc, 8000, 2, "$CQEDDF_TWR:SERVER:FP:DLH123");
    /* client queries and their answers */
    sc_add(sc, 9000, 0, "$CQDLH123:EDDF_TWR:RN");
    sc_add(sc, 9500, 2, "$CREDDF_TWR:DLH123:RN:Ctl R::5");
    sc_add(sc, 10000, 1, "$CQBAW456:DLH123:CAPS");
    sc_add(sc, 10500, 0, "$CRDLH123:BAW456:CAPS:VERSION=1:ATCINFO=1:MODELDESC=1:ACCONFIG=1:VISUPDATE=1");
    sc_add(sc, 11000, 2, "$CQEDDF_TWR:SERVER:CAPS");
    sc_add(sc, 11200, 0, "$CQDLH123:SERVER:IP");
    /* text: private, and on frequency */
    sc_add(sc, 12000, 0, "#TMDLH123:EDDF_TWR:request taxi");
    sc_add(sc, 12500, 2, "#TMEDDF_TWR:DLH123:taxi via N");
    sc_add(sc, 13000, 2, "#TMEDDF_TWR:@19900:all stations, ATIS B");
    /* ATC handoff and controller coordination */
    sc_add(sc, 14000, 2, "$HOEDDF_TWR:EDDF_APP:DLH123");
    sc_add(sc, 15000, 3, "$HAEDDF_APP:EDDF_TWR:DLH123");
    sc_add(sc, 16000, 2, "#PCEDDF_TWR:EDDF_APP:CCP:SC:DLH123:H");
    /* a query for someone who does not exist */
    sc_add(sc, 17000, 0, "#TMDLH123:NOBODY:hello?");
    /* pilot B leaves at the end */
    sc_add(sc, 61000, 1, "#DPBAW456:1004");
    qsort(sc->s, sc->n, sizeof *sc->s, step_cmp);
}

/* ---- reference: openfsd's FSD server -------------------------------------------------------- */

static void ref_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    l_auth(ctx, cid, secret, len, out);
}

static void ref_drain(tclient *c, buf *rx)
{
    tc_drain(c);
    buf_put(rx, c->in, c->n);
    c->n = 0;
}

static void run_reference(const script *sc, buf rx[NP])
{
    env e;
    fsd_config cfg;
    tclient c[NP];
    size_t i;
    int k;
    env_config(&cfg);
    cfg.auth = ref_auth;
    T_EQ_INT(env_start_cfg(&e, &cfg), 0);
    for (k = 0; k < NP; k++)
        c[k].s = SOCK_INVALID;
    for (i = 0; i < sc->n; i++) {
        const step *st = &sc->s[i];
        if (c[st->who].s == SOCK_INVALID) {
            tc_connect(&e, &c[st->who]);
            pump(&e, 3);
        }
        tc_send(&e, &c[st->who], st->line);
        for (k = 0; k < NP; k++)
            if (c[k].s != SOCK_INVALID)
                ref_drain(&c[k], &rx[k]);
    }
    pump(&e, 30);
    for (k = 0; k < NP; k++)
        if (c[k].s != SOCK_INVALID) {
            ref_drain(&c[k], &rx[k]);
            tc_close(&c[k]);
        }
    env_stop(&e);
}

/* ---- the same through links ------------------------------------------------------------------ */

static void run_links(const script *sc, buf rx[NP], uint64_t seed)
{
    lh h;
    lt *t[NP];
    size_t i;
    int k;
    uint64_t start;
    lh_init(&h, seed);
    for (k = 0; k < NP; k++)
        t[k] = lh_link(&h, 0);
    start = h.sm.now;
    for (i = 0; i < sc->n; i++) {
        const step *st = &sc->s[i];
        uint64_t at = start + (uint64_t)st->t * MS;
        if (at > h.sm.now)
            (void)sim_run(&h.sm, at, NULL, NULL);
        if (!lnk_client_connected(t[st->who]->l) && t[st->who]->closed == 0)
            lnk_client_open(t[st->who]->l, lt_now(t[st->who]));
        lt_send(t[st->who], "%s", st->line);
    }
    lh_run(&h, 8 * SEC);
    for (k = 0; k < NP; k++)
        buf_put(&rx[k], t[k]->rx.p, t[k]->rx.len);
    lh_free(&h);
}

/* ---- comparison ----------------------------------------------------------------------------- */

typedef struct {
    char line[400];
} rline;

typedef struct {
    rline *l;
    size_t n, cap;
} lines;

static void lines_of(const buf *b, lines *out)
{
    size_t i = 0;
    memset(out, 0, sizeof *out);
    while (i < b->len) {
        const char *nl = memchr(b->p + i, '\n', b->len - i);
        size_t end = nl ? (size_t)(nl - b->p) : b->len, len = end - i;
        if (len > 0 && b->p[end - 1] == '\r')
            len--;
        if (out->n == out->cap) {
            out->cap = out->cap ? out->cap * 2u : 256u;
            out->l = realloc(out->l, out->cap * sizeof *out->l);
            T_ASSERT(out->l != NULL);
        }
        if (len >= sizeof out->l[0].line)
            len = sizeof out->l[0].line - 1u;
        memcpy(out->l[out->n].line, b->p + i, len);
        out->l[out->n].line[len] = '\0';
        out->n++;
        i = end + 1u;
    }
}

static int is_position(const char *s)
{
    return s[0] == '@' || s[0] == '^' || s[0] == '%' || strncmp(s, "#SL", 3) == 0 || strncmp(s, "#ST", 3) == 0;
}

/* Documented differences (docs/link.md, "What each client sees"), applied to
 * both sides before comparing:
 *   D1  $DI: the challenge is random;
 *   D2  #AP of others: the FSD revision field is 101 behind a link (v2 does
 *       not carry the FSD revision of other clients);
 *   D3  positions are compared by kind and value, not byte for byte;
 *   D4  order across senders differs (the link announces someone when they
 *       come into view): compared as multisets. */
static void normalize(char *s)
{
    if (strncmp(s, "$DISERVER:CLIENT:", 17) == 0) {
        char *c = strrchr(s, ':');
        if (c)
            c[1] = '\0';
    } else if (strncmp(s, "$CRSERVER:", 10) == 0 && strstr(s, ":IP:") != NULL) {
        strstr(s, ":IP:")[4] = '\0'; /* D5: the address differs between the two setups */
    } else if (strncmp(s, "#AP", 3) == 0) {
        /* #AP<cs>:SERVER:<cid>::<rating>:<rev>:<sim>:<name> */
        char *p = s;
        int f;
        for (f = 0; f < 5 && p; f++)
            p = strchr(p + 1, ':');
        if (p && strncmp(p + 1, "10", 2) == 0 && p[4] == ':')
            memcpy(p + 1, "1xx", 3);
    }
}

/* Lines one side has and the other does not, for documented reasons:
 *   D4  #AP/#AA of everyone in view: the FSD server announces a client to
 *       everyone once, at its login; a link announces each one when it
 *       comes into view (also those who logged in earlier);
 *   D6  $SF 0: the server's demand drops when the nearby aircraft leaves,
 *       the FSD server re-evaluates only on the next position. */
static int explained(const char *s, int link_only)
{
    if (link_only && (strncmp(s, "#AP", 3) == 0 || strncmp(s, "#AA", 3) == 0))
        return 1;
    if (strncmp(s, "$SFSERVER:", 10) == 0 && s[strlen(s) - 1] == '0')
        return 1;
    return 0;
}

static int line_cmp(const void *a, const void *b) { return strcmp(((const rline *)a)->line, ((const rline *)b)->line); }

typedef struct {
    char who[16];
    char kind[4];
    int n;
    double lat, lon;
    int alt, squawk;
} posagg;

static void agg_positions(const lines *L, posagg *agg, int *nagg, int cap)
{
    size_t i;
    *nagg = 0;
    for (i = 0; i < L->n; i++) {
        const char *s = L->l[i].line;
        char kind[4], who[16];
        const char *body;
        int k;
        double lat = 0, lon = 0;
        int alt = 0, sq = -1;
        if (!is_position(s))
            continue;
        if (s[0] == '@') {
            /* @N:cs:sq:rating:lat:lon:alt:... */
            char cs[16];
            unsigned sqo;
            snprintf(kind, sizeof kind, "@");
            if (sscanf(s + 3, "%15[^:]:%o:%*d:%lf:%lf:%d", cs, &sqo, &lat, &lon, &alt) != 5)
                continue;
            snprintf(who, sizeof who, "%s", cs);
            sq = (int)sqo;
        } else {
            size_t kl = s[0] == '#' ? 3u : 1u;
            memcpy(kind, s, kl);
            kind[kl] = '\0';
            body = s + kl;
            {
                const char *c = strchr(body, ':');
                size_t wl = c ? (size_t)(c - body) : 0;
                if (wl == 0 || wl >= sizeof who)
                    continue;
                memcpy(who, body, wl);
                who[wl] = '\0';
                if (s[0] == '%') {
                    int f;
                    const char *p = c;
                    for (f = 0; f < 4 && p; f++)
                        p = strchr(p + 1, ':');
                    if (p == NULL || sscanf(p + 1, "%lf:%lf", &lat, &lon) != 2)
                        continue;
                } else if (sscanf(c + 1, "%lf:%lf:%d", &lat, &lon, &alt) != 3) {
                    continue;
                }
            }
        }
        for (k = 0; k < *nagg; k++)
            if (strcmp(agg[k].who, who) == 0 && strcmp(agg[k].kind, kind) == 0)
                break;
        if (k == *nagg) {
            if (*nagg == cap)
                continue;
            memset(&agg[k], 0, sizeof agg[k]);
            snprintf(agg[k].who, sizeof agg[k].who, "%s", who);
            snprintf(agg[k].kind, sizeof agg[k].kind, "%s", kind);
            (*nagg)++;
        }
        agg[k].n++;
        agg[k].lat = lat;
        agg[k].lon = lon;
        agg[k].alt = alt;
        agg[k].squawk = sq;
    }
}

/* Unexplained differences for one receiver; each is printed. */
static int compare_receiver(const char *name, const buf *ref, const buf *lnk_rx)
{
    lines R, L;
    size_t i, j;
    int bad = 0, nr, nl, k, m;
    posagg ar[32], al[32];
    lines_of(ref, &R);
    lines_of(lnk_rx, &L);
    for (i = 0; i < R.n; i++)
        normalize(R.l[i].line);
    for (i = 0; i < L.n; i++)
        normalize(L.l[i].line);
    /* non-position lines as multisets */
    qsort(R.l, R.n, sizeof *R.l, line_cmp);
    qsort(L.l, L.n, sizeof *L.l, line_cmp);
    i = j = 0;
    while (i < R.n || j < L.n) {
        int c;
        if (i < R.n && is_position(R.l[i].line)) {
            i++;
            continue;
        }
        if (j < L.n && is_position(L.l[j].line)) {
            j++;
            continue;
        }
        c = i >= R.n ? 1 : j >= L.n ? -1 : strcmp(R.l[i].line, L.l[j].line);
        if (c == 0) {
            i++;
            j++;
        } else if (c < 0 && explained(R.l[i].line, 0)) {
            fprintf(stderr, "  fidelity %s: explained, only from the FSD server: %s\n", name, R.l[i++].line);
        } else if (c > 0 && explained(L.l[j].line, 1)) {
            fprintf(stderr, "  fidelity %s: explained, only from the link: %s\n", name, L.l[j++].line);
        } else if (c < 0) {
            fprintf(stderr, "  fidelity %s: only from the FSD server: %s\n", name, R.l[i++].line);
            bad++;
        } else {
            fprintf(stderr, "  fidelity %s: only from the link:       %s\n", name, L.l[j++].line);
            bad++;
        }
    }
    /* positions: every kind from every sender the FSD server relayed, and
     * where it ended up, within tolerance */
    agg_positions(&R, ar, &nr, 32);
    agg_positions(&L, al, &nl, 32);
    for (k = 0; k < nr; k++) {
        for (m = 0; m < nl; m++)
            if (strcmp(ar[k].who, al[m].who) == 0 && strcmp(ar[k].kind, al[m].kind) == 0)
                break;
        if (m == nl) {
            /* #SL from a sender at rest becomes #ST (and the other way) */
            fprintf(stderr, "  fidelity %s: no %s from %s through the link\n", name, ar[k].kind, ar[k].who);
            bad++;
            continue;
        }
        if (ar[k].lat - al[m].lat > 0.002 || al[m].lat - ar[k].lat > 0.002 || ar[k].lon - al[m].lon > 0.002 ||
            al[m].lon - ar[k].lon > 0.002 || ar[k].alt - al[m].alt > 100 || al[m].alt - ar[k].alt > 100 ||
            ar[k].squawk != al[m].squawk) {
            fprintf(stderr, "  fidelity %s: %s %s ends at %.5f %.5f %d %04o, through the link %.5f %.5f %d %04o\n",
                    name, ar[k].kind, ar[k].who, ar[k].lat, ar[k].lon, ar[k].alt, (unsigned)ar[k].squawk, al[m].lat,
                    al[m].lon, al[m].alt, (unsigned)al[m].squawk);
            bad++;
        }
    }
    for (m = 0; m < nl; m++) {
        for (k = 0; k < nr; k++)
            if (strcmp(ar[k].who, al[m].who) == 0 && strcmp(ar[k].kind, al[m].kind) == 0)
                break;
        if (k == nr) {
            fprintf(stderr, "  fidelity %s: %d x %s from %s only through the link\n", name, al[m].n, al[m].kind,
                    al[m].who);
            bad++;
        }
    }
    free(R.l);
    free(L.l);
    return bad;
}

static void test_fidelity(void)
{
    script sc;
    buf ref[NP], lk[NP];
    int k, bad = 0;
    T_CASE("link fidelity: vPilot, xPilot, VRC, vatSys sessions, link vs FSD server");
    build_script(&sc);
    for (k = 0; k < NP; k++) {
        buf_init(&ref[k], 16u << 20);
        buf_init(&lk[k], 16u << 20);
    }
    run_reference(&sc, ref);
    log_set_level(LOG_DEBUG);
    run_links(&sc, lk, 21);
    log_set_level(LOG_ERROR);
    for (k = 0; k < NP; k++) {
        int b = compare_receiver(PROFS[k].cs, &ref[k], &lk[k]);
        bad += b;
    }
    T_EQ_INT(bad, 0);
    for (k = 0; k < NP; k++) {
        buf_free(&ref[k]);
        buf_free(&lk[k]);
    }
    free(sc.s);
}

/* ---- the public API over real sockets ------------------------------------------------------- */

static void test_olink_api(void)
{
    olink_config cfg;
    olink *k;
    char err[128];
    T_CASE("olink: config checks and loopback-only listen");
    olink_config_init(&cfg);
    T_EQ_INT((int)cfg.abi, OLINK_ABI);
    T_ASSERT(olink_new(&cfg, err, sizeof err) == NULL);
    T_ASSERT(strstr(err, "no server") != NULL);
    cfg.join_link = "openfsd://bad";
    T_ASSERT(olink_new(&cfg, err, sizeof err) == NULL);
    cfg.join_link = NULL;
    cfg.server = "127.0.0.1:6810";
    cfg.server_key = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
    k = olink_new(&cfg, err, sizeof err);
    if (k == NULL) {
        fprintf(stderr, "  olink_new: %s\n", err);
        T_ASSERT(k != NULL);
        return;
    }
    T_EQ_INT(olink_listen(k, "0.0.0.0:0"), -1);
    T_EQ_INT(olink_listen(k, ":0"), -1);
    T_EQ_INT(olink_listen(k, "10.1.2.3:0"), -1);
    T_ASSERT(olink_listen(k, "127.0.0.1:0") > 0);
    T_CASE("olink: in-process client gets $DI");
    T_EQ_INT(olink_client_open(k), 0);
    T_EQ_INT(olink_client_open(k), -1);
    T_EQ_INT(olink_run(k, 10), 0);
    T_EQ_INT(olink_client_close(k), 0);
    T_EQ_INT(olink_client_write(k, "x", 1), -1);
    T_EQ_INT(olink_run(k, 10), 0);
    olink_stop(k);
    T_EQ_INT(olink_run(k, 0), -1);
    olink_free(k);

    T_CASE("olink: ABI 2 defaults; an ABI 1 config is still accepted");
    olink_config_init(&cfg);
    T_EQ_INT(cfg.hold_s, 60);
    T_ASSERT(cfg.resume_file == NULL);
    cfg.abi = 1;
    cfg.server = "127.0.0.1:6810";
    cfg.server_key = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
    k = olink_new(&cfg, err, sizeof err);
    T_ASSERT(k != NULL);
    olink_free(k);

    T_CASE("olink: ABI 3 login account and group code");
    {
        static char longpw[1100];
        olink_config_init(&cfg);
        T_EQ_INT((long long)cfg.abi, 3);
        T_EQ_INT((long long)cfg.login_cid, 0);
        T_ASSERT(cfg.login_password == NULL && cfg.p2p_group == NULL);
        cfg.server = "127.0.0.1:6810";
        cfg.server_key = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
        cfg.login_cid = 1003;
        cfg.login_password = "pw";
        cfg.login_name = "Launcher Pilot";
        cfg.p2p_group = "FLYIN";
        k = olink_new(&cfg, err, sizeof err);
        T_ASSERT(k != NULL);
        olink_free(k);
        memset(longpw, 'x', sizeof longpw - 1u);
        cfg.login_password = longpw;
        T_ASSERT(olink_new(&cfg, err, sizeof err) == NULL);
        cfg.login_password = "pw";
        cfg.login_cid = 3000000000u;
        T_ASSERT(olink_new(&cfg, err, sizeof err) == NULL);
        cfg.login_cid = 1003;
        cfg.abi = 2; /* an ABI 2 caller's struct ends before these: ignored */
        cfg.login_password = longpw;
        k = olink_new(&cfg, err, sizeof err);
        T_ASSERT(k != NULL);
        olink_free(k);
    }

    T_CASE("olink: an expired or unreadable resume file is deleted at start");
    {
        const char *path = "build/test-olink-resume.state";
        lnk_resume x;
        char text[LNK_RESUME_MAX], back[LNK_RESUME_MAX];
        size_t n = 0;
        int len;
        memset(&x, 0, sizeof x);
        memset(x.r.token, 7, 32);
        x.r.len = 32;
        x.r.server.addr = sim_addr4(127, 0, 0, 1, 6810);
        x.r.session = 42;
        x.r.cid = 1003;
        x.r.role = V2_ROLE_PILOT;
        memcpy(x.r.label, "DLH1", 5);
        x.r.expires = 1000; /* 1970 */
        len = lnk_resume_format(&x, text, sizeof text);
        T_ASSERT(len > 0);
        T_EQ_INT(keys_private_write(path, text, (size_t)len), 0);
        olink_config_init(&cfg);
        cfg.server = "127.0.0.1:6810";
        cfg.server_key = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
        cfg.resume_file = path;
        k = olink_new(&cfg, err, sizeof err);
        T_ASSERT(k != NULL);
        T_EQ_INT(keys_private_read(path, back, sizeof back, &n), 1);
        olink_free(k);
        T_EQ_INT(keys_private_write(path, "openfsd-resume-v1\ngarbage\n", 26), 0);
        k = olink_new(&cfg, err, sizeof err);
        T_ASSERT(k != NULL);
        T_EQ_INT(keys_private_read(path, back, sizeof back, &n), 1);
        olink_free(k);
    }
}

/* Shared tracks through links: a controller that comes online later is
 * told, as FSD lines, what controllers already online built up (owner,
 * scratchpad, altitude, code); later changes arrive once each. */
static void test_link_tracks(void)
{
    lh h;
    lt *p, *a, *b;
    size_t mark;
    char line[256];
    int i;
    T_CASE("link: a late controller learns the shared track as FSD lines");
    lh_init(&h, 31u);
    p = lh_link(&h, 0);
    a = lh_link(&h, 0);
    lt_login(p, "$IDDLH1:SERVER:de1e:vPilot:3:8:1003:12345", "#APDLH1:SERVER:1003:pw:1:101:16:Pilot A");
    lt_login(a, "$IDEDDF_APP:SERVER:de1e:VRC:3:8:1005:12345", "#AAEDDF_APP:SERVER:Ctl A:1005:pw:5:100");
    lh_run(&h, 3 * SEC);
    for (i = 0; i < 2; i++) {
        pilot_at(p, "DLH1", 50.0, 8.0, 3000, 01200);
        lt_send(a, "%%EDDF_APP:20000:5:150:5:50.0300000:8.5700000:0");
        lh_run(&h, 5 * SEC);
    }
    T_ASSERT(lt_expect(a, "#APDLH1:", line, sizeof line) == 0);
    lt_send(a, "$CQEDDF_APP:@94835:IT:DLH1");
    lt_send(a, "$CQEDDF_APP:@94835:SC:DLH1:RNV");
    lt_send(a, "#PCEDDF_APP:@94835:CCP:TA:DLH1:7000");
    lt_send(a, "$CQEDDF_APP:@94835:BC:DLH1:4601");
    lh_run(&h, 2 * SEC);

    b = lh_link(&h, 0);
    lt_login(b, "$IDEDDF_DEP:SERVER:de1e:VRC:3:8:1006:12345", "#AAEDDF_DEP:SERVER:Ctl B:1006:pw:5:100");
    lh_run(&h, 3 * SEC);
    for (i = 0; i < 2; i++) {
        pilot_at(p, "DLH1", 50.0, 8.0, 3000, 01200);
        lt_send(a, "%%EDDF_APP:20000:5:150:5:50.0300000:8.5700000:0");
        lt_send(b, "%%EDDF_DEP:20000:5:150:5:50.0300000:8.5700000:0");
        lh_run(&h, 5 * SEC);
    }
    T_ASSERT(lt_count(b, 0, "#APDLH1:") >= 1);
    T_EQ_INT(lt_count(b, 0, "$CQEDDF_APP:@94835:IT:DLH1"), 1);
    T_EQ_INT(lt_count(b, 0, "$CQEDDF_APP:@94835:SC:DLH1:RNV"), 1);
    T_EQ_INT(lt_count(b, 0, "$CQEDDF_APP:@94835:TA:DLH1:7000"), 1);
    T_EQ_INT(lt_count(b, 0, "$CQEDDF_APP:@94835:BC:DLH1:4601"), 1);
    /* the replay comes after the aircraft's #AP */
    {
        const char *ap = strstr(b->rx.p, "#APDLH1:"), *it = strstr(b->rx.p, "$CQEDDF_APP:@94835:IT:DLH1");
        T_ASSERT(ap != NULL && it != NULL && ap < it);
    }
    /* a change later: once, as the line that made it */
    mark = b->rx.len;
    lt_send(a, "$CQEDDF_APP:@94835:SC:DLH1:ILS");
    lh_run(&h, 2 * SEC);
    T_EQ_INT(lt_count(b, mark, "$CQEDDF_APP:@94835:SC:DLH1:ILS"), 1);
    T_EQ_INT(lt_count(b, mark, "$CQEDDF_APP:@94835:IT:DLH1"), 0);
    /* a pilot's link never gets any */
    T_EQ_INT(lt_count(p, 0, "$CQEDDF_APP:@94835:IT:"), 0);
    /* a plan request: the answer ends with the code the track holds, as
     * from the FSD server */
    lt_send(p, "$FPDLH1:SERVER:I:B738/M:420:EDDF:1200:1200:FL350:EGLL:01:15:02:30:EDDK:+VFPS+/V/PBN/A1:ANEKI");
    lh_run(&h, 2 * SEC);
    mark = b->rx.len;
    lt_send(b, "$CQEDDF_DEP:SERVER:FP:DLH1");
    lh_run(&h, 2 * SEC);
    T_EQ_INT(lt_count(b, mark, "$FPDLH1:"), 1);
    T_EQ_INT(lt_count(b, mark, "#PCserver:EDDF_DEP:CCP:BC:DLH1:4601"), 1);
    lh_free(&h);
}

void suite_link(void)
{
    log_level saved = log_get_level();
    log_set_level(LOG_ERROR);
    test_alias();
    test_lmotion();
    test_state();
    test_link_login();
    test_link_login_as();
    test_link_alias_e2e();
    test_link_devkey();
    test_link_sendfast();
    test_link_search_kill();
    test_link_restart(0);
    test_link_restart(1);
    test_link_restart_atc(0);
    test_link_restart_atc(1);
    test_link_restart_motion();
    test_link_tracks();
    test_resume_file();
    test_client_resume();
    test_link_resume();
    test_link_hold();
    test_link_p2p();
    test_fidelity();
    test_olink_api();
    log_set_level(saved);
}
