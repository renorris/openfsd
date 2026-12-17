/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The nas engine (src/nas): the facility model and records, then the
 * engine end to end: its HTTP endpoints and hub on a real loopback socket,
 * its v2 session on the simulated network against the v2 server, with a
 * pilot and a controller as plain v2 clients beside it. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "nas_client.h"
#include "sim.h"
#include "suites.h"

#include "client/client.h"
#include "core/buf.h"
#include "core/json.h"
#include "core/msgpack.h"
#include "nas/demo.h"
#include "nas/dto.h"
#include "nas/facility.h"
#include "nas/nas.h"
#include "nas/stars.h"
#include "net/loop.h"
#include "net/udp.h"
#include "proto/fsd.h"
#include "store/store.h"
#include "v2srv/v2srv.h"

#define SEC 1000000ull

static int bhas(const buf *b, const char *needle)
{
    size_t n = strlen(needle), i;
    for (i = 0; i + n <= b->len; i++)
        if (memcmp(b->p + i, needle, n) == 0)
            return 1;
    return 0;
}

/* ---- the facility model ------------------------------------------------------------- */

static void test_facility(void)
{
    buf b;
    nas_artcc a;
    char err[200], text[24];
    const nas_pos *twr, *dir, *ctr;
    nas_geo c;
    int r, fi, sf, i1a, i1d, owner[8];
    unsigned char open[8];
    size_t i, banks = 0;
    buf_init(&b, 1u << 20);
    nas_demo_artcc(&b);
    T_ASSERT(!b.err);

    T_CASE("nas: the demo ARTCC parses");
    T_EQ_INT(nas_artcc_parse(&a, b.p, b.len, err, sizeof err), 0);
    T_EQ_STR(a.id, "EISN");
    T_EQ_STR(a.nas_id, "S");
    T_EQ_INT(a.doc_len, b.len);
    T_EQ_INT(a.nfac, 3);
    T_ASSERT(a.ntcp == 2 && a.ntcp <= 8);

    T_CASE("nas: positions by id and by callsign");
    twr = nas_artcc_position(&a, "eidw-twr");
    dir = nas_artcc_by_callsign(&a, "EIDW_F_APP", 119550000);
    ctr = nas_artcc_by_callsign(&a, "eisn_ctr", 0);
    T_ASSERT(twr != NULL && dir != NULL && ctr != NULL);
    T_ASSERT(nas_artcc_by_callsign(&a, "EIDW_TWR", 118600000) == twr);
    T_ASSERT(nas_artcc_by_callsign(&a, "EGLL_TWR", 0) == NULL);
    T_EQ_INT(twr->freq_hz, 118600000);
    T_ASSERT(dir->has_stars && strcmp(dir->tcp, "dub-tcp-1d") == 0);
    T_ASSERT(ctr->has_eram && strcmp(ctr->eram_sector, "01") == 0);

    T_CASE("nas: facilities, STARS parent and view");
    fi = nas_artcc_facility(&a, "EIDW");
    T_ASSERT(fi >= 0);
    sf = nas_artcc_stars_facility(&a, fi);
    T_ASSERT(sf >= 0);
    T_EQ_STR(a.fac[sf].id, "DUB");
    T_EQ_INT(nas_artcc_stars_facility(&a, 0), -1);
    nas_position_view(&a, twr, &c, &r);
    T_EQ_INT(r, 40);
    T_ASSERT(fabs(c.lat - 53.4275) < 1e-6 && fabs(c.lon + 6.256) < 1e-6);
    nas_position_view(&a, dir, &c, &r);
    T_EQ_INT(r, 60);
    T_ASSERT(fabs(c.lat - 53.4213) < 1e-6);
    T_EQ_INT(nas_facility_code(&a, twr, "EIDW_TWR"), 4);
    T_EQ_INT(nas_facility_code(&a, dir, "EIDW_F_APP"), 5);
    T_EQ_INT(nas_facility_code(&a, ctr, "EISN_CTR"), 6);
    T_EQ_INT(nas_facility_code(&a, twr, "EIDW_OBS"), 0);
    T_ASSERT(nas_artcc_video_map(&a, "eidw-surface"));
    T_ASSERT(!nas_artcc_video_map(&a, "nope"));

    T_CASE("nas: beacon code banks are octal");
    for (i = 0; i < a.nbank; i++) {
        if (a.bank[i].fac == sf) {
            T_EQ_INT(a.bank[i].first, 04601);
            T_EQ_INT(a.bank[i].last, 04677);
            banks++;
        } else if (a.bank[i].eram) {
            T_EQ_INT(a.bank[i].first, 02201);
            banks++;
        }
    }
    T_EQ_INT(banks, 2);

    T_CASE("nas: consolidation follows parent TCPs");
    i1a = nas_artcc_tcp_index(&a, "dub-tcp-1a");
    i1d = nas_artcc_tcp_index(&a, "dub-tcp-1d");
    T_ASSERT(i1a >= 0 && i1d >= 0);
    nas_tcp_text(&a.tcp[i1d], text);
    T_EQ_STR(text, "1D");
    memset(open, 0, sizeof open);
    open[i1a] = 1;
    nas_consolidate(&a, sf, open, owner);
    T_EQ_INT(owner[i1d], i1a);
    T_EQ_INT(owner[i1a], -1);
    open[i1a] = 0;
    open[i1d] = 1;
    nas_consolidate(&a, sf, open, owner);
    T_EQ_INT(owner[i1a], -1);
    T_EQ_INT(owner[i1d], -1);

    T_CASE("nas: a malformed document is refused");
    {
        nas_artcc bad;
        T_ASSERT(nas_artcc_parse(&bad, "{\"id\":1}", 8, err, sizeof err) != 0);
        T_ASSERT(nas_artcc_parse(&bad, "[", 1, err, sizeof err) != 0);
    }
    nas_artcc_free(&a);
    buf_free(&b);
}

static void test_records(void)
{
    nas_alt al;
    nas_equip eq;
    uint16_t code;
    buf b;

    T_CASE("nas: altitudes in hundreds of feet");
    nas_alt_parse("FL350", &al);
    T_ASSERT(al.has_alt && al.alt == 350 && !al.vfr);
    nas_alt_parse("35000", &al);
    T_ASSERT(al.has_alt && al.alt == 350);
    nas_alt_parse("170B190", &al);
    T_ASSERT(al.has_low && al.low == 170 && al.alt == 190);
    nas_alt_parse("VFR/055", &al);
    T_ASSERT(al.vfr && al.has_alt && al.alt == 55);
    nas_alt_parse("VFR", &al);
    T_ASSERT(al.vfr && !al.has_alt);
    nas_alt_parse("OTP/115", &al);
    T_ASSERT(al.otp && al.alt == 115);
    nas_alt_parse("cruise", &al);
    T_ASSERT(!al.has_alt);

    T_CASE("nas: equipment, FAA and ICAO forms");
    nas_equip_parse("H/B744/L", &eq);
    T_EQ_STR(eq.type, "B744");
    T_EQ_STR(eq.wake, "H");
    T_EQ_STR(eq.faa_suffix, "L");
    T_ASSERT(eq.rvsm);
    nas_equip_parse("A320/M-SDE2E3FGHIJ1RWY/LB1", &eq);
    T_EQ_STR(eq.type, "A320");
    T_EQ_STR(eq.wake, "M");
    T_EQ_STR(eq.icao_equipment, "SDE2E3FGHIJ1RWY");
    T_EQ_STR(eq.icao_surveillance, "LB1");
    T_ASSERT(eq.rvsm);
    nas_equip_parse("C172/G", &eq);
    T_EQ_STR(eq.type, "C172");
    T_EQ_STR(eq.faa_suffix, "G");
    T_ASSERT(!eq.rvsm);

    T_CASE("nas: beacon codes as decimal digits");
    T_EQ_INT(nas_code_decimal(04601), 4601);
    T_EQ_INT(nas_code_from_decimal(2277, &code), 0);
    T_EQ_INT(code, 02277);
    T_ASSERT(nas_code_from_decimal(1238, &code) != 0);
    T_ASSERT(nas_code_from_decimal(-1, &code) != 0);

    T_CASE("nas: ratings by name");
    T_EQ_INT(nas_rating_of("Controller1"), 5);
    T_EQ_INT(nas_rating_of("Observer"), 1);
    T_EQ_INT(nas_rating_of("Pilot"), 0);
    T_EQ_STR(nas_rating_name(12), "Administrator");

    T_CASE("nas: the demo nav data is the documented vector");
    buf_init(&b, 4096);
    nas_demo_navdata(&b);
    {
        static const char want[] = "0a370a04454944571204454944571a044549534e22064455424c494e290000000000406e4032120904"
                                   "e78c28edb54a401131992a18951419c0121b0a0544554254531212090000000000c04a40110000000000"
                                   "0018c0";
        char hex[512];
        size_t i;
        T_ASSERT(b.len * 2u < sizeof hex);
        for (i = 0; i < b.len && i * 2u + 2u < sizeof hex; i++) {
            static const char D[] = "0123456789abcdef";
            hex[2 * i] = D[(unsigned char)b.p[i] >> 4];
            hex[2 * i + 1] = D[(unsigned char)b.p[i] & 15];
        }
        hex[2 * i] = '\0';
        T_EQ_STR(hex, want);
    }
    buf_free(&b);

    T_CASE("nas: a topic is echoed byte for byte");
    buf_init(&b, 1024);
    mp_array(&b, 4);
    mp_str(&b, "FlightPlans");
    mp_str(&b, "EISN");
    mp_nil(&b);
    mp_nil(&b);
    {
        mp_reader r;
        nas_topic t, u;
        buf o;
        mp_reader_init(&r, b.p, b.len);
        T_EQ_INT(nas_topic_read(&r, &t), 0);
        T_EQ_STR(t.category, "FlightPlans");
        T_EQ_STR(t.facility, "EISN");
        T_ASSERT(!t.has_subset);
        buf_init(&o, 1024);
        nas_topic_put(&o, &t);
        T_EQ_INT(o.len, b.len);
        T_ASSERT(o.len == b.len && memcmp(o.p, b.p, b.len) == 0);
        mp_reader_init(&r, o.p, o.len);
        T_EQ_INT(nas_topic_read(&r, &u), 0);
        T_ASSERT(nas_topic_eq(&t, &u));
        buf_free(&o);
    }
    buf_free(&b);
}

/* ---- the engine end to end ------------------------------------------------------------ */

typedef struct {
    int online, binds, texts, killed, offline;
    uint64_t session;
    char text[256];
    uint64_t from;
    uint8_t to_kind;
    int plans;
    int atis_lines, atis_end, replies;
    char reply0[64];
    int handoffs[5];                  /* by op */
    uint64_t handoff_from;
    int atc_ops[V2_ATC_OP_COUNT];     /* ATC_DATA by op */
    char atc_arg[64];
    uint64_t atc_to;                  /* the destination session (0: not to one) */
    int pointouts;
    uint64_t trk_owner;
} rev;

typedef struct {
    sim sm;
    sim_node *sn;
    v2srv *v;
    v2srv_config cfg;
    noise_keypair key;
    store *db;
    tp_addr saddr;
    long long unix_ms;
    loop *l;
    nas *e;
    nas_config ncfg;
    uint16_t eport;
    v2c *raw[4];
    rev ev[4];
    int nraw;
} nh;

static void n_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    memset(out, 0, sizeof *out);
    if (len != 2 || memcmp(secret, "pw", 2) != 0 || cid < 1000 || cid > 1010)
        return;
    out->ok = 1;
    out->max_rating = cid == 1000 ? 12 : 5;
}

static uint64_t nh_clock(void *ud) { return ((nh *)ud)->sm.now; }
static long long nh_unix_ms(void *ud)
{
    nh *h = ud;
    return h->unix_ms + (long long)(h->sm.now / 1000u);
}
static long long nh_unix_s(void *ud) { return nh_unix_ms(ud) / 1000; }
static void nh_emit(void *ud, const tp_addr *to, const uint8_t *p, size_t n)
{
    nh *h = ud;
    sim_transmit(&h->sm, h->sn, to, p, n);
}
static uint64_t nh_srv_pump(sim *s, sim_node *n, uint64_t now)
{
    nh *h = n->ud;
    (void)s;
    return h->v ? v2srv_poll(h->v, now) : UINT64_MAX;
}

static uint64_t ne_pump(sim *s, sim_node *n, uint64_t now)
{
    nh *h = n->ud;
    (void)s;
    return h->e ? nas_poll(h->e, now) : UINT64_MAX;
}

static void ne_created(void *ud, v2c *c)
{
    nh *h = ud;
    tp_addr a = sim_addr4(192, 0, 2, 50, h->eport++);
    sim_node *n = sim_add(&h->sm, v2c_endpoint(c), &a, 0);
    n->pump = ne_pump;
    n->ud = h;
}

static void ne_freeing(void *ud, v2c *c)
{
    nh *h = ud;
    size_t i;
    for (i = 0; i < h->sm.nnodes; i++)
        if (h->sm.nodes[i].ep == v2c_endpoint(c))
            h->sm.nodes[i].ep = NULL;
}

static void raw_event(void *ud, v2c *c, const v2c_event *ev)
{
    rev *r = ud;
    (void)c;
    switch (ev->type) {
    case V2C_EV_ONLINE:
        r->online++;
        r->session = ev->session;
        break;
    case V2C_EV_BIND: r->binds++; break;
    case V2C_EV_KILLED: r->killed++; break;
    case V2C_EV_OFFLINE: r->offline++; break;
    case V2C_EV_MESSAGE:
        if (ev->msg->type == V2_MSG_TEXT) {
            size_t n = ev->msg->u.text.text.n < sizeof r->text - 1u ? ev->msg->u.text.text.n : sizeof r->text - 1u;
            memcpy(r->text, ev->msg->u.text.text.p, n);
            r->text[n] = '\0';
            r->from = ev->msg->u.text.from;
            r->to_kind = ev->msg->u.text.to.kind;
            r->texts++;
        } else if (ev->msg->type == V2_MSG_FLIGHT_PLAN) {
            r->plans++;
        } else if (ev->msg->type == V2_MSG_ATIS) {
            if (ev->msg->u.atis.part == V2_ATIS_TEXT)
                r->atis_lines++;
            else if (ev->msg->u.atis.part == V2_ATIS_END)
                r->atis_end++;
        } else if (ev->msg->type == V2_MSG_HANDOFF) {
            if (ev->msg->u.handoff.op < 5)
                r->handoffs[ev->msg->u.handoff.op]++;
            r->handoff_from = ev->msg->u.handoff.from;
        } else if (ev->msg->type == V2_MSG_POINTOUT) {
            r->pointouts++;
        } else if (ev->msg->type == V2_MSG_TRACK) {
            r->trk_owner = ev->msg->u.track.owner;
        } else if (ev->msg->type == V2_MSG_ATC_DATA) {
            const v2_atc_data *d = &ev->msg->u.atc_data;
            size_t n = 0;
            if (d->op < V2_ATC_OP_COUNT)
                r->atc_ops[d->op]++;
            r->atc_to = d->to.kind == V2_DEST_SESSION ? d->to.session : 0;
            if (d->argc > 0)
                n = d->argv[0].n < sizeof r->atc_arg - 1u ? d->argv[0].n : sizeof r->atc_arg - 1u;
            if (n)
                memcpy(r->atc_arg, d->argv[0].p, n);
            r->atc_arg[n] = '\0';
        } else if (ev->msg->type == V2_MSG_REPLY && ev->msg->u.query.argc > 0) {
            slice a0 = ev->msg->u.query.argv[0];
            size_t n = a0.n < sizeof r->reply0 - 1u ? a0.n : sizeof r->reply0 - 1u;
            memcpy(r->reply0, a0.p, n);
            r->reply0[n] = '\0';
            r->replies++;
        }
        break;
    default: break;
    }
}

static uint64_t raw_pump(sim *s, sim_node *n, uint64_t now)
{
    (void)s;
    return n->ud ? v2c_poll((v2c *)n->ud, now) : UINT64_MAX;
}

static int raw_add(nh *h, uint8_t role, uint32_t cid, const char *label, const char *name)
{
    v2c_config cc;
    int i = h->nraw++;
    tp_addr a = sim_addr4(192, 0, 2, (uint8_t)(10 + i), 5000);
    sim_node *n;
    v2c_config_defaults(&cc);
    cc.servers[0].addr = h->saddr;
    memcpy(cc.servers[0].pub, h->key.pub, 32);
    cc.nservers = 1;
    cc.role = role;
    cc.cid = cid;
    cc.secret = "pw";
    cc.label = label;
    cc.real_name = name;
    cc.rating = role == V2_ROLE_PILOT ? 1 : 5;
    cc.caps = V2_CAP_ATC_TRACKS;
    cc.on_event = raw_event;
    cc.ud = &h->ev[i];
    cc.random = sim_random_cb;
    cc.random_ud = &h->sm;
    h->raw[i] = v2c_new(&cc, h->sm.now);
    T_ASSERT(h->raw[i] != NULL);
    n = sim_add(&h->sm, v2c_endpoint(h->raw[i]), &a, 0);
    n->pump = raw_pump;
    n->ud = h->raw[i];
    T_EQ_INT(v2c_start(h->raw[i], h->sm.now), 0);
    return i;
}

static uint32_t deg_lat(double d) { return (uint32_t)((d + 90.0) * 4294967296.0 / 360.0); }
static uint32_t deg_lon(double d)
{
    double v = d * 4294967296.0 / 360.0;
    return v < 0 ? (uint32_t)(int64_t)(v + 4294967296.0) : (uint32_t)v;
}

static store *nh_store(void)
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

static void nh_init(nh *h)
{
    uint8_t priv[32];
    char err[200];
    size_t i;
    memset(h, 0, sizeof *h);
    sim_init(&h->sm, 77);
    for (i = 0; i < sizeof priv; i++)
        priv[i] = (uint8_t)(i * 7u + 1u);
    noise_keypair_from_private(&h->key, priv);
    h->saddr = sim_addr4(192, 0, 2, 1, 6810);
    h->db = nh_store();
    h->unix_ms = 1800000000000LL;
    v2srv_config_defaults(&h->cfg);
    h->cfg.external = 1;
    h->cfg.listen = "192.0.2.1:6810";
    h->cfg.key = h->key;
    h->cfg.auth = n_auth;
    h->cfg.emit = nh_emit;
    h->cfg.emit_ud = h;
    h->cfg.random = sim_random_cb;
    h->cfg.random_ud = &h->sm;
    h->cfg.build_threads = 1;
    h->cfg.db = h->db;
    h->cfg.unix_ms = nh_unix_ms;
    h->cfg.unix_ud = h;
    h->cfg.clock = nh_clock;
    h->cfg.clock_ud = h;
    h->v = v2srv_start(&h->cfg, NULL, NULL, NULL);
    T_ASSERT(h->v != NULL);
    h->sn = sim_add(&h->sm, v2srv_endpoint(h->v), &h->saddr, 0);
    h->sn->pump = nh_srv_pump;
    h->sn->ud = h;

    h->l = loop_new();
    T_ASSERT(h->l != NULL);
    h->eport = 7000;
    nas_config_defaults(&h->ncfg);
    h->ncfg.servers[0].addr = h->saddr;
    memcpy(h->ncfg.servers[0].pub, h->key.pub, 32);
    h->ncfg.nservers = 1;
    h->ncfg.random = sim_random_cb;
    h->ncfg.random_ud = &h->sm;
    h->ncfg.v2c_created = ne_created;
    h->ncfg.v2c_freeing = ne_freeing;
    h->ncfg.ud = h;
    h->ncfg.clock = nh_clock;
    h->ncfg.unix_s = nh_unix_s;
    h->e = nas_new(&h->ncfg, h->l, err, sizeof err);
    T_ASSERT(h->e != NULL);
}

static void nh_free(nh *h)
{
    int i;
    size_t k;
    nas_free(h->e);
    h->e = NULL;
    for (i = 0; i < h->nraw; i++)
        v2c_free(h->raw[i]);
    for (k = 0; k < h->sm.nnodes; k++)
        if (&h->sm.nodes[k] != h->sn)
            h->sm.nodes[k].ep = NULL;
    h->sn->ep = NULL;
    v2srv_stop(h->v);
    store_close(h->db);
    sim_free(&h->sm);
    loop_free(h->l);
}

/* One pass: the local sockets, then 5 ms of the simulated network. */
static void nh_pump(void *ud, int ms)
{
    nh *h = ud;
    (void)ms;
    loop_run_once(h->l, 1);
    nas_service(h->e);
    (void)sim_run(&h->sm, h->sm.now + 5000u, NULL, NULL);
    nas_service(h->e);
}

static int nh_until(nh *h, const int *v, int want)
{
    long long end = loop_now_ms() + 5000;
    while (*v < want && loop_now_ms() < end)
        nh_pump(h, 1);
    return *v >= want;
}

static void nh_spin(nh *h, uint64_t sim_us)
{
    uint64_t end = h->sm.now + sim_us;
    long long wall = loop_now_ms() + 5000;
    while (h->sm.now < end && loop_now_ms() < wall)
        nh_pump(h, 1);
}

static void pilot_state(nh *h, int i, double lat, double lon)
{
    v2_motion m;
    memset(&m, 0, sizeof m);
    m.kind = V2_MODEL_FULL;
    m.lat = deg_lat(lat);
    m.lon = deg_lon(lon);
    m.alt = 100000;
    m.flags = V2_MF_ON_GROUND;
    m.disc.xpdr_code = 02000;
    m.disc.xpdr_mode = V2_XPDR_MODE_C;
    (void)v2c_set_own(h->raw[i], &m, h->sm.now);
}

static void atc_state(nh *h, int i, uint8_t facility, uint32_t khz, double lat, double lon)
{
    v2_msg m;
    v2_motion mo;
    v2_msg_init(&m, V2_MSG_ATC_CONFIG);
    m.u.atc_config.facility = facility;
    m.u.atc_config.range_nm = 40;
    m.u.atc_config.nfreq = 1;
    m.u.atc_config.freq_khz[0] = khz;
    T_EQ_INT(v2c_send(h->raw[i], &m), 0);
    memset(&mo, 0, sizeof mo);
    mo.kind = V2_MODEL_STATIC;
    mo.lat = deg_lat(lat);
    mo.lon = deg_lon(lon);
    mo.flags = V2_MF_ON_GROUND;
    (void)v2c_set_own(h->raw[i], &mo, h->sm.now);
}

static void file_plan(nh *h, int i)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
    m.u.fp.op = V2_FP_FILE;
    m.u.fp.to.kind = V2_DEST_SERVER;
    m.u.fp.plan.rules = slice_cstr("I");
    m.u.fp.plan.aircraft = slice_cstr("A320/M-SDE2E3FGHIJ1RWY/LB1");
    m.u.fp.plan.tas = slice_cstr("450");
    m.u.fp.plan.dep = slice_cstr("EIDW");
    m.u.fp.plan.dep_time = slice_cstr("1200");
    m.u.fp.plan.alt = slice_cstr("FL350");
    m.u.fp.plan.dest = slice_cstr("LEMD");
    m.u.fp.plan.hrs_enroute = slice_cstr("2");
    m.u.fp.plan.min_enroute = slice_cstr("30");
    m.u.fp.plan.hrs_fuel = slice_cstr("4");
    m.u.fp.plan.min_fuel = slice_cstr("0");
    m.u.fp.plan.alternate = slice_cstr("LEBL");
    m.u.fp.plan.remarks = slice_cstr("PBN/A1B1 /V/");
    m.u.fp.plan.route = slice_cstr("SUROX UL975 LAPEN DCT");
    T_EQ_INT(v2c_send(h->raw[i], &m), 0);
}

/* An HTTP response's body (after the head), NUL-terminated in b. */
static const char *body_of(buf *b)
{
    const char *p;
    buf_putc(b, '\0');
    p = strstr(b->p, "\r\n\r\n");
    return p ? p + 4 : "";
}

static void topic(buf *b, const char *category, const char *facility)
{
    mp_array(b, 4);
    mp_str(b, category);
    mp_str(b, facility);
    mp_nil(b);
    mp_nil(b);
}

static void put_start(buf *a, const char *position, const char *rating)
{
    mp_array(a, 12);
    mp_str(a, "EISN");
    mp_str(a, "EIDW");
    mp_str(a, position);
    mp_str(a, "Controller");
    mp_str(a, rating);
    mp_str(a, "CRC");
    mp_str(a, "1.0");
    mp_str(a, "Test Controller");
    mp_str(a, "Dublin Tower, information only\nSecond line");
    mp_str(a, "Unknown");
    mp_nil(a);
    mp_bool(a, 0);
}

/* The plan of aircraft in a ReceiveFlightPlans call: its beacon code field
 * (-1: nil). */
static int plan_beacon(const nc_call *k)
{
    mp_reader r;
    uint32_t n, m, f;
    int64_t v;
    mp_reader_init(&r, k->args.p, k->args.len);
    if (mp_read_array(&r, &n) != 0 || n != 2 || mp_skip(&r) != 0 || mp_read_array(&r, &m) != 0 || m < 1 ||
        mp_read_array(&r, &f) != 0 || f != 33)
        return -2;
    if (mp_skip(&r) != 0 || mp_skip(&r) != 0 || mp_skip(&r) != 0)
        return -2;
    if (mp_read_nil_opt(&r) == 1)
        return -1;
    if (mp_read_i64(&r, &v) != 0)
        return -2;
    return (int)v;
}

static void test_engine(void)
{
    nh h;
    nc c;
    buf resp, a;
    char token[64];
    int pilot, gnd;
    nas_stats st;
    memset(&c, 0, sizeof c);
    nh_init(&h);
    c.pump = nh_pump;
    c.pump_ud = &h;
    c.port = nas_http_port(h.e);
    buf_init(&resp, 4u << 20);
    buf_init(&a, 1u << 16);

    T_CASE("nas engine: the configuration points back at the engine");
    T_EQ_INT(nc_http(&c, "GET", "/", "", NULL, &resp), 0);
    {
        const char *body = body_of(&resp);
        char want[64];
        T_ASSERT(strncmp(resp.p, "HTTP/1.1 200", 12) == 0);
        snprintf(want, sizeof want, "http://127.0.0.1:%d/hubs/client", c.port);
        T_ASSERT(strstr(body, want) != NULL);
        T_ASSERT(strstr(body, "\"navDataSerial\":1") != NULL);
        T_ASSERT(strstr(body, "\"isDisabled\":false") != NULL);
    }

    T_CASE("nas engine: ARTCC summaries and the document as stored");
    buf_reset(&resp);
    T_EQ_INT(nc_http(&c, "GET", "/api/artcc-summaries", "", NULL, &resp), 0);
    T_ASSERT(strstr(body_of(&resp), "\"id\":\"EISN\"") != NULL);
    buf_reset(&resp);
    T_EQ_INT(nc_http(&c, "GET", "/api/artccs/EISN", "", NULL, &resp), 0);
    {
        buf doc;
        const char *body = body_of(&resp);
        buf_init(&doc, 1u << 20);
        nas_demo_artcc(&doc);
        T_EQ_INT(strlen(body), doc.len);
        T_ASSERT(memcmp(body, doc.p, doc.len) == 0);
        buf_free(&doc);
    }
    buf_reset(&resp);
    T_EQ_INT(nc_http(&c, "GET", "/api/artccs/..%2Fetc", "", NULL, &resp), 0);
    T_ASSERT(strncmp(resp.p, "HTTP/1.1 404", 12) == 0);
    buf_reset(&resp);
    T_EQ_INT(nc_http(&c, "GET", "/videomaps/EISN/eidw-surface.geojson", "", NULL, &resp), 0);
    T_ASSERT(strncmp(resp.p, "HTTP/1.1 200", 12) == 0);
    T_ASSERT(strstr(body_of(&resp), "FeatureCollection") != NULL);
    buf_reset(&resp);
    T_EQ_INT(nc_http(&c, "GET", "/NavData.dat", "", NULL, &resp), 0);
    T_ASSERT(strncmp(resp.p, "HTTP/1.1 200", 12) == 0);
    buf_reset(&resp);
    T_EQ_INT(nc_http(&c, "GET", "/LatestVersion.json", "", NULL, &resp), 0);
    T_ASSERT(strstr(body_of(&resp), "\"version\":\"0.0.0\"") != NULL);

    T_CASE("nas engine: the hub needs a signed-in token");
    T_ASSERT(nc_connect(&c, "/hubs/client", "nope") != 0);
    nc_close(&c);
    buf_reset(&resp);
    T_EQ_INT(nc_http(&c, "POST", "/api/fsd-jwt", "Content-Type: application/json\r\n",
                     "{\"cid\":\"1001\",\"password\":\"pw\"}", &resp),
             0);
    {
        json_tok t[16];
        const char *body = body_of(&resp);
        int k = json_parse(slice_cstr(body), t, 16), ti = k > 0 ? json_get(t, 0, "token") : -1;
        T_ASSERT(strstr(body, "\"success\":true") != NULL);
        T_ASSERT(ti >= 0 && json_string(&t[ti], token, sizeof token) == 0);
    }

    T_CASE("nas engine: a pilot and a controller on the network");
    pilot = raw_add(&h, V2_ROLE_PILOT, 1003, "EIN123", "Pilot One");
    gnd = raw_add(&h, V2_ROLE_ATC, 1004, "EIDW_GND", "Ground Person");
    T_ASSERT(nh_until(&h, &h.ev[pilot].online, 1));
    T_ASSERT(nh_until(&h, &h.ev[gnd].online, 1));
    pilot_state(&h, pilot, 53.4300, -6.2500);
    atc_state(&h, gnd, 3, 121800, 53.4275, -6.2560);
    file_plan(&h, pilot);
    nh_spin(&h, SEC);

    T_CASE("nas engine: hub, server configuration, session start");
    T_EQ_INT(nc_connect(&c, "/hubs/client", token), 0);
    T_EQ_INT(nc_invoke(&c, "GetServerConfiguration", NULL, 0, 2000), 3);
    {
        mp_reader r;
        uint32_t n;
        int64_t port;
        mp_reader_init(&r, c.done_value.p, c.done_value.len);
        T_EQ_INT(mp_read_array(&r, &n), 0);
        T_EQ_INT(n, 1);
        T_EQ_INT(mp_read_i64(&r, &port), 0);
        T_EQ_INT(port, nas_udp_port(h.e));
    }
    buf_reset(&a);
    put_start(&a, "eidw-twr", "Controller1");
    T_EQ_INT(nc_invoke(&c, "StartSession", &a, 1, 5000), 3);
    {
        mp_reader r;
        uint32_t n;
        char cs[32];
        mp_reader_init(&r, c.done_value.p, c.done_value.len);
        T_EQ_INT(mp_read_array(&r, &n), 0);
        T_EQ_INT(n, 7);
        T_EQ_INT(mp_skip(&r), 0);
        T_EQ_INT(mp_skip(&r), 0);
        T_EQ_INT(mp_skip(&r), 0);
        T_EQ_INT(mp_skip(&r), 0);
        T_EQ_INT(mp_read_cstr(&r, cs, sizeof cs), 0);
        T_EQ_STR(cs, "EIDW_TWR");
    }
    T_ASSERT(nas_online(h.e));
    T_EQ_STR(nas_callsign(h.e), "EIDW_TWR");

    T_CASE("nas engine: a second session is refused");
    buf_reset(&a);
    put_start(&a, "eidw-gnd", "Controller1");
    T_EQ_INT(nc_invoke(&c, "StartSession", &a, 1, 2000), 1);
    T_ASSERT(strstr(c.done_error, "HubException: A session is already running.") != NULL);

    T_CASE("nas engine: activation is confirmed by a call");
    T_EQ_INT(nc_invoke(&c, "ActivateSession", NULL, 0, 2000), 2);
    T_ASSERT(nc_wait(&c, "SetSessionActive", 1000) != NULL);
    buf_reset(&a);
    mp_array(&a, 1);
    mp_int(&a, 118600000);
    mp_array(&a, 1);
    mp_int(&a, 118600000);
    T_EQ_INT(nc_invoke(&c, "SetFrequencies", &a, 2, 2000), 2);
    nh_spin(&h, 2 * SEC);

    T_CASE("nas engine: open positions from who is online");
    buf_reset(&a);
    topic(&a, "OpenPositions", "EIDW");
    T_EQ_INT(nc_invoke(&c, "Subscribe", &a, 1, 2000), 2);
    {
        nc_call *k = nc_wait(&c, "ReceiveOpenPositions", 2000);
        T_ASSERT(k != NULL);
        if (k != NULL) {
            mp_reader r;
            uint32_t n, m;
            mp_reader_init(&r, k->args.p, k->args.len);
            T_EQ_INT(mp_read_array(&r, &n), 0);
            T_EQ_INT(mp_skip(&r), 0);
            T_EQ_INT(mp_read_array(&r, &m), 0);
            T_EQ_INT(m, 2);
            T_ASSERT(bhas(&k->args, "EIDW_TWR"));
            T_ASSERT(bhas(&k->args, "EIDW_GND"));
            T_ASSERT(bhas(&k->args, "eidw-gnd"));
            T_ASSERT(bhas(&k->args, "Ground Person"));
            T_ASSERT(bhas(&k->args, "Atct"));
        }
    }

    T_CASE("nas engine: flight plans from FLIGHT_PLAN");
    buf_reset(&a);
    topic(&a, "FlightPlans", "EISN");
    T_EQ_INT(nc_invoke(&c, "Subscribe", &a, 1, 2000), 2);
    {
        nc_call *k = nc_wait(&c, "ReceiveFlightPlans", 2000);
        T_ASSERT(k != NULL);
        if (k != NULL) {
            T_ASSERT(bhas(&k->args, "EIN123"));
            T_ASSERT(bhas(&k->args, "LEMD"));
            T_ASSERT(bhas(&k->args, "SUROX UL975 LAPEN DCT"));
            T_ASSERT(bhas(&k->args, "Proposed"));
            T_ASSERT(bhas(&k->args, "SDE2E3FGHIJ1RWY"));
            T_EQ_INT(plan_beacon(k), -1);
        }
    }

    T_CASE("nas engine: radio text both ways");
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_TEXT);
        m.u.text.to.kind = V2_DEST_FREQUENCY;
        m.u.text.to.nfreq = 1;
        m.u.text.to.freq_khz[0] = 118600;
        m.u.text.text = slice_cstr("EIN123 ready for departure");
        T_EQ_INT(v2c_send(h.raw[pilot], &m), 0);
    }
    {
        nc_call *k = nc_wait(&c, "ReceiveRadioMessage", 2000);
        T_ASSERT(k != NULL);
        if (k != NULL) {
            T_ASSERT(bhas(&k->args, "EIN123"));
            T_ASSERT(bhas(&k->args, "ready for departure"));
        }
    }
    buf_reset(&a);
    mp_str(&a, "EIN123 line up runway 28");
    {
        int want = h.ev[pilot].texts + 1;
        T_EQ_INT(nc_invoke(&c, "SendRadioMessage", &a, 1, 2000), 2);
        T_ASSERT(nh_until(&h, &h.ev[pilot].texts, want));
        T_EQ_STR(h.ev[pilot].text, "EIN123 line up runway 28");
        T_EQ_INT(h.ev[pilot].to_kind, V2_DEST_FREQUENCY);
    }

    T_CASE("nas engine: private text both ways");
    buf_reset(&a);
    mp_str(&a, "EIDW_GND");
    mp_str(&a, "taking EIN123");
    {
        int want = h.ev[gnd].texts + 1;
        T_EQ_INT(nc_invoke(&c, "SendPrivateMessage", &a, 2, 2000), 2);
        T_ASSERT(nh_until(&h, &h.ev[gnd].texts, want));
        T_EQ_STR(h.ev[gnd].text, "taking EIN123");
        T_EQ_INT(h.ev[gnd].to_kind, V2_DEST_SESSION);
    }
    T_EQ_INT(v2c_text_to(h.raw[gnd], v2c_session(nas_v2c(h.e)), "roger"), 0);
    {
        nc_call *k = nc_wait(&c, "ReceivePrivateMessage", 2000);
        T_ASSERT(k != NULL);
        if (k != NULL) {
            T_ASSERT(bhas(&k->args, "EIDW_GND"));
            T_ASSERT(bhas(&k->args, "roger"));
        }
    }

    T_CASE("nas engine: queries to the controller are answered");
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_QUERY);
        m.u.query.to.kind = V2_DEST_SESSION;
        m.u.query.to.session = v2c_session(nas_v2c(h.e));
        m.u.query.kind = V2_Q_ATIS;
        T_EQ_INT(v2c_send(h.raw[gnd], &m), 0);
        T_ASSERT(nh_until(&h, &h.ev[gnd].atis_end, 1));
        T_EQ_INT(h.ev[gnd].atis_lines, 2);
        m.u.query.kind = V2_Q_REALNAME;
        T_EQ_INT(v2c_send(h.raw[gnd], &m), 0);
        T_ASSERT(nh_until(&h, &h.ev[gnd].replies, 1));
        T_EQ_STR(h.ev[gnd].reply0, "Test Controller");
        m.u.query.kind = V2_Q_COM1;
        T_EQ_INT(v2c_send(h.raw[gnd], &m), 0);
        T_ASSERT(nh_until(&h, &h.ev[gnd].replies, 2));
        T_EQ_STR(h.ev[gnd].reply0, "118.600");
    }

    T_CASE("nas engine: the UDP side channel acknowledges registration");
    {
        udp_sock u;
        udp_msg m;
        uint8_t out[64], in[64];
        buf reg;
        int got = 0;
        long long end = loop_now_ms() + 2000;
        T_EQ_INT(udp_open(&u, "127.0.0.1", 0, 0), 0);
        buf_init(&reg, 64);
        mp_array(&reg, 2);
        mp_int(&reg, 1);
        mp_array(&reg, 1);
        mp_str(&reg, c.conn_id);
        T_ASSERT(reg.len <= sizeof out);
        memcpy(out, reg.p, reg.len);
        memset(&m, 0, sizeof m);
        m.buf = out;
        m.cap = m.len = reg.len;
        T_EQ_INT(udp_addr_parse(&m.addr, "127.0.0.1", (uint16_t)nas_udp_port(h.e)), 0);
        T_EQ_INT(udp_send_batch(&u, &m, 1), 1);
        while (!got && loop_now_ms() < end) {
            nh_pump(&h, 1);
            m.buf = in;
            m.cap = sizeof in;
            m.len = 0;
            if (udp_recv_batch(&u, &m, 1) == 1)
                got = 1;
        }
        T_ASSERT(got);
        T_EQ_INT(m.len, 3);
        T_ASSERT(in[0] == 0x92 && in[1] == 0x02 && in[2] == 0x90);
        nas_get_stats(h.e, &st);
        T_EQ_INT(st.udp_registered, 1);
        buf_free(&reg);
        udp_close(&u);
    }

    T_CASE("nas engine: names and ids of others");
    buf_reset(&a);
    mp_str(&a, "EIN123");
    T_EQ_INT(nc_invoke(&c, "GetRealName", &a, 1, 2000), 3);
    T_ASSERT(bhas(&c.done_value, "Pilot One"));
    T_EQ_INT(nc_invoke(&c, "GetUserId", &a, 1, 2000), 3);
    T_ASSERT(bhas(&c.done_value, "1003"));

    T_CASE("nas engine: a beacon code from the facility's bank, through TRACK");
    nc_clear(&c);
    buf_reset(&a);
    mp_str(&a, "EIN123");
    T_EQ_INT(nc_invoke(&c, "RequestNewBeaconCode", &a, 1, 3000), 2);
    {
        nc_call *k = nc_wait(&c, "ReceiveFlightPlans", 2000);
        int code = k ? plan_beacon(k) : -3;
        uint16_t oct = 0;
        T_ASSERT(k != NULL);
        T_ASSERT(code >= 4601 && code <= 4677);
        T_EQ_INT(nas_code_from_decimal(code, &oct), 0);
    }

    T_CASE("nas engine: an amendment goes back to the network");
    nc_clear(&c);
    {
        int before = h.ev[gnd].plans;
        buf_reset(&a);
        mp_array(&a, 17);
        mp_str(&a, "EIN123");
        mp_int(&a, 4601);       /* beacon code */
        mp_str(&a, "A320/M-SDE2E3FGHIJ1RWY/LB1");
        mp_int(&a, 450);
        mp_str(&a, "FL370");
        mp_str(&a, "EIDW");
        mp_str(&a, "LEMD");
        mp_str(&a, "LEBL");
        mp_str(&a, "SUROX UL975 LAPEN DCT");
        mp_str(&a, "PBN/A1B1 /V/");
        mp_int(&a, 1200);
        mp_int(&a, 0);
        mp_int(&a, 2);
        mp_int(&a, 30);
        mp_int(&a, 4);
        mp_int(&a, 0);
        mp_str(&a, "L");
        T_EQ_INT(nc_invoke(&c, "AmendFlightPlan", &a, 1, 2000), 2);
        T_ASSERT(nh_until(&h, &h.ev[gnd].plans, before + 1));
    }
    {
        nc_call *k;
        long long end = loop_now_ms() + 3000;
        int found = 0;
        while (!found && loop_now_ms() < end && (k = nc_wait(&c, "ReceiveFlightPlans", 500)) != NULL)
            found = bhas(&k->args, "FL370") && plan_beacon(k) == 4601;
        T_ASSERT(found);
    }

    T_CASE("nas engine: METARs come over v2 (none on this network)");
    buf_reset(&resp);
    {
        long long t0 = loop_now_ms();
        T_EQ_INT(nc_http(&c, "GET", "/metar?id=EIDW,EGLL&ts=1", "", NULL, &resp), 0);
        T_ASSERT(strncmp(resp.p, "HTTP/1.1 200", 12) == 0);
        T_ASSERT(loop_now_ms() - t0 < 3000);
    }

    T_CASE("nas engine: unknown methods get an error, never silence");
    T_EQ_INT(nc_invoke(&c, "GetStarsTrackHistory", NULL, 0, 2000), 1);
    T_ASSERT(strstr(c.done_error, "HubException: ") != NULL);
    buf_reset(&a);
    topic(&a, "StarsTracks", "DUB");
    T_EQ_INT(nc_invoke(&c, "Subscribe", &a, 1, 2000), 2);
    T_EQ_INT(nc_invoke(&c, "Unsubscribe", &a, 1, 2000), 2);

    T_CASE("nas engine: a controller leaving is deleted from open positions");
    nc_clear(&c);
    v2c_stop(h.raw[gnd], h.sm.now);
    {
        nc_call *k = nc_wait(&c, "DeleteOpenPositions", 3000);
        T_ASSERT(k != NULL);
    }

    T_CASE("nas engine: the session ends and logs off");
    T_EQ_INT(nc_invoke(&c, "EndSession", NULL, 0, 2000), 2);
    T_ASSERT(!nas_online(h.e));
    T_ASSERT(nas_v2c(h.e) == NULL);
    nh_spin(&h, 3 * SEC);
    nas_get_stats(h.e, &st);
    T_EQ_INT(st.sessions, 1);
    T_ASSERT(st.texts_in >= 2);
    T_ASSERT(st.texts_out >= 2);
    T_EQ_INT(st.amendments, 1);

    T_CASE("nas engine: a refused login fails the start");
    nc_close(&c);
    memset(&c, 0, sizeof c);
    c.pump = nh_pump;
    c.pump_ud = &h;
    c.port = nas_http_port(h.e);
    buf_reset(&resp);
    T_EQ_INT(nc_http(&c, "POST", "/api/fsd-jwt", "", "{\"cid\":\"1001\",\"password\":\"wrong\"}", &resp), 0);
    {
        json_tok t[16];
        const char *body = body_of(&resp);
        int k = json_parse(slice_cstr(body), t, 16), ti = k > 0 ? json_get(t, 0, "token") : -1;
        T_ASSERT(ti >= 0 && json_string(&t[ti], token, sizeof token) == 0);
    }
    T_EQ_INT(nc_connect(&c, "/hubs/client", token), 0);
    T_EQ_INT(nc_invoke(&c, "GetServerConfiguration", NULL, 0, 2000), 3);
    buf_reset(&a);
    put_start(&a, "eidw-twr", "Controller1");
    T_EQ_INT(nc_invoke(&c, "StartSession", &a, 1, 5000), 1);
    T_ASSERT(strstr(c.done_error, "HubException: ") != NULL);
    T_ASSERT(!nas_online(h.e));
    nc_close(&c);

    buf_free(&a);
    buf_free(&resp);
    nh_free(&h);
}

/* ---- the STARS display: records and the entry grammar ------------------------------------ */

static void test_stars_records(void)
{
    nas_stars_entry en;
    buf b;
    mp_reader r;
    uint32_t n;
    char s[64];
    int64_t v;

    T_CASE("nas stars: the entry grammar");
    T_EQ_INT(nas_stars_parse("", &en), NAS_SE_EMPTY);
    T_EQ_INT(nas_stars_parse(".", &en), NAS_SE_CLEAR);
    T_EQ_INT(nas_stars_parse("UN", &en), NAS_SE_UNABLE);
    T_EQ_INT(nas_stars_parse("+AB", &en), NAS_SE_SP2);
    T_EQ_STR(en.text, "AB");
    T_EQ_INT(nas_stars_parse("+", &en), NAS_SE_SP2);
    T_EQ_STR(en.text, "");
    T_EQ_INT(nas_stars_parse("120", &en), NAS_SE_ALT);
    T_EQ_INT(en.alt, 120);
    T_EQ_INT(nas_stars_parse("1D", &en), NAS_SE_TCP);
    T_EQ_INT(en.subset, 1);
    T_EQ_STR(en.sector, "D");
    T_ASSERT(!en.pointout);
    T_EQ_INT(nas_stars_parse("D*", &en), NAS_SE_TCP);
    T_EQ_INT(en.subset, -1);
    T_ASSERT(en.pointout);
    T_EQ_INT(nas_stars_parse("2B1 EIN123", &en), NAS_SE_TCP);
    T_EQ_STR(en.sector, "B1");
    T_EQ_STR(en.acid, "EIN123");
    T_EQ_INT(nas_stars_parse("RNV", &en), NAS_SE_WORD);
    T_EQ_STR(en.text, "RNV");
    T_EQ_INT(nas_stars_parse("EIDW_TWR*", &en), NAS_SE_WORD);
    T_EQ_STR(en.text, "EIDW_TWR");
    T_ASSERT(en.pointout);
    T_EQ_INT(nas_stars_parse("A B C", &en), NAS_SE_BAD);
    T_EQ_INT(nas_stars_parse("*", &en), NAS_SE_BAD);

    T_CASE("nas stars: a track by member names on the hub, by numbers over UDP");
    {
        nas_stars_track t;
        nas_track_owner o;
        nas_stars_hist h[2];
        nas_stars_shared sh;
        int enc;
        memset(&t, 0, sizeof t);
        memset(&o, 0, sizeof o);
        memset(&sh, 0, sizeof sh);
        o.callsign = "EIDW_APP";
        o.facility = "DUB";
        o.has_subset = 1;
        o.subset = 1;
        o.sector = "A";
        o.type = NAS_OWNER_STARS;
        h[0].s = 1800000005;
        h[0].lat = 53.43;
        h[0].lon = -6.25;
        h[1] = h[0];
        h[1].s = 1800000000;
        snprintf(sh.tcp_id, sizeof sh.tcp_id, "dub-tcp-1a");
        sh.highlighted = 1;
        sh.leader = 8;
        t.id = "00000000000000aa";
        t.aircraft_id = "EIN123";
        t.hist = h;
        t.nhist = 2;
        t.lat = 53.43;
        t.lon = -6.25;
        t.has_alt = 1;
        t.alt = 50;
        t.has_beacon = 1;
        t.beacon = 4601;
        t.xpdr = NAS_XPDR_A | NAS_XPDR_C | NAS_XPDR_IDENT;
        t.voice = NAS_VOICE_FULL;
        t.sp1 = "RNV";
        t.owner = &o;
        t.shared = &sh;
        t.nshared = 1;
        for (enc = NAS_ENC_HUB; enc <= NAS_ENC_UDP; enc++) {
            int k;
            buf_init(&b, 4096);
            nas_put_stars_track(&b, &t, enc);
            mp_reader_init(&r, b.p, b.len);
            T_EQ_INT(mp_read_array(&r, &n), 0);
            T_EQ_INT(n, 38);
            T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
            T_EQ_STR(s, "00000000000000aa");
            T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
            T_EQ_STR(s, "EIN123");
            T_EQ_INT(mp_skip(&r), 0);
            T_EQ_INT(mp_read_array(&r, &n), 0); /* history */
            T_EQ_INT(n, 2);
            for (k = 0; k < 2; k++)
                T_EQ_INT(mp_skip(&r), 0);
            for (k = 4; k < 13; k++)
                T_EQ_INT(mp_skip(&r), 0);
            if (enc == NAS_ENC_HUB) {
                T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
                T_EQ_STR(s, "None");
                T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
                T_EQ_STR(s, "A, C, Identing");
            } else {
                T_EQ_INT(mp_read_i64(&r, &v), 0);
                T_EQ_INT(v, 0);
                T_EQ_INT(mp_read_i64(&r, &v), 0);
                T_EQ_INT(v, 14);
            }
            for (k = 15; k < 21; k++)
                T_EQ_INT(mp_skip(&r), 0);
            T_EQ_INT(mp_read_array(&r, &n), 0); /* owner */
            T_EQ_INT(n, 5);
            for (k = 0; k < 4; k++)
                T_EQ_INT(mp_skip(&r), 0);
            if (enc == NAS_ENC_HUB) {
                T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
                T_EQ_STR(s, "Stars");
            } else {
                T_EQ_INT(mp_read_i64(&r, &v), 0);
                T_EQ_INT(v, 2);
            }
            for (k = 22; k < 36; k++)
                T_EQ_INT(mp_skip(&r), 0);
            T_EQ_INT(mp_read_array(&r, &n), 0);
            T_EQ_INT(n, 0);
            T_EQ_INT(mp_read_map(&r, &n), 0);
            T_EQ_INT(n, 1);
            T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
            T_EQ_STR(s, "dub-tcp-1a");
            T_EQ_INT(mp_read_array(&r, &n), 0);
            T_EQ_INT(n, 8);
            T_EQ_INT(mp_skip(&r), 0);
            T_EQ_INT(mp_skip(&r), 0);
            if (enc == NAS_ENC_HUB) {
                T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
                T_EQ_STR(s, "N");
            } else {
                T_EQ_INT(mp_read_i64(&r, &v), 0);
                T_EQ_INT(v, 8);
            }
            for (k = 0; k < 5; k++)
                T_EQ_INT(mp_skip(&r), 0);
            T_ASSERT(mp_at_end(&r));
            buf_free(&b);
        }
    }

    T_CASE("nas stars: a command as the client sends it");
    {
        nas_stars_cmd cmd;
        buf_init(&b, 1024);
        mp_array(&b, 6);
        mp_array(&b, 3);
        mp_str(&b, "DUB");
        mp_int(&b, 1);
        mp_str(&b, "A");
        mp_str(&b, "Handoff");
        mp_str(&b, "1D");
        mp_array(&b, 2);
        mp_str(&b, "00000000000000aa");
        mp_nil(&b);
        mp_array(&b, 2);
        mp_nil(&b);
        mp_array(&b, 2);
        mp_f64(&b, 53.5);
        mp_f64(&b, -6.0);
        mp_bool(&b, 1);
        mp_reader_init(&r, b.p, b.len);
        T_EQ_INT(nas_read_stars_cmd(&r, &cmd), 0);
        T_EQ_STR(cmd.facility, "DUB");
        T_ASSERT(cmd.has_subset && cmd.subset == 1);
        T_EQ_STR(cmd.sector, "A");
        T_EQ_INT(cmd.type, NAS_SC_HANDOFF);
        T_EQ_STR(cmd.text, "1D");
        T_ASSERT(cmd.click[0].has_track && !cmd.click[0].has_loc);
        T_EQ_STR(cmd.click[0].track, "00000000000000aa");
        T_ASSERT(!cmd.click[1].has_track && cmd.click[1].has_loc);
        T_ASSERT(cmd.click[1].lat == 53.5);
        T_ASSERT(cmd.invert);
        buf_free(&b);
    }

    T_CASE("nas stars: a shared track state with a query time");
    {
        nas_stars_shared_update u;
        uint8_t ts[8];
        uint64_t x = (uint64_t)500000000u << 34 | 1800000000u;
        int i;
        for (i = 0; i < 8; i++)
            ts[i] = (uint8_t)(x >> (8 * (7 - i)));
        buf_init(&b, 1024);
        mp_array(&b, 12);
        mp_str(&b, "DUB");
        mp_str(&b, "dub-tcp-1a");
        mp_str(&b, "00000000000000aa");
        mp_str(&b, "EIN123");
        mp_bool(&b, 1);
        mp_bool(&b, 0);
        mp_str(&b, "NE");
        mp_ext(&b, -1, ts, 8);
        mp_bool(&b, 0);
        mp_str(&b, "JRing");
        mp_f64(&b, 3.0);
        mp_bool(&b, 1);
        mp_reader_init(&r, b.p, b.len);
        T_EQ_INT(nas_read_stars_shared(&r, &u), 0);
        T_EQ_STR(u.st.tcp_id, "dub-tcp-1a");
        T_EQ_STR(u.aircraft_id, "EIN123");
        T_ASSERT(u.st.force_fdb && !u.st.highlighted && u.st.recent_po);
        T_EQ_INT(u.st.leader, 9);
        T_ASSERT(u.st.has_query);
        T_EQ_INT(u.st.query_s, 1800000000);
        T_EQ_INT(u.st.query_ns, 500000000);
        T_EQ_INT(u.st.tpa_type, 1);
        buf_free(&b);
    }

    T_CASE("nas stars: a UDP entity update head");
    buf_init(&b, 256);
    nas_put_udp_entity_head(&b, NAS_TOPIC_STARS_TRACKS, "DUB", 0, 0, NULL, NAS_ENTITY_STARS_TRACK);
    {
        static const uint8_t want[] = {0x92, 0x03, 0x92, 0x94, 0x16, 0xa3, 'D', 'U', 'B', 0xc0, 0xc0, 0x92, 0x16};
        T_EQ_INT(b.len, sizeof want);
        T_ASSERT(b.len == sizeof want && memcmp(b.p, want, sizeof want) == 0);
    }
    buf_free(&b);
}

/* ---- the STARS display end to end ------------------------------------------------------------ */

/* What a test reads back from one track in a ReceiveStarsTracks call. */
typedef struct {
    char id[24];
    int alt, temp;               /* -1 nil */
    char xpdr[32];
    char sp1[16], sp2[16];
    char owner[20], owner_type[12], owner_sector[8];
    char peer[20];
    char po_status[12], po_to[24], po_from[24];
    char shared_tcp[48];
    int shared_hl, shared_prev, shared_recent;
} tview;

/* A string, nil (""), or an enumeration by number (its digits). */
static int rd_str(mp_reader *r, char *out, size_t cap)
{
    int k = mp_read_nil_opt(r);
    if (k == 1) {
        out[0] = '\0';
        return 0;
    }
    if (k == 0 && mp_peek(r) == MP_T_INT) {
        int64_t v;
        if (mp_read_i64(r, &v) != 0)
            return -1;
        snprintf(out, cap, "%lld", (long long)v);
        return 0;
    }
    return k < 0 ? -1 : mp_read_cstr(r, out, cap);
}

static int rd_int(mp_reader *r, int *out)
{
    int64_t v;
    int k = mp_read_nil_opt(r);
    if (k == 1) {
        *out = -1;
        return 0;
    }
    if (k < 0 || mp_read_i64(r, &v) != 0)
        return -1;
    *out = (int)v;
    return 0;
}

static int rd_skip(mp_reader *r, int n)
{
    while (n-- > 0)
        if (mp_skip(r) != 0)
            return -1;
    return 0;
}

static int rd_owner(mp_reader *r, char *cs, char *type, char *sector)
{
    uint32_t n;
    cs[0] = type[0] = sector[0] = '\0';
    if (mp_read_nil_opt(r) == 1)
        return 0;
    if (mp_read_array(r, &n) != 0 || n != 5 || rd_str(r, cs, 20) != 0 || mp_skip(r) != 0 || mp_skip(r) != 0 ||
        rd_str(r, sector, 8) != 0 || rd_str(r, type, 12) != 0)
        return -1;
    return 0;
}

static int rd_tcp_id(mp_reader *r, char *id)
{
    uint32_t n;
    if (mp_read_array(r, &n) != 0 || n != 5 || rd_skip(r, 2) != 0 || rd_str(r, id, 24) != 0 || rd_skip(r, 2) != 0)
        return -1;
    return 0;
}

static int rd_track(mp_reader *r, tview *v)
{
    uint32_t n, m, i;
    char dummy[20];
    memset(v, 0, sizeof *v);
    if (mp_read_array(r, &n) != 0 || n != 38 || rd_str(r, v->id, sizeof v->id) != 0 || rd_skip(r, 4) != 0)
        return -1;
    if (mp_skip(r) != 0 || rd_int(r, &v->alt) != 0 || mp_skip(r) != 0 || rd_int(r, &v->temp) != 0 ||
        rd_skip(r, 5) != 0 || rd_str(r, v->xpdr, sizeof v->xpdr) != 0 || rd_skip(r, 3) != 0 ||
        rd_str(r, v->sp1, sizeof v->sp1) != 0 || mp_skip(r) != 0 || rd_str(r, v->sp2, sizeof v->sp2) != 0)
        return -1;
    if (rd_owner(r, v->owner, v->owner_type, v->owner_sector) != 0 || rd_owner(r, v->peer, dummy, dummy) != 0 ||
        mp_skip(r) != 0)
        return -1;
    if (mp_read_nil_opt(r) != 1) {
        if (mp_read_array(r, &m) != 0 || m != 3 || rd_tcp_id(r, v->po_to) != 0 || rd_tcp_id(r, v->po_from) != 0 ||
            rd_str(r, v->po_status, sizeof v->po_status) != 0)
            return -1;
    }
    if (rd_skip(r, 12) != 0 || mp_read_map(r, &m) != 0)
        return -1;
    for (i = 0; i < m; i++) {
        int b;
        if (rd_str(r, v->shared_tcp, sizeof v->shared_tcp) != 0 || mp_read_array(r, &n) != 0 || n != 8 ||
            mp_skip(r) != 0 || mp_read_bool(r, &v->shared_hl) != 0 || rd_skip(r, 2) != 0 ||
            mp_read_bool(r, &v->shared_prev) != 0 || rd_skip(r, 2) != 0 || mp_read_bool(r, &b) != 0)
            return -1;
        v->shared_recent = b;
    }
    return 0;
}

/* The track with this id in a ReceiveStarsTracks call: 0 found. */
static int track_in(const nc_call *k, const char *id, tview *v)
{
    mp_reader r;
    uint32_t n, m, i;
    mp_reader_init(&r, k->args.p, k->args.len);
    if (mp_read_array(&r, &n) != 0 || n != 2 || mp_skip(&r) != 0 || mp_read_array(&r, &m) != 0)
        return -1;
    for (i = 0; i < m; i++) {
        if (rd_track(&r, v) != 0)
            return -1;
        if (strcmp(v->id, id) == 0)
            return 0;
    }
    return -1;
}

typedef int (*tview_ok)(const tview *v, const void *arg);

/* Wait for a pushed track that passes ok. */
static int wait_track(nc *c, const char *id, tview_ok ok, const void *arg, tview *out)
{
    long long end = loop_now_ms() + 4000;
    while (loop_now_ms() < end) {
        nc_call *k = nc_wait(c, "ReceiveStarsTracks", 200);
        if (k != NULL && track_in(k, id, out) == 0 && ok(out, arg))
            return 1;
    }
    return 0;
}

static int tv_any(const tview *v, const void *a) { (void)v, (void)a; return 1; }
static int tv_owner(const tview *v, const void *a) { return strcmp(v->owner, a) == 0; }
static int tv_peer(const tview *v, const void *a) { return strcmp(v->peer, a) == 0; }
static int tv_po(const tview *v, const void *a) { return strcmp(v->po_status, a) == 0; }
static int tv_sp1(const tview *v, const void *a) { return strcmp(v->sp1, a) == 0; }
static int tv_sp2(const tview *v, const void *a) { return strcmp(v->sp2, a) == 0; }
static int tv_temp(const tview *v, const void *a) { return v->temp == *(const int *)a; }
static int tv_hl(const tview *v, const void *a) { (void)a; return v->shared_hl; }

/* A STARS command; the display error ("" success). */
static int stars_cmd(nc *c, const char *type, const char *text, const char *track, char *err, size_t cap)
{
    buf a;
    int rc;
    nc_clear(c); /* what the command changes comes after */
    buf_init(&a, 1024);
    mp_array(&a, 6);
    mp_array(&a, 3);
    mp_str(&a, "DUB");
    mp_int(&a, 1);
    mp_str(&a, "A");
    mp_str(&a, type);
    mp_str(&a, text);
    if (track) {
        mp_array(&a, 2);
        mp_str(&a, track);
        mp_nil(&a);
    } else {
        mp_nil(&a);
    }
    mp_nil(&a);
    mp_bool(&a, 0);
    rc = nc_invoke(c, "ProcessStarsCommand", &a, 1, 3000);
    buf_free(&a);
    err[0] = '\0';
    if (rc != 3)
        return -1;
    {
        mp_reader r;
        uint32_t n;
        mp_reader_init(&r, c->done_value.p, c->done_value.len);
        if (mp_read_array(&r, &n) != 0 || n != 2 || rd_str(&r, err, cap) != 0)
            return -1;
    }
    return 0;
}

static void pilot_fly(nh *h, int i, double lat, double lon, int on_ground, uint16_t code)
{
    v2_motion m;
    memset(&m, 0, sizeof m);
    m.kind = V2_MODEL_FULL;
    m.lat = deg_lat(lat);
    m.lon = deg_lon(lon);
    m.alt = on_ground ? 7400 : 12200; /* just off the runway: 400 ft */
    m.flags = on_ground ? V2_MF_ON_GROUND : 0;
    m.disc.xpdr_code = code;
    m.disc.xpdr_mode = V2_XPDR_MODE_C;
    (void)v2c_set_own(h->raw[i], &m, h->sm.now);
}

/* Consolidation items: the owner TCP id of a TCP ("" none), -1 not there. */
static int consol_owner(const nc_call *k, const char *tcp, char *owner)
{
    mp_reader r;
    uint32_t n, m, i, f;
    mp_reader_init(&r, k->args.p, k->args.len);
    if (mp_read_array(&r, &n) != 0 || n != 2 || mp_skip(&r) != 0 || mp_read_array(&r, &m) != 0)
        return -1;
    for (i = 0; i < m; i++) {
        char id[24];
        if (mp_read_array(&r, &f) != 0 || f != 5 || rd_tcp_id(&r, id) != 0)
            return -1;
        owner[0] = '\0';
        if (mp_read_nil_opt(&r) != 1 && rd_tcp_id(&r, owner) != 0)
            return -1;
        if (rd_skip(&r, 3) != 0)
            return -1;
        if (strcmp(id, tcp) == 0)
            return 0;
    }
    return -1;
}

static void test_stars(void)
{
    nh h;
    nc c;
    buf resp, a;
    char token[64], err[64], tid[17];
    int pilot, dir;
    uint64_t me_s, dir_s, pilot_s;
    tview v;
    memset(&c, 0, sizeof c);
    nh_init(&h);
    c.pump = nh_pump;
    c.pump_ud = &h;
    c.port = nas_http_port(h.e);
    buf_init(&resp, 4u << 20);
    buf_init(&a, 1u << 16);

    T_CASE("nas stars: an approach controller with a director beside it");
    T_EQ_INT(nc_http(&c, "POST", "/api/fsd-jwt", "", "{\"cid\":\"1001\",\"password\":\"pw\"}", &resp), 0);
    {
        json_tok t[16];
        const char *body = body_of(&resp);
        int k = json_parse(slice_cstr(body), t, 16), ti = k > 0 ? json_get(t, 0, "token") : -1;
        T_ASSERT(ti >= 0 && json_string(&t[ti], token, sizeof token) == 0);
    }
    pilot = raw_add(&h, V2_ROLE_PILOT, 1003, "EIN123", "Pilot One");
    dir = raw_add(&h, V2_ROLE_ATC, 1004, "EIDW_F_APP", "Director Person");
    T_ASSERT(nh_until(&h, &h.ev[pilot].online, 1));
    T_ASSERT(nh_until(&h, &h.ev[dir].online, 1));
    pilot_fly(&h, pilot, 53.4300, -6.2500, 1, 02000);
    atc_state(&h, dir, 5, 119550, 53.4213, -6.2701);
    file_plan(&h, pilot);
    nh_spin(&h, SEC);
    pilot_s = v2c_session(h.raw[pilot]);
    dir_s = v2c_session(h.raw[dir]);
    nas_hex64(tid, pilot_s);

    T_EQ_INT(nc_connect(&c, "/hubs/client", token), 0);
    T_EQ_INT(nc_invoke(&c, "GetServerConfiguration", NULL, 0, 2000), 3);
    put_start(&a, "dub-app", "Controller1");
    T_EQ_INT(nc_invoke(&c, "StartSession", &a, 1, 5000), 3);
    T_EQ_STR(nas_callsign(h.e), "EIDW_APP");
    me_s = v2c_session(nas_v2c(h.e));
    T_EQ_INT(nc_invoke(&c, "ActivateSession", NULL, 0, 2000), 2);
    buf_reset(&a);
    mp_array(&a, 1);
    mp_int(&a, 121100000);
    mp_array(&a, 1);
    mp_int(&a, 121100000);
    T_EQ_INT(nc_invoke(&c, "SetFrequencies", &a, 2, 2000), 2);
    nh_spin(&h, 2 * SEC);

    T_CASE("nas stars: consolidation from who is online");
    buf_reset(&a);
    topic(&a, "StarsConsolidation", "DUB");
    T_EQ_INT(nc_invoke(&c, "Subscribe", &a, 1, 2000), 2);
    {
        nc_call *k = nc_wait(&c, "ReceiveStarsConsolidationItems", 2000);
        char owner[24];
        T_ASSERT(k != NULL);
        if (k != NULL) {
            T_EQ_INT(consol_owner(k, "dub-tcp-1a", owner), 0);
            T_EQ_STR(owner, "");
            T_EQ_INT(consol_owner(k, "dub-tcp-1d", owner), 0);
            T_EQ_STR(owner, ""); /* the director staffs it */
        }
    }

    T_CASE("nas stars: tracks and flight plans after subscribing");
    buf_reset(&a);
    topic(&a, "FlightPlans", "EISN");
    T_EQ_INT(nc_invoke(&c, "Subscribe", &a, 1, 2000), 2);
    buf_reset(&a);
    topic(&a, "StarsTracks", "DUB");
    T_EQ_INT(nc_invoke(&c, "Subscribe", &a, 1, 2000), 2);
    T_ASSERT(wait_track(&c, tid, tv_any, NULL, &v));
    T_EQ_STR(v.owner, "");
    T_EQ_STR(v.xpdr, "A, C");
    T_EQ_INT(v.alt, 2);

    T_CASE("nas stars: auto-track starts a departure as it lifts off");
    buf_reset(&a);
    mp_array(&a, 2);
    mp_str(&a, "dub-app");
    mp_array(&a, 1);
    mp_str(&a, "EIDW");
    T_EQ_INT(nc_invoke(&c, "UpdateAutoTrackAirports", &a, 1, 2000), 3);
    T_ASSERT(bhas(&c.done_value, "EIDW"));
    {
        /* a simulator sends frames: the filter sends what it must */
        int i;
        for (i = 0; i < 20 && h.ev[dir].atc_ops[V2_ATC_INIT_TRACK] == 0; i++) {
            pilot_fly(&h, pilot, 53.4300, -6.2500, 0, 04601);
            nh_spin(&h, SEC / 5);
        }
    }
    T_ASSERT(wait_track(&c, tid, tv_owner, "EIDW_APP", &v));
    T_EQ_STR(v.owner_type, "Stars");
    T_EQ_STR(v.owner_sector, "A");
    T_ASSERT(nh_until(&h, &h.ev[dir].atc_ops[V2_ATC_INIT_TRACK], 1));

    T_CASE("nas stars: terminate and initiate control");
    T_EQ_INT(stars_cmd(&c, "TerminateControl", "", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nh_until(&h, &h.ev[dir].atc_ops[V2_ATC_DROP_TRACK], 1));
    T_ASSERT(wait_track(&c, tid, tv_owner, "", &v));
    T_EQ_INT(stars_cmd(&c, "TerminateControl", "", tid, err, sizeof err), 0);
    T_EQ_STR(err, "ILL TRK");
    T_EQ_INT(stars_cmd(&c, "InitiateControl", "EIN123", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nh_until(&h, &h.ev[dir].atc_ops[V2_ATC_INIT_TRACK], 2));
    T_ASSERT(wait_track(&c, tid, tv_owner, "EIDW_APP", &v));

    T_CASE("nas stars: scratchpads and temporary altitude go out as ATC_DATA");
    T_EQ_INT(stars_cmd(&c, "Implied", "RNV", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nh_until(&h, &h.ev[dir].atc_ops[V2_ATC_SCRATCHPAD], 1));
    T_EQ_STR(h.ev[dir].atc_arg, "RNV");
    T_ASSERT(wait_track(&c, tid, tv_sp1, "RNV", &v));
    T_EQ_INT(stars_cmd(&c, "Implied", "+X1", tid, err, sizeof err), 0);
    T_ASSERT(nh_until(&h, &h.ev[dir].atc_ops[V2_ATC_SCRATCHPAD2], 1));
    T_ASSERT(wait_track(&c, tid, tv_sp2, "X1", &v));
    T_EQ_INT(stars_cmd(&c, "Implied", "080", tid, err, sizeof err), 0);
    T_ASSERT(nh_until(&h, &h.ev[dir].atc_ops[V2_ATC_TEMP_ALT], 1));
    T_EQ_STR(h.ev[dir].atc_arg, "8000");
    {
        int want = 80;
        T_ASSERT(wait_track(&c, tid, tv_temp, &want, &v));
    }
    T_EQ_INT(stars_cmd(&c, "Implied", ".", tid, err, sizeof err), 0);
    T_ASSERT(wait_track(&c, tid, tv_sp1, "", &v));

    T_CASE("nas stars: a handoff to a TCP reaches the controller working it");
    T_EQ_INT(stars_cmd(&c, "Implied", "1D", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nh_until(&h, &h.ev[dir].handoffs[V2_HANDOFF_REQUEST], 1));
    T_EQ_INT((long long)h.ev[dir].handoff_from, (long long)me_s);
    T_ASSERT(wait_track(&c, tid, tv_peer, "EIDW_F_APP", &v));
    /* recalled by a click, offered again by F5 */
    T_EQ_INT(stars_cmd(&c, "Implied", "", tid, err, sizeof err), 0);
    T_ASSERT(nh_until(&h, &h.ev[dir].handoffs[V2_HANDOFF_CANCEL], 1));
    T_ASSERT(wait_track(&c, tid, tv_peer, "", &v));
    T_EQ_INT(stars_cmd(&c, "Handoff", "1D", tid, err, sizeof err), 0);
    T_ASSERT(nh_until(&h, &h.ev[dir].handoffs[V2_HANDOFF_REQUEST], 2));
    T_ASSERT(wait_track(&c, tid, tv_peer, "EIDW_F_APP", &v));
    /* the director accepts: owner and previously-owned for our TCP */
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_HANDOFF);
        m.u.handoff.op = V2_HANDOFF_ACCEPT;
        m.u.handoff.to = me_s;
        m.u.handoff.target = pilot_s;
        T_EQ_INT(v2c_send(h.raw[dir], &m), 0);
    }
    T_ASSERT(wait_track(&c, tid, tv_owner, "EIDW_F_APP", &v));
    T_EQ_STR(v.owner_sector, "D");
    T_EQ_STR(v.peer, "");
    T_EQ_STR(v.shared_tcp, "dub-tcp-1a");
    T_ASSERT(v.shared_prev);
    T_EQ_INT(stars_cmd(&c, "Implied", "1D", tid, err, sizeof err), 0);
    T_EQ_STR(err, "ILL TRK");

    T_CASE("nas stars: a point-out to us, accepted by a click");
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_POINTOUT);
        m.u.pointout.to = me_s;
        m.u.pointout.target = pilot_s;
        T_EQ_INT(v2c_send(h.raw[dir], &m), 0);
    }
    T_ASSERT(wait_track(&c, tid, tv_po, "Pending", &v));
    T_EQ_STR(v.po_to, "dub-tcp-1a");
    T_EQ_STR(v.po_from, "dub-tcp-1d");
    T_EQ_INT(stars_cmd(&c, "Implied", "", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nh_until(&h, &h.ev[dir].atc_ops[V2_ATC_POINTOUT_ACCEPT], 1));
    T_EQ_INT((long long)h.ev[dir].atc_to, (long long)dir_s);
    T_ASSERT(wait_track(&c, tid, tv_po, "Accepted", &v));
    T_ASSERT(v.shared_recent);

    T_CASE("nas stars: our point-out to the director, rejected there");
    T_EQ_INT(stars_cmd(&c, "Implied", "1D*", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nh_until(&h, &h.ev[dir].pointouts, 1));
    T_ASSERT(wait_track(&c, tid, tv_po, "Pending", &v));
    T_EQ_STR(v.po_from, "dub-tcp-1a");
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_ATC_DATA);
        m.u.atc_data.to.kind = V2_DEST_SESSION;
        m.u.atc_data.to.session = me_s;
        m.u.atc_data.op = V2_ATC_POINTOUT_REJECT;
        m.u.atc_data.target = pilot_s;
        T_EQ_INT(v2c_send(h.raw[dir], &m), 0);
    }
    T_ASSERT(wait_track(&c, tid, tv_po, "Rejected", &v));
    T_EQ_INT(stars_cmd(&c, "Implied", "9Z*", tid, err, sizeof err), 0);
    T_EQ_STR(err, "ILL POS");

    T_CASE("nas stars: a handoff back to us, accepted with F5");
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_HANDOFF);
        m.u.handoff.op = V2_HANDOFF_REQUEST;
        m.u.handoff.to = me_s;
        m.u.handoff.target = pilot_s;
        T_EQ_INT(v2c_send(h.raw[dir], &m), 0);
    }
    T_ASSERT(wait_track(&c, tid, tv_peer, "EIDW_APP", &v));
    T_EQ_INT(stars_cmd(&c, "Handoff", "EIN123", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nh_until(&h, &h.ev[dir].handoffs[V2_HANDOFF_ACCEPT], 1));
    T_ASSERT(wait_track(&c, tid, tv_owner, "EIDW_APP", &v));

    T_CASE("nas stars: shared display state is kept and echoed");
    buf_reset(&a);
    mp_array(&a, 12);
    mp_str(&a, "DUB");
    mp_str(&a, "dub-tcp-1a");
    mp_str(&a, tid);
    mp_str(&a, "EIN123");
    mp_bool(&a, 0);
    mp_bool(&a, 1);
    mp_str(&a, "Default");
    mp_nil(&a);
    mp_bool(&a, 0);
    mp_str(&a, "None");
    mp_f64(&a, 0.0);
    mp_bool(&a, 0);
    T_EQ_INT(nc_invoke(&c, "UpdateStarsSharedTrackState", &a, 1, 2000), 2);
    T_ASSERT(wait_track(&c, tid, tv_hl, NULL, &v));

    T_CASE("nas stars: flight data in the readout area; unknown functions refused");
    T_EQ_INT(stars_cmd(&c, "FlightData", "EIN123 4601", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nh_until(&h, &h.ev[dir].atc_ops[V2_ATC_BEACON], 1));
    T_EQ_STR(h.ev[dir].atc_arg, "4601");
    nh_spin(&h, SEC);
    nc_clear(&c);
    T_EQ_INT(stars_cmd(&c, "FlightData", "EIN123", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");
    {
        nc_call *k = nc_wait(&c, "ReceiveStarsReadoutArea", 2000);
        T_ASSERT(k != NULL);
        if (k != NULL) {
            T_ASSERT(bhas(&k->args, "EIN123 A320 4601"));
            T_ASSERT(bhas(&k->args, "EIDW LEMD FL350"));
        }
    }
    T_EQ_INT(stars_cmd(&c, "VfrPlan", "EIN123", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "ILL FNCT");
    T_EQ_INT(stars_cmd(&c, "Implied", "RNV", "0000000000000000", err, sizeof err), 0);
    T_EQ_STR(err, "ILL TRK");

    T_CASE("nas stars: position refreshes over the UDP side channel");
    {
        udp_sock u;
        udp_msg m;
        uint8_t out[128], in[1500];
        buf reg;
        int got = 0;
        long long end = loop_now_ms() + 4000;
        T_EQ_INT(udp_open(&u, "127.0.0.1", 0, 0), 0);
        buf_init(&reg, 128);
        mp_array(&reg, 2);
        mp_int(&reg, 1);
        mp_array(&reg, 1);
        mp_str(&reg, c.conn_id);
        memcpy(out, reg.p, reg.len);
        memset(&m, 0, sizeof m);
        m.buf = out;
        m.cap = m.len = reg.len;
        T_EQ_INT(udp_addr_parse(&m.addr, "127.0.0.1", (uint16_t)nas_udp_port(h.e)), 0);
        T_EQ_INT(udp_send_batch(&u, &m, 1), 1);
        while (!got && loop_now_ms() < end) {
            nh_pump(&h, 1);
            m.buf = in;
            m.cap = sizeof in;
            m.len = 0;
            if (udp_recv_batch(&u, &m, 1) == 1 && m.len > 13 && in[0] == 0x92 && in[1] == 0x03)
                got = 1;
        }
        T_ASSERT(got);
        if (got) {
            static const uint8_t head[] = {0x92, 0x03, 0x92, 0x94, 0x16, 0xa3, 'D', 'U', 'B', 0xc0, 0xc0, 0x92, 0x16};
            mp_reader r;
            T_ASSERT(memcmp(in, head, sizeof head) == 0);
            mp_reader_init(&r, in + sizeof head, m.len - sizeof head);
            T_EQ_INT(rd_track(&r, &v), 0);
            T_EQ_STR(v.id, tid);
            T_EQ_STR(v.owner, "EIDW_APP");
        }
        buf_free(&reg);
        udp_close(&u);
    }

    T_CASE("nas stars: the director leaves: its TCP consolidates into ours");
    nc_clear(&c);
    v2c_stop(h.raw[dir], h.sm.now);
    {
        long long end = loop_now_ms() + 4000;
        int ok = 0;
        while (!ok && loop_now_ms() < end) {
            nc_call *k = nc_wait(&c, "ReceiveStarsConsolidationItems", 200);
            char owner[24];
            ok = k != NULL && consol_owner(k, "dub-tcp-1d", owner) == 0 && strcmp(owner, "dub-tcp-1a") == 0;
        }
        T_ASSERT(ok);
    }

    T_EQ_INT(nc_invoke(&c, "EndSession", NULL, 0, 2000), 2);
    nc_close(&c);
    buf_free(&a);
    buf_free(&resp);
    nh_free(&h);
}

void suite_nas_engine(void)
{
    test_facility();
    test_records();
    test_stars_records();
    test_engine();
    test_stars();
}
