/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The nas engine (src/nas): the facility model and records, then the
 * engine end to end: its HTTP endpoints and hub on a real loopback socket,
 * its v2 session on the simulated network against the v2 server, with a
 * pilot and a controller as plain v2 clients beside it. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fsd_client.h"
#include "harness.h"
#include "nas_client.h"
#include "sim.h"
#include "suites.h"

#include "client/client.h"
#include "core/buf.h"
#include "core/json.h"
#include "core/msgpack.h"
#include "crypto/crypto.h"
#include "atc/demo.h"
#include "nas/dto.h"
#include "nas/eram.h"
#include "atc/facility.h"
#include "atc/kinds.h"
#include "atc/magvar.h"
#include "nas/nas.h"
#include "atc/nasrec.h"
#include "atc/navdata.h"
#include "atc/posrec.h"
#include "nas/stars.h"
#include "atc/strips.h"
#include "nas/tower.h"
#include "net/fs.h"
#include "net/loop.h"
#include "net/udp.h"
#include "proto/fsd.h"
#include "store/store.h"
#include "transport/driver.h"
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

static int rd_skip_n(mp_reader *r, int n)
{
    while (n-- > 0)
        if (mp_skip(r) != 0)
            return -1;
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
    T_ASSERT(a.ntcp == 3 && a.ntcp <= 8);

    T_CASE("nas: the STARS adaptation 6d reads");
    {
        int dubf = nas_artcc_facility(&a, "DUB");
        const nas_slist *l = nas_artcc_list(&a, dubf, "P1");
        const nas_tcp *t1 = nas_artcc_tcp(&a, "dub-tcp-1t");
        T_ASSERT(dubf >= 0 && l != NULL && t1 != NULL);
        T_EQ_INT(a.fac[dubf].allow4, 0);
        T_EQ_INT(a.fac[dubf].autoconsol, 1);
        T_EQ_INT(a.fac[dubf].nts, 1);
        T_EQ_STR(a.ids[a.fac[dubf].ts0], "N");
        T_EQ_STR(t1->terminal, "N");
        T_EQ_STR(nas_artcc_default_plan(&a, dubf), "W");
        T_EQ_INT(a.ncfgp, 2);
        T_ASSERT(l != NULL && l->channel && l->ftype == NAS_FT_DEPARTURE && strcmp(l->airport, "EIDW") == 0);
        T_ASSERT(l != NULL && l->nsend == 1 && strcmp(a.ids[l->send0], "dub-tcp-1t") == 0);
        T_ASSERT(l != NULL && l->nrecv == 1 && strcmp(a.crecv[l->recv0].tcp, "dub-tcp-1a") == 0 &&
                 !a.crecv[l->recv0].auto_ack);
        T_EQ_INT(a.nicc, 1);
        T_EQ_STR(a.icc[0].cmd, "SX");
        T_ASSERT(a.icc[0].has_sp1 && !a.icc[0].has_sp2 && a.icc[0].global_leader == 8 && a.icc[0].local_leader == 0);
        T_ASSERT(a.icc[0].ftype == NAS_FT_DEPARTURE && strcmp(a.icc[0].exit, "SUR") == 0);
        T_EQ_INT(a.nrbc, 2);
        T_ASSERT(!a.rbc[0].star && a.rbc[1].star && a.rbc[0].nfix == 1 && strcmp(a.rbcfix[a.rbc[0].fix0].fix, "SUR") == 0);
        T_EQ_INT(a.nsfix, 1);
        T_EQ_STR(a.sfix[0].exit, "SUR");
        T_ASSERT(nas_route_pattern("SUROX#A", "SUROX2A") && !nas_route_pattern("SUROX#A", "SUROXXA") &&
                 !nas_route_pattern("SUROX#A", "SUROX2"));
    }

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

    T_CASE("nas: banks' kinds, neighbours, internal airports, ERAM adaptation");
    for (i = 0; i < a.nbank; i++) {
        if (a.bank[i].eram) {
            T_EQ_INT(a.bank[i].category, NAS_BANK_INTERNAL);
            T_EQ_INT(a.bank[i].priority, 0);
            T_EQ_INT(a.bank[i].subset, 1);
        } else {
            T_EQ_INT(a.bank[i].type, NAS_BANK_ANY);
            T_EQ_INT(a.bank[i].subset, -1);
        }
    }
    T_ASSERT(nas_artcc_neighbour(&a, 0, "EGPX"));
    T_ASSERT(!nas_artcc_neighbour(&a, 0, "EGTT"));
    T_ASSERT(nas_artcc_neighbour(&a, sf, "EISN"));
    T_ASSERT(nas_artcc_internal_airport(&a, sf, "EIDW"));
    T_ASSERT(nas_artcc_internal_airport(&a, 0, "EIDW"));
    T_ASSERT(!nas_artcc_internal_airport(&a, fi, "EIDW"));
    T_EQ_INT(a.fac[0].ca_floor_ft, 3000);
    T_EQ_INT(a.fac[0].nref, 1);
    T_EQ_STR(a.ids[a.fac[0].ref0], "DUB");
    T_EQ_INT(a.fac[0].ncoord, 1);
    T_EQ_INT(a.naptc, 1);
    T_ASSERT(a.naptc == 1 && a.aptc[0].c == 'D' && strcmp(a.aptc[0].airport, "EIDW") == 0);
    T_EQ_INT(a.nasr, 1);
    T_ASSERT(a.nasr == 1 && a.asr[0].range_nm == 60 && a.asr[0].ceiling_ft == 23000 &&
             fabs(a.asr[0].loc.lat - 53.4213) < 1e-9);
    T_EQ_INT(a.nhoid, 1);
    T_ASSERT(a.nhoid == 1 && a.hoid[0].number == 1 && strcmp(a.hoid[0].facility, "EISN") == 0 && a.hoid[0].fac == sf);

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

    T_CASE("nas: nav data, the documented vector");
    {
        static const char hex[] = "0a370a04454944571204454944571a044549534e22064455424c494e290000000000406e4032120904"
                                  "e78c28edb54a401131992a18951419c0121b0a0544554254531212090000000000c04a40110000000000"
                                  "0018c0";
        uint8_t raw[128];
        size_t i, n = strlen(hex) / 2u;
        nas_navdata nav;
        char err[128];
        const nas_airport *ap;
        const nas_fix *fx;
        for (i = 0; i < n; i++) {
            unsigned hi = (unsigned)(hex[2 * i] <= '9' ? hex[2 * i] - '0' : hex[2 * i] - 'a' + 10);
            unsigned lo = (unsigned)(hex[2 * i + 1] <= '9' ? hex[2 * i + 1] - '0' : hex[2 * i + 1] - 'a' + 10);
            raw[i] = (uint8_t)(hi << 4 | lo);
        }
        T_EQ_INT(nas_navdata_parse(&nav, raw, n, err, sizeof err), 0);
        T_EQ_INT(nav.napt, 1);
        T_EQ_INT(nav.nfix, 1);
        ap = nas_navdata_airport(&nav, "EIDW");
        T_ASSERT(ap != NULL);
        if (ap != NULL) {
            T_EQ_STR(ap->artcc, "EISN");
            T_EQ_STR(ap->name, "DUBLIN");
            T_ASSERT(fabs(ap->elevation_ft - 242.0) < 1e-9);
            T_ASSERT(ap->has_loc && fabs(ap->loc.lat - 53.4213) < 1e-9 && fabs(ap->loc.lon + 6.2701) < 1e-9);
        }
        fx = nas_navdata_fix(&nav, "DUBTS", NULL);
        T_ASSERT(fx != NULL && fabs(fx->loc.lat - 53.5) < 1e-9 && fabs(fx->loc.lon + 6.0) < 1e-9);
        T_ASSERT(nas_navdata_fix(&nav, "NOPE", NULL) == NULL);
        nas_navdata_free(&nav);
        /* cut anywhere inside: refused, never read past the end */
        for (i = 1; i < n; i++) {
            if (nas_navdata_parse(&nav, raw, i, err, sizeof err) == 0)
                nas_navdata_free(&nav);
        }
        raw[0] = 0x09; /* field 1 as a fixed64 */
        T_ASSERT(nas_navdata_parse(&nav, raw, n, err, sizeof err) != 0);
    }

    T_CASE("nas: nav data, runways, navaids, airways and procedures");
    buf_init(&b, 4096);
    nas_demo_navdata(&b);
    {
        nas_navdata nav;
        char err[128], frd[32], want[32];
        const nas_airport *ap;
        const nas_runway *rw;
        const nas_fixlist *aw;
        const nas_proc *pr;
        nas_geo p;
        T_EQ_INT(nas_navdata_parse(&nav, (const uint8_t *)b.p, b.len, err, sizeof err), 0);
        ap = nas_navdata_airport(&nav, "EIDW");
        T_ASSERT(ap != NULL && ap->nrw == 4);
        rw = nas_navdata_runway(&nav, ap, "28L");
        T_ASSERT(rw != NULL && rw->lda_ft == 8652 && rw->width_ft == 148 && fabs(rw->true_heading - 275.3) < 1e-9);
        T_ASSERT(rw != NULL && rw->has_start && rw->has_end && fabs(rw->start.lon + 6.2505) < 1e-9);
        T_ASSERT(nas_navdata_runway(&nav, ap, "99") == NULL);
        aw = nas_navdata_airway(&nav, "UL975");
        T_ASSERT(aw != NULL && aw->nf == 3);
        if (aw != NULL && aw->nf == 3)
            T_EQ_STR(nav.names[aw->f0 + 1], "SUROX");
        pr = nas_navdata_sid(&nav, "SUROX2A");
        T_ASSERT(pr != NULL && pr->nb == 2 && pr->nt == 1);
        if (pr != NULL && pr->nt == 1)
            T_EQ_INT(nav.trans[pr->t0].nf, 2);
        pr = nas_navdata_star(&nav, "LAPMO1W");
        T_ASSERT(pr != NULL && pr->nb == 2 && pr->nt == 1);
        if (pr != NULL && pr->nb == 2)
            T_EQ_STR(nav.names[pr->b0], "LAPMO");
        /* an FRD is from the nearest navaid (DUB), not a five-letter fix */
        p.lat = 53.4275;
        p.lon = -6.10;
        T_EQ_INT(nas_navdata_frd(&nav, p, 999.0, 2026.5, frd, sizeof frd), 0);
        nas_frd_text(want, sizeof want, "DUB", 53.5065, -6.3041, p.lat, p.lon, nas_magvar(53.5065, -6.3041, 2026.5));
        T_EQ_STR(frd, want);
        T_ASSERT(strncmp(frd, "DUB", 3) == 0 && strlen(frd) == 9);
        T_ASSERT(nas_navdata_frd(&nav, p, 1.0, 2026.5, frd, sizeof frd) != 0);
        nas_navdata_free(&nav);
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
        buf_reset(&b);
        mp_array(&b, 2);
        mp_int(&b, 22);
        mp_str(&b, "SAN");
        mp_reader_init(&r, b.p, b.len);
        T_EQ_INT(nas_topic_read(&r, &t), 0);
        T_EQ_STR(t.category, "StarsTracks");
        buf_reset(&o);
        nas_topic_put(&o, &t);
        T_ASSERT(o.len == b.len && memcmp(o.p, b.p, b.len) == 0);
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
    int plans, code_results;
    uint16_t code;
    int atis_lines, atis_end, replies;
    char reply0[64];
    int handoffs[5];                  /* by op */
    uint64_t handoff_from;
    int atc_ops[V2_ATC_OP_COUNT];     /* ATC_DATA by op */
    char atc_arg[64];
    char sp_arg[64]; /* the last SCRATCHPAD's */
    char sp2_arg[64]; /* a beacon replay can follow SCRATCHPAD2 in the same batch */
    uint64_t atc_to;                  /* the destination session (0: not to one) */
    int pointouts;
    uint64_t trk_owner;
    char fp_label[16];                /* the last FLIGHT_PLAN's label */
    uint64_t fp_subject;
    int fds;                          /* FACILITY_DATA received: the last one */
    int fd_kinds[64];                 /* by kind */
    uint8_t fd_kind, fd_flags;
    char fd_key[65];
    uint64_t fd_writer, fd_subject;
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
    char dir[512]; /* the server's facility data: the demo's */
} nh;

static void n_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    memset(out, 0, sizeof *out);
    if (len != 2 || memcmp(secret, "pw", 2) != 0 || cid < 1000 || cid > 1040)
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
            slice l = ev->msg->u.fp.label;
            size_t n = l.n < sizeof r->fp_label - 1u ? l.n : sizeof r->fp_label - 1u;
            memcpy(r->fp_label, l.p, n);
            r->fp_label[n] = '\0';
            r->fp_subject = ev->msg->u.fp.subject;
            r->plans++;
        } else if (ev->msg->type == V2_MSG_CODE_RESULT) {
            r->code = ev->msg->u.code_result.code;
            r->code_results++;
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
        } else if (ev->msg->type == V2_MSG_FACILITY_DATA) {
            const v2_facility_data *d = &ev->msg->u.facdata;
            size_t n = d->key.n < sizeof r->fd_key - 1u ? d->key.n : sizeof r->fd_key - 1u;
            memcpy(r->fd_key, d->key.p, n);
            r->fd_key[n] = '\0';
            r->fd_kind = d->kind;
            r->fd_flags = d->flags;
            r->fd_writer = d->writer;
            r->fd_subject = d->subject;
            if (d->kind < 64)
                r->fd_kinds[d->kind]++;
            r->fds++;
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
            if (d->op == V2_ATC_SCRATCHPAD)
                memcpy(r->sp_arg, r->atc_arg, n + 1u);
            if (d->op == V2_ATC_SCRATCHPAD2)
                memcpy(r->sp2_arg, r->atc_arg, n + 1u);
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

static uint64_t raw_caps = V2_CAP_ATC_TRACKS; /* raw_add: CLIENT_INFO.caps */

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
    cc.caps = raw_caps;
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
    for (i = 1000; i <= 1040; i++) {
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

static int nh_put(const char *dir, const char *name, const buf *b)
{
    char path[600];
    FILE *f;
    int ok;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    f = fopen(path, "wb");
    if (f == NULL)
        return -1;
    ok = fwrite(b->p, 1, b->len, f) == b->len;
    return fclose(f) == 0 && ok ? 0 : -1;
}

/* The built-in Dublin set as the server's facility data, so the server
 * runs the facility's automation as it would with an operator's. */
static void nh_data(nh *h)
{
    static const char *const vars[] = {"TMPDIR", "TEMP", "TMP"};
    static int seq;
    const char *base = "/tmp";
    char path[600];
    buf b;
    size_t i;
    for (i = 0; i < 3; i++)
        if (getenv(vars[i]) != NULL && getenv(vars[i])[0]) {
            base = getenv(vars[i]);
            break;
        }
    snprintf(h->dir, sizeof h->dir, "%s/ofsd-nh-%lld-%d", base, loop_now_ms(), ++seq);
    snprintf(path, sizeof path, "%s/ARTCCs", h->dir);
    T_EQ_INT(fs_mkdir(h->dir), 0);
    T_EQ_INT(fs_mkdir(path), 0);
    buf_init(&b, 4u << 20);
    nas_demo_artcc(&b);
    T_EQ_INT(nh_put(h->dir, "ARTCCs/EISN.json", &b), 0);
    buf_reset(&b);
    nas_demo_navdata(&b);
    T_EQ_INT(nh_put(h->dir, "NavData.dat", &b), 0);
    buf_free(&b);
}

static void nh_data_free(nh *h)
{
    char path[600];
    snprintf(path, sizeof path, "%s/ARTCCs/EISN.json", h->dir);
    (void)remove(path);
    snprintf(path, sizeof path, "%s/NavData.dat", h->dir);
    (void)remove(path);
    snprintf(path, sizeof path, "%s/ARTCCs", h->dir);
    (void)remove(path);
    (void)remove(h->dir);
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
    nh_data(h);
    h->cfg.facility_dir = h->dir;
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
    nh_data_free(h);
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

    T_CASE("nas engine: subscription errors and the active session");
    T_EQ_INT(nc_invoke(&c, "GetSessions", NULL, 0, 2000), 3);
    T_ASSERT(bhas(&c.done_value, "EIDW_TWR"));
    buf_reset(&a);
    topic(&a, "NoSuchTopic", "EIDW");
    T_EQ_INT(nc_invoke(&c, "Subscribe", &a, 1, 2000), 1);
    T_ASSERT(strstr(c.done_error, "Unknown topic.") != NULL);
    T_EQ_INT(nc_invoke(&c, "Subscribe", NULL, 0, 2000), 1);
    T_ASSERT(strstr(c.done_error, "Malformed topic.") != NULL);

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
            T_ASSERT(bhas(&k->args, "SUROX UL975 LAPEN")); /* DCT stripped */
            T_ASSERT(!bhas(&k->args, "DCT"));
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
    T_ASSERT(strstr(c.done_error, "HubException: Unknown method.") != NULL);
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

    T_CASE("nas engine: a lost link and its recovery each reach the same display once");
    {
        const char *event = "HandleFsdConnectionStateChanged";
        uint64_t id = v2c_session(nas_v2c(h.e));
        nc_call *msg;
        size_t idx;
        for (idx = 0; idx < h.sm.nnodes; idx++)
            if (h.sm.nodes[idx].ep == v2c_endpoint(nas_v2c(h.e)))
                break;
        T_ASSERT(idx < h.sm.nnodes);
        if (idx < h.sm.nnodes) {
            h.sm.nodes[idx].out.loss = 1.0;
            h.sn->out.loss = 1.0;
            msg = nc_wait(&c, event, 15000);
            T_ASSERT(msg != NULL && msg->args.len == 2 && (uint8_t)msg->args.p[1] == 0xc2);
            nh_spin(&h, 4 * SEC); /* a second retry still means one outage */
            h.sm.nodes[idx].out.loss = 0;
            h.sn->out.loss = 0;
            msg = nc_wait(&c, event, 15000);
            T_ASSERT(msg != NULL && msg->args.len == 2 && (uint8_t)msg->args.p[1] == 0xc3);
            T_EQ_INT(nc_count(&c, event), 2);
            T_ASSERT(nas_v2c(h.e) != NULL && v2c_session(nas_v2c(h.e)) == id);
        }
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

static const char *const SX_NAMES[] = {"NONE", "CLICK", "HANDOFF", "POINTOUT", "UNABLE", "STARSTAR", "FQL", "SP1",
                                        "SP2", "REPALT", "TEMPALT", "REQALT", "CODE", "TYPE", "SPC", "MODEC", "ASSOC",
                                        "UNSUP", "INIT", "TERM", "HO_ANSWER", "HO_NEAREST", "FDATA", "VFR", "VOICE",
                                        "CA", "RPOS_FLID", "RPOS_LOC", "RPOS_TRACK", "GLEADER", "CONSOL_SELF",
                                        "CONSOL", "COORD", "COORD_AUTO", "CLEAR_PREVIEW"};

static void sx_add(char *out, size_t cap, const char *k, const char *v)
{
    size_t n = strlen(out);
    (void)snprintf(out + n, cap - n, " %s=%s", k, v);
}

/* What a parse says, as text: the action, then every field set. */
static void sx_desc(const nas_sx *x, char *out, size_t cap)
{
    char v[64];
    int i;
    (void)snprintf(out, cap, "%s", SX_NAMES[x->act]);
    if (x->flid[0])
        sx_add(out, cap, "flid", x->flid);
    if (x->aid[0])
        sx_add(out, cap, "aid", x->aid);
    if (x->id[0])
        sx_add(out, cap, "id", x->id);
    if (x->ho_kind) {
        (void)snprintf(v, sizeof v, "%d:%d:%s:%c:%d", x->ho_kind, x->subset, x->sector, x->ho_letter ? x->ho_letter : '-',
                       x->ho_number);
        sx_add(out, cap, "ho", v);
    }
    if (x->also_sp)
        sx_add(out, cap, "also_sp", "1");
    if (x->val[0])
        sx_add(out, cap, "val", x->val);
    if (x->val2[0])
        sx_add(out, cap, "val2", x->val2);
    if (x->has_sp1)
        sx_add(out, cap, "sp1", "1");
    if (x->has_sp2)
        sx_add(out, cap, "sp2", "1");
    if (x->act == NAS_SX_REPALT || x->act == NAS_SX_TEMPALT || x->act == NAS_SX_REQALT || x->has_alt) {
        (void)snprintf(v, sizeof v, "%d", x->alt);
        sx_add(out, cap, "alt", v);
    }
    if (x->has_code) {
        (void)snprintf(v, sizeof v, "%04o", (unsigned)x->code);
        sx_add(out, cap, "code", v);
    }
    if (x->type[0])
        sx_add(out, cap, "type", x->type);
    if (x->equip[0])
        sx_add(out, cap, "eq", x->equip);
    if (x->dep[0])
        sx_add(out, cap, "dep", x->dep);
    if (x->dest[0])
        sx_add(out, cap, "dest", x->dest);
    if (x->rules) {
        v[0] = x->rules;
        v[1] = '\0';
        sx_add(out, cap, "rules", v);
    }
    if (x->spc) {
        (void)snprintf(v, sizeof v, "%#x", x->spc);
        sx_add(out, cap, "spc", v);
    }
    if (x->voice) {
        v[0] = (char)x->voice;
        v[1] = '\0';
        sx_add(out, cap, "voice", v);
    }
    if (x->leader) {
        (void)snprintf(v, sizeof v, "%d", x->leader);
        sx_add(out, cap, "leader", v);
    }
    if (x->all)
        sx_add(out, cap, "all", "1");
    for (i = 0; i < x->ntcp; i++)
        sx_add(out, cap, "tcp", x->tcps[i]);
    if (x->list[0])
        sx_add(out, cap, "list", x->list);
    if (x->hold)
        sx_add(out, cap, "hold", "1");
    if (x->reorder)
        sx_add(out, cap, "reorder", "1");
    if (x->line) {
        (void)snprintf(v, sizeof v, "%d", x->line);
        sx_add(out, cap, "line", v);
    }
}

static int sx_is_list(void *ctx, const char *id)
{
    (void)ctx;
    return strcmp(id, "P1") == 0;
}

/* Clicks: 0 none, 'T' a track, 'L' a location. */
typedef struct {
    int type;
    const char *text;
    char c1, c2;
    int allow4;
    const char *want; /* "ERR <display error>" or the description */
} sx_case;

static const sx_case SX_CASES[] = {
    /* implied, with a track: handoffs and point-outs */
    {NAS_SC_IMPLIED, "", 'T', 0, 0, "CLICK"},
    {NAS_SC_IMPLIED, "1D", 'T', 0, 0, "HANDOFF id=1D ho=1:1:D:-:0 also_sp=1 val=1D"},
    {NAS_SC_IMPLIED, "D", 'T', 0, 0, "HANDOFF id=D ho=1:-1:D:D:0 also_sp=1 val=D"},
    {NAS_SC_IMPLIED, "C", 'T', 0, 0, "HANDOFF id=C ho=1:-1:C:C:0 also_sp=1 val=C"},
    {NAS_SC_IMPLIED, "C37", 'T', 0, 0, "HANDOFF id=C37 ho=2:-1:37:C:0 also_sp=1 val=C37"},
    {NAS_SC_IMPLIED, "`21A", 'T', 0, 0, "HANDOFF id=`21A ho=3:1:A:-:2"},
    {NAS_SC_IMPLIED, "`2A", 'T', 0, 0, "HANDOFF id=`2A ho=3:-1:A:-:2 also_sp=1 val=`2A"},
    {NAS_SC_IMPLIED, "EIDW_TWR", 'T', 0, 0, "HANDOFF id=EIDW_TWR"},
    {NAS_SC_IMPLIED, "1D*", 'T', 0, 0, "POINTOUT id=1D ho=1:1:D:-:0"},
    {NAS_SC_IMPLIED, "D*", 'T', 0, 0, "POINTOUT id=D ho=1:-1:D:D:0"},
    {NAS_SC_IMPLIED, "EIDW_TWR*", 'T', 0, 0, "POINTOUT id=EIDW_TWR"},
    {NAS_SC_IMPLIED, "UN", 'T', 0, 0, "UNABLE"},
    {NAS_SC_IMPLIED, "**", 'T', 0, 0, "STARSTAR"},
    {NAS_SC_IMPLIED, "**ALL", 'T', 0, 0, "FQL all=1"},
    {NAS_SC_IMPLIED, "**1D", 'T', 0, 0, "FQL tcp=1D"},
    {NAS_SC_IMPLIED, "**1D 1A D", 'T', 0, 0, "FQL tcp=1D tcp=1A tcp=D"},
    {NAS_SC_IMPLIED, "**1D XX9", 'T', 0, 0, "ERR FORMAT"},
    {NAS_SC_IMPLIED, "**EIN123 1D 1A", 0, 0, 0, "FQL flid=EIN123 tcp=1D tcp=1A"},
    {NAS_SC_IMPLIED, "**EIN123 ALL", 0, 0, 0, "FQL flid=EIN123 all=1"},
    {NAS_SC_IMPLIED, "**EIN123", 0, 0, 0, "ERR FORMAT"},
    /* scratchpads */
    {NAS_SC_IMPLIED, "RNV", 'T', 0, 0, "ASSOC aid=RNV also_sp=1 val=RNV"},
    {NAS_SC_IMPLIED, "R1", 'T', 0, 0, "HANDOFF id=R1 ho=1:-1:R1:-:0 also_sp=1 val=R1"},
    {NAS_SC_IMPLIED, "1RZ", 'T', 0, 0, "SP1 val=1RZ"},
    {NAS_SC_IMPLIED, "R`V", 'T', 0, 0, "SP1 val=R`V"},
    {NAS_SC_IMPLIED, "C37*", 'T', 0, 0, "TYPE type=C37"},
    {NAS_SC_IMPLIED, "C3**", 'T', 0, 0, "TYPE type=C3"},
    {NAS_SC_IMPLIED, "C3*7", 'T', 0, 0, "ERR FORMAT"},
    {NAS_SC_IMPLIED, "B7*", 'T', 0, 0, "POINTOUT id=B7 ho=1:-1:B7:-:0"},
    {NAS_SC_IMPLIED, "RNVX", 'T', 0, 0, "TYPE type=RNVX"},
    {NAS_SC_IMPLIED, "RNVX", 'T', 0, 1, "ASSOC aid=RNVX also_sp=1 val=RNVX"},
    {NAS_SC_IMPLIED, "1234", 'T', 0, 1, "SP1 val=1234"},
    {NAS_SC_IMPLIED, "1234", 'T', 0, 0, "ERR FORMAT"},
    {NAS_SC_IMPLIED, ".", 'T', 0, 0, "SP1"},
    {NAS_SC_IMPLIED, "+AB", 'T', 0, 0, "SP2 val=AB"},
    {NAS_SC_IMPLIED, "+", 'T', 0, 0, "SP2"},
    {NAS_SC_IMPLIED, "+ABCD", 'T', 0, 0, "ERR FORMAT"},
    /* altitudes: reported, temporary, requested */
    {NAS_SC_IMPLIED, "080", 'T', 0, 0, "REPALT alt=80"},
    {NAS_SC_IMPLIED, "000", 'T', 0, 0, "REPALT alt=0"},
    {NAS_SC_IMPLIED, "+080", 'T', 0, 0, "TEMPALT alt=80"},
    {NAS_SC_IMPLIED, "+000", 'T', 0, 0, "TEMPALT alt=0"},
    {NAS_SC_IMPLIED, "++350", 'T', 0, 0, "REQALT alt=350"},
    {NAS_SC_IMPLIED, "++35", 'T', 0, 0, "ERR FORMAT"},
    /* type, SPCs, association */
    {NAS_SC_IMPLIED, "C17*", 'T', 0, 0, "TYPE type=C17"},
    {NAS_SC_IMPLIED, "B738/L", 'T', 0, 0, "TYPE type=B738 eq=L"},
    {NAS_SC_IMPLIED, "B738/L", 'T', 0, 1, "TYPE type=B738 eq=L"},
    {NAS_SC_IMPLIED, "HJ", 'T', 0, 0, "SPC spc=0x1"},
    {NAS_SC_IMPLIED, "MI", 'T', 0, 0, "SPC spc=0x10"},
    {NAS_SC_IMPLIED, "LN", 'T', 0, 0, "SPC spc=0x400"},
    {NAS_SC_IMPLIED, "EIN123", 'T', 0, 0, "ASSOC aid=EIN123"},
    {NAS_SC_IMPLIED, "EIN123 4601", 'T', 0, 0, "ASSOC aid=EIN123 code=4601"},
    {NAS_SC_IMPLIED, "EIN123 4681", 'T', 0, 0, "ERR FORMAT"},
    {NAS_SC_IMPLIED, "A B C", 'T', 0, 0, "ERR FORMAT"},
    {NAS_SC_IMPLIED, "*", 'T', 0, 0, "ERR FORMAT"},
    /* on the scope: an unsupported data block */
    {NAS_SC_IMPLIED, "N925RC", 'L', 0, 0, "UNSUP aid=N925RC"},
    {NAS_SC_IMPLIED, "925", 'L', 0, 0, "ERR FORMAT"},
    /* no click: plans */
    {NAS_SC_IMPLIED, "N925RC EIDW C172", 0, 0, 0, "VFR aid=N925RC type=C172 dest=EIDW"},
    {NAS_SC_IMPLIED, "N925RC EIWT*EIDW C172/G 045", 0, 0, 0,
     "VFR aid=N925RC alt=45 type=C172 eq=G dep=EIWT dest=EIDW"},
    {NAS_SC_IMPLIED, "N925RC 4304 +VFF C182 065", 0, 0, 0,
     "FDATA aid=N925RC val2=VFF sp2=1 alt=65 code=4304 type=C182"},
    {NAS_SC_IMPLIED, "N925RC", 0, 0, 0, "FDATA aid=N925RC"},
    {NAS_SC_IMPLIED, "123", 0, 0, 0, "ERR FORMAT"},
    {NAS_SC_FLIGHT_DATA, "N925RC", 0, 0, 0, "FDATA aid=N925RC"},
    {NAS_SC_FLIGHT_DATA, "N925RC `SUR .E B738/L 350", 0, 0, 0,
     "FDATA aid=N925RC val=SUR sp1=1 alt=350 type=B738 eq=L rules=E"},
    {NAS_SC_FLIGHT_DATA, "N925RC .V .P", 0, 0, 0, "ERR FORMAT"},
    {NAS_SC_FLIGHT_DATA, "N925RC 4304 4305", 0, 0, 0, "ERR FORMAT"},
    {NAS_SC_FLIGHT_DATA, "", 0, 0, 0, "ERR FORMAT"},
    {NAS_SC_FLIGHT_DATA, "N925RC", 'T', 0, 0, "ERR FORMAT"},
    {NAS_SC_VFR_PLAN, "N925RC EIDW C172", 0, 0, 0, "VFR aid=N925RC type=C172 dest=EIDW"},
    {NAS_SC_VFR_PLAN, "N925RC 4304", 0, 0, 0, "ERR FORMAT"},
    {NAS_SC_VFR_PLAN, "V", 'T', 0, 0, "VOICE voice=V"},
    {NAS_SC_VFR_PLAN, "R", 'T', 0, 0, "VOICE voice=R"},
    {NAS_SC_VFR_PLAN, "T", 'T', 0, 0, "VOICE voice=T"},
    {NAS_SC_VFR_PLAN, "X", 'T', 0, 0, "ERR FORMAT"},
    /* tracks */
    {NAS_SC_INITIATE, "", 'T', 0, 0, "INIT"},
    {NAS_SC_INITIATE, "EIN123", 0, 0, 0, "INIT flid=EIN123"},
    {NAS_SC_INITIATE, "", 0, 0, 0, "ERR FORMAT"},
    {NAS_SC_TERMINATE, "", 'T', 0, 0, "TERM"},
    {NAS_SC_TERMINATE, "4601", 0, 0, 0, "TERM flid=4601"},
    {NAS_SC_TERMINATE, "ALL", 0, 0, 0, "TERM all=1"},
    {NAS_SC_TERMINATE, "EIN123", 'T', 0, 0, "ERR FORMAT"},
    {NAS_SC_TERMINATE, "", 0, 0, 0, "ERR FORMAT"},
    /* handoffs by keyboard */
    {NAS_SC_HANDOFF, "", 'T', 0, 0, "HO_ANSWER"},
    {NAS_SC_HANDOFF, "", 0, 0, 0, "HO_NEAREST"},
    {NAS_SC_HANDOFF, "EIN123", 0, 0, 0, "HO_ANSWER flid=EIN123"},
    {NAS_SC_HANDOFF, "1D EIN123", 0, 0, 0, "HANDOFF flid=EIN123 id=1D ho=1:1:D:-:0"},
    {NAS_SC_HANDOFF, "1D", 'T', 0, 0, "HANDOFF id=1D ho=1:1:D:-:0"},
    {NAS_SC_HANDOFF, "1D EIN123", 'T', 0, 0, "ERR FORMAT"},
    {NAS_SC_HANDOFF, "XYZ1 EIN123", 0, 0, 0, "ERR FORMAT"},
    /* multifunction */
    {NAS_SC_MULTIFUNC, "YRNV", 'T', 0, 0, "SP1 val=RNV"},
    {NAS_SC_MULTIFUNC, "Y EIN123 RNV", 0, 0, 0, "SP1 flid=EIN123 val=RNV"},
    {NAS_SC_MULTIFUNC, "Y+AB", 'T', 0, 0, "SP2 val=AB"},
    {NAS_SC_MULTIFUNC, "Y EIN123 +AB", 0, 0, 0, "SP2 flid=EIN123 val=AB"},
    {NAS_SC_MULTIFUNC, "Y", 'T', 0, 0, "SP1"},
    {NAS_SC_MULTIFUNC, "Y EIN123", 0, 0, 0, "SP1 flid=EIN123"},
    {NAS_SC_MULTIFUNC, "Y+", 'T', 0, 0, "SP2"},
    {NAS_SC_MULTIFUNC, "Y+EIN123", 0, 0, 0, "SP2 flid=EIN123"},
    {NAS_SC_MULTIFUNC, "Y080", 'T', 0, 0, "REPALT alt=80"},
    {NAS_SC_MULTIFUNC, "Y EIN123 080", 0, 0, 0, "REPALT flid=EIN123 alt=80"},
    {NAS_SC_MULTIFUNC, "M", 'T', 0, 0, "MODEC"},
    {NAS_SC_MULTIFUNC, "M`080", 'T', 0, 0, "TEMPALT alt=80"},
    {NAS_SC_MULTIFUNC, "M EIN123 `080", 0, 0, 0, "TEMPALT flid=EIN123 alt=80"},
    {NAS_SC_MULTIFUNC, "M`SUR", 'T', 0, 0, "SP1 val=SUR"},
    {NAS_SC_MULTIFUNC, "M EIN123 `SUR", 0, 0, 0, "SP1 flid=EIN123 val=SUR"},
    {NAS_SC_MULTIFUNC, "M+AB", 'T', 0, 0, "SP2 val=AB"},
    {NAS_SC_MULTIFUNC, "M EIN123 +AB", 0, 0, 0, "SP2 flid=EIN123 val=AB"},
    {NAS_SC_MULTIFUNC, "M350", 'T', 0, 0, "REQALT alt=350"},
    {NAS_SC_MULTIFUNC, "M EIN123 350", 0, 0, 0, "REQALT flid=EIN123 alt=350"},
    {NAS_SC_MULTIFUNC, "M4601", 'T', 0, 0, "CODE code=4601"},
    {NAS_SC_MULTIFUNC, "M EIN123 4601", 0, 0, 0, "CODE flid=EIN123 code=4601"},
    {NAS_SC_MULTIFUNC, "M EIN123 4681", 0, 0, 0, "ERR FORMAT"},
    {NAS_SC_MULTIFUNC, "M EIN123", 0, 0, 0, "ERR FORMAT"},
    {NAS_SC_MULTIFUNC, "L66", 'T', 0, 0, "GLEADER leader=6"},
    {NAS_SC_MULTIFUNC, "L66 EIN123", 0, 0, 0, "GLEADER flid=EIN123 leader=6"},
    {NAS_SC_MULTIFUNC, "L67", 'T', 0, 0, "ERR FORMAT"},
    {NAS_SC_MULTIFUNC, "C", 0, 0, 0, "CONSOL_SELF"},
    {NAS_SC_MULTIFUNC, "C1A1D", 0, 0, 0, "CONSOL tcp=1A tcp=1D"},
    {NAS_SC_MULTIFUNC, "C 1A 1D+", 0, 0, 0, "CONSOL all=1 tcp=1A tcp=1D"},
    {NAS_SC_MULTIFUNC, "C1A", 0, 0, 0, "ERR FORMAT"},
    {NAS_SC_MULTIFUNC, "I*", 0, 0, 0, "CLEAR_PREVIEW"},
    {NAS_SC_MULTIFUNC, "A", 0, 0, 0, "ERR ILL FNCT"},
    {NAS_SC_MULTIFUNC, "W", 0, 0, 0, "ERR ILL FNCT"},
    /* conflict alerts */
    {NAS_SC_CONFLICT_ALERT, "K", 'T', 0, 0, "CA"},
    {NAS_SC_CONFLICT_ALERT, "K EIN123", 0, 0, 0, "CA flid=EIN123"},
    {NAS_SC_CONFLICT_ALERT, "K", 0, 0, 0, "ERR FORMAT"},
    {NAS_SC_CONFLICT_ALERT, "Z", 0, 0, 0, "ERR ILL FNCT"},
    /* reposition */
    {NAS_SC_REPOSITION, "EIN123", 'T', 0, 0, "RPOS_FLID flid=EIN123"},
    {NAS_SC_REPOSITION, "", 'T', 'L', 0, "RPOS_LOC"},
    {NAS_SC_REPOSITION, "", 'T', 'T', 0, "RPOS_TRACK"},
    {NAS_SC_REPOSITION, "", 'T', 0, 0, "ERR FORMAT"},
    /* coordination */
    {NAS_SC_COORDINATION, "", 0, 0, 0, "COORD"},
    {NAS_SC_COORDINATION, "EIN123", 0, 0, 0, "COORD flid=EIN123"},
    {NAS_SC_COORDINATION, "P1 EIN123", 0, 0, 0, "COORD flid=EIN123 list=P1"},
    {NAS_SC_COORDINATION, "P1", 0, 0, 0, "ERR FORMAT"},
    {NAS_SC_COORDINATION, "P1 EIN123 /", 0, 0, 0, "COORD flid=EIN123 list=P1 hold=1"},
    {NAS_SC_COORDINATION, "EIN123 / 2", 0, 0, 0, "COORD flid=EIN123 hold=1 line=2"},
    {NAS_SC_COORDINATION, "EIN123 / 2 RWY 28", 0, 0, 0, "COORD flid=EIN123 val=RWY 28 hold=1 line=2"},
    {NAS_SC_COORDINATION, "EIN123 3", 0, 0, 0, "COORD flid=EIN123 reorder=1 line=3"},
    {NAS_SC_COORDINATION, "EIN123 RWY 28", 0, 0, 0, "COORD flid=EIN123 val=RWY 28"},
    {NAS_SC_COORDINATION, "P1 A*", 0, 0, 0, "COORD_AUTO all=1 list=P1"},
    {NAS_SC_COORDINATION, "P1 M*", 0, 0, 0, "COORD_AUTO list=P1"},
    {NAS_SC_COORDINATION, "EIN123", 'T', 0, 0, "ERR FORMAT"},
    /* other command types */
    {1, "", 0, 0, 0, "ERR ILL FNCT"},
};

static void stars_grammar_table(void)
{
    size_t i;
    for (i = 0; i < sizeof SX_CASES / sizeof SX_CASES[0]; i++) {
        const sx_case *c = &SX_CASES[i];
        nas_sx_in in;
        nas_sx x;
        const char *err;
        char got[512];
        memset(&in, 0, sizeof in);
        in.type = c->type;
        in.text = c->text;
        in.click_track = c->c1 == 'T';
        in.click_loc = c->c1 == 'L';
        in.click2_track = c->c2 == 'T';
        in.click2_loc = c->c2 == 'L';
        in.allow4 = c->allow4;
        in.is_list = sx_is_list;
        err = nas_sx_parse(&in, &x);
        if (err != NULL)
            (void)snprintf(got, sizeof got, "ERR %s", err);
        else
            sx_desc(&x, got, sizeof got);
        if (strcmp(got, c->want) != 0)
            fprintf(stderr, "  grammar: type %d \"%s\" %c%c: got \"%s\"\n", c->type, c->text, c->c1 ? c->c1 : '-',
                    c->c2 ? c->c2 : '-', got);
        T_EQ_STR(got, c->want);
    }
}

static void test_stars_records(void)
{
    buf b;
    mp_reader r;
    uint32_t n;
    char s[64];
    int64_t v;

    T_CASE("nas stars: the command grammar");
    stars_grammar_table();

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

/* ---- the ERAM display: records and grammar ------------------------------------------------- */

/* An ERAM message from text tokens, a pick last (NULL: none). */
static void eram_msg_of(const char *text, const char *pick, nas_eram_msg *m)
{
    const char *s = text;
    memset(m, 0, sizeof *m);
    while (*s) {
        size_t n = 0;
        while (*s == ' ')
            s++;
        while (s[n] && s[n] != ' ')
            n++;
        if (n > 0 && m->n < NAS_ERAM_MAX_ELEMENTS) {
            memcpy(m->el[m->n].text, s, n < NAS_ERAM_TOKEN_MAX - 1u ? n : NAS_ERAM_TOKEN_MAX - 1u);
            m->n++;
        }
        s += n;
    }
    if (pick) {
        m->el[m->n].is_pick = 1;
        snprintf(m->el[m->n].text, sizeof m->el[m->n].text, "%s", pick);
        m->n++;
    }
}

static int eparse(const char *text, const char *pick, nas_eram_cmd *c)
{
    nas_eram_msg m;
    eram_msg_of(text, pick, &m);
    return nas_eram_parse(&m, c);
}

static void test_eram_records(void)
{
    nas_eram_cmd c;
    buf b;
    mp_reader r;
    uint32_t n;
    char s[64];
    int64_t v;

    T_CASE("nas eram: implied messages");
    T_EQ_INT(eparse("", "EIN123", &c), NAS_EM_PICK);
    T_EQ_STR(c.flid, "EIN123");
    T_ASSERT(c.flid_pick);
    T_EQ_INT(eparse("12A", NULL, &c), NAS_EM_PICK);
    T_ASSERT(!c.flid_pick);
    T_EQ_INT(eparse("02 12A", NULL, &c), NAS_EM_HANDOFF);
    T_EQ_STR(c.sector, "02");
    T_EQ_STR(c.flid, "12A");
    T_EQ_INT(eparse("EIDW_APP", "EIN123", &c), NAS_EM_HANDOFF);
    T_EQ_STR(c.sector, "EIDW_APP");
    T_EQ_INT(eparse("350 EIN123", NULL, &c), NAS_EM_ASSIGNED);
    T_EQ_INT(c.alt, 350);
    T_EQ_INT(eparse("6 EIN123", NULL, &c), NAS_EM_LEADER);
    T_EQ_INT(c.leader, 6);
    T_EQ_INT(c.length, -1);
    T_EQ_INT(eparse("/2 EIN123", NULL, &c), NAS_EM_LEADER);
    T_EQ_INT(c.leader, -1);
    T_EQ_INT(c.length, 2);
    {
        nas_eram_msg m;
        eram_msg_of("7/1 EIN123", NULL, &m);
        m.invert = 1;
        T_EQ_INT(nas_eram_parse(&m, &c), NAS_EM_LEADER);
        T_EQ_INT(c.leader, 1); /* the keypad's rows swapped */
        T_EQ_INT(c.length, 1);
    }
    T_EQ_INT(eparse("A B EIN123", NULL, &c), NAS_EM_BAD);
    T_EQ_STR(c.err, "FORMAT");

    T_CASE("nas eram: altitudes");
    T_EQ_INT(eparse("QZ 240 12A", NULL, &c), NAS_EM_ASSIGNED);
    T_EQ_INT(c.alt, 240);
    T_EQ_INT(c.alt_kind, NAS_EA_PLAIN);
    T_EQ_INT(eparse("QZ VFR/055 12A", NULL, &c), NAS_EM_ASSIGNED);
    T_EQ_INT(c.alt_kind, NAS_EA_VFR);
    T_EQ_INT(c.alt, 55);
    T_EQ_INT(eparse("QZ 12A", NULL, &c), NAS_EM_PICK); /* QZ prefixes implied messages too */
    T_EQ_INT(eparse("QZ 350", NULL, &c), NAS_EM_BAD);
    T_EQ_STR(c.err, "NOT ENOUGH PARAMETERS");
    T_EQ_INT(eparse("QQ 110 12A", NULL, &c), NAS_EM_INTERIM);
    T_ASSERT(c.has_alt && c.alt == 110 && c.alt_kind == NAS_EA_PLAIN);
    T_EQ_INT(eparse("QQ L090 12A", NULL, &c), NAS_EM_INTERIM);
    T_ASSERT(c.has_alt && c.alt == 90 && c.alt_kind == NAS_EA_LOCAL);
    T_EQ_INT(eparse("QQ P 12A", NULL, &c), NAS_EM_INTERIM);
    T_ASSERT(!c.has_alt && c.alt_kind == NAS_EA_PROC);
    T_EQ_INT(eparse("QQ 12A", NULL, &c), NAS_EM_INTERIM);
    T_ASSERT(!c.has_alt && c.alt_kind == NAS_EA_PLAIN);
    T_EQ_INT(eparse("QR 123 12A", NULL, &c), NAS_EM_REPORTED);
    T_ASSERT(c.has_alt && c.alt == 123);
    T_EQ_INT(eparse("QQ 1100 12A", NULL, &c), NAS_EM_BAD);

    T_CASE("nas eram: the fourth line");
    T_EQ_INT(eparse("QS H270 12A", NULL, &c), NAS_EM_HSF);
    T_ASSERT(c.set_heading == 1 && c.set_speed == 0 && c.set_text == 0);
    T_EQ_STR(c.heading, "H270");
    T_EQ_INT(eparse("QS 20L/S250+ 12A", NULL, &c), NAS_EM_HSF);
    T_EQ_STR(c.heading, "20L");
    T_EQ_STR(c.speed, "S250+");
    T_EQ_INT(eparse("QS /M.79 12A", NULL, &c), NAS_EM_HSF);
    T_ASSERT(c.set_heading == 0 && c.set_speed == 1);
    T_EQ_STR(c.speed, "M79");
    T_EQ_INT(eparse("QS /280- 12A", NULL, &c), NAS_EM_HSF);
    T_EQ_STR(c.speed, "S280-");
    T_EQ_INT(eparse("QS */* 12A", NULL, &c), NAS_EM_HSF);
    T_ASSERT(c.set_heading == -1 && c.set_speed == -1);
    T_EQ_INT(eparse("QS \xC2\x87RNV 12A", NULL, &c), NAS_EM_HSF);
    T_ASSERT(c.set_text == 1);
    T_EQ_STR(c.text, "RNV");
    T_EQ_INT(eparse("QS * 12A", NULL, &c), NAS_EM_HSF);
    T_EQ_INT(c.set_text, -1);
    T_EQ_INT(eparse("QS", "EIN123", &c), NAS_EM_HSF_TOGGLE);
    T_EQ_INT(eparse("QS H999 12A", NULL, &c), NAS_EM_BAD);
    T_EQ_INT(eparse("QS \xC2\x87TOOLONGTEXT 12A", NULL, &c), NAS_EM_BAD);
    {
        nas_eram_hsf h;
        char out[12];
        memset(&h, 0, sizeof h);
        nas_eram_hsf_apply(&h, "", "H270");
        nas_eram_hsf_apply(&h, "H270", "S250");
        nas_eram_hsf_apply(&h, "S250", "0.79");
        nas_eram_hsf_apply(&h, "0.79", "RNV");
        T_EQ_STR(h.heading, "H270");
        T_EQ_STR(h.speed, "M79");
        T_EQ_STR(h.text, "RNV");
        nas_eram_hsf_apply(&h, "RNV", "");
        T_EQ_STR(h.text, "");
        nas_eram_hsf_apply(&h, "", "S240");
        nas_eram_hsf_apply(&h, "S240", "");
        T_EQ_STR(h.speed, "");
        T_EQ_STR(h.heading, "H270");
        T_EQ_INT(nas_eram_hsf_class("250", out, sizeof out), NAS_HSF_TEXT);
        T_EQ_INT(nas_eram_hsf_class("PH", out, sizeof out), NAS_HSF_HEADING);
        nas_eram_speed_wire("M79+", out, sizeof out);
        T_EQ_STR(out, "0.79+");
        nas_eram_speed_wire("S250", out, sizeof out);
        T_EQ_STR(out, "S250");
    }

    T_CASE("nas eram: tracks, point-outs, codes, readouts");
    T_EQ_INT(eparse("QT 12A", NULL, &c), NAS_EM_TRACK_START);
    {
        nas_eram_msg m;
        eram_msg_of("QT D", "EIN123", &m);
        snprintf(m.el[m.n].text, sizeof m.el[m.n].text, "EIN123");
        m.n++;
        T_EQ_INT(nas_eram_parse(&m, &c), NAS_EM_TRACK_START);
        T_EQ_STR(c.flid, "EIN123");
    }
    T_EQ_INT(eparse("QX 12A", NULL, &c), NAS_EM_TRACK_DROP);
    T_EQ_INT(eparse("QF", "EIN123", &c), NAS_EM_READOUT);
    T_EQ_INT(eparse("QP 02 12A", NULL, &c), NAS_EM_POINTOUT);
    T_EQ_STR(c.sector, "02");
    T_EQ_INT(eparse("QP A abc", "EIN123", &c), NAS_EM_PO_ACK);
    T_EQ_STR(c.po_id, "abc");
    T_EQ_INT(eparse("QP A 12A", NULL, &c), NAS_EM_PO_ACK);
    T_EQ_STR(c.po_id, "");
    T_EQ_INT(eparse("QB 4601 12A", NULL, &c), NAS_EM_BEACON);
    T_ASSERT(c.has_beacon && c.beacon == 4601);
    T_EQ_INT(eparse("QB 12A", NULL, &c), NAS_EM_BEACON);
    T_ASSERT(!c.has_beacon);
    T_EQ_INT(eparse("QB 4681 12A", NULL, &c), NAS_EM_BAD);
    T_EQ_STR(c.err, "BCN CODE FORMAT");
    T_EQ_INT(eparse("QN // 12A", NULL, &c), NAS_EM_ON_FREQ);
    T_EQ_INT(eparse("QU 12A", NULL, &c), NAS_EM_ROUTE_CLEAR);
    T_EQ_INT(eparse("AM 12A 8 350", NULL, &c), NAS_EM_AMEND);
    T_EQ_INT(eparse("QX", NULL, &c), NAS_EM_BAD);
    T_EQ_STR(c.err, "NOT ENOUGH PARAMETERS");
    {
        nas_eram_msg m;
        memset(&m, 0, sizeof m);
        T_EQ_INT(nas_eram_parse(&m, &c), NAS_EM_BAD);
        m.too_long = 1;
        T_EQ_INT(nas_eram_parse(&m, &c), NAS_EM_BAD);
        T_EQ_STR(c.err, "MESSAGE TOO LONG");
    }

    T_CASE("nas eram: a message as the client sends it");
    buf_init(&b, 1024);
    mp_array(&b, 3);
    mp_str(&b, "RSide");
    mp_array(&b, 3);
    mp_array(&b, 7);
    mp_str(&b, "QZ");
    mp_nil(&b), mp_nil(&b), mp_nil(&b), mp_nil(&b), mp_nil(&b), mp_nil(&b);
    mp_array(&b, 7);
    mp_str(&b, "350");
    mp_nil(&b), mp_nil(&b), mp_nil(&b), mp_nil(&b), mp_nil(&b), mp_nil(&b);
    mp_array(&b, 7);
    mp_nil(&b);
    mp_str(&b, "EIN123");
    mp_nil(&b), mp_nil(&b), mp_nil(&b), mp_nil(&b);
    mp_array(&b, 2);
    mp_f64(&b, 53.5);
    mp_f64(&b, -6.5);
    mp_bool(&b, 1);
    {
        nas_eram_msg m;
        mp_reader_init(&r, b.p, b.len);
        T_EQ_INT(nas_read_eram_msg(&r, &m), 0);
        T_EQ_INT(m.n, 3);
        T_ASSERT(m.invert && !m.dside);
        T_ASSERT(m.el[2].is_pick && m.el[2].has_loc);
        T_EQ_STR(m.el[2].text, "EIN123");
        T_EQ_INT(nas_eram_parse(&m, &c), NAS_EM_ASSIGNED);
        T_ASSERT(c.flid_pick);
    }

    T_CASE("nas eram: records by member names on the hub, by numbers over UDP");
    buf_reset(&b);
    {
        nas_eram_target t;
        memset(&t, 0, sizeof t);
        t.aircraft_id = "EIN123";
        t.has_beacon = 1;
        t.beacon = 4601;
        t.symbol = NAS_ESYM_CORR_BEACON;
        nas_put_eram_target(&b, &t, NAS_ENC_HUB);
        mp_reader_init(&r, b.p, b.len);
        T_ASSERT(mp_read_array(&r, &n) == 0 && n == 11);
        T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
        T_EQ_STR(s, "EIN123");
        T_EQ_INT(mp_skip(&r), 0);
        T_EQ_INT(mp_read_i64(&r, &v), 0);
        T_EQ_INT(v, 4601);
        T_EQ_INT(rd_skip_n(&r, 5), 0);
        T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
        T_EQ_STR(s, "CorrelatedBeacon");
        buf_reset(&b);
        nas_put_eram_target(&b, &t, NAS_ENC_UDP);
        mp_reader_init(&r, b.p, b.len);
        T_ASSERT(mp_read_array(&r, &n) == 0 && rd_skip_n(&r, 8) == 0 && mp_read_i64(&r, &v) == 0 && v == 4);
    }
    buf_reset(&b);
    {
        nas_eram_track t;
        nas_track_owner o;
        nas_eram_pointout po;
        const char *freq[1] = {"01"};
        memset(&t, 0, sizeof t);
        memset(&o, 0, sizeof o);
        memset(&po, 0, sizeof po);
        o.callsign = "EISN_CTR";
        o.facility = "EISN";
        o.sector = "01";
        o.type = NAS_OWNER_ERAM;
        po.id = "p1";
        po.from.facility = "EISN";
        po.from.sector = "01";
        po.to.facility = "DUB";
        po.to.has_subset = 1;
        po.to.subset = 1;
        po.to.sector = "A";
        t.aircraft_id = "EIN123";
        t.correlated = 1;
        t.owner = &o;
        t.po = &po;
        t.npo = 1;
        t.has_interim = 1;
        t.interim = 240;
        t.heading = "H270";
        t.on_freq = freq;
        t.non_freq = 1;
        nas_put_eram_track(&b, &t, NAS_ENC_HUB);
        mp_reader_init(&r, b.p, b.len);
        T_ASSERT(mp_read_array(&r, &n) == 0 && n == 22);
        T_EQ_INT(rd_skip_n(&r, 2), 0);
        T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
        T_EQ_STR(s, "Normal");
        T_ASSERT(mp_read_array(&r, &n) == 0 && n == 5 && rd_skip_n(&r, 4) == 0);
        T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
        T_EQ_STR(s, "Eram");
        T_EQ_INT(rd_skip_n(&r, 7), 0);
        T_ASSERT(mp_read_array(&r, &n) == 0 && n == 1 && mp_read_array(&r, &n) == 0 && n == 7);
        T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
        T_EQ_STR(s, "p1");
        T_EQ_INT(rd_skip_n(&r, 1), 0);
        T_ASSERT(mp_read_array(&r, &n) == 0 && n == 3);
        T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
        T_EQ_STR(s, "DUB");
        T_ASSERT(mp_read_i64(&r, &v) == 0 && v == 1);
        T_EQ_INT(rd_skip_n(&r, 1 + 4 + 2 + 2), 0);
        T_ASSERT(mp_read_i64(&r, &v) == 0 && v == 240);
        T_EQ_INT(rd_skip_n(&r, 2), 0);
        T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
        T_EQ_STR(s, "H270");
        T_EQ_INT(rd_skip_n(&r, 1), 0);
        T_ASSERT(mp_read_array(&r, &n) == 0 && n == 1);
        T_ASSERT(mp_at_end(&r) == 0 || mp_skip(&r) == 0);
    }
    buf_reset(&b);
    {
        nas_eram_block d;
        memset(&d, 0, sizeof d);
        d.id = d.aircraft_id = "EIN123";
        d.format = NAS_EDB_FDB;
        d.leader = 0;
        d.length = -1;
        nas_put_eram_block(&b, &d, NAS_ENC_HUB);
        mp_reader_init(&r, b.p, b.len);
        T_ASSERT(mp_read_array(&r, &n) == 0 && n == 10 && rd_skip_n(&r, 2) == 0);
        T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
        T_EQ_STR(s, "Fdb");
        T_EQ_INT(rd_skip_n(&r, 1), 0);
        T_EQ_INT(mp_read_cstr(&r, s, sizeof s), 0);
        T_EQ_STR(s, "Default");
        T_ASSERT(mp_read_i64(&r, &v) == 0 && v == 5);
    }
    buf_reset(&b);
    {
        const char *fb[2] = {"ACCEPT", "TRACK DROP EIN123"};
        nas_put_eram_result(&b, 1, fb, 2, NULL);
        mp_reader_init(&r, b.p, b.len);
        T_ASSERT(mp_read_array(&r, &n) == 0 && n == 3);
        {
            int ok;
            T_ASSERT(mp_read_bool(&r, &ok) == 0 && ok == 1);
        }
        T_ASSERT(mp_read_array(&r, &n) == 0 && n == 2);
    }
    buf_reset(&b);
    nas_put_eram_sector_config(&b, 2, NAS_CRR_WHITE, NAS_ENC_HUB);
    {
        int vv, crr;
        mp_reader_init(&r, b.p, b.len);
        T_EQ_INT(nas_read_eram_sector_config(&r, &vv, &crr), 0);
        T_ASSERT(vv == 2 && crr == NAS_CRR_WHITE);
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
    char owner[20], owner_type[12], owner_sector[24];
    char peer[20];
    char po_status[12], po_to[24], po_from[24];
    char shared_tcp[48];
    int shared_hl, shared_prev, shared_recent;
    /* 6d */
    char aid[16];
    int unsupported, rep, req_shown;
    double lat, lon;
    char spcs[48], voice[16], rd_by[20];
    int modec_off, ca_off;
    char gleader[12];
    int nforced;
    char forced[48];             /* the first forced quick look TCP's id */
    /* 6e */
    int adsb;
    char coast[12], tpa[24], atpa_target[24], atpa_alert[48], atpa_monitor[48];
    double atpa_sep;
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

static int rd_geo(mp_reader *r, double *lat, double *lon)
{
    uint32_t n;
    if (mp_read_array(r, &n) != 0 || n != 2 || mp_read_f64(r, lat) != 0 || mp_read_f64(r, lon) != 0)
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
        rd_str(r, sector, 24) != 0 || rd_str(r, type, 12) != 0)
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

/* A list of strings, joined by commas. */
static int rd_strs(mp_reader *r, char *out, size_t cap)
{
    uint32_t n, i;
    size_t k = 0;
    out[0] = '\0';
    if (mp_read_array(r, &n) != 0)
        return -1;
    for (i = 0; i < n; i++) {
        char one[24];
        if (mp_read_cstr(r, one, sizeof one) != 0)
            return -1;
        k += (size_t)snprintf(out + k, k < cap ? cap - k : 0, "%s%s", i ? "," : "", one);
        if (k >= cap)
            return -1;
    }
    return 0;
}

static int rd_track(mp_reader *r, tview *v)
{
    uint32_t n, m, i;
    char dummy[24];
    memset(v, 0, sizeof *v);
    if (mp_read_array(r, &n) != 0 || n != 38 || rd_str(r, v->id, sizeof v->id) != 0 ||
        rd_str(r, v->aid, sizeof v->aid) != 0 || mp_read_bool(r, &v->adsb) != 0 || mp_skip(r) != 0 ||
        mp_read_bool(r, &v->unsupported) != 0)
        return -1;
    if (mp_read_array(r, &m) != 0 || m != 2 || mp_read_f64(r, &v->lat) != 0 || mp_read_f64(r, &v->lon) != 0)
        return -1;
    if (rd_int(r, &v->alt) != 0 || rd_int(r, &v->rep) != 0 || rd_int(r, &v->temp) != 0 ||
        mp_read_bool(r, &v->req_shown) != 0 || rd_skip(r, 3) != 0 || rd_str(r, v->spcs, sizeof v->spcs) != 0 ||
        rd_str(r, v->xpdr, sizeof v->xpdr) != 0 || rd_skip(r, 2) != 0 || rd_str(r, v->voice, sizeof v->voice) != 0 ||
        rd_str(r, v->sp1, sizeof v->sp1) != 0 || mp_skip(r) != 0 || rd_str(r, v->sp2, sizeof v->sp2) != 0)
        return -1;
    if (rd_owner(r, v->owner, v->owner_type, v->owner_sector) != 0 || rd_owner(r, v->peer, dummy, dummy) != 0 ||
        rd_owner(r, v->rd_by, dummy, dummy) != 0)
        return -1;
    if (mp_read_nil_opt(r) != 1) {
        if (mp_read_array(r, &m) != 0 || m != 3 || rd_tcp_id(r, v->po_to) != 0 || rd_tcp_id(r, v->po_from) != 0 ||
            rd_str(r, v->po_status, sizeof v->po_status) != 0)
            return -1;
    }
    if (rd_str(r, v->coast, sizeof v->coast) != 0 || mp_read_bool(r, &v->modec_off) != 0 || mp_skip(r) != 0 ||
        mp_read_bool(r, &v->ca_off) != 0 || mp_skip(r) != 0 || rd_str(r, v->tpa, sizeof v->tpa) != 0 ||
        rd_str(r, v->atpa_target, sizeof v->atpa_target) != 0)
        return -1;
    if (mp_read_nil_opt(r) == 1) {
        if (rd_skip(r, 2) != 0)
            return -1;
    } else if (mp_read_f64(r, &v->atpa_sep) != 0 || rd_strs(r, v->atpa_alert, sizeof v->atpa_alert) != 0 ||
               rd_strs(r, v->atpa_monitor, sizeof v->atpa_monitor) != 0) {
        return -1;
    }
    if (rd_str(r, v->gleader, sizeof v->gleader) != 0 || mp_read_array(r, &m) != 0)
        return -1;
    v->nforced = (int)m;
    for (i = 0; i < m; i++)
        if (rd_tcp_id(r, i == 0 ? v->forced : dummy) != 0)
            return -1;
    if (mp_read_map(r, &m) != 0)
        return -1;
    /* the display's own TCP's state (dub-tcp-1a), else the last */
    for (i = 0; i < m; i++) {
        int b, hl, prev;
        char tcp[48];
        if (rd_str(r, tcp, sizeof tcp) != 0 || mp_read_array(r, &n) != 0 || n != 8 || mp_skip(r) != 0 ||
            mp_read_bool(r, &hl) != 0 || rd_skip(r, 2) != 0 || mp_read_bool(r, &prev) != 0 || rd_skip(r, 2) != 0 ||
            mp_read_bool(r, &b) != 0)
            return -1;
        if (strcmp(v->shared_tcp, "dub-tcp-1a") == 0 && strcmp(tcp, "dub-tcp-1a") != 0)
            continue;
        memcpy(v->shared_tcp, tcp, sizeof tcp);
        v->shared_hl = hl;
        v->shared_prev = prev;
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
static int tv_prev(const tview *v, const void *a) { return strcmp(v->shared_tcp, a) == 0 && v->shared_prev; }
static int tv_recent(const tview *v, const void *a) { return strcmp(v->shared_tcp, a) == 0 && v->shared_recent; }
static int tv_rep(const tview *v, const void *a) { return v->rep == *(const int *)a; }
static int tv_modec_off(const tview *v, const void *a) { return v->modec_off == *(const int *)a; }
static int tv_ca_off(const tview *v, const void *a) { return v->ca_off == *(const int *)a; }
static int tv_req(const tview *v, const void *a) { (void)a; return v->req_shown; }
static int tv_rd(const tview *v, const void *a) { return strcmp(v->rd_by, a) == 0; }
static int tv_spcs(const tview *v, const void *a) { return strcmp(v->spcs, a) == 0; }
static int tv_voice(const tview *v, const void *a) { return strcmp(v->voice, a) == 0; }
static int tv_gleader(const tview *v, const void *a) { return strcmp(v->gleader, a) == 0; }
static int tv_forced(const tview *v, const void *a) { return v->nforced > 0 && strcmp(v->forced, a) == 0; }
static int tv_unforced(const tview *v, const void *a) { (void)a; return v->nforced == 0; }
static int tv_unsup_at(const tview *v, const void *a)
{
    const double *ll = a;
    return v->unsupported && v->lat > ll[0] - 1e-4 && v->lat < ll[0] + 1e-4 && v->lon > ll[1] - 1e-4 && v->lon < ll[1] + 1e-4;
}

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
        int i, more = 10; /* and goes on sending them */
        for (i = 0; i < 30 && (h.ev[dir].atc_ops[V2_ATC_INIT_TRACK] == 0 || more-- > 0); i++) {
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
    /* F3 needs an associated track: nobody assigned the code it squawks */
    T_EQ_INT(stars_cmd(&c, "InitiateControl", "EIN123", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "ILL TRK");
    /* force association: the code squawked becomes the assigned code */
    T_EQ_INT(stars_cmd(&c, "Implied", "EIN123", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nh_until(&h, &h.ev[dir].atc_ops[V2_ATC_INIT_TRACK], 2));
    T_ASSERT(nh_until(&h, &h.ev[dir].atc_ops[V2_ATC_BEACON], 1));
    T_EQ_STR(h.ev[dir].atc_arg, "4601");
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
    T_EQ_INT(stars_cmd(&c, "Implied", "+080", tid, err, sizeof err), 0);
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
    T_ASSERT(wait_track(&c, tid, tv_prev, "dub-tcp-1a", &v));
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
    T_ASSERT(wait_track(&c, tid, tv_recent, "dub-tcp-1a", &v));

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
    T_ASSERT(nh_until(&h, &h.ev[dir].atc_ops[V2_ATC_BEACON], 2));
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
    T_EQ_STR(err, "FORMAT");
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

/* ---- the ERAM display end to end ----------------------------------------------------------------- */

typedef struct {
    char aid[16];
    int correlated;
    char owner[20], owner_type[12], owner_sector[24];
    char peer[20], peer_sector[24];
    char recent[20];
    int npo, po_ack;
    char po_id[48], po_to[24];
    int cera, local, interim;
    char text[16], hdg[8], spd[8];
    int nfreq;
    char status[12];
    int forced, reached;
    double lat, lon;
} etview;

static int rd_spec(mp_reader *r, char *sector)
{
    uint32_t n;
    if (mp_read_array(r, &n) != 0 || n != 3 || rd_skip(r, 2) != 0 || rd_str(r, sector, 24) != 0)
        return -1;
    return 0;
}

static int rd_etrack(mp_reader *r, etview *v)
{
    uint32_t n, m, i;
    char t[20], sec[24];
    memset(v, 0, sizeof *v);
    if (mp_read_array(r, &n) != 0 || n != 22 || rd_str(r, v->aid, sizeof v->aid) != 0 ||
        mp_read_bool(r, &v->correlated) != 0 || rd_str(r, v->status, sizeof v->status) != 0 ||
        rd_owner(r, v->owner, v->owner_type, v->owner_sector) != 0 || rd_geo(r, &v->lat, &v->lon) != 0 ||
        mp_skip(r) != 0 || mp_read_bool(r, &v->reached) != 0 || rd_skip(r, 3) != 0 ||
        rd_owner(r, v->peer, t, v->peer_sector) != 0 || mp_read_array(r, &m) != 0)
        return -1;
    v->npo = (int)m;
    for (i = 0; i < m; i++) {
        uint32_t f;
        if (mp_read_array(r, &f) != 0 || f != 7 || rd_str(r, v->po_id, sizeof v->po_id) != 0 ||
            rd_spec(r, sec) != 0 || rd_spec(r, v->po_to) != 0 || mp_read_bool(r, &v->po_ack) != 0 ||
            rd_skip(r, 3) != 0)
            return -1;
    }
    if (rd_owner(r, v->recent, t, sec) != 0 || mp_read_bool(r, &v->forced) != 0 || rd_int(r, &v->cera) != 0 ||
        rd_int(r, &v->local) != 0 || rd_int(r, &v->interim) != 0 || mp_skip(r) != 0 ||
        rd_str(r, v->text, sizeof v->text) != 0 || rd_str(r, v->hdg, sizeof v->hdg) != 0 ||
        rd_str(r, v->spd, sizeof v->spd) != 0 || mp_read_array(r, &m) != 0 || rd_skip(r, (int)m) != 0)
        return -1;
    v->nfreq = (int)m;
    return 0;
}

typedef struct {
    char aid[16], format[16], leader[12];
    int length, suppress, dwell;
    char conflict[24], halo[12], crr[8];
} ebview;

static int rd_eblock(mp_reader *r, ebview *v)
{
    uint32_t n;
    memset(v, 0, sizeof *v);
    if (mp_read_array(r, &n) != 0 || n != 10 || mp_skip(r) != 0 || rd_str(r, v->aid, sizeof v->aid) != 0 ||
        rd_str(r, v->format, sizeof v->format) != 0 || rd_str(r, v->conflict, sizeof v->conflict) != 0 ||
        rd_str(r, v->leader, sizeof v->leader) != 0 || rd_int(r, &v->length) != 0 ||
        rd_str(r, v->halo, sizeof v->halo) != 0 || mp_read_bool(r, &v->suppress) != 0 ||
        mp_read_bool(r, &v->dwell) != 0 || rd_str(r, v->crr, sizeof v->crr) != 0)
        return -1;
    return 0;
}

typedef int (*et_ok)(const etview *v, const void *arg);
typedef int (*eb_ok)(const ebview *v, const void *arg);

/* Wait for a pushed track or block of aid that passes ok. */
static int wait_etrack(nc *c, const char *aid, et_ok ok, const void *arg, etview *out)
{
    long long end = loop_now_ms() + 4000;
    while (loop_now_ms() < end) {
        nc_call *k = nc_wait(c, "ReceiveEramTracks", 200);
        mp_reader r;
        uint32_t n, m, i;
        if (k == NULL)
            continue;
        mp_reader_init(&r, k->args.p, k->args.len);
        if (mp_read_array(&r, &n) != 0 || n != 2 || mp_skip(&r) != 0 || mp_read_array(&r, &m) != 0)
            return 0;
        for (i = 0; i < m; i++) {
            if (rd_etrack(&r, out) != 0)
                return 0;
            if (strcmp(out->aid, aid) == 0 && ok(out, arg))
                return 1;
        }
    }
    return 0;
}

static int wait_eblock(nc *c, const char *aid, eb_ok ok, const void *arg, ebview *out)
{
    long long end = loop_now_ms() + 4000;
    while (loop_now_ms() < end) {
        nc_call *k = nc_wait(c, "ReceiveEramDataBlocks", 200);
        mp_reader r;
        uint32_t n, m, i;
        if (k == NULL)
            continue;
        mp_reader_init(&r, k->args.p, k->args.len);
        if (mp_read_array(&r, &n) != 0 || n != 2 || mp_skip(&r) != 0 || mp_read_array(&r, &m) != 0)
            return 0;
        for (i = 0; i < m; i++) {
            if (rd_eblock(&r, out) != 0)
                return 0;
            if (strcmp(out->aid, aid) == 0 && ok(out, arg))
                return 1;
        }
    }
    return 0;
}

static int et_level(const etview *v, const void *a) { return v->reached && strcmp(v->owner, a) == 0; }
static int et_owner(const etview *v, const void *a) { return strcmp(v->owner, a) == 0; }
static int et_peer(const etview *v, const void *a) { return strcmp(v->peer, a) == 0; }
static int et_interim(const etview *v, const void *a) { return v->interim == *(const int *)a; }
static int et_hdg(const etview *v, const void *a) { return strcmp(v->hdg, a) == 0; }
static int et_spd(const etview *v, const void *a) { return strcmp(v->spd, a) == 0; }
static int et_text(const etview *v, const void *a) { return strcmp(v->text, a) == 0; }
static int et_npo(const etview *v, const void *a) { return v->npo == *(const int *)a; }
static int et_ack(const etview *v, const void *a) { (void)a; return v->npo == 1 && v->po_ack; }
static int et_local(const etview *v, const void *a) { return v->local == *(const int *)a; }
static int eb_format(const ebview *v, const void *a) { return strcmp(v->format, a) == 0; }
static int et_forced(const etview *v, const void *a) { return v->forced == *(const int *)a; }
static int et_status(const etview *v, const void *a) { return strcmp(v->status, a) == 0; }
static int et_status_owner(const etview *v, const void *a)
{
    const char *const *w = a;
    return strcmp(v->status, w[0]) == 0 && strcmp(v->owner, w[1]) == 0;
}
static int et_near(const etview *v, const void *a)
{
    const double *p = a;
    return fabs(v->lat - p[0]) < 1e-3 && fabs(v->lon - p[1]) < 1e-3;
}
static int eb_halo(const ebview *v, const void *a) { return strcmp(v->halo, a) == 0; }
static int eb_crr(const ebview *v, const void *a) { return strcmp(v->crr, a) == 0; }
static int eb_conflict(const ebview *v, const void *a) { return strcmp(v->conflict, a) == 0; }
static int eb_leader(const ebview *v, const void *a) { return strcmp(v->leader, a) == 0; }
static int eb_dwell(const ebview *v, const void *a) { (void)a; return v->dwell; }

/* An ERAM message: text tokens, then a pick (NULL: none). 1 accepted, 0
 * refused, -1 no answer; the first feedback line and the response. */
static char eram_line2[96]; /* the last message's second feedback line */

static int eram_cmd(nc *c, const char *text, const char *pick, char *fb, size_t cap, char *resp, size_t rcap)
{
    nas_eram_msg m;
    buf a;
    size_t i;
    int rc, ok = 0;
    eram_line2[0] = '\0';
    eram_msg_of(text, pick, &m);
    nc_clear(c);
    buf_init(&a, 1024);
    mp_array(&a, 3);
    mp_str(&a, "RSide");
    mp_array(&a, (uint32_t)m.n);
    for (i = 0; i < m.n; i++) {
        mp_array(&a, 7);
        if (m.el[i].is_pick && m.el[i].text[0] == '@') { /* a place: "@lat,lon" */
            char *end;
            double lat = strtod(m.el[i].text + 1, &end), lon = strtod(end + 1, NULL);
            mp_nil(&a), mp_nil(&a), mp_nil(&a), mp_nil(&a), mp_nil(&a), mp_nil(&a);
            mp_array(&a, 2);
            mp_f64(&a, lat);
            mp_f64(&a, lon);
            continue;
        }
        if (m.el[i].is_pick) {
            mp_nil(&a);
            mp_str(&a, m.el[i].text);
        } else {
            mp_str(&a, m.el[i].text);
            mp_nil(&a);
        }
        mp_nil(&a), mp_nil(&a), mp_nil(&a), mp_nil(&a), mp_nil(&a);
    }
    mp_bool(&a, 0);
    rc = nc_invoke(c, "ProcessEramMessage", &a, 1, 3000);
    buf_free(&a);
    fb[0] = '\0';
    if (resp)
        resp[0] = '\0';
    if (rc != 3)
        return -1;
    {
        mp_reader r;
        uint32_t n, nf;
        mp_reader_init(&r, c->done_value.p, c->done_value.len);
        if (mp_read_array(&r, &n) != 0 || n != 3 || mp_read_bool(&r, &ok) != 0 || mp_read_array(&r, &nf) != 0 ||
            nf < 1 || rd_str(&r, fb, cap) != 0)
            return -1;
        if (nf > 1 && rd_str(&r, eram_line2, sizeof eram_line2) != 0)
            return -1;
        if (nf > 2 && rd_skip(&r, (int)nf - 2) != 0)
            return -1;
        if (resp && rd_str(&r, resp, rcap) != 0)
            return -1;
    }
    return ok;
}

static void topic_sector(buf *b, const char *category, const char *facility, const char *sector)
{
    mp_array(b, 4);
    mp_str(b, category);
    mp_str(b, facility);
    mp_nil(b);
    mp_str(b, sector);
}

/* The computer id of aid in a ReceiveFlightPlans call: 0 found. */
static int plan_cid(const nc_call *k, const char *aid, char *cid)
{
    mp_reader r;
    uint32_t n, m, f, i;
    mp_reader_init(&r, k->args.p, k->args.len);
    if (mp_read_array(&r, &n) != 0 || n != 2 || mp_skip(&r) != 0 || mp_read_array(&r, &m) != 0)
        return -1;
    for (i = 0; i < m; i++) {
        char id[16];
        if (mp_read_array(&r, &f) != 0 || f != 33 || rd_str(&r, id, sizeof id) != 0 || rd_str(&r, cid, 8) != 0 ||
            rd_skip(&r, 31) != 0)
            return -1;
        if (strcmp(id, aid) == 0)
            return 0;
    }
    return -1;
}

static void test_eram(void)
{
    nh h;
    nc c;
    buf resp, a;
    char token[64], fb[64], text[1100], cid[8] = "", po[48];
    int pilot, nctr, want, plans0;
    uint64_t me_s, nctr_s, pilot_s;
    etview v;
    ebview d;
    memset(&c, 0, sizeof c);
    nh_init(&h);
    c.pump = nh_pump;
    c.pump_ud = &h;
    c.port = nas_http_port(h.e);
    buf_init(&resp, 4u << 20);
    buf_init(&a, 1u << 16);

    T_CASE("nas eram: a centre sector with the next sector beside it");
    T_EQ_INT(nc_http(&c, "POST", "/api/fsd-jwt", "", "{\"cid\":\"1001\",\"password\":\"pw\"}", &resp), 0);
    {
        json_tok t[16];
        const char *body = body_of(&resp);
        int k = json_parse(slice_cstr(body), t, 16), ti = k > 0 ? json_get(t, 0, "token") : -1;
        T_ASSERT(ti >= 0 && json_string(&t[ti], token, sizeof token) == 0);
    }
    pilot = raw_add(&h, V2_ROLE_PILOT, 1003, "EIN123", "Pilot One");
    nctr = raw_add(&h, V2_ROLE_ATC, 1004, "EISN_N_CTR", "North Person");
    T_ASSERT(nh_until(&h, &h.ev[pilot].online, 1));
    T_ASSERT(nh_until(&h, &h.ev[nctr].online, 1));
    pilot_fly(&h, pilot, 53.4300, -6.2500, 1, 02000);
    atc_state(&h, nctr, 6, 124700, 53.4213, -6.2701);
    file_plan(&h, pilot);
    nh_spin(&h, SEC);
    pilot_s = v2c_session(h.raw[pilot]);
    nctr_s = v2c_session(h.raw[nctr]);

    T_EQ_INT(nc_connect(&c, "/hubs/client", token), 0);
    T_EQ_INT(nc_invoke(&c, "GetServerConfiguration", NULL, 0, 2000), 3);
    buf_reset(&a);
    mp_array(&a, 12);
    mp_str(&a, "EISN");
    mp_str(&a, "EISN");
    mp_str(&a, "eisn-ctr");
    mp_str(&a, "Controller");
    mp_str(&a, "Controller1");
    mp_str(&a, "CRC");
    mp_str(&a, "1.0");
    mp_str(&a, "Test Controller");
    mp_str(&a, "");
    mp_str(&a, "Unknown");
    mp_str(&a, "RSide");
    mp_bool(&a, 0);
    T_EQ_INT(nc_invoke(&c, "StartSession", &a, 1, 5000), 3);
    T_EQ_STR(nas_callsign(h.e), "EISN_CTR");
    me_s = v2c_session(nas_v2c(h.e));
    T_EQ_INT(nc_invoke(&c, "ActivateSession", NULL, 0, 2000), 2);
    buf_reset(&a);
    mp_array(&a, 1);
    mp_int(&a, 127500000);
    mp_array(&a, 1);
    mp_int(&a, 127500000);
    T_EQ_INT(nc_invoke(&c, "SetFrequencies", &a, 2, 2000), 2);
    nh_spin(&h, 2 * SEC);

    T_CASE("nas eram: subscriptions push targets, blocks and the sector configuration");
    buf_reset(&a);
    topic(&a, "FlightPlans", "EISN");
    T_EQ_INT(nc_invoke(&c, "Subscribe", &a, 1, 2000), 2);
    {
        nc_call *k = nc_wait(&c, "ReceiveFlightPlans", 2000);
        T_ASSERT(k != NULL && plan_cid(k, "EIN123", cid) == 0);
        T_EQ_INT(strlen(cid), 3);
    }
    buf_reset(&a);
    topic(&a, "EramTargets", "EISN");
    T_EQ_INT(nc_invoke(&c, "Subscribe", &a, 1, 2000), 2);
    {
        long long end = loop_now_ms() + 4000;
        int got = 0;
        while (!got && loop_now_ms() < end) {
            nc_call *k = nc_wait(&c, "ReceiveEramTargets", 200);
            /* below the conflict alert floor, its track not started: uncorrelated */
            got = k != NULL && bhas(&k->args, "EIN123") && bhas(&k->args, "UncorrelatedBeacon");
        }
        T_ASSERT(got);
    }
    buf_reset(&a);
    topic(&a, "EramTracks", "EISN");
    T_EQ_INT(nc_invoke(&c, "Subscribe", &a, 1, 2000), 2);
    buf_reset(&a);
    topic_sector(&a, "EramDataBlocks", "EISN", "01");
    T_EQ_INT(nc_invoke(&c, "Subscribe", &a, 1, 2000), 2);
    T_ASSERT(wait_eblock(&c, "EIN123", eb_format, "UnpairedLdb", &d));
    buf_reset(&a);
    topic_sector(&a, "EramSectorConfiguration", "EISN", "01");
    T_EQ_INT(nc_invoke(&c, "Subscribe", &a, 1, 2000), 2);
    {
        nc_call *k = nc_wait(&c, "ReceiveEramSectorConfiguration", 2000);
        T_ASSERT(k != NULL && bhas(&k->args, "White"));
    }
    buf_reset(&a);
    mp_array(&a, 2);
    mp_int(&a, 2);
    mp_str(&a, "Yellow");
    T_EQ_INT(nc_invoke(&c, "SetEramSectorConfiguration", &a, 1, 2000), 2);
    {
        nc_call *k = nc_wait(&c, "ReceiveEramSectorConfiguration", 2000);
        T_ASSERT(k != NULL && bhas(&k->args, "Yellow"));
    }

    T_CASE("nas eram: track start by computer id: an FSD-visible INIT_TRACK");
    T_EQ_INT(eram_cmd(&c, "QT", cid, fb, sizeof fb, NULL, 0), 0); /* a pick names an aircraft, not a CID */
    T_EQ_STR(fb, "FLID NOT FOUND");
    {
        char m[32];
        snprintf(m, sizeof m, "QT %s", cid);
        T_EQ_INT(eram_cmd(&c, m, NULL, fb, sizeof fb, NULL, 0), 1);
        T_EQ_STR(fb, "ACCEPT");
    }
    T_ASSERT(nh_until(&h, &h.ev[nctr].atc_ops[V2_ATC_INIT_TRACK], 1));
    T_ASSERT(wait_etrack(&c, "EIN123", et_owner, "EISN_CTR", &v));
    T_EQ_STR(v.owner_type, "Eram");
    T_EQ_STR(v.owner_sector, "01");
    T_ASSERT(v.correlated);
    T_ASSERT(wait_eblock(&c, "EIN123", eb_format, "Fdb", &d));

    T_CASE("nas eram: assigned and interim altitudes");
    plans0 = h.ev[nctr].plans;
    T_EQ_INT(eram_cmd(&c, "QZ 350 EIN123", NULL, fb, sizeof fb, NULL, 0), 1);
    T_ASSERT(nh_until(&h, &h.ev[nctr].atc_ops[V2_ATC_FINAL_ALT], 1));
    T_EQ_STR(h.ev[nctr].atc_arg, "35000");
    T_ASSERT(nh_until(&h, &h.ev[nctr].plans, plans0 + 1)); /* the amended plan */
    T_EQ_INT(eram_cmd(&c, "QQ 240 EIN123", NULL, fb, sizeof fb, NULL, 0), 1);
    T_ASSERT(nh_until(&h, &h.ev[nctr].atc_ops[V2_ATC_TEMP_ALT], 1));
    T_EQ_STR(h.ev[nctr].atc_arg, "24000");
    want = 240;
    T_ASSERT(wait_etrack(&c, "EIN123", et_interim, &want, &v));
    T_EQ_INT(eram_cmd(&c, "QQ L090 EIN123", NULL, fb, sizeof fb, NULL, 0), 1);
    want = 90;
    T_ASSERT(wait_etrack(&c, "EIN123", et_local, &want, &v));

    T_CASE("nas eram: heading, speed and free text through the shared scratchpad");
    T_EQ_INT(eram_cmd(&c, "QS H270 EIN123", NULL, fb, sizeof fb, NULL, 0), 1);
    T_ASSERT(nh_until(&h, &h.ev[nctr].atc_ops[V2_ATC_SCRATCHPAD], 1));
    T_EQ_STR(h.ev[nctr].atc_arg, "H270");
    T_ASSERT(wait_etrack(&c, "EIN123", et_hdg, "H270", &v));
    T_EQ_INT(eram_cmd(&c, "QS /M79 EIN123", NULL, fb, sizeof fb, NULL, 0), 1);
    T_ASSERT(nh_until(&h, &h.ev[nctr].atc_ops[V2_ATC_SCRATCHPAD], 2));
    T_EQ_STR(h.ev[nctr].atc_arg, "0.79");
    T_ASSERT(wait_etrack(&c, "EIN123", et_spd, "M79", &v));
    T_EQ_STR(v.hdg, "H270");
    T_EQ_INT(eram_cmd(&c, "QS \xC2\x87RNV EIN123", NULL, fb, sizeof fb, NULL, 0), 1);
    T_ASSERT(wait_etrack(&c, "EIN123", et_text, "RNV", &v));
    T_EQ_STR(v.spd, "M79");
    T_EQ_INT(eram_cmd(&c, "QS */ EIN123", NULL, fb, sizeof fb, NULL, 0), 1);
    T_ASSERT(wait_etrack(&c, "EIN123", et_hdg, "", &v));
    T_EQ_STR(v.text, "RNV");
    {
        /* a plaintext-style heading from the other controller */
        v2_msg m;
        v2_msg_init(&m, V2_MSG_ATC_DATA);
        m.u.atc_data.to.kind = V2_DEST_ATC_NEARBY;
        m.u.atc_data.op = V2_ATC_SCRATCHPAD;
        m.u.atc_data.target = pilot_s;
        m.u.atc_data.argc = 1;
        m.u.atc_data.argv[0] = slice_cstr("H090");
        T_EQ_INT(v2c_send(h.raw[nctr], &m), 0);
    }
    T_ASSERT(wait_etrack(&c, "EIN123", et_hdg, "H090", &v));

    T_CASE("nas eram: a handoff to the next sector, accepted there");
    T_EQ_INT(eram_cmd(&c, "09 EIN123", NULL, fb, sizeof fb, NULL, 0), 0);
    T_EQ_STR(fb, "ILLEGAL SECTOR");
    T_EQ_INT(eram_cmd(&c, "02 EIN123", NULL, fb, sizeof fb, NULL, 0), 1);
    T_ASSERT(nh_until(&h, &h.ev[nctr].handoffs[V2_HANDOFF_REQUEST], 1));
    T_EQ_INT((long long)h.ev[nctr].handoff_from, (long long)me_s);
    T_ASSERT(wait_etrack(&c, "EIN123", et_peer, "EISN_N_CTR", &v));
    T_EQ_STR(v.peer_sector, "02");
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_HANDOFF);
        m.u.handoff.op = V2_HANDOFF_ACCEPT;
        m.u.handoff.to = me_s;
        m.u.handoff.target = pilot_s;
        T_EQ_INT(v2c_send(h.raw[nctr], &m), 0);
    }
    T_ASSERT(wait_etrack(&c, "EIN123", et_owner, "EISN_N_CTR", &v));
    T_EQ_STR(v.owner_sector, "02");
    T_EQ_STR(v.peer, "");
    T_EQ_STR(v.recent, "EISN_N_CTR");
    T_ASSERT(wait_eblock(&c, "EIN123", eb_format, "PairedLdb", &d));
    T_EQ_INT(eram_cmd(&c, "QX EIN123", NULL, fb, sizeof fb, NULL, 0), 0);
    T_EQ_STR(fb, "TRACK NOT OWNED");
    /* a click brings the full block up by hand */
    T_EQ_INT(eram_cmd(&c, "", "EIN123", fb, sizeof fb, NULL, 0), 1);
    T_ASSERT(wait_eblock(&c, "EIN123", eb_format, "Fdb", &d));
    T_EQ_INT(eram_cmd(&c, "", "EIN123", fb, sizeof fb, NULL, 0), 1);
    T_ASSERT(wait_eblock(&c, "EIN123", eb_format, "PairedLdb", &d));

    T_CASE("nas eram: a point-out to us, acknowledged and cleared");
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_POINTOUT);
        m.u.pointout.to = me_s;
        m.u.pointout.target = pilot_s;
        T_EQ_INT(v2c_send(h.raw[nctr], &m), 0);
    }
    want = 1;
    T_ASSERT(wait_etrack(&c, "EIN123", et_npo, &want, &v));
    T_ASSERT(!v.po_ack);
    T_EQ_STR(v.po_to, "01");
    snprintf(po, sizeof po, "%s", v.po_id);
    T_ASSERT(wait_eblock(&c, "EIN123", eb_format, "Fdb", &d));
    {
        char m[96];
        snprintf(m, sizeof m, "QP A %s", po);
        T_EQ_INT(eram_cmd(&c, m, "EIN123", fb, sizeof fb, NULL, 0), 1);
    }
    T_ASSERT(nh_until(&h, &h.ev[nctr].atc_ops[V2_ATC_POINTOUT_ACCEPT], 1));
    T_EQ_INT((long long)h.ev[nctr].atc_to, (long long)nctr_s);
    T_ASSERT(wait_etrack(&c, "EIN123", et_ack, NULL, &v));
    buf_reset(&a);
    mp_str(&a, "EIN123");
    mp_str(&a, po);
    T_EQ_INT(nc_invoke(&c, "ClearEramPointout", &a, 2, 2000), 2);
    want = 0;
    T_ASSERT(wait_etrack(&c, "EIN123", et_npo, &want, &v));

    T_CASE("nas eram: our point-out to the next sector");
    T_EQ_INT(eram_cmd(&c, "QP 02 EIN123", NULL, fb, sizeof fb, NULL, 0), 1);
    T_ASSERT(nh_until(&h, &h.ev[nctr].pointouts, 1));
    T_EQ_INT(eram_cmd(&c, "QP 01 EIN123", NULL, fb, sizeof fb, NULL, 0), 0);
    T_EQ_STR(fb, "OWN SECTOR");

    T_CASE("nas eram: a handoff back to us, accepted by a pick");
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_HANDOFF);
        m.u.handoff.op = V2_HANDOFF_REQUEST;
        m.u.handoff.to = me_s;
        m.u.handoff.target = pilot_s;
        T_EQ_INT(v2c_send(h.raw[nctr], &m), 0);
    }
    T_ASSERT(wait_etrack(&c, "EIN123", et_peer, "EISN_CTR", &v));
    T_EQ_INT(eram_cmd(&c, "", "EIN123", fb, sizeof fb, NULL, 0), 1);
    T_ASSERT(nh_until(&h, &h.ev[nctr].handoffs[V2_HANDOFF_ACCEPT], 1));
    T_ASSERT(wait_etrack(&c, "EIN123", et_owner, "EISN_CTR", &v));

    T_CASE("nas eram: leader lines and dwell stay with this display");
    T_EQ_INT(eram_cmd(&c, "6 EIN123", NULL, fb, sizeof fb, NULL, 0), 1);
    T_ASSERT(wait_eblock(&c, "EIN123", eb_leader, "E", &d));
    buf_reset(&a);
    mp_str(&a, "EIN123");
    T_EQ_INT(nc_invoke(&c, "ToggleEramDwellLock", &a, 1, 2000), 2);
    T_ASSERT(wait_eblock(&c, "EIN123", eb_dwell, NULL, &d));

    T_CASE("nas eram: codes, readouts and what is not there");
    T_EQ_INT(eram_cmd(&c, "QB 4601 EIN123", NULL, fb, sizeof fb, NULL, 0), 1);
    T_ASSERT(nh_until(&h, &h.ev[nctr].atc_ops[V2_ATC_BEACON], 1));
    T_EQ_STR(h.ev[nctr].atc_arg, "4601");
    nh_spin(&h, SEC);
    T_EQ_INT(eram_cmd(&c, "QF 4601", NULL, fb, sizeof fb, text, sizeof text), 1);
    T_ASSERT(strstr(text, "EIN123") != NULL && strstr(text, cid) != NULL && strstr(text, "A320") != NULL);
    T_ASSERT(strstr(text, "SUROX UL975 LAPEN DCT") != NULL && strstr(text, " 350") != NULL);
    T_EQ_INT(eram_cmd(&c, "FP EIN123", NULL, fb, sizeof fb, NULL, 0), 0);
    T_EQ_STR(fb, "FORMAT"); /* not a message the engine takes */
    T_EQ_INT(eram_cmd(&c, "QZ 350 ZZZ999", NULL, fb, sizeof fb, NULL, 0), 0);
    T_EQ_STR(fb, "FLID NOT FOUND");
    T_EQ_INT(eram_cmd(&c, "QX", NULL, fb, sizeof fb, NULL, 0), 0);
    T_EQ_STR(fb, "NOT ENOUGH PARAMETERS");

    T_CASE("nas eram: positions and history over the UDP side channel");
    buf_reset(&a);
    topic(&a, "EramTargetHistories", "EISN");
    T_EQ_INT(nc_invoke(&c, "Subscribe", &a, 1, 2000), 2);
    {
        udp_sock u;
        udp_msg m;
        uint8_t out[128], in[1500];
        buf reg;
        int tgt = 0, hist = 0;
        long long end = loop_now_ms() + 15000;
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
        while (!(tgt && hist) && loop_now_ms() < end) {
            loop_run_once(h.l, 0);
            nas_service(h.e);
            (void)sim_run(&h.sm, h.sm.now + 100000u, NULL, NULL);
            nas_service(h.e);
            m.buf = in;
            m.cap = sizeof in;
            m.len = 0;
            while (udp_recv_batch(&u, &m, 1) == 1) {
                if (m.len > 13 && in[0] == 0x92 && in[1] == 0x03 && in[4] == 14 && in[m.len - 1] != 0xc0)
                    tgt = 1;
                if (m.len > 13 && in[0] == 0x92 && in[1] == 0x03 && in[4] == 15)
                    hist = 1;
                m.len = 0;
            }
        }
        T_ASSERT(tgt);
        T_ASSERT(hist);
        buf_free(&reg);
        udp_close(&u);
    }

    T_CASE("nas eram: the track ends when we drop it");
    nc_clear(&c);
    T_EQ_INT(eram_cmd(&c, "QX EIN123", NULL, fb, sizeof fb, NULL, 0), 1);
    T_ASSERT(nh_until(&h, &h.ev[nctr].atc_ops[V2_ATC_DROP_TRACK], 1));
    {
        long long end = loop_now_ms() + 4000;
        while (nc_count(&c, "DeleteEramTracks") == 0 && loop_now_ms() < end)
            nh_pump(&h, 1);
        T_ASSERT(nc_count(&c, "DeleteEramTracks") > 0);
    }
    T_ASSERT(wait_eblock(&c, "EIN123", eb_format, "UnpairedLdb", &d));

    T_EQ_INT(nc_invoke(&c, "EndSession", NULL, 0, 2000), 2);
    nc_close(&c);
    buf_free(&a);
    buf_free(&resp);
    nh_free(&h);
}

/* ---- the tower displays ------------------------------------------------------------------ */

static void tw_fly(nh *h, int i, double lat, double lon, int32_t alt_cm, int on_ground, uint16_t code)
{
    v2_motion m;
    memset(&m, 0, sizeof m);
    m.kind = V2_MODEL_FULL;
    m.lat = deg_lat(lat);
    m.lon = deg_lon(lon);
    m.alt = alt_cm;
    m.flags = (uint8_t)((on_ground ? V2_MF_ON_GROUND : 0) | V2_MF_TELEPORT); /* a jump: not a flight */
    m.disc.xpdr_code = code;
    m.disc.xpdr_mode = V2_XPDR_MODE_C;
    (void)v2c_set_own(h->raw[i], &m, h->sm.now);
}

static nas_artcc *demo_artcc(void)
{
    static nas_artcc a;
    buf d;
    char err[200];
    buf_init(&d, 1u << 16);
    nas_demo_artcc(&d);
    memset(&a, 0, sizeof a);
    T_EQ_INT(nas_artcc_parse(&a, d.p, d.len, err, sizeof err), 0);
    buf_free(&d);
    return &a;
}

static void test_tower_records(void)
{
    nas_artcc *art = demo_artcc();
    int fi = nas_artcc_facility(art, "EIDW"), di = nas_artcc_facility(art, "DUB");
    const nas_fac *f = fi >= 0 ? &art->fac[fi] : NULL;
    buf b;
    mp_reader r;
    uint32_t n;
    char s[256], fix[4];
    buf_init(&b, 1u << 14);

    T_CASE("nas tower: the demo tower's surface displays and strip bays");
    T_ASSERT(f != NULL && di >= 0);
    T_ASSERT(f->has_asdex && f->has_cab && f->has_said && f->has_strips);
    T_EQ_INT(f->asdex_range_nm, 15);
    T_EQ_INT(f->asdex_ceiling_ft, 1500);
    T_EQ_INT(f->cab_ceiling_ft, 6000);
    T_ASSERT(fabs(f->said_tower.lat - 53.4275) < 1e-9);
    T_ASSERT(f->strips_arrivals && f->strips_sep_printers);
    {
        const nas_strip_bay *cd = nas_artcc_bay(art, fi, "eidw-cd"), *gc = nas_artcc_bay(art, fi, "eidw-gc");
        T_ASSERT(cd != NULL && gc != NULL && nas_artcc_bay(art, di, "dub-arr") != NULL);
        T_EQ_INT(cd->racks, 2);
        T_EQ_INT(cd->default_rack, 0);
        T_EQ_INT(gc->racks, 3);
        T_EQ_INT(gc->default_rack, -1);
        T_ASSERT(nas_artcc_bay(art, fi, "dub-arr") == NULL);
        T_EQ_INT(art->nxbay, 1);
        T_EQ_STR(art->xbay[0].facility, "DUB");
    }
    nas_asdex_fix(art, fi, 0, "SUROX UL975 LAPEN", "LEMD", 1, fix);
    T_EQ_STR(fix, "SUR");
    nas_asdex_fix(art, fi, 1, "SUROX UL975 LAPEN", "LEMD", 1, fix);
    T_EQ_STR(fix, "SUR");
    nas_asdex_fix(art, fi, 1, "DCT LAPEN", "", 1, fix);
    T_EQ_STR(fix, ""); /* no FAA id: no fallback */
    nas_asdex_fix(art, fi, 1, "DCT LAPEN", "BOS", 1, fix);
    T_EQ_STR(fix, "BOS");
    nas_asdex_fix(art, fi, 1, "SUROXA UL975", "BOS", 0, fix);
    T_EQ_STR(fix, ""); /* the rule's pattern is a whole route element */
    nas_asdex_fix(art, di, 0, "SUROX", "BOS", 0, fix);
    T_EQ_STR(fix, "");

    T_CASE("nas tower: ASDE-X and SAID records");
    {
        nas_asdex_track t;
        nas_asdex_target g;
        nas_point hist[1] = {{53.42, -6.27}};
        memset(&t, 0, sizeof t);
        t.id = "00000000000000aa";
        t.aircraft_id = "EIN123";
        t.status = NAS_AT_TAGGED;
        t.has_loc = 1;
        t.callsign = "EIN123";
        t.coast_id = "7";
        nas_put_asdex_track(&b, &t, NAS_ENC_HUB);
        mp_reader_init(&r, b.p, b.len);
        T_ASSERT(mp_read_array(&r, &n) == 0 && n == 18);
        T_ASSERT(bhas(&b, "ManuallyTagged"));
        buf_reset(&b);
        nas_put_said_track(&b, &t, 1, NAS_ENC_UDP);
        mp_reader_init(&r, b.p, b.len);
        T_ASSERT(mp_read_array(&r, &n) == 0 && n == 19);
        T_ASSERT(rd_skip(&r, 2) == 0);
        {
            int v = 0;
            int64_t st = -1;
            T_ASSERT(mp_read_bool(&r, &v) == 0 && v == 1);
            T_ASSERT(rd_skip(&r, 1) == 0 && mp_read_i64(&r, &st) == 0);
            T_EQ_INT(st, NAS_AT_TAGGED);
        }
        memset(&g, 0, sizeof g);
        g.aircraft_id = "EIN123";
        g.hist = hist;
        g.nhist = 1;
        buf_reset(&b);
        nas_put_said_target(&b, &g);
        mp_reader_init(&r, b.p, b.len);
        T_ASSERT(mp_read_array(&r, &n) == 0 && n == 6);
        buf_reset(&b);
        nas_put_asdex_target(&b, &g);
        mp_reader_init(&r, b.p, b.len);
        T_ASSERT(mp_read_array(&r, &n) == 0 && n == 7);
    }

    T_CASE("nas tower: a track's shared state round trips");
    {
        nas_tower_annot an, back;
        nas_tower_annot_init(&an);
        T_ASSERT(nas_tower_annot_empty(&an));
        an.suspended = 1;
        an.inhibited = 1;
        strcpy(an.coast_id, "12");
        an.ov_type = 1;
        strcpy(an.type, "B738");
        an.ov_beacon = 1;
        an.beacon = 4601;
        T_ASSERT(!nas_tower_annot_empty(&an));
        buf_reset(&b);
        nas_put_tower_annot(&b, &an);
        T_EQ_INT(nas_read_tower_annot(slice_make(b.p, b.len), &back), 0);
        T_ASSERT(back.suspended && back.inhibited && !back.tagged && back.ov_type && back.ov_beacon && !back.ov_fix);
        T_EQ_STR(back.coast_id, "12");
        T_EQ_STR(back.type, "B738");
        T_EQ_INT(back.beacon, 4601);
        T_EQ_INT(nas_read_tower_annot(slice_cstr("\x91\x01"), &back), -1);
        T_ASSERT(nas_tower_annot_empty(&back));
        T_EQ_INT(back.beacon, -1);
    }

    T_CASE("nas tower: strip items, records and commands");
    {
        nas_strip_item it, back;
        nas_strip_loc l, bl;
        nas_strip_pos pos;
        nas_strip_plan p;
        char fac[48], id[48];
        memset(&it, 0, sizeof it);
        memset(&p, 0, sizeof p);
        p.callsign = "EIN123";
        p.cid = "12A";
        p.equipment = "A320/L";
        p.has_beacon = 1;
        p.beacon = 04601;
        p.etd = 1200;
        p.altitude = "FL350";
        p.dep = "EIDW";
        p.dest = "LEMD";
        p.route = "SUROX UL975";
        p.remarks = "/V/";
        strcpy(it.id, "s1");
        strcpy(it.aircraft_id, "EIN123");
        it.type = NAS_STRIP_DEPARTURE;
        nas_strip_fields(NAS_STRIP_DEPARTURE, &p, &it);
        T_EQ_INT(it.nfields, NAS_STRIP_BOXES);
        T_EQ_STR(it.field[0], "EIN123");
        T_EQ_STR(it.field[4], "4601");
        T_EQ_STR(it.field[5], "P1200");
        T_EQ_STR(it.field[7], "EIDW");
        T_EQ_STR(it.field[8], "SUROX UL975 LEMD");
        nas_strip_fields(NAS_STRIP_ARRIVAL, &p, &back);
        T_EQ_STR(back.field[5], "EIDW");
        T_EQ_STR(back.field[8], "LEMD /V/");
        memset(&l, 0, sizeof l);
        l.where = NAS_STRIP_IN_BAY;
        strcpy(l.bay, "eidw-gc");
        l.rack = 2;
        l.order = -1.5;
        l.how = NAS_STRIP_PLACED;
        buf_reset(&b);
        nas_put_strip_rec(&b, &it, &l);
        T_EQ_INT(nas_read_strip_rec(slice_make(b.p, b.len), "s1", &back, &bl), 0);
        T_EQ_STR(back.id, "s1");
        T_EQ_STR(back.aircraft_id, "EIN123");
        T_EQ_STR(back.field[5], "P1200");
        T_EQ_STR(bl.bay, "eidw-gc");
        T_EQ_INT(bl.rack, 2);
        T_ASSERT(bl.order == -1.5 && bl.how == NAS_STRIP_PLACED && bl.where == NAS_STRIP_IN_BAY);
        buf_reset(&b);
        nas_put_strip_item(&b, &it);
        T_ASSERT(bhas(&b, "DepartureStrip"));
        /* the client's form: a string or a number for the type */
        mp_reader_init(&r, b.p, b.len);
        T_EQ_INT(nas_read_strip_item(&r, &back), 0);
        T_EQ_INT(back.type, NAS_STRIP_DEPARTURE);
        buf_reset(&b);
        mp_array(&b, 3);
        mp_str(&b, "EIDW");
        mp_str(&b, "s1");
        mp_array(&b, 4);
        mp_str(&b, "DUB");
        mp_str(&b, "dub-arr");
        mp_int(&b, 1);
        mp_int(&b, 0);
        mp_reader_init(&r, b.p, b.len);
        T_EQ_INT(nas_read_strip_move(&r, fac, sizeof fac, id, sizeof id, &pos), 0);
        T_EQ_STR(fac, "EIDW");
        T_EQ_STR(pos.facility, "DUB");
        T_EQ_INT(pos.rack, 1);
        buf_reset(&b);
        mp_array(&b, 6);
        mp_str(&b, "x");
        mp_nil(&b);
        mp_bool(&b, 0);
        mp_int(&b, NAS_STRIP_RED_SEP);
        mp_bool(&b, 1);
        mp_nil(&b);
        mp_reader_init(&r, b.p, b.len);
        T_EQ_INT(nas_read_strip_item(&r, &back), 0);
        T_EQ_INT(back.type, NAS_STRIP_RED_SEP);
        T_ASSERT(back.offset && back.nfields == 0 && back.aircraft_id[0] == '\0');
        buf_reset(&b);
        mp_array(&b, 6);
        mp_str(&b, "x");
        mp_nil(&b);
        mp_bool(&b, 0);
        mp_str(&b, "PurpleStrip");
        mp_bool(&b, 1);
        mp_nil(&b);
        mp_reader_init(&r, b.p, b.len);
        T_EQ_INT(nas_read_strip_item(&r, &back), -1);
    }

    T_CASE("nas tower: clearances, holds and FRDs");
    {
        nas_clearance cl;
        slice raw;
        double lat, lon;
        buf_reset(&b);
        mp_array(&b, 9);
        mp_str(&b, "FL350 10 MIN AFT DP");
        mp_str(&b, "SUROX1A");
        mp_str(&b, "LAPEN");
        mp_nil(&b);
        mp_str(&b, "CLIMB VIA SID");
        mp_str(&b, "5000");
        mp_nil(&b);
        mp_str(&b, "INFO B");
        mp_str(&b, "119.550");
        mp_reader_init(&r, b.p, b.len);
        T_EQ_INT(nas_read_clearance(&r, &cl, &raw), 0);
        T_EQ_INT(raw.n, b.len);
        T_ASSERT(!cl.has[NAS_CLR_CLIMBOUT] && cl.has[NAS_CLR_SID]);
        nas_pdc_text(s, sizeof s, "EIN123", "EIDW", "LEMD", "SUROX UL975", 1, 04601, &cl);
        T_EQ_STR(s, "PDC EIN123 CLRD TO LEMD OFF EIDW VIA SUROX1A.LAPEN THEN AS FILED CLIMB VIA SID MAINT 5000 "
                    "EXP FL350 10 MIN AFT DP DEP FREQ 119.550 SQUAWK 4601 INFO B");
        memset(&cl, 0, sizeof cl);
        nas_pdc_text(s, sizeof s, "EIN123", "EIDW", "LEMD", "SUROX UL975", 0, 0, &cl);
        T_EQ_STR(s, "PDC EIN123 CLRD TO LEMD OFF EIDW VIA SUROX UL975");
        buf_reset(&b);
        mp_array(&b, 3);
        mp_nil(&b);
        mp_nil(&b);
        mp_nil(&b);
        mp_reader_init(&r, b.p, b.len);
        T_EQ_INT(nas_read_clearance(&r, &cl, &raw), -1);
        buf_reset(&b);
        mp_array(&b, 6);
        mp_str(&b, "DUBTS");
        mp_str(&b, "North");
        mp_str(&b, "Right");
        mp_int(&b, 10);
        mp_bool(&b, 1);
        mp_int(&b, 1230);
        mp_reader_init(&r, b.p, b.len);
        T_EQ_INT(nas_read_hold(&r, &raw), 0);
        T_EQ_INT(raw.n, b.len);
        buf_reset(&b);
        mp_array(&b, 2);
        mp_f64(&b, 53.5);
        mp_f64(&b, -6.27);
        mp_reader_init(&r, b.p, b.len);
        T_EQ_INT(nas_read_geo(&r, &lat, &lon), 0);
        nas_frd_text(s, sizeof s, "EIDW", 53.42, -6.27, 53.42 + 10.0 / 60.0, -6.27, 0.0);
        T_EQ_STR(s, "EIDW360010");
        nas_frd_text(s, sizeof s, "EIDW", 53.42, -6.27, 53.42,
                     -6.27 + 5.0 / (60.0 * cos(53.42 * 3.14159265358979 / 180.0)), 0.0);
        T_EQ_STR(s, "EIDW090005");
        nas_frd_text(s, sizeof s, "EIDW", 53.42, -6.27, 53.42 + 10.0 / 60.0, -6.27, -1.4);
        T_EQ_STR(s, "EIDW001010"); /* 1.4 degrees west: magnetic is 1.4 more */
    }
    buf_free(&b);
    nas_artcc_free(art);
}

/* A surface track in a Receive...Tracks call. */
typedef struct {
    char id[24], status[24], callsign[16], cat[4], type[8], fix[8], sp1[16], coast[8];
} atview;

static int atrk_find(const nc_call *k, const char *aid, int said, atview *v)
{
    mp_reader r;
    uint32_t n, m, f, i;
    mp_reader_init(&r, k->args.p, k->args.len);
    if (mp_read_array(&r, &n) != 0 || n != 2 || mp_skip(&r) != 0 || mp_read_array(&r, &m) != 0)
        return -1;
    for (i = 0; i < m; i++) {
        char a[16];
        memset(v, 0, sizeof *v);
        if (mp_read_array(&r, &f) != 0 || f != (said ? 19u : 18u) || rd_str(&r, v->id, sizeof v->id) != 0 ||
            rd_str(&r, a, sizeof a) != 0 || rd_skip(&r, said ? 2 : 1) != 0 ||
            rd_str(&r, v->status, sizeof v->status) != 0 || rd_skip(&r, 6) != 0 ||
            rd_str(&r, v->callsign, sizeof v->callsign) != 0 || rd_str(&r, v->cat, sizeof v->cat) != 0 ||
            rd_str(&r, v->type, sizeof v->type) != 0 || rd_str(&r, v->fix, sizeof v->fix) != 0 ||
            rd_str(&r, v->sp1, sizeof v->sp1) != 0 || rd_skip(&r, 1) != 0 ||
            rd_str(&r, v->coast, sizeof v->coast) != 0 || rd_skip(&r, 1) != 0)
            return -1;
        if (strcmp(a, aid) == 0)
            return 0;
    }
    return -1;
}

/* Wait for a track of aid whose status is want (and, when not NULL, type). */
static int wait_atrk(nc *c, int said, const char *aid, const char *want, const char *type, atview *v)
{
    long long end = loop_now_ms() + 5000;
    while (loop_now_ms() < end) {
        nc_call *k = nc_wait(c, said ? "ReceiveSaabSaidTracks" : "ReceiveAsdexTracks", 200);
        if (k != NULL && atrk_find(k, aid, said, v) == 0 && strcmp(v->status, want) == 0 &&
            (type == NULL || strcmp(v->type, type) == 0))
            return 1;
    }
    return 0;
}

/* The AlertsInhibited flag of aid's target in a ReceiveAsdexTargets call
 * (-1: not there). */
static int atgt_inhibited(const nc_call *k, const char *aid)
{
    mp_reader r;
    uint32_t n, m, f, i;
    mp_reader_init(&r, k->args.p, k->args.len);
    if (mp_read_array(&r, &n) != 0 || n != 2 || mp_skip(&r) != 0 || mp_read_array(&r, &m) != 0)
        return -1;
    for (i = 0; i < m; i++) {
        char a[16];
        int v = 0;
        if (mp_read_array(&r, &f) != 0 || f != 7 || rd_str(&r, a, sizeof a) != 0 || rd_skip(&r, 5) != 0 ||
            mp_read_bool(&r, &v) != 0)
            return -1;
        if (strcmp(a, aid) == 0)
            return v;
    }
    return -1;
}

/* The items of a ReceiveStripItems call: the id of the first of type (by
 * name) for aircraft aid ("" any). */
static int strip_find(const nc_call *k, const char *type, const char *aid, char *id, int *offset)
{
    mp_reader r;
    uint32_t n, m, f, i;
    mp_reader_init(&r, k->args.p, k->args.len);
    if (mp_read_array(&r, &n) != 0 || n != 2 || mp_skip(&r) != 0 || mp_read_array(&r, &m) != 0)
        return -1;
    for (i = 0; i < m; i++) {
        char a[16], t[32];
        int disc = 0, off = 0;
        if (mp_read_array(&r, &f) != 0 || f != 6 || rd_str(&r, id, 48) != 0 || rd_str(&r, a, sizeof a) != 0 ||
            mp_read_bool(&r, &disc) != 0 || rd_str(&r, t, sizeof t) != 0 || mp_read_bool(&r, &off) != 0 ||
            mp_skip(&r) != 0)
            return -1;
        if (strcmp(t, type) == 0 && (aid[0] == '\0' || strcmp(a, aid) == 0)) {
            if (offset)
                *offset = off;
            return 0;
        }
    }
    return -1;
}

static nc_call *wait_strip(nc *c, const char *type, const char *aid, char *id)
{
    long long end = loop_now_ms() + 5000;
    while (loop_now_ms() < end) {
        nc_call *k = nc_wait(c, "ReceiveStripItems", 200);
        if (k != NULL && strip_find(k, type, aid, id, NULL) == 0)
            return k;
    }
    return NULL;
}

/* A ReceiveFlightStripsState call: is id in the printer (bay NULL) or in
 * bay at rack? And its new-item flags. */
typedef struct {
    int new_printer, new_arr_printer;
    char new_bay[48], by[24];
} stflags;

static int state_has(const nc_call *k, const char *bay, int rack, const char *id, stflags *fl)
{
    mp_reader r;
    uint32_t n, m, i, j, nr, ni;
    char s[64];
    int found = 0;
    mp_reader_init(&r, k->args.p, k->args.len);
    if (mp_read_array(&r, &n) != 0 || n != 2 || mp_skip(&r) != 0 || mp_read_array(&r, &m) != 0 || m != 6 ||
        mp_read_array(&r, &ni) != 0)
        return -1;
    for (i = 0; i < ni; i++) {
        if (rd_str(&r, s, sizeof s) != 0)
            return -1;
        found |= bay == NULL && strcmp(s, id) == 0;
    }
    if (mp_read_array(&r, &m) != 0)
        return -1;
    for (i = 0; i < m; i++) {
        char bid[48];
        if (mp_read_array(&r, &n) != 0 || n != 2 || rd_str(&r, bid, sizeof bid) != 0 || mp_read_array(&r, &nr) != 0)
            return -1;
        for (j = 0; j < nr; j++) {
            uint32_t q;
            if (mp_read_array(&r, &ni) != 0)
                return -1;
            for (q = 0; q < ni; q++) {
                if (rd_str(&r, s, sizeof s) != 0)
                    return -1;
                found |= bay != NULL && strcmp(bay, bid) == 0 && (int)j == rack && strcmp(s, id) == 0;
            }
        }
    }
    if (fl != NULL) {
        memset(fl, 0, sizeof *fl);
        if (mp_read_bool(&r, &fl->new_printer) != 0 || mp_read_bool(&r, &fl->new_arr_printer) != 0 ||
            rd_str(&r, fl->new_bay, sizeof fl->new_bay) != 0 || rd_str(&r, fl->by, sizeof fl->by) != 0)
            return -1;
    }
    return found;
}

static int wait_state(nc *c, const char *bay, int rack, const char *id, int want, stflags *fl)
{
    long long end = loop_now_ms() + 5000;
    while (loop_now_ms() < end) {
        nc_call *k = nc_wait(c, "ReceiveFlightStripsState", 200);
        if (k != NULL && state_has(k, bay, rack, id, fl) == want)
            return 1;
    }
    return 0;
}

/* Fields 27 to 29 of aid's plan in a ReceiveFlightPlans call: dumped, and
 * whether the clearance and hold annotations are there. -1 not found. */
static int plan_tdls(const nc_call *k, const char *aid, int *dumped, int *clr, int *hold)
{
    mp_reader r;
    uint32_t n, m, f, i;
    mp_reader_init(&r, k->args.p, k->args.len);
    if (mp_read_array(&r, &n) != 0 || n != 2 || mp_skip(&r) != 0 || mp_read_array(&r, &m) != 0)
        return -1;
    for (i = 0; i < m; i++) {
        char id[16];
        if (mp_read_array(&r, &f) != 0 || f != 33 || rd_str(&r, id, sizeof id) != 0 || rd_skip(&r, 26) != 0 ||
            mp_read_bool(&r, dumped) != 0)
            return -1;
        *clr = mp_read_nil_opt(&r) == 0;
        if (*clr && mp_skip(&r) != 0)
            return -1;
        *hold = mp_read_nil_opt(&r) == 0;
        if (*hold && mp_skip(&r) != 0)
            return -1;
        if (rd_skip(&r, 3) != 0)
            return -1;
        if (strcmp(id, aid) == 0)
            return 0;
    }
    return -1;
}

static int wait_plan_tdls(nc *c, const char *aid, int dumped, int clr, int hold)
{
    long long end = loop_now_ms() + 5000;
    while (loop_now_ms() < end) {
        nc_call *k = nc_wait(c, "ReceiveFlightPlans", 200);
        int d = 0, cl = 0, ho = 0;
        if (k != NULL && plan_tdls(k, aid, &d, &cl, &ho) == 0 && d == dumped && cl == clr && ho == hold)
            return 1;
    }
    return 0;
}

static int fac_call(nc *c, const char *method, const char *fac, const char *arg)
{
    buf a;
    int rc;
    buf_init(&a, 256);
    mp_str(&a, fac);
    if (arg != NULL)
        mp_str(&a, arg);
    rc = nc_invoke(c, method, &a, arg != NULL ? 2u : 1u, 3000);
    buf_free(&a);
    return rc;
}

static int fac_int_call(nc *c, const char *method, const char *fac, int v)
{
    buf a;
    int rc;
    buf_init(&a, 256);
    mp_str(&a, fac);
    mp_int(&a, v);
    rc = nc_invoke(c, method, &a, 2, 3000);
    buf_free(&a);
    return rc;
}

static void sub_topic(nc *c, const char *cat, const char *fac)
{
    buf a;
    buf_init(&a, 128);
    topic(&a, cat, fac);
    T_EQ_INT(nc_invoke(c, "Subscribe", &a, 1, 2000), 2);
    buf_free(&a);
}

static void put_pos(buf *a, const char *fac, const char *bay, int rack, int idx)
{
    mp_array(a, 4);
    mp_str(a, fac);
    mp_str(a, bay);
    mp_int(a, rack);
    mp_int(a, idx);
}

static void test_tower(void)
{
    nh h;
    nc c;
    buf resp, a;
    char token[64], tid[24], sid[48], bid[48], autoid[48], key[17];
    int pilot, arr, gnd, offset = -1;
    uint64_t pilot_s, me_s;
    uint16_t code = 0;
    atview v;
    stflags fl;
    memset(&c, 0, sizeof c);
    nh_init(&h);
    c.pump = nh_pump;
    c.pump_ud = &h;
    c.port = nas_http_port(h.e);
    buf_init(&resp, 4u << 20);
    buf_init(&a, 1u << 16);

    T_CASE("nas tower: Dublin Tower with an aircraft on the ground and one in the air");
    T_EQ_INT(nc_http(&c, "POST", "/api/fsd-jwt", "", "{\"cid\":\"1001\",\"password\":\"pw\"}", &resp), 0);
    {
        json_tok t[16];
        const char *body = body_of(&resp);
        int k = json_parse(slice_cstr(body), t, 16), ti = k > 0 ? json_get(t, 0, "token") : -1;
        T_ASSERT(ti >= 0 && json_string(&t[ti], token, sizeof token) == 0);
    }
    pilot = raw_add(&h, V2_ROLE_PILOT, 1003, "EIN123", "Pilot One");
    arr = raw_add(&h, V2_ROLE_PILOT, 1005, "RYR2", "Pilot Two");
    raw_caps = V2_CAP_ATC_TRACKS | V2_CAP_FACILITY_DATA;
    gnd = raw_add(&h, V2_ROLE_ATC, 1004, "EIDW_GND", "Ground Person");
    raw_caps = V2_CAP_ATC_TRACKS;
    T_ASSERT(nh_until(&h, &h.ev[pilot].online, 1));
    T_ASSERT(nh_until(&h, &h.ev[arr].online, 1));
    T_ASSERT(nh_until(&h, &h.ev[gnd].online, 1));
    tw_fly(&h, pilot, 53.4280, -6.2600, 7400, 1, 02000);
    tw_fly(&h, arr, 53.40, -6.40, 91440, 0, 02001); /* 3000 ft, 5 nm out */
    atc_state(&h, gnd, 3, 121800, 53.4213, -6.2701);
    file_plan(&h, pilot);
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_FACILITY_SUBSCRIBE);
        m.u.facsub.n = 1;
        m.u.facsub.facility[0] = slice_cstr("EIDW");
        T_EQ_INT(v2c_send(h.raw[gnd], &m), 0);
    }
    nh_spin(&h, SEC);
    pilot_s = v2c_session(h.raw[pilot]);
    nas_hex64(key, pilot_s);

    T_EQ_INT(nc_connect(&c, "/hubs/client", token), 0);
    T_EQ_INT(nc_invoke(&c, "GetServerConfiguration", NULL, 0, 2000), 3);
    buf_reset(&a);
    put_start(&a, "eidw-twr", "Controller1");
    T_EQ_INT(nc_invoke(&c, "StartSession", &a, 1, 5000), 3);
    me_s = v2c_session(nas_v2c(h.e));
    T_EQ_INT(nc_invoke(&c, "ActivateSession", NULL, 0, 2000), 2);
    buf_reset(&a);
    mp_array(&a, 1);
    mp_int(&a, 118600000);
    mp_array(&a, 1);
    mp_int(&a, 118600000);
    T_EQ_INT(nc_invoke(&c, "SetFrequencies", &a, 2, 2000), 2);
    /* a code assigned by another controller, squawked: the track is the plan's */
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_ATC_DATA);
        m.u.atc_data.to.kind = V2_DEST_ATC_NEARBY;
        m.u.atc_data.op = V2_ATC_BEACON;
        m.u.atc_data.target = v2c_session(h.raw[pilot]);
        m.u.atc_data.argc = 1;
        m.u.atc_data.argv[0] = slice_cstr("2000");
        T_EQ_INT(v2c_send(h.raw[gnd], &m), 0);
        code = 02000;
    }
    tw_fly(&h, pilot, 53.4280, -6.2600, 7400, 1, code);
    nh_spin(&h, 2 * SEC);

    T_CASE("nas tower: who each topic shows");
    sub_topic(&c, "AsdexTargets", "EIDW");
    {
        long long end = loop_now_ms() + 4000;
        nc_call *k = NULL;
        while (loop_now_ms() < end && (k == NULL || !bhas(&k->args, "EIN123")))
            k = nc_wait(&c, "ReceiveAsdexTargets", 200);
        T_ASSERT(k != NULL && bhas(&k->args, "EIN123") && !bhas(&k->args, "RYR2"));
    }
    sub_topic(&c, "AsdexTracks", "EIDW");
    T_ASSERT(wait_atrk(&c, 0, "EIN123", "Associated", NULL, &v));
    T_EQ_STR(v.id, key);
    T_EQ_STR(v.callsign, "EIN123");
    T_EQ_STR(v.cat, "F");
    T_EQ_STR(v.type, "A320");
    T_EQ_STR(v.fix, "SUR");
    snprintf(tid, sizeof tid, "%s", v.id);
    sub_topic(&c, "TowerCabAircraft", "EIDW");
    {
        nc_call *k = nc_wait(&c, "ReceiveTowerCabAircrafts", 3000);
        T_ASSERT(k != NULL && bhas(&k->args, "EIN123") && bhas(&k->args, "RYR2"));
    }
    sub_topic(&c, "GroundTargets", "EISN");
    {
        nc_call *k = nc_wait(&c, "ReceiveGroundTargets", 3000);
        T_ASSERT(k != NULL && bhas(&k->args, "EIN123") && !bhas(&k->args, "RYR2"));
    }
    sub_topic(&c, "SaabSaidTargets", "EIDW");
    {
        nc_call *k = nc_wait(&c, "ReceiveSaabSaidTargets", 3000);
        T_ASSERT(k != NULL && bhas(&k->args, "EIN123"));
    }
    sub_topic(&c, "SaabSaidTracks", "EIDW");
    T_ASSERT(wait_atrk(&c, 1, "EIN123", "Associated", NULL, &v));
    sub_topic(&c, "AsdexTempData", "EIDW");
    sub_topic(&c, "AsdexTempDataPresets", "EIDW");
    sub_topic(&c, "AsdexSafetyLogicConfiguration", "EIDW");
    {
        nc_call *k = nc_wait(&c, "ReceiveAsdexSafetyLogicConfiguration", 3000);
        T_ASSERT(k != NULL && bhas(&k->args, "limited"));
    }
    sub_topic(&c, "AsdexHoldBars", "EIDW");
    T_ASSERT(nc_wait(&c, "ReceiveAsdexHoldBars", 3000) != NULL);

    T_CASE("nas tower: a tag and a suspension, shared through facility records");
    nc_clear(&c);
    T_EQ_INT(fac_call(&c, "TagAsdexTarget", "EIDW", "EIN123"), 2);
    /* the tag is kept; the track shows associated, its code being the plan's */
    T_ASSERT(nh_until(&h, &h.ev[gnd].fd_kinds[1], 1));
    T_EQ_INT(h.ev[gnd].fd_kind, 1);
    T_EQ_STR(h.ev[gnd].fd_key, key);
    T_EQ_INT((long long)h.ev[gnd].fd_writer, (long long)me_s);
    T_EQ_INT((long long)h.ev[gnd].fd_subject, (long long)pilot_s);
    /* the SAID track is a display of its own */
    T_ASSERT(wait_atrk(&c, 1, "EIN123", "Associated", NULL, &v));
    T_EQ_INT(fac_call(&c, "SuspendAsdexTrack", "EIDW", tid), 2);
    T_ASSERT(wait_atrk(&c, 0, "EIN123", "Suspended", NULL, &v));
    T_EQ_STR(v.coast, "A"); /* suspended tracks are lettered */
    T_EQ_INT(fac_call(&c, "UnsuspendAsdexTrack", "EIDW", tid), 2);
    T_ASSERT(wait_atrk(&c, 0, "EIN123", "Associated", NULL, &v));
    T_EQ_INT(fac_call(&c, "TagAsdexTarget", "LFPG", "EIN123"), 1);
    T_EQ_INT(fac_call(&c, "TagAsdexTarget", "EIDW", "NOPE1"), 1);
    T_ASSERT(strstr(c.done_error, "NO TARGET") != NULL);

    T_CASE("nas tower: another controller's record shows here");
    {
        nas_tower_annot an;
        buf val;
        v2_msg m;
        nas_tower_annot_init(&an);
        an.tagged = 1;
        an.inhibited = 1;
        buf_init(&val, 128);
        nas_put_tower_annot(&val, &an);
        v2_msg_init(&m, V2_MSG_FACILITY_DATA);
        m.u.facdata.facility = slice_cstr("EIDW");
        m.u.facdata.kind = 1;
        m.u.facdata.key = slice_cstr(key);
        m.u.facdata.subject = pilot_s;
        m.u.facdata.value = slice_make(val.p, val.len);
        T_EQ_INT(v2c_send(h.raw[gnd], &m), 0);
        buf_free(&val);
    }
    {
        long long end = loop_now_ms() + 4000;
        int got = 0;
        while (!got && loop_now_ms() < end) {
            nc_call *k = nc_wait(&c, "ReceiveAsdexTargets", 200);
            got = k != NULL && atgt_inhibited(k, "EIN123") == 1;
        }
        T_ASSERT(got);
    }
    T_EQ_INT(fac_call(&c, "InhibitAsdexAlerts", "EIDW", "EIN123"), 2);
    {
        long long end = loop_now_ms() + 4000;
        int got = 0;
        while (!got && loop_now_ms() < end) {
            nc_call *k = nc_wait(&c, "ReceiveAsdexTargets", 200);
            got = k != NULL && atgt_inhibited(k, "EIN123") == 0;
        }
        T_ASSERT(got);
    }
    T_EQ_INT(fac_call(&c, "EnableAllAsdexAlerts", "EIDW", NULL), 2);

    T_CASE("nas tower: a data block edit: scratchpads shared, the rest a record");
    nc_clear(&c);
    buf_reset(&a);
    mp_array(&a, 9);
    mp_str(&a, "EIDW");
    mp_str(&a, tid);
    mp_str(&a, "EIN123");
    mp_str(&a, "2000");
    mp_str(&a, "F");
    mp_str(&a, "B738");
    mp_str(&a, "SUR");
    mp_str(&a, "R28L");
    mp_str(&a, "");
    T_EQ_INT(nc_invoke(&c, "EditAsdexDbFields", &a, 1, 3000), 2);
    T_ASSERT(nh_until(&h, &h.ev[gnd].atc_ops[V2_ATC_SCRATCHPAD], 1));
    T_EQ_STR(h.ev[gnd].sp_arg, "R28L");
    T_ASSERT(wait_atrk(&c, 0, "EIN123", "Associated", "B738", &v));
    {
        long long end = loop_now_ms() + 4000;
        int got = 0;
        while (!got && loop_now_ms() < end)
            got = wait_atrk(&c, 0, "EIN123", "Associated", "B738", &v) && strcmp(v.sp1, "R28L") == 0;
        T_ASSERT(got);
    }
    /* SAID edits are their own */
    T_ASSERT(wait_atrk(&c, 1, "EIN123", "Associated", "A320", &v));
    T_EQ_INT(fac_call(&c, "TagSaabSaidTarget", "EIDW", "EIN123"), 2);
    T_ASSERT(wait_atrk(&c, 1, "EIN123", "Associated", "A320", &v));

    T_CASE("nas tower: temporary data, its sets, the safety logic configuration");
    nc_clear(&c);
    buf_reset(&a);
    mp_str(&a, "EIDW");
    mp_array(&a, 7);
    mp_str(&a, "td-1");
    mp_nil(&a);
    mp_str(&a, "Text");
    mp_array(&a, 2);
    mp_f64(&a, 53.42);
    mp_f64(&a, -6.27);
    mp_array(&a, 1);
    mp_str(&a, "WIP");
    mp_nil(&a);
    mp_nil(&a);
    T_EQ_INT(nc_invoke(&c, "AddAsdexTempData", &a, 2, 3000), 2);
    {
        nc_call *k = nc_wait(&c, "ReceiveAsdexTempDatas", 3000);
        T_ASSERT(k != NULL && bhas(&k->args, "td-1") && bhas(&k->args, "WIP"));
    }
    T_ASSERT(nh_until(&h, &h.ev[gnd].fd_kinds[2], 1));
    buf_reset(&a);
    mp_str(&a, "EIDW");
    mp_array(&a, 4);
    mp_int(&a, 5);
    mp_str(&a, "td-1");
    mp_str(&a, "WORKS");
    mp_bool(&a, 1);
    T_EQ_INT(nc_invoke(&c, "SaveAsdexTempDataPreset", &a, 2, 3000), 3);
    T_EQ_INT(c.done_value.len, 1);
    T_EQ_INT((unsigned char)c.done_value.p[0], 0xc0); /* nil: saved */
    {
        nc_call *k = nc_wait(&c, "ReceiveAsdexTempDataPresets", 3000);
        T_ASSERT(k != NULL && bhas(&k->args, "WORKS"));
    }
    T_EQ_INT(nc_invoke(&c, "SaveAsdexTempDataPreset", &a, 2, 3000), 3);
    T_EQ_INT((unsigned char)c.done_value.p[0], 0xff); /* set 5 is taken: -1 */
    buf_reset(&a);
    mp_str(&a, "EIDW");
    mp_array(&a, 4);
    mp_int(&a, 6);
    mp_str(&a, "td-1");
    mp_str(&a, "AGAIN");
    mp_bool(&a, 1);
    T_EQ_INT(nc_invoke(&c, "SaveAsdexTempDataPreset", &a, 2, 3000), 3);
    T_EQ_INT((unsigned char)c.done_value.p[0], 5); /* the data is in set 5 already */
    T_EQ_INT(fac_int_call(&c, "ToggleAsdexTempDataPreset", "EIDW", 5), 2);
    T_EQ_INT(fac_int_call(&c, "ToggleAsdexTempDataPreset", "EIDW", 6), 1);
    T_ASSERT(strstr(c.done_error, "INVALID SET") != NULL);
    T_EQ_INT(fac_int_call(&c, "DeleteAsdexTempDataPreset", "EIDW", 5), 2);
    T_ASSERT(nc_wait(&c, "DeleteAsdexTempDataPresets", 3000) != NULL);
    {
        nc_call *k = nc_wait(&c, "DeleteAsdexTempDatas", 3000);
        T_ASSERT(k != NULL && bhas(&k->args, "td-1"));
    }
    buf_reset(&a);
    mp_str(&a, "EIDW");
    mp_array(&a, 3);
    mp_array(&a, 0);
    mp_str(&a, "west");
    mp_array(&a, 0);
    T_EQ_INT(nc_invoke(&c, "UpdateAsdexSafetyLogicConfiguration", &a, 2, 3000), 2);
    {
        nc_call *k = nc_wait(&c, "ReceiveAsdexSafetyLogicConfiguration", 3000);
        T_ASSERT(k != NULL && bhas(&k->args, "west"));
    }

    T_CASE("nas tower: flight strips: the server printed EIN123's departure strip when it filed");
    nc_clear(&c);
    sub_topic(&c, "FlightStrips", "EIDW");
    {
        nc_call *k = nc_wait(&c, "ReceiveStripItems", 3000);
        T_ASSERT(k != NULL && strip_find(k, "DepartureStrip", "EIN123", autoid, NULL) == 0);
        T_ASSERT(strncmp(autoid, "EIN123-D", 8) == 0);
    }

    T_CASE("nas tower: flight strips: printed, moved, pushed to another facility");
    T_ASSERT(nc_wait(&c, "ReceiveFlightStripsState", 3000) != NULL);
    T_EQ_INT(fac_call(&c, "RequestFlightStrip", "EIDW", "EIN123"), 2);
    {
        nc_call *k = wait_strip(&c, "DepartureStrip", "EIN123", sid);
        T_ASSERT(k != NULL && bhas(&k->args, "P1200") && bhas(&k->args, "SUROX UL975 LAPEN DCT LEMD"));
    }
    T_ASSERT(wait_state(&c, NULL, 0, sid, 1, &fl));
    T_ASSERT(fl.new_printer && !fl.new_arr_printer);
    {
        char me[17];
        nas_hex64(me, me_s);
        T_EQ_STR(fl.by, me);
    }
    T_ASSERT(nh_until(&h, &h.ev[gnd].fd_kinds[10], 1)); /* the strip record reaches the facility */
    T_EQ_INT(fac_call(&c, "RequestBlankStrip", "EIDW", NULL), 2);
    T_ASSERT(wait_strip(&c, "BlankStrip", "", bid) != NULL);
    buf_reset(&a);
    mp_array(&a, 3);
    mp_str(&a, "EIDW");
    mp_str(&a, sid);
    put_pos(&a, "EIDW", "eidw-gc", 1, 0);
    T_EQ_INT(nc_invoke(&c, "MoveStripItem", &a, 1, 3000), 3);
    T_ASSERT(bhas(&c.done_value, "Succeeded"));
    T_ASSERT(wait_state(&c, "eidw-gc", 1, sid, 1, &fl));
    T_ASSERT(!fl.new_printer && fl.new_bay[0] == '\0');
    /* the blank strip above it */
    buf_reset(&a);
    mp_array(&a, 3);
    mp_str(&a, "EIDW");
    mp_str(&a, bid);
    put_pos(&a, "EIDW", "eidw-gc", 1, 0);
    T_EQ_INT(nc_invoke(&c, "MoveStripItem", &a, 1, 3000), 3);
    T_ASSERT(wait_state(&c, "eidw-gc", 1, bid, 1, NULL));
    buf_reset(&a);
    mp_array(&a, 2);
    mp_str(&a, "EIDW");
    mp_array(&a, 6);
    mp_str(&a, bid);
    mp_nil(&a);
    mp_bool(&a, 0);
    mp_str(&a, "BlankStrip");
    mp_bool(&a, 1);
    mp_array(&a, 1);
    mp_str(&a, "HELLO");
    T_EQ_INT(nc_invoke(&c, "UpdateStripItem", &a, 1, 3000), 2);
    {
        long long end = loop_now_ms() + 4000;
        int got = 0;
        while (!got && loop_now_ms() < end) {
            nc_call *k = nc_wait(&c, "ReceiveStripItems", 200);
            got = k != NULL && strip_find(k, "BlankStrip", "", bid, &offset) == 0 && offset == 1 &&
                  bhas(&k->args, "HELLO");
        }
        T_ASSERT(got);
    }
    buf_reset(&a);
    mp_array(&a, 2);
    mp_str(&a, "EIDW");
    mp_str(&a, bid);
    T_EQ_INT(nc_invoke(&c, "DeleteStripItem", &a, 1, 3000), 2);
    T_ASSERT(wait_state(&c, "eidw-gc", 1, bid, 0, NULL));
    buf_reset(&a);
    mp_array(&a, 2);
    mp_array(&a, 6);
    mp_str(&a, "");
    mp_nil(&a);
    mp_bool(&a, 0);
    mp_str(&a, "RedSeparator");
    mp_bool(&a, 0);
    mp_array(&a, 0);
    put_pos(&a, "EIDW", "eidw-cd", -1, 0);
    T_EQ_INT(nc_invoke(&c, "CreateStripItem", &a, 1, 3000), 2);
    {
        char rid[48];
        T_ASSERT(wait_strip(&c, "RedSeparator", "", rid) != NULL);
        T_ASSERT(wait_state(&c, "eidw-cd", 0, rid, 1, &fl));
        T_EQ_STR(fl.new_bay, "eidw-cd");
    }
    buf_reset(&a);
    mp_array(&a, 3);
    mp_str(&a, "EIDW");
    mp_str(&a, sid);
    put_pos(&a, "DUB", "dub-arr", 0, 0);
    T_EQ_INT(nc_invoke(&c, "MoveStripItem", &a, 1, 3000), 3);
    T_ASSERT(bhas(&c.done_value, "PushedToVacantFacility"));
    T_ASSERT(wait_state(&c, "eidw-gc", 1, sid, 0, NULL));
    buf_reset(&a);
    mp_array(&a, 3);
    mp_str(&a, "EIDW");
    mp_str(&a, "no-such");
    put_pos(&a, "EIDW", "eidw-gc", 0, 0);
    T_EQ_INT(nc_invoke(&c, "MoveStripItem", &a, 1, 3000), 1);
    T_EQ_INT(fac_call(&c, "RequestFlightStrip", "DUB", "EIN123"), 2); /* DUB has bays too */
    T_EQ_INT(fac_call(&c, "RequestFlightStrip", "EISN", "EIN123"), 1);

    T_CASE("nas tower: a strip another controller pushes prints here");
    buf_reset(&a); /* the server's printed strip goes first: one strip per aircraft */
    mp_array(&a, 2);
    mp_str(&a, "EIDW");
    mp_str(&a, autoid);
    T_EQ_INT(nc_invoke(&c, "DeleteStripItem", &a, 1, 3000), 2);
    nh_spin(&h, 300);
    nc_clear(&c);
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_ATC_DATA);
        m.u.atc_data.to.kind = V2_DEST_SESSION;
        m.u.atc_data.to.session = me_s;
        m.u.atc_data.op = V2_ATC_STRIP;
        m.u.atc_data.target = pilot_s;
        T_EQ_INT(v2c_send(h.raw[gnd], &m), 0);
    }
    T_ASSERT(wait_strip(&c, "DepartureStrip", "EIN123", sid) != NULL);
    T_ASSERT(wait_state(&c, NULL, 0, sid, 1, &fl));
    {
        v2_msg m; /* again: the facility has it, nothing more is printed */
        nc_call *k;
        char other[48];
        int extra = 0;
        v2_msg_init(&m, V2_MSG_ATC_DATA);
        m.u.atc_data.to.kind = V2_DEST_SESSION;
        m.u.atc_data.to.session = me_s;
        m.u.atc_data.op = V2_ATC_STRIP;
        m.u.atc_data.target = pilot_s;
        T_EQ_INT(v2c_send(h.raw[gnd], &m), 0);
        nh_spin(&h, SEC);
        nc_spin(&c, 100);
        while ((k = nc_wait(&c, "ReceiveStripItems", 10)) != NULL)
            extra += strip_find(k, "DepartureStrip", "EIN123", other, NULL) == 0 && strcmp(other, sid) != 0;
        T_EQ_INT(extra, 0);
    }
    T_EQ_INT(fac_call(&c, "RequestFullFlightStripsState", "EIDW", NULL), 2);
    T_ASSERT(wait_state(&c, NULL, 0, sid, 1, NULL));

    T_CASE("nas tower: a departure clearance, a TDLS dump and hold annotations in the plan");
    nc_clear(&c);
    sub_topic(&c, "FlightPlans", "EISN");
    T_ASSERT(wait_plan_tdls(&c, "EIN123", 0, 0, 0));
    buf_reset(&a);
    mp_str(&a, "EIN123");
    mp_array(&a, 9);
    mp_str(&a, "FL350 10 MIN AFT DP");
    mp_str(&a, "SUROX1A");
    mp_nil(&a);
    mp_nil(&a);
    mp_str(&a, "CLIMB VIA SID");
    mp_str(&a, "5000");
    mp_nil(&a);
    mp_nil(&a);
    mp_str(&a, "119.550");
    T_EQ_INT(nc_invoke(&c, "SendClearance", &a, 2, 3000), 2);
    T_EQ_INT(nc_invoke(&c, "SendClearance", &a, 2, 3000), 1);
    T_ASSERT(strstr(c.done_error, "A clearance was already sent.") != NULL);
    T_ASSERT(nh_until(&h, &h.ev[pilot].texts, 1));
    T_ASSERT(strncmp(h.ev[pilot].text, "PDC EIN123 CLRD TO LEMD OFF EIDW VIA SUROX1A", 44) == 0);
    T_ASSERT(wait_plan_tdls(&c, "EIN123", 0, 1, 0));
    buf_reset(&a);
    mp_str(&a, "EIN123");
    T_EQ_INT(nc_invoke(&c, "TdlsDump", &a, 1, 3000), 2);
    T_ASSERT(wait_plan_tdls(&c, "EIN123", 1, 1, 0));
    buf_reset(&a);
    mp_str(&a, "EIN123");
    mp_array(&a, 6);
    mp_str(&a, "DUBTS");
    mp_str(&a, "North");
    mp_str(&a, "Right");
    mp_int(&a, 10);
    mp_bool(&a, 1);
    mp_int(&a, 1230);
    T_EQ_INT(nc_invoke(&c, "SetHoldAnnotations", &a, 2, 3000), 2);
    T_ASSERT(wait_plan_tdls(&c, "EIN123", 1, 1, 1));
    buf_reset(&a);
    mp_str(&a, "EIN123");
    T_EQ_INT(nc_invoke(&c, "DeleteHoldAnnotations", &a, 1, 3000), 2);
    T_ASSERT(wait_plan_tdls(&c, "EIN123", 1, 1, 0));
    buf_reset(&a);
    mp_array(&a, 2);
    mp_f64(&a, 53.4275);
    mp_f64(&a, -6.10);
    T_EQ_INT(nc_invoke(&c, "GenerateFrd", &a, 1, 3000), 3);
    {
        char want[32];
        nas_frd_text(want, sizeof want, "DUB", 53.5065, -6.3041, 53.4275, -6.10,
                     nas_magvar(53.5065, -6.3041, nas_decimal_year((int64_t)time(NULL))));
        T_ASSERT(bhas(&c.done_value, want));
    }

    T_CASE("nas tower: surface tracks over the UDP side channel");
    {
        udp_sock u;
        udp_msg m;
        uint8_t out[128], in[1500];
        buf reg;
        int trk = 0;
        long long end = loop_now_ms() + 15000;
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
        while (!trk && loop_now_ms() < end) {
            loop_run_once(h.l, 0);
            nas_service(h.e);
            (void)sim_run(&h.sm, h.sm.now + 100000u, NULL, NULL);
            nas_service(h.e);
            m.buf = in;
            m.cap = sizeof in;
            m.len = 0;
            while (udp_recv_batch(&u, &m, 1) == 1) {
                if (m.len > 13 && in[0] == 0x92 && in[1] == 0x03 && in[4] == NAS_TOPIC_SAID_TRACKS)
                    trk = 1;
                m.len = 0;
            }
        }
        T_ASSERT(trk);
        buf_free(&reg);
        udp_close(&u);
    }

    T_CASE("nas tower: a track out of range coasts until terminated");
    nc_clear(&c);
    tw_fly(&h, pilot, 53.70, -6.256, 7400, 1, code); /* 16 nm north, on the ground */
    nh_spin(&h, 2 * SEC);
    T_ASSERT(wait_atrk(&c, 0, "EIN123", "CoastingVisible", NULL, &v));
    T_EQ_STR(v.coast, "001"); /* coasted: the lowest free three digits */
    T_EQ_INT(fac_call(&c, "TerminateAsdexTrack", "EIDW", tid), 2);
    {
        nc_call *k = nc_wait(&c, "DeleteAsdexTracks", 3000);
        T_ASSERT(k != NULL && bhas(&k->args, tid));
    }
    /* back in range: terminated, so only the target shows */
    tw_fly(&h, pilot, 53.4280, -6.2600, 7400, 1, code);
    nh_spin(&h, 2 * SEC);
    {
        nc_call *k = nc_wait(&c, "ReceiveAsdexTargets", 4000);
        T_ASSERT(k != NULL);
    }
    T_EQ_INT(fac_call(&c, "TagAsdexTarget", "EIDW", "EIN123"), 2); /* a tag starts it again */
    T_ASSERT(wait_atrk(&c, 0, "EIN123", "Associated", NULL, &v));

    T_CASE("nas tower: climbing out deletes the track at once");
    nc_clear(&c);
    tw_fly(&h, pilot, 53.4280, -6.2600, 91440, 0, code);
    nh_spin(&h, 2 * SEC);
    {
        nc_call *k = nc_wait(&c, "DeleteAsdexTracks", 4000);
        T_ASSERT(k != NULL && bhas(&k->args, tid));
    }

    T_CASE("nas tower: writes the server refuses are taken back");
    {
        v2srv_stats vs;
        int i, before = h.ev[gnd].fd_kinds[2], accepted;
        size_t dels = 0;
        char id[16];
        nc_clear(&c);
        for (i = 0; i < 130; i++) {
            snprintf(id, sizeof id, "fl-%d", i);
            buf_reset(&a);
            mp_str(&a, "EIDW");
            mp_array(&a, 7);
            mp_str(&a, id);
            mp_nil(&a);
            mp_str(&a, "Text");
            mp_array(&a, 2);
            mp_f64(&a, 53.42);
            mp_f64(&a, -6.27);
            mp_array(&a, 0);
            mp_nil(&a);
            mp_nil(&a);
            T_EQ_INT(nc_invoke(&c, "AddAsdexTempData", &a, 2, 3000), 2);
        }
        v2srv_get_stats(h.v, &vs);
        T_ASSERT(vs.writes_limited > 0);
        nh_spin(&h, 5 * SEC);
        nc_spin(&c, 200);
        accepted = h.ev[gnd].fd_kinds[2] - before;
        T_ASSERT(accepted < 130 && accepted >= 100);
        for (i = 0; (size_t)i < c.ncalls; i++)
            if (strcmp(c.calls[i].target, "DeleteAsdexTempDatas") == 0)
                dels++;
        T_EQ_INT(dels, 130 - accepted);
    }

    T_CASE("nas tower: changes need an active session");
    T_EQ_INT(nc_invoke(&c, "DeactivateSession", NULL, 0, 2000), 2);
    T_EQ_INT(fac_call(&c, "TagAsdexTarget", "EIDW", "EIN123"), 1);
    T_ASSERT(strstr(c.done_error, "NOT ALLOWED IN CURRENT STATE") != NULL);
    T_EQ_INT(fac_call(&c, "RequestBlankStrip", "EIDW", NULL), 1);
    buf_reset(&a);
    mp_str(&a, "EIN123");
    T_EQ_INT(nc_invoke(&c, "TdlsDump", &a, 1, 3000), 1);

    T_EQ_INT(nc_invoke(&c, "EndSession", NULL, 0, 2000), 2);
    nc_close(&c);
    buf_free(&a);
    buf_free(&resp);
    nh_free(&h);
}

/* ---- open positions: the record and what is computed from it ----------------------------- */

static void test_posrec(void)
{
    nas_posrec r, back;
    buf b;
    T_CASE("nas posrec: a record round-trips; a later version's extra fields are skipped");
    memset(&r, 0, sizeof r);
    r.active = 1;
    r.role = NAS_ROLE_CONTROLLER;
    r.rating = 5;
    r.alive_ms = 123456u;
    memcpy(r.callsign, "EIDW_APP", 9);
    memcpy(r.real_name, "Test Controller", 16);
    r.npos = 2;
    r.pos[0].primary = 1;
    r.pos[0].active = 1;
    r.pos[0].has_subset = 1;
    r.pos[0].subset = 1;
    memcpy(r.pos[0].facility, "DUB", 4);
    memcpy(r.pos[0].position, "dub-app", 8);
    memcpy(r.pos[0].type, "Tracon", 7);
    memcpy(r.pos[0].radar_facility, "DUB", 4);
    memcpy(r.pos[0].sector, "A", 2);
    memcpy(r.pos[0].callsign, "EIDW_APP", 9);
    r.pos[0].freq_hz = 121100000u;
    r.pos[1] = r.pos[0];
    r.pos[1].primary = 0;
    r.pos[1].active = 0;
    memcpy(r.pos[1].position, "dub-dir", 8);
    memcpy(r.pos[1].sector, "D", 2);
    r.pos[1].ntrk = 2;
    r.pos[1].trk[0] = 0x0001aaaabbbbccccull;
    r.pos[1].trk[1] = 7;
    r.nshows = 2;
    memcpy(r.shows[0], "EIDW", 5);
    memcpy(r.shows[1], "DUB", 4);
    buf_init(&b, 8192);
    nas_put_posrec(&b, &r);
    T_ASSERT(b.len < 6144u);
    T_EQ_INT(nas_read_posrec(slice_make(b.p, b.len), &back), 0);
    T_EQ_INT(back.nshows, 2);
    T_ASSERT(nas_posrec_shows(&back, "EIDW") && nas_posrec_shows(&back, "DUB") && !nas_posrec_shows(&back, "EIDX"));
    T_EQ_STR(back.callsign, "EIDW_APP");
    T_EQ_INT(back.npos, 2);
    T_EQ_INT(back.pos[0].subset, 1);
    T_EQ_STR(back.pos[1].sector, "D");
    T_EQ_INT(back.pos[1].ntrk, 2);
    T_ASSERT(back.pos[1].trk[0] == 0x0001aaaabbbbccccull);
    T_EQ_INT(back.pos[0].freq_hz, 121100000);
    T_EQ_INT(back.alive_ms, 123456);
    T_ASSERT(nas_posrec_works(&back, "dub-app"));
    T_ASSERT(!nas_posrec_works(&back, "dub-dir")); /* not active */
    back.pos[1].active = 1;
    T_ASSERT(nas_posrec_works(&back, "dub-dir"));
    T_EQ_STR(nas_posrec_owner_pos(&back, 7)->position, "dub-dir");
    T_EQ_STR(nas_posrec_owner_pos(&back, 8)->position, "dub-app");
    {
        /* a later version: an extra record field and an extra position field */
        buf c;
        mp_reader m;
        size_t i;
        buf_init(&c, 8192);
        mp_array(&c, 10);
        mp_reader_init(&m, b.p, b.len);
        {
            uint32_t n;
            T_EQ_INT(mp_read_array(&m, &n), 0);
            buf_put(&c, b.p + m.off, b.len - m.off);
        }
        mp_str(&c, "later");
        T_EQ_INT(nas_read_posrec(slice_make(c.p, c.len), &back), 0);
        T_EQ_STR(back.real_name, "Test Controller");
        /* a role this version does not know controls nothing */
        for (i = 0; i < c.len; i++)
            if ((unsigned char)c.p[i] == 0x00 && (unsigned char)c.p[i + 1u] == 0x05) /* role 0, rating 5 */
                break;
        T_ASSERT(i < c.len);
        if (i < c.len) {
            c.p[i] = 0x09;
            T_EQ_INT(nas_read_posrec(slice_make(c.p, c.len), &back), 0);
            T_EQ_INT(back.role, NAS_ROLE_OBSERVER);
        }
        buf_free(&c);
    }
    r.role = NAS_ROLE_OBSERVER;
    buf_reset(&b);
    nas_put_posrec(&b, &r);
    T_EQ_INT(nas_read_posrec(slice_make(b.p, b.len), &back), 0);
    T_EQ_INT(back.role, NAS_ROLE_OBSERVER);
    T_EQ_INT(nas_read_posrec(slice_make(b.p, b.len - 1u), &back), -1);
    T_EQ_INT(nas_read_posrec(slice_cstr("\x93\x01\x02\x03"), &back), -1);
    r.pos[0].primary = 0; /* the first position must be the primary */
    buf_reset(&b);
    nas_put_posrec(&b, &r);
    T_EQ_INT(nas_read_posrec(slice_make(b.p, b.len), &back), -1);
    buf_free(&b);
    T_EQ_STR(nas_role_name(NAS_ROLE_STUDENT), "Student");
    T_EQ_INT(nas_role_of("Instructor"), NAS_ROLE_INSTRUCTOR);
    T_EQ_INT(nas_role_of("Observer"), NAS_ROLE_OBSERVER);

    T_CASE("nas posrec: handoff strings for STARS TCPs and ERAM sectors");
    {
        static const struct {
            int stars, eram;
            const char *facility, *nas_id;
            int subset;
            const char *sector;
            int active;
        } P[] = {
            {1, 0, "DUB", NULL, 1, "A", 1},
            {1, 0, "DUB", NULL, 1, "D", 1},
            {1, 0, "SNN", NULL, 2, "S", 1},
            {0, 1, "EISN", "S", 0, "01", 1},
            {0, 1, "EGGX", "G", 0, "20", 1},
            {0, 1, "EGGX", "G", 0, "21", 0},
        };
        static const struct {
            size_t i;
            const char *want; /* the strings, space-separated */
        } W[] = {
            {0, "1A A D1A DUB1A `31A `3A"},
            {2, "2S S N2S N SHA2S SHA"},
            {3, "S01 01 S"},
            {4, "G20 20 G"},
        };
        nas_hs_pos hp[6];
        nas_hs_stars ids[3];
        size_t i;
        memset(hp, 0, sizeof hp);
        for (i = 0; i < 6; i++) {
            hp[i].stars = P[i].stars;
            hp[i].eram = P[i].eram;
            hp[i].facility = P[i].facility;
            hp[i].nas_id = P[i].nas_id;
            hp[i].subset = P[i].subset;
            hp[i].sector = P[i].sector;
            hp[i].active = P[i].active;
        }
        ids[0].facility = "DUB";
        ids[0].stars_id = "DUB";
        ids[0].single = 'D';
        ids[0].number = 3;
        ids[1].facility = "SNN";
        ids[1].stars_id = "SHA";
        ids[1].single = 'N';
        ids[1].number = -1;
        ids[2].facility = "XXX";
        ids[2].stars_id = "";
        ids[2].single = 0;
        ids[2].number = -1;
        for (i = 0; i < sizeof W / sizeof W[0]; i++) {
            char out[NAS_HS_MAX][24], got[200];
            size_t n = nas_handoff_strings(hp, 6, W[i].i, ids, 3, out), k;
            size_t at = 0;
            got[0] = '\0';
            for (k = 0; k < n; k++)
                at += (size_t)snprintf(got + at, sizeof got - at, "%s%s", k ? " " : "", out[k]);
            T_EQ_STR(got, W[i].want);
        }
    }

    T_CASE("nas posrec: alternative callsigns");
    {
        char out[32];
        T_EQ_INT(nas_callsign_alt("BOS_CTR", 1, out, sizeof out), 0);
        T_EQ_STR(out, "BOS_1_CTR");
        T_EQ_INT(nas_callsign_alt("EIDW_F_APP", 2, out, sizeof out), 0);
        T_EQ_STR(out, "EIDW_F_2_APP");
        T_EQ_INT(nas_callsign_alt("BOS", 3, out, sizeof out), 0);
        T_EQ_STR(out, "BOS_3");
        T_EQ_INT(nas_callsign_alt("BOS_CTR", 0, out, sizeof out), -1);
        T_EQ_INT(nas_callsign_alt("ABCDEFGHIJ_CTR", 1, out, sizeof out), -1); /* longer than a callsign */
    }
}

/* ---- several engines against one server, beside plaintext and v2 controllers ------------- */

/* Everything here runs on real loopback sockets: the FSD server, the v2
 * server on it, the engines' hubs and v2 sessions, a plaintext controller
 * and plain v2 clients. Waits are for conditions, up to NX_WAIT_MS. */
#define NX_ENG 5
#define NX_RAW 28
#define NX_WAIT_MS 15000

static int nx_coord_ms; /* coordination timing for engines made now (0: the defaults) */
static const char *nx_cache; /* engines made now copy the server's facility data here (NULL: x->dir) */
static int nx_eram_ms;  /* ERAM timing for engines made now: route lines last this long, coasting
                         * tracks twice as long, conflict alert passes a fifth of it (0: the defaults) */
static int nx_asdex_ms; /* surface timing for engines made now: coasted tracks last this long,
                         * suspended ones and arrival alert inhibits twice as long (0: the defaults) */

typedef struct {
    env e;
    v2srv *v;
    store *db;
    char dir[512];
    nas *eng[NX_ENG];
    nc hub[NX_ENG];
    int hub_on[NX_ENG];
    int neng;
    v2c *ev2c[2 * NX_ENG];
    v2c *raw[NX_RAW];
    rev ev[NX_RAW];
    int nraw;
    v2_motion own[NX_RAW]; /* what a raw client's simulator keeps sending */
    int has_own[NX_RAW];
    long long own_at[NX_RAW];
    int frozen[NX_ENG]; /* an engine that stopped dead: nothing of it runs */
} nx;

/* Match the accounts accepted by n_auth: the plans table references users. */
static v2srv *nx_server(nx *x, v2srv_config *vc)
{
    x->db = nh_store();
    vc->db = x->db;
    return v2srv_start(vc, x->e.l, x->e.w, x->e.srv);
}

static void nx_stop(nx *x)
{
    v2srv_stop(x->v);
    env_stop(&x->e);
    store_close(x->db);
}

static int nx_frozen_v2c(const nx *x, const v2c *c)
{
    int i;
    for (i = 0; i < x->neng; i++)
        if (x->frozen[i] && nas_v2c(x->eng[i]) == c)
            return 1;
    return 0;
}

/* A raw client's own state, sent again every second like a simulator's
 * frames (a silent aircraft goes stale). */
static void nx_own(nx *x, int i, const v2_motion *m)
{
    x->own[i] = *m;
    x->has_own[i] = 1;
    x->own_at[i] = loop_now_ms();
    (void)v2c_set_own(x->raw[i], m, tp_driver_now());
}

static void nx_created(void *ud, v2c *c)
{
    nx *x = ud;
    size_t i;
    T_EQ_INT(v2c_attach(c, x->e.l), 0);
    for (i = 0; i < 2 * NX_ENG; i++)
        if (x->ev2c[i] == NULL) {
            x->ev2c[i] = c;
            return;
        }
    T_ASSERT(0);
}

static void nx_freeing(void *ud, v2c *c)
{
    nx *x = ud;
    size_t i;
    for (i = 0; i < 2 * NX_ENG; i++)
        if (x->ev2c[i] == c)
            x->ev2c[i] = NULL;
}

static void nx_pump(void *ud, int ms)
{
    nx *x = ud;
    int i, wait = ms < 2 ? ms : 2;
    wait = v2srv_timeout_ms(x->v, wait);
    for (i = 0; i < x->nraw; i++)
        wait = v2c_timeout_ms(x->raw[i], wait);
    for (i = 0; i < 2 * NX_ENG; i++)
        if (x->ev2c[i] != NULL && !nx_frozen_v2c(x, x->ev2c[i]))
            wait = v2c_timeout_ms(x->ev2c[i], wait);
    loop_run_once(x->e.l, wait);
    for (i = 0; i < x->nraw; i++)
        if (x->has_own[i] && loop_now_ms() - x->own_at[i] >= 1000) {
            x->own_at[i] = loop_now_ms();
            (void)v2c_set_own(x->raw[i], &x->own[i], tp_driver_now());
        }
    fsd_server_flush(x->e.srv);
    v2srv_service(x->v);
    for (i = 0; i < x->nraw; i++)
        v2c_service(x->raw[i]);
    for (i = 0; i < x->neng; i++)
        if (!x->frozen[i])
            nas_service(x->eng[i]);
    for (i = 0; i < 2 * NX_ENG; i++)
        if (x->ev2c[i] != NULL && !nx_frozen_v2c(x, x->ev2c[i]))
            v2c_service(x->ev2c[i]);
    for (i = 0; i < x->neng; i++)
        if (!x->frozen[i])
            (void)nas_poll(x->eng[i], tp_driver_now());
    for (i = 0; i < 2 * NX_ENG; i++)
        if (x->ev2c[i] != NULL && !nx_frozen_v2c(x, x->ev2c[i]))
            v2c_service(x->ev2c[i]);
    fsd_server_flush(x->e.srv);
    for (i = 0; i < x->neng; i++)
        if (x->hub_on[i] && !x->frozen[i])
            nc_read(&x->hub[i]);
}

static int nx_until(nx *x, const int *v, int want)
{
    long long end = loop_now_ms() + NX_WAIT_MS;
    while (*v < want && loop_now_ms() < end)
        nx_pump(x, 2);
    return *v >= want;
}

static void nx_spin(nx *x, int ms)
{
    long long end = loop_now_ms() + ms;
    while (loop_now_ms() < end)
        nx_pump(x, 2);
}

/* A line on the plaintext client starting with prefix (consumed with
 * everything before it), while everything keeps running. 0 found. */
static int nx_take(tclient *c, const char *prefix, char *out, size_t cap)
{
    size_t start = 0, i, plen = strlen(prefix);
    tc_drain(c);
    for (i = 0; i + 1 < c->n; i++) {
        if (c->in[i] != '\r' || c->in[i + 1] != '\n')
            continue;
        if (i - start >= plen && memcmp(c->in + start, prefix, plen) == 0) {
            size_t len = i - start, k = len < cap - 1u ? len : cap - 1u;
            memcpy(out, c->in + start, k);
            out[k] = '\0';
            memmove(c->in, c->in + i + 2, c->n - (i + 2));
            c->n -= i + 2;
            return 0;
        }
        start = i + 2;
    }
    return -1;
}

static int nx_expect(nx *x, tclient *c, const char *prefix)
{
    char line[1024];
    long long end = loop_now_ms() + NX_WAIT_MS;
    while (loop_now_ms() < end) {
        if (nx_take(c, prefix, line, sizeof line) == 0)
            return 1;
        nx_pump(x, 2);
    }
    return nx_take(c, prefix, line, sizeof line) == 0;
}

/* A line starting with prefix that has text in it. */
static int nx_line(nx *x, tclient *c, const char *prefix, const char *text)
{
    char line[1024];
    long long end = loop_now_ms() + NX_WAIT_MS;
    while (loop_now_ms() < end) {
        if (nx_take(c, prefix, line, sizeof line) == 0) {
            if (strstr(line, text) != NULL)
                return 1;
            continue;
        }
        nx_pump(x, 2);
    }
    return 0;
}

/* Has the plaintext client received text anywhere (consumed or not)? */
static int nx_saw(tclient *c, const char *text)
{
    size_t n = strlen(text), i;
    tc_drain(c);
    for (i = 0; i + n <= c->n; i++)
        if (memcmp(c->in + i, text, n) == 0)
            return 1;
    return 0;
}

static int nx_raw(nx *x, uint8_t role, uint32_t cid, const char *label, uint64_t caps)
{
    v2c_config cc;
    int i = x->nraw++;
    v2c_config_defaults(&cc);
    T_EQ_INT(v2c_config_link(&cc, v2srv_join_link(x->v)), 0);
    cc.role = role;
    cc.cid = cid;
    cc.secret = "pw";
    cc.label = label;
    cc.real_name = "Test Person";
    cc.rating = role == V2_ROLE_PILOT ? 1 : 5;
    cc.caps = caps;
    cc.on_event = raw_event;
    cc.ud = &x->ev[i];
    x->raw[i] = v2c_new(&cc, tp_driver_now());
    T_ASSERT(x->raw[i] != NULL);
    T_EQ_INT(v2c_attach(x->raw[i], x->e.l), 0);
    T_EQ_INT(v2c_start(x->raw[i], tp_driver_now()), 0);
    return i;
}

static void nx_fly(nx *x, int i, double lat, double lon)
{
    v2_motion m;
    memset(&m, 0, sizeof m);
    m.kind = V2_MODEL_FULL;
    m.lat = deg_lat(lat);
    m.lon = deg_lon(lon);
    m.alt = 152400; /* 5,000 ft */
    m.disc.xpdr_code = 02000;
    m.disc.xpdr_mode = V2_XPDR_MODE_C;
    nx_own(x, i, &m);
}

static const char EGGX_DOC[] =
    "{\"id\":\"EGGX\",\"lastUpdatedAt\":\"2026-12-16T00:00:00Z\",\"facility\":{\"id\":\"EGGX\",\"type\":\"Artcc\","
    "\"name\":\"Oceanic Test Centre\",\"eramConfiguration\":{\"nasId\":\"G\",\"sectors\":[],\"internalAirports\":[],"
    "\"beaconCodeBanks\":[],\"neighboringStarsConfigurations\":[{\"id\":\"eggx-ns1\",\"facilityId\":\"DUB\","
    "\"starsId\":\"DUB\",\"singleCharacterStarsId\":\"D\",\"fieldELetter\":null,\"fieldEFormat\":\"OneLetterAndSubset\"}],"
    "\"referenceFixes\":[],\"coordinationFixes\":[],\"conflictAlertFloor\":3000,\"airportSingleChars\":[],"
    "\"asrSites\":[],\"geoMaps\":[]},"
    "\"positions\":[{\"id\":\"eggx-ctr\",\"name\":\"Oceanic Centre\",\"starred\":true,\"radioName\":\"Oceanic Control\","
    "\"callsign\":\"EGGX_CTR\",\"frequency\":127650000,\"eramConfiguration\":{\"sectorId\":\"20\"},"
    "\"transceiverIds\":[]}],\"neighboringFacilityIds\":[\"EISN\"],\"nonNasFacilityIds\":[],\"childFacilities\":[]},"
    "\"visibilityCenters\":[{\"lat\":45.0,\"lon\":-40.0}],\"aliasesLastUpdatedAt\":\"2026-12-16T00:00:00Z\","
    "\"videoMaps\":[],\"transceivers\":[],\"restrictions\":[],\"airportGroups\":[],\"autoAtcRules\":[],"
    "\"commonUrls\":[],\"airspaceConfigurations\":[]}";

static int write_file(const char *path, const char *p, size_t n)
{
    FILE *f = fopen(path, "wb");
    int ok;
    if (f == NULL)
        return -1;
    ok = fwrite(p, 1, n, f) == n;
    return fclose(f) == 0 && ok ? 0 : -1;
}

/* Facility data with two ARTCCs far apart: the demo's EISN (naming EGGX
 * a neighbour) and an oceanic EGGX naming EISN. */
static int nx_data(nx *x)
{
    static const char *const vars[] = {"TMPDIR", "TEMP", "TMP"};
    const char *base = "/tmp";
    char path[600];
    buf b;
    const char *at;
    size_t i;
    int rc = 0;
    for (i = 0; i < 3; i++)
        if (getenv(vars[i]) != NULL && getenv(vars[i])[0]) {
            base = getenv(vars[i]);
            break;
        }
    snprintf(x->dir, sizeof x->dir, "%s/ofsd-nas-%lld", base, loop_now_ms());
    snprintf(path, sizeof path, "%s/ARTCCs", x->dir);
    if (fs_mkdir(x->dir) != 0 || fs_mkdir(path) != 0)
        return -1;
    buf_init(&b, 1u << 20);
    nas_demo_artcc(&b);
    buf_putc(&b, '\0');
    at = strstr(b.p, "\"neighboringFacilityIds\":[\"EGPX\"]");
    if (at == NULL) {
        buf_free(&b);
        return -1;
    }
    {
        buf o;
        size_t head = (size_t)(at - b.p);
        buf_init(&o, 1u << 20);
        buf_put(&o, b.p, head);
        buf_puts(&o, "\"neighboringFacilityIds\":[\"EGPX\",\"EGGX\"]");
        buf_puts(&o, at + strlen("\"neighboringFacilityIds\":[\"EGPX\"]"));
        snprintf(path, sizeof path, "%s/ARTCCs/EISN.json", x->dir);
        rc |= write_file(path, o.p, o.len);
        buf_free(&o);
    }
    buf_free(&b);
    snprintf(path, sizeof path, "%s/ARTCCs/EGGX.json", x->dir);
    rc |= write_file(path, EGGX_DOC, sizeof EGGX_DOC - 1u);
    return rc;
}

static void nx_data_free(nx *x)
{
    char path[600];
    snprintf(path, sizeof path, "%s/NavData.dat", x->dir);
    (void)remove(path);
    snprintf(path, sizeof path, "%s/ARTCCs/EISN.json", x->dir);
    (void)remove(path);
    snprintf(path, sizeof path, "%s/ARTCCs/EGGX.json", x->dir);
    (void)remove(path);
    snprintf(path, sizeof path, "%s/ARTCCs", x->dir);
    (void)remove(path);
    (void)remove(x->dir);
}

/* The demo NavData.dat in the data directory too (a server's facility
 * data needs one). */
static int nx_navdata(nx *x)
{
    char path[600];
    buf b;
    int rc;
    buf_init(&b, 64u << 20);
    nas_demo_navdata(&b);
    snprintf(path, sizeof path, "%s/NavData.dat", x->dir);
    rc = b.err ? -1 : write_file(path, b.p, b.len);
    buf_free(&b);
    return rc;
}

/* An engine with the hub signed in as cid. Its index. */
static int nx_engine(nx *x, int cid)
{
    nas_config cfg;
    v2c_config link;
    char err[200], body[96], token[64];
    buf resp;
    int i = x->neng;
    nc *c = &x->hub[i];
    v2c_config_defaults(&link);
    T_EQ_INT(v2c_config_link(&link, v2srv_join_link(x->v)), 0);
    nas_config_defaults(&cfg);
    cfg.servers[0] = link.servers[0];
    cfg.nservers = 1;
    cfg.v2c_created = nx_created;
    cfg.v2c_freeing = nx_freeing;
    cfg.ud = x;
    if (nx_cache != NULL) {
        cfg.cache_dir = nx_cache; /* the server's facility data */
        cfg.sync_ms = 1000;       /* and its changes, soon */
    } else {
        cfg.data_dir = x->dir;
        cfg.artccs = "EISN,EGGX";
    }
    cfg.hub_timeout_ms = 600000; /* the test client sends no pings */
    cfg.coord_ack_ms = nx_coord_ms;
    cfg.coord_warn_ms = nx_coord_ms / 2;
    cfg.coord_recall_ms = nx_coord_ms / 3;
    cfg.eram_route_ms = nx_eram_ms;
    cfg.asdex_suspend_ms = 2 * nx_asdex_ms;
    cfg.asdex_inhibit_ms = 2 * nx_asdex_ms;
    x->eng[i] = nas_new(&cfg, x->e.l, err, sizeof err);
    T_ASSERT(x->eng[i] != NULL);
    if (x->eng[i] == NULL)
        return -1;
    x->neng++;
    if (nx_cache != NULL) {
        long long end = loop_now_ms() + NX_WAIT_MS;
        while (!nas_data_ready(x->eng[i]) && loop_now_ms() < end)
            nx_pump(x, 2);
        T_ASSERT(nas_data_ready(x->eng[i]));
    }
    memset(c, 0, sizeof *c);
    c->pump = nx_pump;
    c->pump_ud = x;
    c->port = nas_http_port(x->eng[i]);
    buf_init(&resp, 1u << 20);
    snprintf(body, sizeof body, "{\"cid\":\"%d\",\"password\":\"pw\"}", cid);
    T_EQ_INT(nc_http(c, "POST", "/api/fsd-jwt", "", body, &resp), 0);
    {
        json_tok t[16];
        const char *b = body_of(&resp);
        int k = json_parse(slice_cstr(b), t, 16), ti = k > 0 ? json_get(t, 0, "token") : -1;
        T_ASSERT(ti >= 0 && json_string(&t[ti], token, sizeof token) == 0);
    }
    buf_free(&resp);
    T_EQ_INT(nc_connect(c, "/hubs/client", token), 0);
    x->hub_on[i] = 1;
    T_EQ_INT(nc_invoke(c, "GetServerConfiguration", NULL, 0, 3000), 3);
    return i;
}

/* StartSession: 3 on success (the result), 1 refused. */
static int nx_start(nx *x, int i, const char *artcc, const char *fac, const char *pos, const char *role,
                    const char *rating)
{
    buf a;
    int rc;
    buf_init(&a, 4096);
    mp_array(&a, 12);
    mp_str(&a, artcc);
    mp_str(&a, fac);
    mp_str(&a, pos);
    mp_str(&a, role);
    mp_str(&a, rating);
    mp_str(&a, "CRC");
    mp_str(&a, "2.18.3");
    mp_str(&a, "Test Controller");
    mp_str(&a, "information only");
    mp_str(&a, "Unknown");
    mp_nil(&a);
    mp_bool(&a, 0);
    rc = nc_invoke(&x->hub[i], "StartSession", &a, 1, NX_WAIT_MS);
    buf_free(&a);
    return rc;
}

static void nx_activate(nx *x, int i, uint32_t hz)
{
    buf a;
    buf_init(&a, 256);
    T_EQ_INT(nc_invoke(&x->hub[i], "ActivateSession", NULL, 0, 3000), 2);
    mp_array(&a, 1);
    mp_int(&a, hz);
    mp_array(&a, 1);
    mp_int(&a, hz);
    T_EQ_INT(nc_invoke(&x->hub[i], "SetFrequencies", &a, 2, 3000), 2);
    buf_free(&a);
}

static void nx_sub(nx *x, int i, const char *category, const char *facility)
{
    buf a;
    buf_init(&a, 256);
    topic(&a, category, facility);
    T_EQ_INT(nc_invoke(&x->hub[i], "Subscribe", &a, 1, 3000), 2);
    buf_free(&a);
}

/* Wait until calls of target (those not yet taken, then new ones) have
 * held every needle (a NULL ends them) between them. */
static int nx_call_has(nx *x, int i, const char *target, ...)
{
    long long end = loop_now_ms() + NX_WAIT_MS;
    const char *need[16];
    int seen[16], n = 0, k, left;
    va_list ap;
    va_start(ap, target);
    while (n < 16 && (need[n] = va_arg(ap, const char *)) != NULL)
        n++;
    va_end(ap);
    memset(seen, 0, sizeof seen);
    left = n;
    while (left > 0 && loop_now_ms() < end) {
        nc_call *c = nc_wait(&x->hub[i], target, 200);
        if (c == NULL && x->hub[i].closed)
            return 0;
        if (c == NULL)
            continue;
        if (getenv("NX_DEBUG")) {
            size_t z;
            fprintf(stderr, "[%d %s] ", i, target);
            for (z = 0; z < c->args.len; z++)
                fputc(c->args.p[z] >= 32 && c->args.p[z] < 127 ? c->args.p[z] : '.', stderr);
            fputc('\n', stderr);
        }
        for (k = 0; k < n; k++)
            if (!seen[k] && bhas(&c->args, need[k])) {
                seen[k] = 1;
                left--;
            }
    }
    return left == 0;
}

/* A position change (ChangeActiveStarsPosition): 2 done, 1 refused. */
static int nx_pos_change(nx *x, int i, const char *fac, const char *from, const char *to)
{
    buf a;
    int rc;
    buf_init(&a, 256);
    mp_array(&a, 3);
    mp_str(&a, fac);
    mp_str(&a, from);
    mp_str(&a, to);
    rc = nc_invoke(&x->hub[i], "ChangeActiveStarsPosition", &a, 1, 3000);
    buf_free(&a);
    return rc;
}

static int nx_secondary(nx *x, int i, const char *method, const char *fac, const char *pos)
{
    buf a;
    int rc;
    buf_init(&a, 256);
    mp_array(&a, 2);
    mp_str(&a, fac);
    mp_str(&a, pos);
    rc = nc_invoke(&x->hub[i], method, &a, 1, 3000);
    buf_free(&a);
    return rc;
}

/* A STARS command from a display of DUB, subset 1, sector. */
static int nx_stars(nx *x, int i, const char *sector, const char *type, const char *text, const char *track,
                    char *err, size_t cap)
{
    buf a;
    int rc;
    nc *c = &x->hub[i];
    nc_clear(c);
    buf_init(&a, 1024);
    mp_array(&a, 6);
    mp_array(&a, 3);
    mp_str(&a, "DUB");
    mp_int(&a, 1);
    mp_str(&a, sector);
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

/* A click: a track id, or a place (track NULL). */
typedef struct {
    const char *track;
    double lat, lon;
} nx_click;

static void nx_put_click(buf *a, const nx_click *k)
{
    if (k == NULL) {
        mp_nil(a);
        return;
    }
    mp_array(a, 2);
    if (k->track) {
        mp_str(a, k->track);
        mp_nil(a);
    } else {
        mp_nil(a);
        mp_array(a, 2);
        mp_f64(a, k->lat);
        mp_f64(a, k->lon);
    }
}

/* F3 on cs once its assigned code has reached the engine (the
 * track must be associated): err as nx_stars leaves it. */
static int nx_init_cs(nx *x, int i, const char *sector, const char *cs, char *err, size_t cap)
{
    long long end = loop_now_ms() + NX_WAIT_MS;
    int rc;
    do {
        rc = nx_stars(x, i, sector, "InitiateControl", cs, NULL, err, cap);
        if (rc != 0 || (strcmp(err, "ILL TRK") != 0 && strcmp(err, "NO FLIGHT") != 0))
            return rc;
        nx_spin(x, 100);
    } while (loop_now_ms() < end);
    return rc;
}

static int nx_init(nx *x, int i, const char *sector, char *err, size_t cap)
{
    return nx_init_cs(x, i, sector, "EIN123", err, cap);
}

/* A STARS command with any clicks. */
static int nx_stars_at(nx *x, int i, const char *sector, const char *type, const char *text, const nx_click *k1,
                       const nx_click *k2, char *err, size_t cap)
{
    buf a;
    int rc;
    nc *c = &x->hub[i];
    nc_clear(c);
    buf_init(&a, 1024);
    mp_array(&a, 6);
    mp_array(&a, 3);
    mp_str(&a, "DUB");
    mp_int(&a, 1);
    mp_str(&a, sector);
    mp_str(&a, type);
    mp_str(&a, text);
    nx_put_click(&a, k1);
    nx_put_click(&a, k2);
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

/* A track pushed to engine i's client by its aircraft id. */
static int nx_track_aid(nx *x, int i, const char *aid, tview_ok ok, const void *arg, tview *out)
{
    long long end = loop_now_ms() + NX_WAIT_MS;
    (void)x;
    while (loop_now_ms() < end) {
        nc_call *k = nc_wait(&x->hub[i], "ReceiveStarsTracks", 200);
        mp_reader r;
        uint32_t n, m, j;
        if (k == NULL)
            continue;
        mp_reader_init(&r, k->args.p, k->args.len);
        if (mp_read_array(&r, &n) != 0 || n != 2 || mp_skip(&r) != 0 || mp_read_array(&r, &m) != 0)
            continue;
        for (j = 0; j < m; j++) {
            if (rd_track(&r, out) != 0)
                break;
            if (strcmp(out->aid, aid) == 0 && ok(out, arg))
                return 1;
        }
    }
    return 0;
}

/* A coordination list pushed with an entry for aid in this state. */
static int nx_coord(nx *x, int i, const char *aid, const char *status)
{
    long long end = loop_now_ms() + NX_WAIT_MS;
    (void)x;
    while (loop_now_ms() < end) {
        nc_call *k = nc_wait(&x->hub[i], "ReceiveStarsCoordinationLists", 200);
        if (k != NULL && bhas(&k->args, aid) && bhas(&k->args, status))
            return 1;
    }
    return 0;
}

static int nx_track_owner(nx *x, int i, const char *tid, const char *owner, const char *sector)
{
    long long end = loop_now_ms() + NX_WAIT_MS;
    tview v;
    (void)x;
    while (loop_now_ms() < end)
        if (wait_track(&x->hub[i], tid, tv_owner, owner, &v) && (sector == NULL || strcmp(v.owner_sector, sector) == 0))
            return 1;
    return 0;
}

static int nx_etrack_owner(nx *x, int i, const char *aid, const char *owner)
{
    long long end = loop_now_ms() + NX_WAIT_MS;
    etview v;
    (void)x;
    while (loop_now_ms() < end)
        if (wait_etrack(&x->hub[i], aid, et_owner, owner, &v))
            return 1;
    return 0;
}

static int raw_owner_is(nx *x, int i, uint64_t want)
{
    long long end = loop_now_ms() + NX_WAIT_MS;
    while (x->ev[i].trk_owner != want && loop_now_ms() < end)
        nx_pump(x, 2);
    return x->ev[i].trk_owner == want;
}

static void put_plan(buf *a, const char *aid, const char *route)
{
    mp_array(a, 17);
    mp_str(a, aid);
    mp_nil(a);
    mp_str(a, "B738/L");
    mp_int(a, 440);
    mp_str(a, "FL350");
    mp_str(a, "EIDW");
    mp_str(a, "LEMD");
    mp_str(a, "LEBL");
    mp_str(a, route);
    mp_str(a, "/V/");
    mp_int(a, 1300);
    mp_int(a, 0);
    mp_int(a, 2);
    mp_int(a, 30);
    mp_int(a, 4);
    mp_int(a, 0);
    mp_str(a, "L");
}

static void test_shared(void)
{
    nx x;
    fsd_config fc;
    v2srv_config vc;
    noise_keypair key;
    uint8_t priv[32];
    tclient fsd;
    buf a;
    char tid[17], err[64];
    int A, B, C, D, E, pilot, v2atc, ryr;
    uint64_t pilot_s, a_s, b_s, c_s;
    memset(&x, 0, sizeof x);
    buf_init(&a, 1u << 16);

    T_CASE("nas shared: two ARTCCs' engines, a plaintext controller and a plain v2 controller on one network");
    T_EQ_INT(nx_data(&x), 0);
    T_EQ_INT(nx_navdata(&x), 0);
    env_config(&fc);
    fc.auth = n_auth;
    T_EQ_INT(env_start_cfg(&x.e, &fc), 0);
    memset(priv, 5, sizeof priv);
    noise_keypair_from_private(&key, priv);
    v2srv_config_defaults(&vc);
    vc.listen = "127.0.0.1:0";
    vc.facility_dir = x.dir; /* the server gives a position's tracks to a co-worker */
    vc.key = key;
    vc.auth = n_auth;
    vc.build_threads = 1;
    x.v = nx_server(&x, &vc);
    T_ASSERT(x.v != NULL);
    if (x.v == NULL) {
        nx_stop(&x);
        nx_data_free(&x);
        buf_free(&a);
        return;
    }
    login_atc(&x.e, &fsd, "EIDW_DEL", 1009, 5);
    pump(&x.e, 5);
    tc_send(&x.e, &fsd, "%EIDW_DEL:21900:2:50:5:53.42130:-6.27010:0");
    pilot = nx_raw(&x, V2_ROLE_PILOT, 1003, "EIN123", 0);
    v2atc = nx_raw(&x, V2_ROLE_ATC, 1004, "EIDW_X_DEL", V2_CAP_ATC_TRACKS);
    T_ASSERT(nx_until(&x, &x.ev[pilot].online, 1));
    T_ASSERT(nx_until(&x, &x.ev[v2atc].online, 1));
    {
        v2_msg m;
        v2_motion mo;
        v2_msg_init(&m, V2_MSG_ATC_CONFIG);
        m.u.atc_config.facility = 2;
        m.u.atc_config.range_nm = 50;
        m.u.atc_config.nfreq = 1;
        m.u.atc_config.freq_khz[0] = 121875;
        T_EQ_INT(v2c_send(x.raw[v2atc], &m), 0);
        memset(&mo, 0, sizeof mo);
        mo.kind = V2_MODEL_STATIC;
        mo.lat = deg_lat(53.4213);
        mo.lon = deg_lon(-6.2701);
        nx_own(&x, v2atc, &mo);
    }
    nx_fly(&x, pilot, 53.4800, -6.1500);
    tc_send(&x.e, &fsd, "$CQEIDW_DEL:@94835:BC:EIN123:2000"); /* its assigned code: the track is associated */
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
        m.u.fp.plan.remarks = slice_cstr("/V/");
        m.u.fp.plan.route = slice_cstr("SUROX UL975 LAPEN DCT");
        T_EQ_INT(v2c_send(x.raw[pilot], &m), 0);
    }
    pilot_s = v2c_session(x.raw[pilot]);
    nas_hex64(tid, pilot_s);
    T_ASSERT(nx_expect(&x, &fsd, "$FPEIN123:"));

    /* A: Dublin approach (a supervisor); B: an oceanic centre far out of
     * view; C: Shannon centre; E: an observer in Shannon */
    A = nx_engine(&x, 1000);
    B = nx_engine(&x, 1005);
    C = nx_engine(&x, 1006);
    T_EQ_INT(nx_start(&x, A, "EISN", "DUB", "dub-app", "Controller", "Supervisor"), 3);
    T_EQ_INT(nx_start(&x, B, "EGGX", "EGGX", "eggx-ctr", "Controller", "Controller1"), 3);
    T_EQ_INT(nx_start(&x, C, "EISN", "EISN", "eisn-ctr", "Controller", "Controller1"), 3);
    T_EQ_STR(nas_callsign(x.eng[A]), "EIDW_APP");
    T_EQ_STR(nas_callsign(x.eng[B]), "EGGX_CTR");
    T_EQ_STR(nas_callsign(x.eng[C]), "EISN_CTR");
    nx_activate(&x, A, 121100000);
    nx_activate(&x, B, 127650000);
    nx_activate(&x, C, 127500000);
    a_s = v2c_session(nas_v2c(x.eng[A]));
    b_s = v2c_session(nas_v2c(x.eng[B]));
    c_s = v2c_session(nas_v2c(x.eng[C]));

    T_CASE("nas shared: the engines list each other's positions with handoff strings, out of view");
    nx_sub(&x, A, "OpenPositions", "DUB");
    nx_sub(&x, B, "OpenPositions", "EGGX");
    nx_sub(&x, C, "OpenPositions", "EISN");
    T_ASSERT(nx_call_has(&x, C, "ReceiveOpenPositions", "EGGX_CTR", "Oceanic Centre", "G20", "EIDW_APP", "DUB1A",
                         "D1A", (const char *)NULL));
    T_ASSERT(nx_call_has(&x, B, "ReceiveOpenPositions", "EISN_CTR", "Shannon Centre", "S01", (const char *)NULL));
    T_ASSERT(v2c_find_session(nas_v2c(x.eng[C]), b_s) == NULL); /* out of view of each other */
    T_ASSERT(v2c_find_session(nas_v2c(x.eng[B]), c_s) == NULL);
    /* the approach lists the centre above it, and those in view who are not engines by callsign */
    T_ASSERT(nx_call_has(&x, A, "ReceiveOpenPositions", "EISN_CTR", "S01", "EIDW_DEL", "EIDW_X_DEL",
                         (const char *)NULL));

    T_EQ_INT(nc_invoke(&x.hub[A], "GetSessions", NULL, 0, 2000), 3);
    T_ASSERT(bhas(&x.hub[A].done_value, "EISN_CTR") && bhas(&x.hub[A].done_value, "EIDW_APP"));

    T_CASE("nas 6i: a forced transfer adds a plan outside the receiving centre's coverage");
    {
        char fb[96];
        T_ASSERT(v2c_find_session(nas_v2c(x.eng[B]), pilot_s) == NULL);
        nx_sub(&x, B, "FlightPlans", "EGGX");
        {
            nc_call *snapshot = nc_wait(&x.hub[B], "ReceiveFlightPlans", 2000);
            T_ASSERT(snapshot && !bhas(&snapshot->args, "EIN123"));
        }
        nx_sub(&x, C, "FlightPlans", "EISN");
        T_ASSERT(nx_call_has(&x, C, "ReceiveFlightPlans", "EIN123", (const char *)NULL));
        T_EQ_INT(eram_cmd(&x.hub[C], "RF EIN123 ZZZZ", NULL, fb, sizeof fb, NULL, 0), 0);
        T_EQ_STR(fb, "ILLEGAL FACILITY");
        T_EQ_INT(eram_cmd(&x.hub[C], "RF EIN123 EGGX", NULL, fb, sizeof fb, NULL, 0), 1);
        T_EQ_STR(fb, "ACCEPT");
        T_EQ_STR(eram_line2, "FP TRANSFER EIN123 EGGX");
        T_ASSERT(nx_call_has(&x, B, "ReceiveFlightPlans", "EIN123", "LEMD", (const char *)NULL));
    }

    T_CASE("nas shared: a secondary position is listed on the primary's frequency");
    T_EQ_INT(nx_secondary(&x, A, "OpenSecondaryPosition", "DUB", "dub-dir"), 2);
    T_EQ_INT(nx_secondary(&x, A, "ActivateSecondaryPosition", "DUB", "dub-dir"), 2);
    T_ASSERT(nx_call_has(&x, C, "ReceiveOpenPositions", "-dub-dir", "Dublin Director", "DUB1D", (const char *)NULL));
    T_EQ_INT(nx_secondary(&x, B, "OpenSecondaryPosition", "EGGX", "eggx-ctr"), 1);

    T_CASE("nas shared: a track started on the secondary position is owned there");
    nx_sub(&x, A, "StarsTracks", "DUB");
    nx_sub(&x, C, "EramTracks", "EISN");
    T_EQ_INT(nx_init(&x, A, "D", err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_APP:@94835:IT:EIN123"));
    T_ASSERT(raw_owner_is(&x, v2atc, a_s));
    T_ASSERT(nx_track_owner(&x, A, tid, "EIDW_APP", "D"));
    T_ASSERT(nx_etrack_owner(&x, C, "EIN123", "EIDW_APP"));

    T_CASE("nas shared: an observer reads the records; its commands are refused");
    E = nx_engine(&x, 1002);
    T_EQ_INT(nx_start(&x, E, "EISN", "EISN", "eisn-n", "Observer", "Controller1"), 3);
    nx_sub(&x, E, "OpenPositions", "EISN");
    T_ASSERT(nx_call_has(&x, E, "ReceiveOpenPositions", "EIDW_APP", "-dub-dir", "EGGX_CTR", "EISN_CTR",
                         (const char *)NULL));
    nx_sub(&x, E, "EramTracks", "EISN");
    T_ASSERT(nx_etrack_owner(&x, E, "EIN123", "EIDW_APP"));
    {
        char fb[64];
        T_EQ_INT(eram_cmd(&x.hub[E], "QZ 350 EIN123", NULL, fb, sizeof fb, NULL, 0), 0);
        T_EQ_STR(fb, "REJECT - NOT ACTIVE");
    }
    buf_reset(&a);
    mp_str(&a, "TEST");
    T_EQ_INT(nc_invoke(&x.hub[E], "SendVnasBroadcastMessage", &a, 1, 3000), 1);
    T_ASSERT(strstr(x.hub[E].done_error, "Only supervisors can send that.") != NULL);

    T_CASE("nas shared: closing the secondary position drops its tracks (nobody else works it)");
    T_EQ_INT(nx_secondary(&x, A, "CloseSecondaryPosition", "DUB", "dub-dir"), 2);
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_APP:@94835:DR:EIN123"));
    T_ASSERT(raw_owner_is(&x, v2atc, 0));
    T_ASSERT(nx_call_has(&x, C, "DeleteOpenPositions", "-dub-dir", (const char *)NULL));

    T_CASE("nas shared: a position change keeps the callsign and moves the tracks");
    T_EQ_INT(nx_stars(&x, A, "A", "InitiateControl", "EIN123", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_APP:@94835:IT:EIN123"));
    T_ASSERT(nx_track_owner(&x, A, tid, "EIDW_APP", "A"));
    nc_clear(&x.hub[C]);
    T_EQ_INT(nx_pos_change(&x, A, "DUB", "dub-app", "dub-dir"), 2);
    T_EQ_STR(nas_callsign(x.eng[A]), "EIDW_APP");
    T_ASSERT(nx_track_owner(&x, A, tid, "EIDW_APP", "D"));
    T_ASSERT(nx_call_has(&x, C, "ReceiveOpenPositions", "EIDW_APP", "DUB1D", (const char *)NULL));
    T_ASSERT(x.ev[v2atc].trk_owner == a_s); /* the same owner: nothing for others to see */
    T_EQ_INT(nx_pos_change(&x, A, "DUB", "dub-dir", "dub-app"), 2);
    T_ASSERT(nx_track_owner(&x, A, tid, "EIDW_APP", "A"));

    T_CASE("nas shared: a second user on the position logs in as _1_ and shares its tracks");
    D = nx_engine(&x, 1007);
    T_EQ_INT(nx_start(&x, D, "EISN", "DUB", "dub-app", "Controller", "Controller1"), 3);
    T_EQ_STR(nas_callsign(x.eng[D]), "EIDW_1_APP");
    nx_spin(&x, 100);
    T_ASSERT(!nx_saw(&fsd, "#AAEIDW_APP_2:"));
    T_ASSERT(!nx_saw(&fsd, "#DAEIDW_APP_2:"));
    T_ASSERT(nx_expect(&x, &fsd, "#AAEIDW_1_APP:"));
    nx_sub(&x, D, "StarsTracks", "DUB");
    T_ASSERT(nx_track_owner(&x, D, tid, "EIDW_APP", "A"));

    T_CASE("nas shared: an inactive session's STARS commands are refused");
    T_EQ_INT(nx_stars(&x, D, "A", "TerminateControl", "", tid, err, sizeof err), 0);
    T_EQ_STR(err, "NOT ACTIVE");
    /* Bypass the client check: the server must also refuse control. */
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_ATC_DATA);
        m.u.atc_data.op = V2_ATC_INIT_TRACK;
        m.u.atc_data.target = pilot_s;
        m.u.atc_data.to.kind = V2_DEST_ATC_NEARBY;
        T_EQ_INT(v2c_send(nas_v2c(x.eng[D]), &m), 0);
        nx_spin(&x, 150);
        T_ASSERT(!nx_saw(&fsd, "$CQEIDW_1_APP:@94835:IT:EIN123"));
        T_ASSERT(nx_track_owner(&x, A, tid, "EIDW_APP", "A"));
    }
    nx_activate(&x, D, 121100000);

    T_CASE("nas shared: the position's tracks stay with a co-worker when the controller moves");
    T_EQ_INT(nx_pos_change(&x, A, "DUB", "dub-app", "dub-dir"), 2);
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_1_APP:@94835:IT:EIN123"));
    T_ASSERT(raw_owner_is(&x, v2atc, v2c_session(nas_v2c(x.eng[D]))));
    T_ASSERT(nx_track_owner(&x, A, tid, "EIDW_1_APP", "A"));
    T_ASSERT(nx_track_owner(&x, D, tid, "EIDW_1_APP", "A"));
    T_ASSERT(nx_etrack_owner(&x, C, "EIN123", "EIDW_1_APP"));
    T_ASSERT(nx_etrack_owner(&x, E, "EIN123", "EIDW_1_APP"));
    T_EQ_INT(nx_stars(&x, D, "A", "TerminateControl", "", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_1_APP:@94835:DR:EIN123"));
    T_ASSERT(raw_owner_is(&x, v2atc, 0));
    T_ASSERT(nx_track_owner(&x, A, tid, "", NULL));

    T_CASE("nas shared: a co-worker's track is the position's: either may act on it");
    T_EQ_INT(nx_stars(&x, D, "A", "InitiateControl", "EIN123", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_1_APP:@94835:IT:EIN123"));
    T_EQ_INT(nx_pos_change(&x, A, "DUB", "dub-dir", "dub-app"), 2);
    T_ASSERT(nx_track_owner(&x, A, tid, "EIDW_1_APP", "A"));
    T_EQ_INT(nx_stars(&x, A, "A", "TerminateControl", "", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_APP:@94835:IT:EIN123")); /* A takes it first, as FSD sees it */
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_APP:@94835:DR:EIN123"));
    T_ASSERT(raw_owner_is(&x, v2atc, 0));

    T_CASE("nas shared: a vNAS broadcast reaches the other engines, not the plaintext or plain v2 controllers");
    buf_reset(&a);
    mp_str(&a, "NAS WIDE TEST");
    T_EQ_INT(nc_invoke(&x.hub[A], "SendVnasBroadcastMessage", &a, 1, 3000), 2);
    T_ASSERT(nx_call_has(&x, B, "ReceiveVnasBroadcastMessage", "NAS WIDE TEST", (const char *)NULL));
    T_ASSERT(nx_call_has(&x, D, "ReceiveVnasBroadcastMessage", "NAS WIDE TEST", (const char *)NULL));
    T_ASSERT(nx_call_has(&x, E, "ReceiveVnasBroadcastMessage", "NAS WIDE TEST", (const char *)NULL));
    nx_spin(&x, 300);
    T_ASSERT(!nx_saw(&fsd, "NAS WIDE TEST"));
    T_ASSERT(strstr(x.ev[v2atc].text, "NAS WIDE TEST") == NULL);

    T_CASE("nas shared: a plan for a callsign not connected reaches everyone and attaches when it connects");
    nx_sub(&x, A, "FlightPlans", "EISN");
    nx_sub(&x, D, "FlightPlans", "EISN");
    buf_reset(&a);
    put_plan(&a, "RYR99", "SUROX UL975 NAS");
    T_EQ_INT(nc_invoke(&x.hub[A], "CreateFlightPlan", &a, 1, 3000), 2);
    T_ASSERT(nx_expect(&x, &fsd, "$AMEIDW_APP:*A:RYR99:"));
    {
        long long end = loop_now_ms() + NX_WAIT_MS;
        while (strcmp(x.ev[v2atc].fp_label, "RYR99") != 0 && loop_now_ms() < end)
            nx_pump(&x, 2);
        T_EQ_STR(x.ev[v2atc].fp_label, "RYR99");
    }
    T_ASSERT(nx_call_has(&x, A, "ReceiveFlightPlans", "RYR99", "SUROX UL975 NAS", (const char *)NULL));
    T_ASSERT(nx_call_has(&x, D, "ReceiveFlightPlans", "RYR99", "SUROX UL975 NAS", (const char *)NULL));
    ryr = nx_raw(&x, V2_ROLE_PILOT, 1008, "RYR99", 0);
    T_ASSERT(nx_until(&x, &x.ev[ryr].online, 1));
    nx_fly(&x, ryr, 53.4500, -6.2000);
    T_ASSERT(nx_expect(&x, &fsd, "$FPRYR99:*A:I:B738/L:440:EIDW:"));
    {
        long long end = loop_now_ms() + NX_WAIT_MS;
        uint64_t rs = v2c_session(x.raw[ryr]);
        while (x.ev[v2atc].fp_subject != rs && loop_now_ms() < end)
            nx_pump(&x, 2);
        T_ASSERT(x.ev[v2atc].fp_subject == rs);
    }
    T_ASSERT(nx_call_has(&x, D, "ReceiveFlightPlans", "RYR99", "SUROX UL975 NAS", (const char *)NULL));

    T_CASE("nas shared: names, versions and client information of controllers out of view");
    nc_clear(&x.hub[C]);
    buf_reset(&a);
    mp_str(&a, "EGGX_CTR");
    T_EQ_INT(nc_invoke(&x.hub[C], "GetRealName", &a, 1, 3000), 3);
    T_ASSERT(bhas(&x.hub[C].done_value, "Test Controller"));
    T_EQ_INT(nc_invoke(&x.hub[C], "RequestClientVersion", &a, 1, 3000), 2);
    T_ASSERT(nx_call_has(&x, C, "ReceiveServerMessage", "EGGX_CTR is using CRC 2.18.", (const char *)NULL));
    T_EQ_INT(nc_invoke(&x.hub[C], "RequestClientInfo", &a, 1, 3000), 1);
    T_ASSERT(strstr(x.hub[C].done_error, "Only supervisors can request client information.") != NULL);
    nc_clear(&x.hub[A]);
    T_EQ_INT(nc_invoke(&x.hub[A], "RequestClientInfo", &a, 1, 3000), 2);
    T_ASSERT(nx_call_has(&x, A, "ReceiveServerMessage", "Client information for EGGX_CTR: CRC CID=1005 (",
                         "POS=eggx-ctr", (const char *)NULL));
    buf_reset(&a);
    mp_str(&a, "EIDW_DEL");
    T_EQ_INT(nc_invoke(&x.hub[C], "RequestClientVersion", &a, 1, 3000), 2);
    T_ASSERT(nx_call_has(&x, C, "ReceiveServerMessage", "EIDW_DEL is using VATSYS", (const char *)NULL));
    buf_reset(&a);
    mp_str(&a, "NOBODY_CTR");
    T_EQ_INT(nc_invoke(&x.hub[C], "RequestClientVersion", &a, 1, 3000), 2);
    T_ASSERT(nx_call_has(&x, C, "ReceiveServerError", "NOBODY_CTR is not connected.", (const char *)NULL));

    T_CASE("nas shared: a plaintext controller's capability query is answered by an engine");
    tc_send(&x.e, &fsd, "$CQEIDW_DEL:EIDW_APP:CAPS");
    T_ASSERT(nx_expect(&x, &fsd, "$CREIDW_APP:EIDW_DEL:CAPS:VERSION=1:ATCINFO=1:SECPOS=1:MODELDESC=1"));

    T_CASE("nas shared: radio text names the position to engines and the callsign to others");
    nc_clear(&x.hub[D]);
    buf_reset(&a);
    mp_str(&a, "EIN123 descend FL100");
    T_EQ_INT(nc_invoke(&x.hub[A], "SendRadioMessage", &a, 1, 3000), 2);
    T_ASSERT(nx_call_has(&x, D, "ReceiveRadioMessage", "Dublin Approach", "EIN123 descend FL100", (const char *)NULL));
    T_ASSERT(nx_expect(&x, &fsd, "#TMEIDW_APP:@21100:EIN123 descend FL100"));

    T_CASE("nas shared: a code assigned by one engine names its sector to the others");
    nc_clear(&x.hub[D]);
    buf_reset(&a);
    mp_str(&a, "EIN123");
    T_EQ_INT(nc_invoke(&x.hub[A], "RequestNewBeaconCode", &a, 1, 3000), 2);
    {
        long long end = loop_now_ms() + NX_WAIT_MS;
        int code = -1;
        while (loop_now_ms() < end) {
            nc_call *k = nc_wait(&x.hub[D], "ReceiveFlightPlans", 200);
            if (k != NULL && bhas(&k->args, "EIN123") && (code = plan_beacon(k)) >= 4601 && bhas(&k->args, "DUB"))
                break;
        }
        T_ASSERT(code >= 4601 && code <= 4677);
        {
            char want[48];
            snprintf(want, sizeof want, "$CQEIDW_APP:@94835:BC:EIN123:%d", code);
            T_ASSERT(nx_expect(&x, &fsd, want));
        }
    }

    T_CASE("nas shared: an engine's sessions end and the others drop it");
    T_EQ_INT(nc_invoke(&x.hub[A], "EndSession", NULL, 0, 3000), 2);
    T_ASSERT(nx_call_has(&x, C, "DeleteOpenPositions", (const char *)NULL));

    {
        int i;
        for (i = 0; i < x.neng; i++) {
            nc_close(&x.hub[i]);
            x.hub_on[i] = 0;
        }
        for (i = 0; i < x.neng; i++)
            nas_free(x.eng[i]);
        x.neng = 0;
        for (i = 0; i < x.nraw; i++)
            v2c_free(x.raw[i]);
        x.nraw = 0;
    }
    tc_close(&fsd);
    nx_stop(&x);
    nx_data_free(&x);
    buf_free(&a);
}

static void nx_ground(nx *x, int i, double lat, double lon, int on_ground)
{
    v2_motion m;
    memset(&m, 0, sizeof m);
    m.kind = V2_MODEL_FULL;
    m.lat = deg_lat(lat);
    m.lon = deg_lon(lon);
    m.alt = on_ground ? 7400 : 10400; /* the field, or just off the runway */
    m.flags = on_ground ? V2_MF_ON_GROUND : 0;
    m.disc.xpdr_code = 02000;
    m.disc.xpdr_mode = V2_XPDR_MODE_C;
    nx_own(x, i, &m);
}

/* A pilot's own plan (rules "I" or "V") from EIDW, cruising at alt. */
static void nx_file_alt(nx *x, int i, const char *rules, const char *route, const char *remarks, const char *alt)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
    m.u.fp.op = V2_FP_FILE;
    m.u.fp.to.kind = V2_DEST_SERVER;
    m.u.fp.plan.rules = slice_cstr(rules);
    m.u.fp.plan.aircraft = slice_cstr("A320/M-SDE2E3FGHIJ1J5RWY/LB1");
    m.u.fp.plan.tas = slice_cstr("450");
    m.u.fp.plan.dep = slice_cstr("EIDW");
    m.u.fp.plan.dep_time = slice_cstr("1200");
    m.u.fp.plan.alt = slice_cstr(alt);
    m.u.fp.plan.dest = slice_cstr("LEMD");
    m.u.fp.plan.hrs_enroute = slice_cstr("2");
    m.u.fp.plan.min_enroute = slice_cstr("30");
    m.u.fp.plan.hrs_fuel = slice_cstr("4");
    m.u.fp.plan.min_fuel = slice_cstr("0");
    m.u.fp.plan.alternate = slice_cstr("LEBL");
    m.u.fp.plan.remarks = slice_cstr(remarks);
    m.u.fp.plan.route = slice_cstr(route);
    T_EQ_INT(v2c_send(x->raw[i], &m), 0);
}

static void nx_file(nx *x, int i, const char *rules, const char *route, const char *remarks)
{
    nx_file_alt(x, i, rules, route, remarks, rules[0] == 'V' ? "VFR" : "FL350");
}

/* A plan for a callsign not connected, from a plain v2 controller. */
static int nx_kept_plan(nx *x, int i, const char *label)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
    m.u.fp.op = V2_FP_AMEND;
    m.u.fp.to.kind = V2_DEST_SERVER;
    m.u.fp.label = slice_cstr(label);
    m.u.fp.plan.rules = slice_cstr("I");
    m.u.fp.plan.aircraft = slice_cstr("B738/L");
    m.u.fp.plan.tas = slice_cstr("440");
    m.u.fp.plan.dep = slice_cstr("EIDW");
    m.u.fp.plan.alt = slice_cstr("FL350");
    m.u.fp.plan.dest = slice_cstr("LEMD");
    m.u.fp.plan.route = slice_cstr("SUROX UL975 NAS");
    return v2c_send(x->raw[i], &m);
}

static int et_cera(const etview *v, const void *a) { return v->cera == *(const int *)a; }
static int et_recent(const etview *v, const void *a) { return strcmp(v->recent, a) == 0; }
static int et_nfreq(const etview *v, const void *a) { return v->nfreq == *(const int *)a; }
static int eb_length(const ebview *v, const void *a) { return v->length == *(const int *)a; }
static int eb_suppress(const ebview *v, const void *a) { (void)a; return v->suppress; }

/* ERAM views from one engine's hub, waiting the network's way. */
static int nx_et(nx *x, int i, et_ok ok, const void *arg)
{
    long long end = loop_now_ms() + NX_WAIT_MS;
    etview v;
    (void)x;
    while (loop_now_ms() < end)
        if (wait_etrack(&x->hub[i], "EIN123", ok, arg, &v))
            return 1;
    return 0;
}

static int nx_eb(nx *x, int i, eb_ok ok, const void *arg)
{
    long long end = loop_now_ms() + NX_WAIT_MS;
    ebview v;
    (void)x;
    while (loop_now_ms() < end)
        if (wait_eblock(&x->hub[i], "EIN123", ok, arg, &v))
            return 1;
    return 0;
}

static int nx_tv(nx *x, int i, const char *tid, tview_ok ok, const void *arg)
{
    long long end = loop_now_ms() + NX_WAIT_MS;
    tview v;
    (void)x;
    while (loop_now_ms() < end)
        if (wait_track(&x->hub[i], tid, ok, arg, &v))
            return 1;
    return 0;
}

static int nx_ecmd(nx *x, int i, const char *text, const char *pick, const char *want)
{
    char fb[64];
    int rc = eram_cmd(&x->hub[i], text, pick, fb, sizeof fb, NULL, 0);
    if (rc != 1 && want == NULL)
        fprintf(stderr, "ERAM \"%s\": %s\n", text, fb);
    return want == NULL ? rc == 1 : strcmp(fb, want) == 0;
}

/* UpdateAutoTrackAirports at engine i: the list returned holds every needle. */
static int nx_autotrack(nx *x, int i, const char *pos, const char *const *ids, size_t n, const char *need1,
                        const char *need2)
{
    buf a;
    size_t k;
    int ok;
    buf_init(&a, 256);
    mp_array(&a, 2);
    mp_str(&a, pos);
    mp_array(&a, (uint32_t)n);
    for (k = 0; k < n; k++)
        mp_str(&a, ids[k]);
    ok = nc_invoke(&x->hub[i], "UpdateAutoTrackAirports", &a, 1, 3000) == 3;
    if (!ok)
        fprintf(stderr, "UpdateAutoTrackAirports: %s\n", x->hub[i].done_error);
    if (ok && need1 != NULL)
        ok = bhas(&x->hub[i].done_value, need1);
    if (ok && need2 != NULL)
        ok = bhas(&x->hub[i].done_value, need2);
    buf_free(&a);
    return ok;
}

static void nx_shared_state(buf *a, const char *tid, int hl)
{
    buf_reset(a);
    mp_array(a, 12);
    mp_str(a, "DUB");
    mp_str(a, "dub-tcp-1a");
    mp_str(a, tid);
    mp_str(a, "EIN123");
    mp_bool(a, 0);
    mp_bool(a, hl);
    mp_str(a, "Default");
    mp_nil(a);
    mp_bool(a, 0);
    mp_str(a, "None");
    mp_f64(a, 0.0);
    mp_bool(a, 0);
}

static void nx_end(nx *x, int i)
{
    T_EQ_INT(nc_invoke(&x->hub[i], "EndSession", NULL, 0, 3000), 2);
}

/* Shared display state and allocation (phase 6c): two engines and more on
 * one network, beside a plaintext and a plain v2 controller. */
static void test_shared6c(void)
{
    nx x;
    fsd_config fc;
    v2srv_config vc;
    noise_keypair key;
    uint8_t priv[32];
    tclient fsd;
    buf a;
    char tid[17], err[64];
    int A, C, D, G, N, pilot, dep, dm, vfr, v2atc, w[20];
    int i, k;
    uint64_t pilot_s;
    memset(&x, 0, sizeof x);
    buf_init(&a, 1u << 16);

    T_CASE("nas 6c: engines on DUB and EISN, a plaintext and a plain v2 controller");
    T_EQ_INT(nx_data(&x), 0);
    T_EQ_INT(nx_navdata(&x), 0);
    env_config(&fc);
    fc.auth = n_auth;
    T_EQ_INT(env_start_cfg(&x.e, &fc), 0);
    memset(priv, 6, sizeof priv);
    noise_keypair_from_private(&key, priv);
    v2srv_config_defaults(&vc);
    vc.listen = "127.0.0.1:0";
    vc.key = key;
    vc.auth = n_auth;
    vc.build_threads = 1;
    vc.max_per_ip = 0; /* every client is on loopback */
    vc.login_burst = 0;
    vc.facility_dir = x.dir; /* the server runs the facility's automation */
    x.v = nx_server(&x, &vc);
    T_ASSERT(x.v != NULL);
    if (x.v == NULL) {
        nx_stop(&x);
        nx_data_free(&x);
        buf_free(&a);
        return;
    }
    login_atc(&x.e, &fsd, "EIDW_DEL", 1009, 5);
    pump(&x.e, 5);
    tc_send(&x.e, &fsd, "%EIDW_DEL:21900:2:50:5:53.42130:-6.27010:0");
    pilot = nx_raw(&x, V2_ROLE_PILOT, 1003, "EIN123", 0);
    v2atc = nx_raw(&x, V2_ROLE_ATC, 1004, "EIDW_X_DEL", V2_CAP_ATC_TRACKS);
    T_ASSERT(nx_until(&x, &x.ev[pilot].online, 1));
    T_ASSERT(nx_until(&x, &x.ev[v2atc].online, 1));
    {
        v2_msg m;
        v2_motion mo;
        v2_msg_init(&m, V2_MSG_ATC_CONFIG);
        m.u.atc_config.facility = 2;
        m.u.atc_config.range_nm = 50;
        m.u.atc_config.nfreq = 1;
        m.u.atc_config.freq_khz[0] = 121875;
        T_EQ_INT(v2c_send(x.raw[v2atc], &m), 0);
        memset(&mo, 0, sizeof mo);
        mo.kind = V2_MODEL_STATIC;
        mo.lat = deg_lat(53.4213);
        mo.lon = deg_lon(-6.2701);
        nx_own(&x, v2atc, &mo);
    }
    nx_fly(&x, pilot, 53.4800, -6.1500);
    tc_send(&x.e, &fsd, "$CQEIDW_DEL:@94835:BC:EIN123:2000"); /* its assigned code: the track is associated */
    nx_file(&x, pilot, "I", "N0450F350 SUROX UL975 LAPEN DCT", "PBN/A1B1 DOF/261217 RMK/TCAS /V/");
    pilot_s = v2c_session(x.raw[pilot]);
    nas_hex64(tid, pilot_s);
    T_ASSERT(nx_expect(&x, &fsd, "$FPEIN123:"));
    A = nx_engine(&x, 1000);
    D = nx_engine(&x, 1007);
    C = nx_engine(&x, 1006);
    G = nx_engine(&x, 1001);
    N = nx_engine(&x, 1002);
    T_EQ_INT(nx_start(&x, A, "EISN", "DUB", "dub-app", "Controller", "Supervisor"), 3);
    T_EQ_INT(nx_start(&x, D, "EISN", "DUB", "dub-app", "Controller", "Controller1"), 3);
    T_EQ_INT(nx_start(&x, C, "EISN", "EISN", "eisn-ctr", "Controller", "Controller1"), 3);
    T_EQ_INT(nx_start(&x, G, "EISN", "EISN", "eisn-ctr", "Controller", "Controller1"), 3);
    T_EQ_INT(nx_start(&x, N, "EISN", "EISN", "eisn-n", "Controller", "Controller1"), 3);
    T_EQ_STR(nas_callsign(x.eng[D]), "EIDW_1_APP");
    T_EQ_STR(nas_callsign(x.eng[G]), "EISN_1_CTR");
    nx_activate(&x, A, 121100000);
    nx_activate(&x, D, 121100000);
    nx_activate(&x, C, 127500000);
    nx_activate(&x, G, 127500000);
    nx_activate(&x, N, 129100000);
    nx_sub(&x, A, "StarsTracks", "DUB");
    nx_sub(&x, D, "StarsTracks", "DUB");
    nx_sub(&x, A, "FlightPlans", "EISN");
    nx_sub(&x, C, "FlightPlans", "EISN");
    for (i = 0; i < 3; i++) {
        int e = i == 0 ? C : i == 1 ? G : N;
        nx_sub(&x, e, "EramTracks", "EISN");
        buf_reset(&a);
        topic_sector(&a, "EramDataBlocks", "EISN", e == N ? "02" : "01");
        T_EQ_INT(nc_invoke(&x.hub[e], "Subscribe", &a, 1, 3000), 2);
        buf_reset(&a);
        topic_sector(&a, "EramSectorConfiguration", "EISN", e == N ? "02" : "01");
        T_EQ_INT(nc_invoke(&x.hub[e], "Subscribe", &a, 1, 3000), 2);
    }

    T_CASE("nas 6c: plans: DCT, speed and level groups and item 18 indicators stripped; SATCOM from the equipment");
    T_ASSERT(nx_call_has(&x, C, "ReceiveFlightPlans", "EIN123", "SUROX UL975 LAPEN", "TCAS /V/", (const char *)NULL));

    T_CASE("nas 6c: STARS per-TCP track state set at one engine is shown at the co-worker's");
    T_EQ_INT(nx_init(&x, A, "A", err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_APP:@94835:IT:EIN123"));
    nx_shared_state(&a, tid, 1);
    T_EQ_INT(nc_invoke(&x.hub[A], "UpdateStarsSharedTrackState", &a, 1, 3000), 2);
    T_ASSERT(nx_tv(&x, D, tid, tv_hl, NULL));

    T_CASE("nas 6c: the ERAM fourth line is shared, goes to plaintext clients in their form, and leaves STARS alone");
    T_EQ_INT(nx_stars(&x, A, "A", "Implied", "RNV", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_APP:@94835:SC:EIN123:RNV"));
    T_ASSERT(nx_ecmd(&x, C, "QS H270 EIN123", NULL, NULL));
    T_ASSERT(nx_expect(&x, &fsd, "$CQEISN_CTR:@94835:SC:EIN123:H270"));
    T_ASSERT(nx_et(&x, G, et_hdg, "H270"));
    T_ASSERT(nx_et(&x, N, et_hdg, "H270"));
    T_ASSERT(nx_tv(&x, D, tid, tv_sp1, "RNV")); /* STARS keeps its scratchpad */
    T_ASSERT(nx_ecmd(&x, N, "QS */ EIN123", NULL, NULL));
    T_ASSERT(nx_expect(&x, &fsd, "$CQEISN_N_CTR:@94835:SC:EIN123:RNV")); /* what it replaced comes back */
    T_ASSERT(nx_et(&x, C, et_hdg, ""));
    tc_send(&x.e, &fsd, "$CQEIDW_DEL:@94835:SC:EIN123:S250");
    T_ASSERT(nx_et(&x, G, et_spd, "S250")); /* a plaintext controller's speed joins the fourth line */
    T_ASSERT(nx_et(&x, C, et_spd, "S250"));
    T_ASSERT(nx_tv(&x, A, tid, tv_sp1, "S250"));

    T_CASE("nas 6c: local interim, procedure and reported altitudes are the ARTCC's");
    T_ASSERT(nx_ecmd(&x, C, "QQ L120 EIN123", NULL, "TRACK NOT OWNED")); /* not C's track */
    T_ASSERT(nx_ecmd(&x, C, "QQ /TT L120 EIN123", NULL, NULL));
    k = 120;
    T_ASSERT(nx_et(&x, G, et_local, &k));
    T_ASSERT(nx_et(&x, N, et_local, &k));
    T_ASSERT(nx_ecmd(&x, N, "QR 090 EIN123", NULL, NULL));
    k = 90;
    T_ASSERT(nx_et(&x, C, et_cera, &k));
    T_ASSERT(nx_et(&x, G, et_cera, &k));

    T_CASE("nas 6c: a sector's data block state is shared by everyone on the sector, not by other sectors");
    T_ASSERT(nx_ecmd(&x, C, "6 EIN123", NULL, NULL));
    T_ASSERT(nx_eb(&x, G, eb_leader, "E"));
    T_ASSERT(nx_ecmd(&x, G, "/2 EIN123", NULL, NULL));
    k = 2;
    T_ASSERT(nx_eb(&x, C, eb_length, &k));
    T_ASSERT(nx_ecmd(&x, C, "QS EIN123", NULL, NULL));
    T_ASSERT(nx_eb(&x, G, eb_suppress, NULL));
    buf_reset(&a);
    mp_str(&a, "EIN123");
    T_EQ_INT(nc_invoke(&x.hub[G], "ToggleEramDwellLock", &a, 1, 3000), 2);
    T_ASSERT(nx_eb(&x, C, eb_dwell, NULL));
    T_ASSERT(nx_ecmd(&x, C, "QN // EIN123", NULL, NULL));
    k = 1;
    T_ASSERT(nx_et(&x, N, et_nfreq, &k)); /* on frequency of sector 01, shown to every sector */
    T_ASSERT(nx_eb(&x, N, eb_format, "PairedLdb"));
    T_ASSERT(nx_ecmd(&x, N, "", "EIN123", NULL)); /* N brings up the full block: its sector only */
    T_ASSERT(nx_eb(&x, N, eb_format, "Fdb"));

    T_CASE("nas 6c: a sector's velocity vector and CRR colour are its controllers'");
    buf_reset(&a);
    mp_array(&a, 2);
    mp_int(&a, 4);
    mp_str(&a, "Green");
    T_EQ_INT(nc_invoke(&x.hub[C], "SetEramSectorConfiguration", &a, 1, 3000), 2);
    T_ASSERT(nx_call_has(&x, G, "ReceiveEramSectorConfiguration", "01", (const char *)NULL));
    {
        nc_call *kc;
        long long end = loop_now_ms() + NX_WAIT_MS;
        int ok = 0;
        nc_clear(&x.hub[G]);
        buf_reset(&a);
        topic_sector(&a, "EramSectorConfiguration", "EISN", "01");
        T_EQ_INT(nc_invoke(&x.hub[G], "Subscribe", &a, 1, 3000), 2);
        while (!ok && loop_now_ms() < end) {
            mp_reader r;
            uint32_t n2, m2;
            int64_t vv;
            kc = nc_wait(&x.hub[G], "ReceiveEramSectorConfiguration", 200);
            if (kc == NULL)
                continue;
            mp_reader_init(&r, kc->args.p, kc->args.len);
            ok = mp_read_array(&r, &n2) == 0 && n2 == 2 && mp_skip(&r) == 0 && mp_read_array(&r, &m2) == 0 &&
                 mp_read_int(&r, 0, 8, &vv) == 0 && vv == 4;
        }
        T_ASSERT(ok);
    }

    T_CASE("nas 6c: a TCP's previously-owned and accepted point-out marks are shown at its co-worker's display");
    T_EQ_INT(nx_stars(&x, A, "A", "Handoff", "EIDW_X_DEL", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    {
        uint64_t a_s = v2c_session(nas_v2c(x.eng[A]));
        v2_msg m;
        T_ASSERT(nx_until(&x, &x.ev[v2atc].handoffs[V2_HANDOFF_REQUEST], 1));
        v2_msg_init(&m, V2_MSG_HANDOFF);
        m.u.handoff.op = V2_HANDOFF_ACCEPT;
        m.u.handoff.to = a_s;
        m.u.handoff.target = pilot_s;
        T_EQ_INT(v2c_send(x.raw[v2atc], &m), 0);
        T_ASSERT(raw_owner_is(&x, v2atc, v2c_session(x.raw[v2atc])));
        T_ASSERT(nx_tv(&x, D, tid, tv_prev, "dub-tcp-1a"));
        v2_msg_init(&m, V2_MSG_POINTOUT);
        m.u.pointout.to = a_s;
        m.u.pointout.target = pilot_s;
        T_EQ_INT(v2c_send(x.raw[v2atc], &m), 0);
        T_ASSERT(nx_tv(&x, A, tid, tv_po, "Pending"));
        T_EQ_INT(nx_stars(&x, A, "A", "Implied", "", tid, err, sizeof err), 0);
        T_EQ_STR(err, "");
        T_ASSERT(nx_tv(&x, D, tid, tv_recent, "dub-tcp-1a"));
        v2_msg_init(&m, V2_MSG_ATC_DATA); /* the point-out done with */
        m.u.atc_data.to.kind = V2_DEST_SESSION;
        m.u.atc_data.to.session = a_s;
        m.u.atc_data.op = V2_ATC_POINTOUT_RECALL;
        m.u.atc_data.target = pilot_s;
        T_EQ_INT(v2c_send(x.raw[v2atc], &m), 0);
        v2_msg_init(&m, V2_MSG_ATC_DATA);
        m.u.atc_data.to.kind = V2_DEST_ATC_NEARBY;
        m.u.atc_data.op = V2_ATC_DROP_TRACK;
        m.u.atc_data.target = pilot_s;
        T_EQ_INT(v2c_send(x.raw[v2atc], &m), 0);
        T_ASSERT(raw_owner_is(&x, v2atc, 0));
        T_ASSERT(nx_call_has(&x, C, "DeleteEramTracks", "EIN123", (const char *)NULL)); /* a track no more */
    }

    T_CASE("nas 6c: an accepted handoff shows its peer to every display of the ARTCC");
    T_ASSERT(nx_ecmd(&x, C, "QT EIN123", NULL, NULL));
    T_ASSERT(raw_owner_is(&x, v2atc, v2c_session(nas_v2c(x.eng[C]))));
    T_ASSERT(nx_etrack_owner(&x, N, "EIN123", "EISN_CTR"));
    {
        /* flights by computer id, several at once */
        const char *cid = nas_plan_cid(x.eng[C], "EIN123");
        char cmd[48];
        T_ASSERT(cid != NULL && strlen(cid) == 3);
        T_EQ_STR(cid, nas_plan_cid(x.eng[N], "EIN123"));
        snprintf(cmd, sizeof cmd, "QQ 130 EIN123/%s", cid != NULL ? cid : "");
        T_ASSERT(nx_ecmd(&x, C, cmd, NULL, NULL));
        k = 130;
        T_ASSERT(nx_et(&x, G, et_interim, &k));
        T_ASSERT(nx_ecmd(&x, C, "QQ 140 EIN123/ZZZ999", NULL, "FLID NOT FOUND"));
    }
    T_ASSERT(nx_ecmd(&x, C, "02 EIN123", NULL, NULL));
    T_ASSERT(nx_et(&x, N, et_peer, "EISN_N_CTR"));
    T_ASSERT(nx_ecmd(&x, N, "", "EIN123", NULL));
    T_ASSERT(nx_etrack_owner(&x, G, "EIN123", "EISN_N_CTR"));
    T_ASSERT(raw_owner_is(&x, v2atc, v2c_session(nas_v2c(x.eng[N])))); /* a plain v2 controller too */
    T_ASSERT(nx_et(&x, G, et_recent, "EISN_N_CTR"));
    T_ASSERT(nx_et(&x, C, et_recent, "EISN_N_CTR"));

    T_CASE("nas 6c: a point-out cleared on a sector is off that sector's displays only");
    T_ASSERT(nx_ecmd(&x, N, "QP 01 EIN123", NULL, NULL));
    k = 1;
    T_ASSERT(nx_et(&x, G, et_npo, &k));
    {
        etview v;
        long long end = loop_now_ms() + NX_WAIT_MS;
        int ok = 0;
        while (!ok && loop_now_ms() < end)
            ok = wait_etrack(&x.hub[C], "EIN123", et_npo, &k, &v);
        T_ASSERT(ok);
        buf_reset(&a);
        mp_str(&a, "EIN123");
        mp_str(&a, v.po_id);
        T_EQ_INT(nc_invoke(&x.hub[C], "ClearEramPointout", &a, 2, 3000), 2);
    }
    k = 0;
    T_ASSERT(nx_et(&x, G, et_npo, &k)); /* the co-worker's display too */

    T_CASE("nas 6c: what an engine set survives it reconnecting");
    nx_end(&x, A);
    T_EQ_INT(nx_start(&x, A, "EISN", "DUB", "dub-app", "Controller", "Supervisor"), 3);
    nx_activate(&x, A, 121100000);
    nx_sub(&x, A, "StarsTracks", "DUB");
    T_ASSERT(nx_tv(&x, A, tid, tv_hl, NULL));
    nx_end(&x, C);
    T_EQ_INT(nx_start(&x, C, "EISN", "EISN", "eisn-ctr", "Controller", "Controller1"), 3);
    nx_activate(&x, C, 127500000);
    nx_sub(&x, C, "EramTracks", "EISN");
    buf_reset(&a);
    topic_sector(&a, "EramDataBlocks", "EISN", "01");
    T_EQ_INT(nc_invoke(&x.hub[C], "Subscribe", &a, 1, 3000), 2);
    k = 120;
    T_ASSERT(nx_et(&x, C, et_local, &k));
    T_ASSERT(nx_eb(&x, C, eb_leader, "E"));
    T_ASSERT(nx_eb(&x, C, eb_dwell, NULL));

    T_CASE("nas 6c: auto-track lists are the position's: set at one engine, read at its co-worker's");
    {
        const char *ids[] = {"EIDW", "EICK"};
        const char *rm[] = {"-EICK"};
        T_ASSERT(nx_autotrack(&x, A, "dub-app", ids, 2, "EIDW", "EICK"));
        T_ASSERT(nx_autotrack(&x, A, "dub-app", rm, 1, "EIDW", NULL));
        nx_spin(&x, 300);
        T_ASSERT(nx_autotrack(&x, D, "dub-app", NULL, 0, "EIDW", NULL));
        T_ASSERT(!bhas(&x.hub[D].done_value, "EICK"));
    }

    T_CASE("nas 6c: a departure from an auto-track airport is activated and tracked by the position");
    dep = nx_raw(&x, V2_ROLE_PILOT, 1010, "EIN200", 0);
    T_ASSERT(nx_until(&x, &x.ev[dep].online, 1));
    nx_ground(&x, dep, 53.4213, -6.2701, 1);
    nx_file(&x, dep, "I", "SUROX UL975 LAPEN", "/V/");
    T_ASSERT(nx_expect(&x, &fsd, "$FPEIN200:"));
    T_ASSERT(nx_call_has(&x, C, "ReceiveFlightPlans", "EIN200", "Proposed", (const char *)NULL));
    for (i = 0; i < 10; i++) { /* a simulator sends frames */
        nx_ground(&x, dep, 53.4213, -6.2701, 1);
        nx_spin(&x, 200);
    }
    for (i = 0; i < 10; i++) {
        nx_ground(&x, dep, 53.4213, -6.2701, 0);
        nx_spin(&x, 200);
    }
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_")); /* IT from whichever engine of the position is lower */
    T_ASSERT(nx_call_has(&x, C, "ReceiveFlightPlans", "EIN200", "Active", (const char *)NULL));

    T_CASE("nas 6c: DM activates a plan on the ground for every engine");
    dm = nx_raw(&x, V2_ROLE_PILOT, 1011, "EIN300", 0);
    T_ASSERT(nx_until(&x, &x.ev[dm].online, 1));
    for (i = 0; i < 5; i++) {
        nx_ground(&x, dm, 53.4213, -6.2701, 1);
        nx_spin(&x, 200);
    }
    nx_file(&x, dm, "I", "SUROX UL975 LAPEN", "/V/");
    T_ASSERT(nx_call_has(&x, A, "ReceiveFlightPlans", "EIN300", "Proposed", (const char *)NULL));
    T_ASSERT(nx_ecmd(&x, C, "DM EIN300", NULL, NULL));
    T_ASSERT(nx_call_has(&x, A, "ReceiveFlightPlans", "EIN300", "Active", (const char *)NULL));
    T_ASSERT(nx_call_has(&x, C, "ReceiveFlightPlans", "EIN300", "Active", (const char *)NULL));

    T_CASE("nas 6c: a pilot's VFR plan is not shown; its remarks are there for the asking");
    vfr = nx_raw(&x, V2_ROLE_PILOT, 1012, "EIVFR", 0);
    T_ASSERT(nx_until(&x, &x.ev[vfr].online, 1));
    nx_fly(&x, vfr, 53.4600, -6.2000);
    nc_clear(&x.hub[A]);
    nx_file(&x, vfr, "V", "DCT", "SIGHTSEEING DUBLIN BAY");
    T_ASSERT(nx_expect(&x, &fsd, "$FPEIVFR:")); /* a plaintext controller sees it as before */
    nx_spin(&x, 1500);
    {
        nc_call *kc;
        int shown = 0;
        while ((kc = nc_wait(&x.hub[A], "ReceiveFlightPlans", 10)) != NULL)
            shown += bhas(&kc->args, "EIVFR");
        T_EQ_INT(shown, 0);
    }
    buf_reset(&a);
    mp_str(&a, "EIVFR");
    T_EQ_INT(nc_invoke(&x.hub[A], "GetVfrFlightPlanRemarks", &a, 1, 3000), 3);
    T_ASSERT(bhas(&x.hub[A].done_value, "SIGHTSEEING DUBLIN BAY"));
    buf_reset(&a);
    mp_str(&a, "EIN123");
    T_EQ_INT(nc_invoke(&x.hub[A], "GetVfrFlightPlanRemarks", &a, 1, 3000), 3);
    T_ASSERT(!bhas(&x.hub[A].done_value, "TCAS"));

    T_CASE("nas 6c: computer ids agree at every engine for 200 plans, an engine leaving mid-run; none ever changes");
    for (i = 0; i < 20; i++) { /* ten plans each: a session's burst */
        char cs[12];
        snprintf(cs, sizeof cs, "EIDW_%c_DEL", 'A' + i);
        w[i] = nx_raw(&x, V2_ROLE_ATC, (uint32_t)(1013 + i), cs, V2_CAP_ATC_TRACKS);
        T_ASSERT(nx_until(&x, &x.ev[w[i]].online, 1));
    }
    {
        int eng[5], gone = -1, left[2], nleft = 0, ok = 0, n, changed = 0;
        uint64_t low = 0;
        long long end;
        static char shown[200][4];
        memset(shown, 0, sizeof shown);
        eng[0] = A, eng[1] = D, eng[2] = C, eng[3] = G, eng[4] = N;
        for (i = 0; i < 5; i++) {
            uint64_t sess = v2c_session(nas_v2c(x.eng[eng[i]]));
            if (gone < 0 || sess < low) {
                low = sess;
                gone = eng[i];
            }
        }
        for (i = 0; i < 5 && nleft < 2; i++)
            if (eng[i] != gone)
                left[nleft++] = eng[i];
        for (i = 0; i < 200; i++) {
            char cs[12];
            snprintf(cs, sizeof cs, "TST%03d", i);
            T_EQ_INT(nx_kept_plan(&x, w[i / 10], cs), 0);
            if (i == 100) {
                nx_spin(&x, 1500);
                nx_end(&x, gone); /* an engine goes mid-run */
            }
            nx_pump(&x, 0);
        }
        end = loop_now_ms() + 40000;
        while (!ok && loop_now_ms() < end) {
            nx_spin(&x, 200);
            for (n = 0, i = 0; i < 200; i++) {
                char cs[12];
                const char *c0, *c1;
                snprintf(cs, sizeof cs, "TST%03d", i);
                c0 = nas_plan_cid(x.eng[left[0]], cs);
                c1 = nas_plan_cid(x.eng[left[1]], cs);
                n += c0 != NULL && c1 != NULL && c0[0] && strcmp(c0, c1) == 0;
                if (c0 != NULL && c0[0]) { /* once shown, an id stays */
                    if (shown[i][0] && strcmp(shown[i], c0) != 0)
                        changed++;
                    snprintf(shown[i], sizeof shown[i], "%s", c0);
                }
            }
            ok = n == 200;
        }
        T_EQ_INT(changed, 0);
        if (!ok)
            for (i = 0; i < 200; i += 20) {
                char cs[12];
                const char *c0, *c1;
                snprintf(cs, sizeof cs, "TST%03d", i);
                c0 = nas_plan_cid(x.eng[left[0]], cs);
                c1 = nas_plan_cid(x.eng[left[1]], cs);
                fprintf(stderr, "%s: [%s] [%s]\n", cs, c0 ? c0 : "(none)", c1 ? c1 : "(none)");
            }
        T_ASSERT(ok);
        {
            /* unique */
            static char seen[3600];
            int dup = 0;
            memset(seen, 0, sizeof seen);
            for (i = 0; i < 200; i++) {
                char cs[12];
                const char *c0;
                int idx;
                snprintf(cs, sizeof cs, "TST%03d", i);
                c0 = nas_plan_cid(x.eng[left[0]], cs);
                if (c0 == NULL || strlen(c0) != 3)
                    continue;
                idx = (c0[0] - '0') * 360 + (c0[1] - '0') * 36 +
                      (c0[2] >= 'A' ? c0[2] - 'A' + 10 : c0[2] - '0');
                if (idx >= 0 && idx < 3600)
                    dup += seen[idx]++ != 0;
            }
            T_EQ_INT(dup, 0);
        }
        {
            const char *c0 = nas_plan_cid(x.eng[left[0]], "EIN123"), *c1 = nas_plan_cid(x.eng[left[1]], "EIN123");
            T_ASSERT(c0 != NULL && c1 != NULL && c0[0] && strcmp(c0, c1) == 0);
        }
    }

    {
        for (i = 0; i < x.neng; i++) {
            nc_close(&x.hub[i]);
            x.hub_on[i] = 0;
        }
        for (i = 0; i < x.neng; i++)
            nas_free(x.eng[i]);
        x.neng = 0;
        for (i = 0; i < x.nraw; i++)
            v2c_free(x.raw[i]);
        x.nraw = 0;
    }
    tc_close(&fsd);
    nx_stop(&x);
    nx_data_free(&x);
    buf_free(&a);
}

static int same_icao(void *ctx, const char *x, const char *y)
{
    (void)ctx;
    if (strcmp(x, y) == 0)
        return 1;
    return (x[0] == 'K' && strcmp(x + 1, y) == 0) || (y[0] == 'K' && strcmp(y + 1, x) == 0);
}

static void route_is(const char *in, const char *want)
{
    char out[256];
    nas_route_clean(slice_cstr(in), out, sizeof out);
    T_EQ_STR(out, want);
}

static void remarks_is(const char *in, const char *want)
{
    char out[256];
    nas_remarks_clean(slice_cstr(in), out, sizeof out);
    T_EQ_STR(out, want);
}

static void test_nasrec(void)
{
    buf b;
    buf_init(&b, 8192);

    T_CASE("nasrec: NAS_TRACK round-trips; a later version's fields are kept");
    {
        nas_trackrec r, back;
        mp_reader m;
        uint32_t n;
        buf c;
        nas_trackrec_init(&r);
        r.at_ms = 4000000000u;
        r.local = 120;
        r.cera = 350;
        memcpy(r.heading, "H270", 5);
        memcpy(r.speed, "S250+", 6);
        memcpy(r.text, "DIRECT", 7);
        r.sp1_cleared = 1;
        r.ho_from = 0x0001aaaabbbbccccull;
        r.ho_to = 7;
        r.ho_at_ms = 99;
        memcpy(r.act_dep, "EIDW", 5);
        memcpy(r.pad, "H270", 5);
        memcpy(r.pad_under, "RNV", 4);
        nas_put_trackrec(&b, &r);
        T_EQ_INT(nas_read_trackrec(slice_make(b.p, b.len), &back), 0);
        T_ASSERT(nas_trackrec_same(&r, &back));
        T_EQ_INT(back.at_ms, (long long)4000000000u);
        T_EQ_INT(back.proc, -1);
        T_EQ_STR(back.pad_under, "RNV");
        T_EQ_STR(nas_sp1_visible("H270", &back), "RNV");
        T_EQ_STR(nas_sp1_visible("RV", &back), "RV");
        buf_init(&c, 1024);
        mp_reader_init(&m, b.p, b.len);
        T_EQ_INT(mp_read_array(&m, &n), 0);
        mp_array(&c, n + 2u);
        buf_put(&c, b.p + m.off, b.len - m.off);
        mp_str(&c, "later");
        mp_int(&c, 5);
        T_EQ_INT(nas_read_trackrec(slice_make(c.p, c.len), &back), 0);
        T_EQ_INT(back.tail.n, 2);
        buf_reset(&b);
        nas_put_trackrec(&b, &back);
        T_EQ_INT((long long)b.len, (long long)c.len);
        T_ASSERT(memcmp(b.p, c.p, c.len) == 0);
        buf_free(&c);
        T_ASSERT(nas_ms_after(5u, 0xfffffff0u));
        T_ASSERT(!nas_ms_after(0xfffffff0u, 5u));
        T_EQ_INT(nas_read_trackrec(slice_cstr("\x92\x02\x00"), &back), -1); /* another version */
    }

    T_CASE("nasrec: STARS TCP state, consolidation, sector and block records round-trip");
    {
        nas_stars_shared s, sb;
        nas_rec_tail t, tb;
        nas_consolrec cr, cb;
        nas_sectorrec sr, sb2;
        nas_blockrec br, bb;
        memset(&s, 0, sizeof s);
        memset(&t, 0, sizeof t);
        memcpy(s.tcp_id, "dub-tcp-1a", 11);
        s.force_fdb = 1;
        s.leader = 9;
        s.has_query = 1;
        s.query_s = 1765000000;
        s.query_ns = 5;
        s.prev_owned = 1;
        s.tpa_type = 2;
        s.tpa_size = 2.5;
        s.recent_po = 1;
        buf_reset(&b);
        nas_put_tcprec(&b, &s, &t);
        T_EQ_INT(nas_read_tcprec(slice_make(b.p, b.len), &sb, &tb), 0);
        T_ASSERT(nas_tcprec_same(&s, &sb));
        memset(&cr, 0, sizeof cr);
        memcpy(cr.to, "1A", 3);
        cr.basic = 1;
        buf_reset(&b);
        nas_put_consolrec(&b, &cr);
        T_EQ_INT(nas_read_consolrec(slice_make(b.p, b.len), &cb), 0);
        T_EQ_STR(cb.to, "1A");
        T_EQ_INT(cb.basic, 1);
        memset(&sr, 0, sizeof sr);
        sr.vector_minutes = 4;
        sr.crr_color = 3;
        buf_reset(&b);
        nas_put_sectorrec(&b, &sr);
        T_EQ_INT(nas_read_sectorrec(slice_make(b.p, b.len), &sb2), 0);
        T_EQ_INT(sb2.vector_minutes, 4);
        T_EQ_INT(sb2.crr_color, 3);
        nas_blockrec_init(&br);
        T_EQ_INT(br.leader, -1);
        br.dwell = 1;
        br.fdb_owner = 0x0001aaaabbbbccccull;
        br.on_freq = 1;
        br.leader = 3;
        br.ncleared = 1;
        br.cleared[0][0] = 5;
        br.cleared[0][1] = 6;
        buf_reset(&b);
        nas_put_blockrec(&b, &br);
        T_EQ_INT(nas_read_blockrec(slice_make(b.p, b.len), &bb), 0);
        T_ASSERT(nas_blockrec_same(&br, &bb));
        T_EQ_INT(bb.length, -1);
    }

    T_CASE("nasrec: auto-track lists take additions, removals and NONE; FAA and ICAO ids match");
    {
        nas_autorec r, back;
        const char *add[] = {"KBOS", "JFK"};
        const char *del[] = {"-BOS"};
        const char *none[] = {"NONE", "EIDW"};
        const char *bad[] = {"EI:W"};
        memset(&r, 0, sizeof r);
        T_EQ_INT(nas_autorec_apply(&r, add, 2, same_icao, NULL), 0);
        T_EQ_INT(r.n, 2);
        T_EQ_INT(nas_autorec_apply(&r, add, 2, same_icao, NULL), 0);
        T_EQ_INT(r.n, 2); /* already there */
        T_EQ_INT(nas_autorec_apply(&r, del, 1, same_icao, NULL), 0);
        T_EQ_INT(r.n, 1);
        T_EQ_STR(r.apt[0], "JFK");
        T_EQ_INT(nas_autorec_apply(&r, bad, 1, same_icao, NULL), -1);
        T_EQ_INT(r.n, 1);
        T_EQ_INT(nas_autorec_apply(&r, none, 2, same_icao, NULL), 0);
        T_EQ_INT(r.n, 1);
        T_EQ_STR(r.apt[0], "EIDW");
        buf_reset(&b);
        nas_put_autorec(&b, &r);
        T_EQ_INT(nas_read_autorec(slice_make(b.p, b.len), &back), 0);
        T_EQ_INT(back.n, 1);
        T_EQ_STR(back.apt[0], "EIDW");
    }

    T_CASE("nasrec: computer ids: two digits and a digit or letter, a fixed start per callsign");
    {
        char id[4];
        nas_cidrec r, back;
        size_t i;
        nas_cid_text(0, id);
        T_EQ_STR(id, "000");
        nas_cid_text(35, id);
        T_EQ_STR(id, "00Z");
        nas_cid_text(36, id);
        T_EQ_STR(id, "010");
        nas_cid_text(3599, id);
        T_EQ_STR(id, "99Z");
        T_EQ_INT(nas_cid_start("EIN123"), nas_cid_start("EIN123"));
        T_ASSERT(nas_cid_start("EIN123") < 3600u);
        memset(&r, 0, sizeof r);
        for (i = 0; i < 300; i++) {
            nas_cid_text((unsigned)i, r.e[i].cid);
            memcpy(r.e[i].callsign, "ABC1234", 8);
        }
        r.n = 300;
        buf_reset(&b);
        nas_put_cidrec(&b, &r);
        T_ASSERT(b.len <= V2_FACDATA_VALUE_MAX);
        T_EQ_INT(nas_read_cidrec(slice_make(b.p, b.len), &back), 0);
        T_EQ_INT((long long)back.n, 300);
        T_EQ_STR(back.e[299].cid, r.e[299].cid);
    }

    T_CASE("nasrec: routes lose DCT and speed and level groups; remarks lose item 18 indicators");
    route_is("SUROX UL975 LAPEN DCT BAGSO", "SUROX UL975 LAPEN BAGSO");
    route_is("N0450F350 SUROX UL975 LAPEN/N0460F370 UN546 DCT", "SUROX UL975 LAPEN UN546");
    route_is("M082F370 BOS J60 DCT", "BOS J60");
    route_is("KEMBO1 KEMBO", "KEMBO1 KEMBO");
    route_is("", "");
    remarks_is("PBN/A1B1 DOF/261217 REG/EIABC RMK/TCAS EQUIPPED /V/", "TCAS EQUIPPED /V/");
    remarks_is("PBN/A1B1 DOF/261217 /T/", "/T/");
    remarks_is("FIRST FLIGHT /V/", "FIRST FLIGHT /V/");
    T_ASSERT(nas_satcom("SDE2E3FGHIJ1J5RWY"));
    T_ASSERT(nas_satcom("SDFGM1"));
    T_ASSERT(!nas_satcom("SDE2E3FGHIJ1RWY"));
    buf_free(&b);
}

/* ---- 6d: STARS commands between engines ---------------------------------------------------- */

/* A manual terminal and two Canadian positions for cross-system handoffs. */
static int nx_adapt(nx *x)
{
    const char *key = "\"automaticConsolidation\":true";
    const char *cfg = "\"eramConfiguration\":{";
    const char *pos, *ec;
    char path[600], err[200];
    buf b, out;
    nas_artcc a;
    int rc = -1;
    buf_init(&b, 1u << 20);
    buf_init(&out, 1u << 20);
    nas_demo_artcc(&b);
    buf_putc(&b, 0);
    if (b.err || (pos = strstr(b.p, key)) == NULL || (ec = strstr(b.p, cfg)) == NULL || ec >= pos)
        goto done;
    ec += strlen(cfg);
    buf_puts(&out, "{\"openfsdForeignPositions\":["
                   "{\"facility\":\"TEST\",\"acc\":\"TEST\",\"prefix\":\"TOR\",\"suffix\":\"CTR\",\"hz\":123700000,\"sector\":\"CE\"},"
                   "{\"facility\":\"TEST\",\"acc\":\"TEST\",\"prefix\":\"TOR\",\"suffix\":\"APP\",\"hz\":125000000,\"sector\":\"AN\"}],");
    buf_put(&out, b.p + 1, (size_t)(ec - b.p) - 1u);
    buf_puts(&out, "\"neighboringCaatsConfigurations\":[{\"accId\":\"TEST\",\"handoffLetter\":\"Y\"}],");
    buf_put(&out, ec, (size_t)(pos - ec));
    buf_puts(&out, "\"automaticConsolidation\":false");
    buf_puts(&out, pos + strlen(key));
    if (out.err || nas_artcc_parse(&a, out.p, out.len, err, sizeof err) != 0)
        goto done;
    T_ASSERT(a.nforeign == 2 && !a.fac[1].autoconsol);
    T_ASSERT(nas_foreign_position(&a, "TOR_CTR", 123700000) == a.foreign);
    T_ASSERT(nas_foreign_position(&a, "TOR_N_APP", 125000000) == a.foreign + 1);
    T_ASSERT(nas_foreign_position(&a, "TOR_CTR", 125000000) == NULL);
    T_ASSERT(nas_foreign_position(&a, "TORX_CTR", 123700000) == NULL);
    T_ASSERT(nas_foreign_position(&a, "TOR_CTR", 0) == NULL);
    nas_artcc_free(&a);
    snprintf(path, sizeof path, "%s/ARTCCs/EISN.json", x->dir);
    rc = write_file(path, out.p, out.len);
done:
    buf_free(&out);
    buf_free(&b);
    return rc;
}

static void test_stars6d(void)
{
    nx x;
    fsd_config fc;
    v2srv_config vc;
    noise_keypair key;
    uint8_t priv[32];
    tclient fsd;
    buf a;
    char tid[17], err[64], bid[24];
    int A, F, T, pilot, gnd, v2atc, i, k;
    uint64_t pilot_s;
    nx_click on, there, here;
    tview v;
    memset(&x, 0, sizeof x);
    buf_init(&a, 1u << 16);

    T_CASE("nas 6d: three STARS engines on DUB (1A, 1D, 1T), a plaintext and a plain v2 controller");
    T_EQ_INT(nx_data(&x), 0);
    T_EQ_INT(nx_adapt(&x), 0);
    env_config(&fc);
    fc.auth = n_auth;
    T_EQ_INT(env_start_cfg(&x.e, &fc), 0);
    memset(priv, 6, sizeof priv);
    noise_keypair_from_private(&key, priv);
    v2srv_config_defaults(&vc);
    vc.listen = "127.0.0.1:0";
    vc.key = key;
    vc.auth = n_auth;
    vc.build_threads = 1;
    vc.max_per_ip = 0;
    vc.login_burst = 0;
    x.v = nx_server(&x, &vc);
    T_ASSERT(x.v != NULL);
    if (x.v == NULL) {
        nx_stop(&x);
        nx_data_free(&x);
        buf_free(&a);
        return;
    }
    login_atc(&x.e, &fsd, "EIDW_DEL", 1009, 5);
    pump(&x.e, 5);
    tc_send(&x.e, &fsd, "%EIDW_DEL:21900:2:50:5:53.42130:-6.27010:0");
    pilot = nx_raw(&x, V2_ROLE_PILOT, 1003, "EIN123", 0);
    gnd = nx_raw(&x, V2_ROLE_PILOT, 1010, "EIN200", 0);
    v2atc = nx_raw(&x, V2_ROLE_ATC, 1004, "EIDW_X_DEL", V2_CAP_ATC_TRACKS);
    T_ASSERT(nx_until(&x, &x.ev[pilot].online, 1));
    T_ASSERT(nx_until(&x, &x.ev[gnd].online, 1));
    T_ASSERT(nx_until(&x, &x.ev[v2atc].online, 1));
    {
        v2_msg m;
        v2_motion mo;
        v2_msg_init(&m, V2_MSG_ATC_CONFIG);
        m.u.atc_config.facility = 2;
        m.u.atc_config.range_nm = 50;
        m.u.atc_config.nfreq = 1;
        m.u.atc_config.freq_khz[0] = 121875;
        T_EQ_INT(v2c_send(x.raw[v2atc], &m), 0);
        memset(&mo, 0, sizeof mo);
        mo.kind = V2_MODEL_STATIC;
        mo.lat = deg_lat(53.4213);
        mo.lon = deg_lon(-6.2701);
        nx_own(&x, v2atc, &mo);
    }
    nx_fly(&x, pilot, 53.4800, -6.1500);
    tc_send(&x.e, &fsd, "$CQEIDW_DEL:@94835:BC:EIN123:2000"); /* its assigned code: the track is associated */
    nx_ground(&x, gnd, 53.4260, -6.2500, 1);
    nx_file(&x, pilot, "I", "N0450F350 SUROX UL975 LAPEN DCT", "PBN/A1B1 RMK/TCAS");
    nx_file(&x, gnd, "I", "SUROX1A SUROX UL975 LAPEN", "PBN/A1B1");
    pilot_s = v2c_session(x.raw[pilot]);
    nas_hex64(tid, pilot_s);
    T_ASSERT(nx_expect(&x, &fsd, "$FPEIN123:"));
    nx_coord_ms = 3000;
    A = nx_engine(&x, 1000);
    F = nx_engine(&x, 1007);
    T = nx_engine(&x, 1006);
    nx_coord_ms = 0;
    T_EQ_INT(nx_start(&x, A, "EISN", "DUB", "dub-app", "Controller", "Supervisor"), 3);
    T_EQ_INT(nx_start(&x, F, "EISN", "DUB", "dub-dir", "Controller", "Controller1"), 3);
    T_EQ_INT(nx_start(&x, T, "EISN", "EIDW", "eidw-twr", "Controller", "Controller1"), 3);
    T_EQ_STR(nas_callsign(x.eng[F]), "EIDW_F_APP");
    T_EQ_STR(nas_callsign(x.eng[T]), "EIDW_TWR");
    nx_activate(&x, A, 121100000);
    nx_activate(&x, F, 119550000);
    nx_activate(&x, T, 118600000);
    for (i = 0; i < 3; i++)
        nx_sub(&x, i == 0 ? A : i == 1 ? F : T, "StarsTracks", "DUB");
    nx_sub(&x, A, "StarsCoordination", "DUB");
    nx_sub(&x, T, "StarsCoordination", "DUB");
    on.track = tid;
    on.lat = on.lon = 0;

    T_CASE("nas 6d: a terminal sector's configuration plan is the facility's first");
    nx_sub(&x, A, "StarsConfiguration", "DUB");
    T_ASSERT(nx_call_has(&x, A, "ReceiveStarsConfigurationItems", "StarsConfiguration", (const char *)NULL));

    T_CASE("nas 6i: forcing a different aircraft's plan onto this track is rejected");
    T_ASSERT(nx_tv(&x, A, tid, tv_any, NULL));
    T_EQ_INT(nx_stars(&x, A, "A", "Implied", "EIN200 2102", tid, err, sizeof err), 0);
    T_EQ_STR(err, "ILL FNCT");

    T_CASE("nas 6d: a handoff by sector id, redirected by its receiver, accepted by the third");
    T_ASSERT(nx_tv(&x, A, tid, tv_any, NULL));
    T_ASSERT(nx_tv(&x, F, tid, tv_any, NULL));
    T_ASSERT(nx_tv(&x, T, tid, tv_any, NULL));
    T_EQ_INT(nx_init(&x, A, "A", err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_track_owner(&x, F, tid, "EIDW_APP", "A"));
    T_EQ_INT(nx_stars(&x, A, "A", "Implied", "D", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_tv(&x, F, tid, tv_peer, "EIDW_F_APP"));
    T_EQ_INT(nx_stars(&x, F, "D", "Implied", "T", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_tv(&x, T, tid, tv_peer, "EIDW_TWR"));
    T_ASSERT(nx_tv(&x, A, tid, tv_rd, "EIDW_F_APP"));
    T_EQ_INT(nx_stars(&x, T, "T", "Implied", "", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_track_owner(&x, A, tid, "EIDW_TWR", "T"));
    T_ASSERT(raw_owner_is(&x, v2atc, v2c_session(nas_v2c(x.eng[T])))); /* a plain v2 controller sees it */

    T_CASE("nas 6d: ** takes a point-out as an accepted handoff");
    T_EQ_INT(nx_stars(&x, T, "T", "Implied", "1A*", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_tv(&x, A, tid, tv_po, "Pending"));
    T_EQ_INT(nx_stars(&x, A, "A", "Implied", "**", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_track_owner(&x, F, tid, "EIDW_APP", "A"));

    T_CASE("nas 6d: scratchpad entries undo; the plaintext controller sees each");
    T_EQ_INT(nx_stars(&x, A, "A", "Implied", "RNV", tid, err, sizeof err), 0);
    T_ASSERT(nx_tv(&x, F, tid, tv_sp1, "RNV"));
    T_EQ_INT(nx_stars(&x, A, "A", "Implied", "SUR", tid, err, sizeof err), 0);
    T_ASSERT(nx_tv(&x, F, tid, tv_sp1, "SUR"));
    T_EQ_INT(nx_stars(&x, A, "A", "Implied", "SUR", tid, err, sizeof err), 0);
    T_ASSERT(nx_tv(&x, F, tid, tv_sp1, "RNV"));
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_APP:@94835:SC:EIN123:RNV"));
    T_EQ_INT(nx_stars(&x, A, "A", "MultiFunc", "Y+AB", tid, err, sizeof err), 0);
    T_ASSERT(nx_tv(&x, T, tid, tv_sp2, "AB"));

    T_CASE("nas 6d: temporary, reported and requested altitudes");
    T_EQ_INT(nx_stars(&x, A, "A", "Implied", "+080", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    k = 80;
    T_ASSERT(nx_tv(&x, F, tid, tv_temp, &k));
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_APP:@94835:TA:EIN123:8000"));
    T_EQ_INT(nx_stars(&x, A, "A", "Implied", "090", tid, err, sizeof err), 0);
    T_EQ_STR(err, "ILL FNCT"); /* Mode C reports it */
    T_EQ_INT(nx_stars(&x, A, "A", "MultiFunc", "M", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    k = 1;
    T_ASSERT(nx_tv(&x, F, tid, tv_modec_off, &k));
    T_EQ_INT(nx_stars(&x, A, "A", "Implied", "090", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    k = 90;
    T_ASSERT(nx_tv(&x, T, tid, tv_rep, &k));
    T_EQ_INT(nx_stars(&x, A, "A", "Implied", "++330", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_tv(&x, F, tid, tv_req, NULL));
    T_ASSERT(nx_line(&x, &fsd, "$AMEIDW_APP:", ":33000:"));

    T_CASE("nas 6d: type, voice, special codes, conflict alerts and the global leader");
    T_EQ_INT(nx_stars(&x, A, "A", "Implied", "B738/L", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_line(&x, &fsd, "$AMEIDW_APP:", "B738"));
    T_EQ_INT(nx_stars(&x, A, "A", "VfrPlan", "T", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_tv(&x, F, tid, tv_voice, "TextOnly"));
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_APP:@94835:VT:EIN123:t"));
    T_EQ_INT(nx_stars(&x, A, "A", "Implied", "MI", tid, err, sizeof err), 0);
    T_ASSERT(nx_tv(&x, F, tid, tv_spcs, "MI"));
    T_EQ_INT(nx_stars(&x, A, "A", "ConflictAlert", "K", tid, err, sizeof err), 0);
    k = 1;
    T_ASSERT(nx_tv(&x, T, tid, tv_ca_off, &k));
    T_EQ_INT(nx_stars(&x, A, "A", "MultiFunc", "L66", tid, err, sizeof err), 0);
    T_ASSERT(nx_tv(&x, F, tid, tv_gleader, "E"));

    T_CASE("nas 6d: a forced quick look shows at the TCP named until it clicks the track");
    T_EQ_INT(nx_stars(&x, A, "A", "Implied", "**1D", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_tv(&x, F, tid, tv_forced, "dub-tcp-1d"));
    T_EQ_INT(nx_stars(&x, F, "D", "Implied", "", tid, err, sizeof err), 0);
    T_ASSERT(nx_tv(&x, A, tid, tv_unforced, NULL));

    T_CASE("nas 6d: basic consolidation sends handoffs to the receiver; full moves the tracks");
    T_EQ_INT(nx_stars(&x, T, "T", "MultiFunc", "C1D1T", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");
    nx_spin(&x, 300);
    T_EQ_INT(nx_stars(&x, A, "A", "Implied", "T", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_tv(&x, T, tid, tv_peer, "EIDW_F_APP")); /* 1T is worked at 1D */
    T_EQ_INT(nx_stars(&x, A, "A", "Handoff", "", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_tv(&x, F, tid, tv_peer, ""));
    T_EQ_INT(nx_stars(&x, T, "T", "MultiFunc", "C", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");
    nx_spin(&x, 300);
    T_EQ_INT(nx_stars(&x, A, "A", "Implied", "T", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_tv(&x, T, tid, tv_peer, "EIDW_TWR"));
    T_EQ_INT(nx_stars(&x, T, "T", "Handoff", "", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_track_owner(&x, A, tid, "EIDW_TWR", "T"));
    T_EQ_INT(nx_stars(&x, A, "A", "MultiFunc", "C1A1T+", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_track_owner(&x, F, tid, "EIDW_APP", "A"));
    T_EQ_INT(nx_stars(&x, T, "T", "MultiFunc", "C", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");

    T_CASE("nas 6d: a handoff to a plaintext controller by callsign and back");
    T_EQ_INT(nx_stars(&x, A, "A", "Implied", "EIDW_DEL", tid, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_expect(&x, &fsd, "$HOEIDW_APP:EIDW_DEL:EIN123"));
    tc_send(&x.e, &fsd, "$HAEIDW_DEL:EIDW_APP:EIN123");
    T_ASSERT(nx_track_owner(&x, A, tid, "EIDW_DEL", NULL));
    tc_send(&x.e, &fsd, "$HOEIDW_DEL:EIDW_APP:EIN123");
    T_ASSERT(nx_tv(&x, A, tid, tv_peer, "EIDW_APP"));
    T_EQ_INT(nx_stars(&x, A, "A", "Handoff", "EIN123", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_track_owner(&x, F, tid, "EIDW_APP", "A"));

    T_CASE("nas 6d: a coordination list entry through each state, at the sender and the receiver");
    T_EQ_INT(nx_stars(&x, T, "T", "Coordination", "EIN200", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_coord(&x, A, "EIN200", "Unacknowledged"));
    T_ASSERT(nx_coord(&x, T, "SUR", "Unacknowledged")); /* the exit fix */
    T_EQ_INT(nx_stars(&x, F, "D", "Coordination", "EIN200", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "ILL FNCT"); /* 1D has no coordination list */
    T_EQ_INT(nx_stars(&x, A, "A", "Coordination", "", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_coord(&x, T, "EIN200", "Acknowledged"));
    T_ASSERT(nx_coord(&x, T, "EIN200", "DepartureExpirationWarning"));
    T_ASSERT(nx_coord(&x, A, "EIN200", "VoidUnacknowledged"));
    T_EQ_INT(nx_stars(&x, T, "T", "Coordination", "EIN200 /", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_coord(&x, A, "EIN200", "Recalled"));
    T_ASSERT(nx_coord(&x, T, "EIN200", "Unsent"));
    T_EQ_INT(nx_stars(&x, T, "T", "Coordination", "EIN200 RWY 28", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_coord(&x, T, "RWY 28", "Unsent"));
    T_EQ_INT(nx_stars(&x, A, "A", "Coordination", "P1 A*", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_EQ_INT(nx_stars(&x, T, "T", "Coordination", "EIN200 /", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_coord(&x, A, "RWY 28", "Unacknowledged")); /* text needs a person */
    T_EQ_INT(nx_stars(&x, T, "T", "Coordination", "EIN200", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_EQ_INT(nx_stars(&x, T, "T", "Coordination", "EIN200", NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_coord(&x, A, "EIN200", "Acknowledged")); /* released automatically */

    T_CASE("nas 6i: both displays leave a vacated TCP unassigned in manual mode");
    nx_end(&x, F);
    nx_spin(&x, 300);
    for (i = 0; i < 2; i++) {
        int display = i == 0 ? A : T;
        nc_call *msg;
        char target[24];
        nx_sub(&x, display, "StarsConsolidation", "DUB");
        msg = nc_wait(&x.hub[display], "ReceiveStarsConsolidationItems", 2000);
        T_ASSERT(msg != NULL && consol_owner(msg, "dub-tcp-1d", target) == 0 && !target[0]);
    }

    T_CASE("nas 6d: an unsupported data block: made, moved, joined to its track");
    T_EQ_INT(nx_start(&x, F, "EISN", "DUB", "dub-dir", "Controller", "Controller1"), 3);
    nx_activate(&x, F, 119550000);
    nx_sub(&x, F, "StarsTracks", "DUB");
    there.track = NULL;
    there.lat = 53.5;
    there.lon = -6.3;
    T_EQ_INT(nx_stars_at(&x, A, "A", "Implied", "EIN200", &there, NULL, err, sizeof err), 0);
    T_EQ_STR(err, "");
    {
        double ll[2] = {53.5, -6.3};
        T_ASSERT(nx_track_aid(&x, F, "EIN200", tv_unsup_at, ll, &v));
    }
    snprintf(bid, sizeof bid, "%s", v.id);
    here.track = NULL;
    here.lat = 53.45;
    here.lon = -6.2;
    on.track = bid;
    T_EQ_INT(nx_stars_at(&x, F, "D", "TrackReposition", "", &on, &here, err, sizeof err), 0);
    T_EQ_STR(err, "ILL TRK"); /* not F's */
    T_EQ_INT(nx_stars_at(&x, A, "A", "TrackReposition", "", &on, &here, err, sizeof err), 0);
    T_EQ_STR(err, "");
    {
        double ll[2] = {53.45, -6.2};
        T_ASSERT(nx_track_aid(&x, F, "EIN200", tv_unsup_at, ll, &v));
    }
    T_EQ_INT(nx_stars_at(&x, A, "A", "Implied", "EIN200", &there, NULL, err, sizeof err), 0);
    T_EQ_STR(err, ""); /* several blocks for one flight */
    {
        char gid[17];
        nx_click g;
        nas_hex64(gid, v2c_session(x.raw[gnd]));
        g.track = gid;
        g.lat = g.lon = 0;
        T_EQ_INT(nx_stars_at(&x, A, "A", "TrackReposition", "", &on, &g, err, sizeof err), 0);
        T_EQ_STR(err, "");
        T_ASSERT(nx_track_owner(&x, F, gid, "EIDW_APP", "A"));
        T_ASSERT(nx_call_has(&x, F, "DeleteStarsTracks", bid, (const char *)NULL));
    }

    for (i = 0; i < x.neng; i++) {
        nc_close(&x.hub[i]);
        x.hub_on[i] = 0;
    }
    for (i = 0; i < x.neng; i++)
        nas_free(x.eng[i]);
    x.neng = 0;
    for (i = 0; i < x.nraw; i++)
        v2c_free(x.raw[i]);
    x.nraw = 0;
    tc_close(&fsd);
    nx_stop(&x);
    nx_data_free(&x);
    buf_free(&a);
}

/* ---- 6e: STARS automation ----------------------------------------------------------------- */

#define NX_MOVE_MS 45000 /* a target moved miles converges on its new place for a while */

/* A target at lat, lon, alt_ft, heading hdg (degrees true), squawking code
 * (octal) with Mode C, not moving. */
static void nx_put(nx *x, int i, double lat, double lon, int alt_ft, double hdg, unsigned code)
{
    v2_motion m;
    memset(&m, 0, sizeof m);
    m.kind = V2_MODEL_FULL;
    m.lat = deg_lat(lat);
    m.lon = deg_lon(lon);
    m.alt = (int32_t)lround(alt_ft * 30.48);
    m.hdg = (uint16_t)lround(fmod(hdg, 360.0) * 65536.0 / 360.0);
    m.disc.xpdr_code = (uint16_t)code;
    m.disc.xpdr_mode = V2_XPDR_MODE_C;
    nx_own(x, i, &m);
}

/* The point nm out on EIDW 28L's extended centreline. */
static void nx_final(double nm, double *lat, double *lon)
{
    double brg = (275.3 + 180.0) * 3.14159265358979323846 / 180.0;
    *lat = 53.4213 + nm * cos(brg) / 60.0;
    *lon = -6.2505 + nm * sin(brg) / (60.0 * cos(53.4213 * 3.14159265358979323846 / 180.0));
}

/* An engine stops dead: nothing of it runs, and its session goes quiet. */
static void nx_freeze(nx *x, int i)
{
    const udp_sock *u = v2c_socket(nas_v2c(x->eng[i]));
    if (u != NULL)
        loop_remove(x->e.l, u->fd);
    x->frozen[i] = 1;
}

/* A topic's whole state as the display gets it on subscribing: the first
 * call of target after a fresh subscription. NULL none. */
static nc_call *nx_snapshot(nx *x, int i, const char *category, const char *target)
{
    buf a;
    size_t from, k;
    nc *c = &x->hub[i];
    buf_init(&a, 256);
    topic(&a, category, "DUB");
    (void)nc_invoke(c, "Unsubscribe", &a, 1, 3000);
    from = c->ncalls;
    if (nc_invoke(c, "Subscribe", &a, 1, 3000) != 2) {
        buf_free(&a);
        return NULL;
    }
    buf_free(&a);
    for (k = 0; k < 50; k++) {
        size_t j;
        if (c->ncalls < from) /* the list was compacted: look at all of it */
            from = 0;
        for (j = from; j < c->ncalls; j++)
            if (strcmp(c->calls[j].target, target) == 0)
                return &c->calls[j];
        nx_pump(x, 2);
        nc_read(c);
    }
    return NULL;
}

/* The line number engine i's display shows for aid (0 none), -1 no answer. */
static int nx_line_now(nx *x, int i, const char *aid)
{
    nc_call *k = nx_snapshot(x, i, "StarsLineNumbers", "ReceiveStarsLineNumbers");
    mp_reader r;
    uint32_t n, m, j;
    if (k == NULL)
        return -1;
    mp_reader_init(&r, k->args.p, k->args.len);
    if (mp_read_array(&r, &n) != 0 || n != 2 || mp_skip(&r) != 0 || mp_read_array(&r, &m) != 0)
        return -1;
    for (j = 0; j < m; j++) {
        uint32_t f;
        char id[16];
        int64_t v;
        if (mp_read_array(&r, &f) != 0 || f != 2 || mp_read_cstr(&r, id, sizeof id) != 0 || mp_read_i64(&r, &v) != 0)
            return -1;
        if (strcmp(id, aid) == 0)
            return (int)v;
    }
    return 0;
}

/* Wait (up to ms) until engine i shows a line number for aid (want: that
 * one, 0 any; -1 none at all). The number, or -2. */
static int nx_lnum(nx *x, int i, const char *aid, int want, int ms)
{
    long long end = loop_now_ms() + ms;
    do {
        int n = nx_line_now(x, i, aid);
        if (want > 0 ? n == want : want == 0 ? n > 0 : n == 0)
            return n;
        nx_spin(x, 250);
    } while (loop_now_ms() < end);
    return -2;
}

/* Does engine i's display list a conflict between tracks a and b (the
 * pair's id in id)? want 1: wait until listed, 0: until not. */
static int nx_conflict(nx *x, int i, const char *a, const char *b, int want, char *id, size_t cap)
{
    long long end = loop_now_ms() + NX_MOVE_MS;
    do {
        nc_call *k = nx_snapshot(x, i, "StarsShortTermConflicts", "ReceiveStarsShortTermConflicts");
        mp_reader r;
        uint32_t n, m, j;
        int found = 0;
        if (k != NULL) {
            mp_reader_init(&r, k->args.p, k->args.len);
            if (mp_read_array(&r, &n) == 0 && n == 2 && mp_skip(&r) == 0 && mp_read_array(&r, &m) == 0)
                for (j = 0; j < m; j++) {
                    uint32_t f;
                    char cid[40], ta[24], tb[24];
                    int ack;
                    if (mp_read_array(&r, &f) != 0 || f != 4 || mp_read_cstr(&r, cid, sizeof cid) != 0 ||
                        mp_read_cstr(&r, ta, sizeof ta) != 0 || mp_read_cstr(&r, tb, sizeof tb) != 0 ||
                        mp_read_bool(&r, &ack) != 0)
                        break;
                    if ((strcmp(ta, a) == 0 && strcmp(tb, b) == 0) || (strcmp(ta, b) == 0 && strcmp(tb, a) == 0)) {
                        found = 1;
                        if (id != NULL)
                            snprintf(id, cap, "%s", cid);
                    }
                }
            if (found == want)
                return 1;
        }
        nx_spin(x, 250);
    } while (loop_now_ms() < end);
    return 0;
}

/* nx_tv after a target jumped: what others see of it glides there. */
static int nx_tv_moved(nx *x, int i, const char *tid, tview_ok ok, const void *arg)
{
    long long end = loop_now_ms() + NX_MOVE_MS;
    tview v;
    while (loop_now_ms() < end)
        if (wait_track(&x->hub[i], tid, ok, arg, &v))
            return 1;
    return 0;
}

static int tv_coast(const tview *v, const void *a) { return strcmp(v->coast, a) == 0; }
static int tv_atpa(const tview *v, const void *a)
{
    const char *const *w = a; /* type, target */
    return strcmp(v->tpa, w[0]) == 0 && strcmp(v->atpa_target, w[1]) == 0;
}
static int tv_adsb(const tview *v, const void *a) { return v->adsb == *(const int *)a; }

/* The STARS automation (phase 6e): two engines on DUB (1A, 1D) beside a
 * plaintext and a plain v2 controller. */
static void test_stars6e(void)
{
    nx x;
    fsd_config fc;
    v2srv_config vc;
    noise_keypair key;
    uint8_t priv[32];
    tclient fsd;
    buf a;
    char tid[17], tid2[17], rid[17], sid[17], err[64], caid[40], caid2[40];
    int A, D, p1, p2, p3, p4, dep, v2atc, i, n1, n2, n3, nn, sc_seen;
    double lat, lon;
    memset(&x, 0, sizeof x);
    buf_init(&a, 1u << 16);

    T_CASE("nas 6e: two STARS engines on DUB (1A, 1D), a plaintext and a plain v2 controller");
    T_EQ_INT(nx_data(&x), 0);
    T_EQ_INT(nx_navdata(&x), 0);
    env_config(&fc);
    fc.auth = n_auth;
    T_EQ_INT(env_start_cfg(&x.e, &fc), 0);
    memset(priv, 7, sizeof priv);
    noise_keypair_from_private(&key, priv);
    v2srv_config_defaults(&vc);
    vc.listen = "127.0.0.1:0";
    vc.key = key;
    vc.auth = n_auth;
    vc.build_threads = 1;
    vc.max_per_ip = 0;
    vc.login_burst = 0;
    vc.facility_dir = x.dir; /* the server runs the facility's automation */
    vc.stars_coast_list_ms = 3000;
    vc.stars_coast_keep_ms = 6000;
    vc.stars_line_hold_ms = 120000;
    x.v = nx_server(&x, &vc);
    T_ASSERT(x.v != NULL);
    if (x.v == NULL) {
        nx_stop(&x);
        nx_data_free(&x);
        buf_free(&a);
        return;
    }
    login_atc(&x.e, &fsd, "EIDW_DEL", 1009, 5);
    pump(&x.e, 5);
    tc_send(&x.e, &fsd, "%EIDW_DEL:21900:2:50:5:53.42130:-6.27010:0");
    p1 = nx_raw(&x, V2_ROLE_PILOT, 1003, "EIN123", 0);
    p2 = nx_raw(&x, V2_ROLE_PILOT, 1011, "EIN456", 0);
    p3 = nx_raw(&x, V2_ROLE_PILOT, 1012, "RYR1", 0);
    dep = nx_raw(&x, V2_ROLE_PILOT, 1013, "EIN200", 0);
    v2atc = nx_raw(&x, V2_ROLE_ATC, 1004, "EIDW_X_DEL", V2_CAP_ATC_TRACKS);
    for (i = 0; i < x.nraw; i++)
        T_ASSERT(nx_until(&x, &x.ev[i].online, 1));
    {
        v2_msg m;
        v2_motion mo;
        v2_msg_init(&m, V2_MSG_ATC_CONFIG);
        m.u.atc_config.facility = 2;
        m.u.atc_config.range_nm = 50;
        m.u.atc_config.nfreq = 1;
        m.u.atc_config.freq_khz[0] = 121875;
        T_EQ_INT(v2c_send(x.raw[v2atc], &m), 0);
        memset(&mo, 0, sizeof mo);
        mo.kind = V2_MODEL_STATIC;
        mo.lat = deg_lat(53.4213);
        mo.lon = deg_lon(-6.2701);
        nx_own(&x, v2atc, &mo);
    }
    /* all four on the ground at the field first: proposed departures */
    nx_ground(&x, p1, 53.4260, -6.2500, 1);
    nx_ground(&x, p2, 53.4262, -6.2500, 1);
    nx_ground(&x, p3, 53.4264, -6.2500, 1);
    nx_ground(&x, dep, 53.4260, -6.2500, 1);
    x.own[p2].disc.xpdr_code = 02001;
    nx_own(&x, p2, &x.own[p2]);
    x.own[p3].disc.xpdr_code = 02002;
    nx_own(&x, p3, &x.own[p3]);
    nx_file(&x, p1, "I", "N0450F350 SUROX UL975 LAPEN DCT", "PBN/A1B1");
    nx_file_alt(&x, p2, "I", "SUROX UL975 LAPEN", "PBN/A1B1", "FL240");
    nx_file(&x, p3, "I", "SUROX UL975 LAPEN", "PBN/A1B1");
    nx_file(&x, dep, "I", "SUROX UL975 LAPEN", "PBN/A1B1");
    T_ASSERT(nx_expect(&x, &fsd, "$FPEIN123:"));
    T_ASSERT(nx_expect(&x, &fsd, "$FPEIN456:"));
    T_ASSERT(nx_expect(&x, &fsd, "$FPRYR1:"));
    T_ASSERT(nx_expect(&x, &fsd, "$FPEIN200:"));
    /* the codes they squawk are the assigned ones: the tracks are associated */
    tc_send(&x.e, &fsd, "$CQEIDW_DEL:@94835:BC:EIN123:2000");
    tc_send(&x.e, &fsd, "$CQEIDW_DEL:@94835:BC:EIN456:2001");
    tc_send(&x.e, &fsd, "$CQEIDW_DEL:@94835:BC:RYR1:2002");
    nas_hex64(tid, v2c_session(x.raw[p1]));
    nas_hex64(rid, v2c_session(x.raw[p3]));
    nas_hex64(sid, v2c_session(x.raw[p2]));
    A = nx_engine(&x, 1000);
    D = nx_engine(&x, 1007);
    T_EQ_INT(nx_start(&x, A, "EISN", "DUB", "dub-app", "Controller", "Supervisor"), 3);
    T_EQ_INT(nx_start(&x, D, "EISN", "DUB", "dub-dir", "Controller", "Controller1"), 3);
    nx_activate(&x, A, 121100000);
    nx_activate(&x, D, 119550000);
    nx_sub(&x, A, "StarsTracks", "DUB");
    nx_sub(&x, D, "StarsTracks", "DUB");
    T_ASSERT(nx_tv(&x, A, tid, tv_any, NULL));
    T_ASSERT(nx_tv(&x, D, rid, tv_any, NULL));
    sc_seen = nx_line(&x, &fsd, "$CQ", ":SC:EIN456:SUR");

    T_CASE("nas 6e: line numbers: every flight on a list gets one, the same at both engines");
    /* proposed departures from an SSA airport are on the TAB list */
    n1 = nx_lnum(&x, A, "EIN123", 0, NX_WAIT_MS);
    n2 = nx_lnum(&x, A, "EIN456", 0, NX_WAIT_MS);
    n3 = nx_lnum(&x, A, "RYR1", 0, NX_WAIT_MS);
    nn = nx_lnum(&x, A, "EIN200", 0, NX_WAIT_MS);
    T_ASSERT(n1 >= 1 && n1 <= 4 && n2 >= 1 && n2 <= 4 && n3 >= 1 && n3 <= 4 && nn >= 1 && nn <= 4);
    T_ASSERT(n1 != n2 && n1 != n3 && n2 != n3 && nn != n1 && nn != n2 && nn != n3);
    T_EQ_INT(nx_lnum(&x, D, "EIN123", n1, NX_WAIT_MS), n1);
    T_EQ_INT(nx_lnum(&x, D, "EIN456", n2, NX_WAIT_MS), n2);
    T_EQ_INT(nx_lnum(&x, D, "RYR1", n3, NX_WAIT_MS), n3);
    T_EQ_INT(nx_lnum(&x, D, "EIN200", nn, NX_WAIT_MS), nn);
    /* then airborne miles away (not departures seen lifting off): EIN123 and
     * RYR1 north-east of the field, EIN456 well apart. Off the TAB list now,
     * they keep their numbers for the hold. */
    nx_put(&x, p1, 53.4800, -6.1500, 5000, 90.0, 02000);
    nx_put(&x, p2, 53.6000, -6.0000, 9000, 90.0, 02001);
    nx_put(&x, p3, 53.5500, -6.1500, 7000, 90.0, 02002);

    T_CASE("nas 6e: F3 needs an associated track; a line number is a flight id");
    {
        char num[4];
        snprintf(num, sizeof num, "%d", n1);
        T_EQ_INT(nx_init_cs(&x, A, "A", num, err, sizeof err), 0);
        T_EQ_STR(err, "");
        T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_APP:@94835:IT:EIN123"));
        T_ASSERT(nx_track_owner(&x, D, tid, "EIDW_APP", "A"));
        T_EQ_INT(nx_lnum(&x, D, "EIN123", n1, NX_WAIT_MS), n1); /* tracked now, the same number */
    }
    {
        int adsb = 1;
        T_ASSERT(nx_tv(&x, D, tid, tv_adsb, &adsb)); /* a transponder on: an ADS-B target */
    }

    T_CASE("nas 6e: scratchpad rules fire once, when the flight is associated; FSD sees SC");
    T_ASSERT(sc_seen); /* from the server's automation, as soon as it was associated */
    T_EQ_INT(nx_init_cs(&x, A, "A", "EIN456", err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_APP:@94835:IT:EIN456"));
    T_ASSERT(nx_tv(&x, D, sid, tv_sp1, "SUR"));
    T_ASSERT(nx_tv(&x, D, sid, tv_sp2, "240")); /* the secondary rule: ### the cruise level */
    T_ASSERT(nx_tv(&x, A, tid, tv_sp2, "350"));  /* EIN123 at FL350: the primary rule's ceiling is 250 */
    T_ASSERT(nx_tv(&x, A, tid, tv_sp1, ""));
    T_EQ_INT(nx_stars(&x, A, "A", "Implied", ".", sid, err, sizeof err), 0); /* cleared: it stays cleared */
    T_EQ_STR(err, "");
    T_ASSERT(nx_tv(&x, D, sid, tv_sp1, ""));
    nx_spin(&x, 3000);
    T_ASSERT(!nx_saw(&fsd, "SC:EIN456:SUR"));
    T_ASSERT(nx_tv(&x, A, sid, tv_sp1, ""));

    T_CASE("nas 6e: a conflict alert: both engines list the same pair, and it clears");
    {
        double plat, plon;
        /* RYR1 a mile east of EIN123 at its level */
        plat = 53.4800;
        plon = -6.1500 + 1.0 / (60.0 * cos(53.48 * 3.14159265358979323846 / 180.0));
        nx_put(&x, p3, plat, plon, 5200, 90.0, 02002);
        T_ASSERT(nx_conflict(&x, A, tid, rid, 1, caid, sizeof caid));
        T_ASSERT(nx_conflict(&x, D, tid, rid, 1, caid2, sizeof caid2));
        T_EQ_STR(caid, caid2);
        /* the plain v2 and FSD controllers' traffic is the same targets: nothing for them to do */
        nx_put(&x, p3, plat, plon, 6500, 90.0, 02002); /* 1,500 ft apart */
        T_ASSERT(nx_conflict(&x, A, tid, rid, 0, NULL, 0));
        T_ASSERT(nx_conflict(&x, D, tid, rid, 0, NULL, 0));
    }

    T_CASE("nas 6e: on final the conflict alert is suppressed and ATPA alerts, the same at both engines");
    {
        const char *want[2];
        nx_final(6.0, &lat, &lon);
        nx_put(&x, p3, lat, lon, 2000, 275.3, 02002); /* the lead, 6 nm out */
        nx_final(8.0, &lat, &lon);
        nx_put(&x, p1, lat, lon, 2600, 275.3, 02000); /* EIN123 2 nm behind it, 600 ft above */
        want[0] = "AtpaAlertCone";
        want[1] = rid;
        T_ASSERT(nx_tv_moved(&x, A, tid, tv_atpa, want));
        T_ASSERT(nx_tv_moved(&x, D, tid, tv_atpa, want));
        {
            tview v;
            T_ASSERT(wait_track(&x.hub[D], tid, tv_atpa, want, &v));
            T_ASSERT(v.atpa_sep > 2.49 && v.atpa_sep < 2.51); /* A320s inside 10 nm: 2.5 nm */
            T_EQ_STR(v.atpa_alert, "1D,1T");
            T_EQ_STR(v.atpa_monitor, "1D");
        }
        T_ASSERT(nx_conflict(&x, A, tid, rid, 0, NULL, 0)); /* inside the suppression zone */
        /* 5 nm behind: monitored only */
        nx_final(11.0, &lat, &lon);
        nx_put(&x, p1, lat, lon, 3500, 275.3, 02000);
        want[0] = "AtpaMonitorCone";
        T_ASSERT(nx_tv_moved(&x, A, tid, tv_atpa, want));
        T_ASSERT(nx_tv_moved(&x, D, tid, tv_atpa, want));
        want[0] = "";
        want[1] = "";
        nx_put(&x, p1, 53.4800, -6.1500, 5000, 90.0, 02000); /* off the final: no cone */
        T_ASSERT(nx_tv_moved(&x, D, tid, tv_atpa, want));
        nx_put(&x, p3, 53.5500, -6.1500, 7000, 90.0, 02002);
    }

    T_CASE("nas 6e: a code assigned at an engine: that controller acquires the departure");
    {
        long long end;
        int code = -1;
        nc_clear(&x.hub[A]);
        nx_sub(&x, A, "FlightPlans", "DUB");
        buf_reset(&a);
        mp_str(&a, "EIN200");
        T_EQ_INT(nc_invoke(&x.hub[A], "RequestNewBeaconCode", &a, 1, 3000), 2);
        end = loop_now_ms() + NX_WAIT_MS;
        while (loop_now_ms() < end && code < 0) {
            nc_call *k = nc_wait(&x.hub[A], "ReceiveFlightPlans", 200);
            int c;
            if (k != NULL && bhas(&k->args, "EIN200") && (c = plan_beacon(k)) >= 4601)
                code = c;
        }
        T_ASSERT(code >= 4601 && code <= 4677);
        x.own[dep].disc.xpdr_code = (uint16_t)(((code / 1000) % 10) << 9 | ((code / 100) % 10) << 6 |
                                               ((code / 10) % 10) << 3 | (code % 10));
        nx_own(&x, dep, &x.own[dep]);
        nx_spin(&x, 1500);
        nx_ground(&x, dep, 53.4260, -6.2600, 0); /* lifts off */
        x.own[dep].disc.xpdr_code = (uint16_t)(((code / 1000) % 10) << 9 | ((code / 100) % 10) << 6 |
                                               ((code / 10) % 10) << 3 | (code % 10));
        nx_own(&x, dep, &x.own[dep]);
        T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_APP:@94835:IT:EIN200"));
    }

    T_CASE("nas 6e: a coasting track: shown at both engines, then on the Coast/Suspend list, then gone");
    v2c_stop(x.raw[p1], tp_driver_now()); /* EIN123's pilot drops */
    x.has_own[p1] = 0;
    T_ASSERT(nx_tv(&x, A, tid, tv_coast, "Phase1"));
    T_ASSERT(nx_tv(&x, D, tid, tv_coast, "Phase1"));
    T_ASSERT(nx_tv(&x, D, tid, tv_owner, "EIDW_APP"));
    T_ASSERT(nx_tv(&x, A, tid, tv_coast, "Phase2")); /* after 3 s here (30 s by default) */
    T_ASSERT(nx_tv(&x, D, tid, tv_coast, "Phase2"));
    T_EQ_INT(nx_lnum(&x, D, "EIN123", n1, NX_WAIT_MS), n1); /* the coasting flight keeps its number */
    T_ASSERT(nx_call_has(&x, D, "DeleteStarsTracks", tid, (const char *)NULL)); /* 6 s on the list here */

    T_CASE("nas 6e: a coasting track re-correlates with its flight squawking the assigned code");
    /* back after the coast ended: a new track, started by hand */
    p1 = nx_raw(&x, V2_ROLE_PILOT, 1003, "EIN123", 0);
    T_ASSERT(nx_until(&x, &x.ev[p1].online, 1));
    nx_put(&x, p1, 53.4800, -6.1500, 5000, 90.0, 02000);
    T_ASSERT(nx_until(&x, &x.ev[p1].plans, 1)); /* the stored plan relinks */
    T_ASSERT(nx_expect(&x, &fsd, "$FPEIN123:"));
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_DEL:@94835:BC:EIN123:2000")); /* its code back too */
    nas_hex64(tid2, v2c_session(x.raw[p1]));
    T_ASSERT(nx_tv(&x, A, tid2, tv_any, NULL));
    T_EQ_INT(nx_init(&x, A, "A", err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_ASSERT(nx_track_owner(&x, D, tid2, "EIDW_APP", "A"));
    nx_spin(&x, 2500); /* the automation's passes have seen it */
    T_EQ_INT(nx_stars(&x, A, "A", "Implied", "+X7", tid2, err, sizeof err), 0); /* scratchpad 2 */
    T_ASSERT(nx_tv(&x, D, tid2, tv_sp2, "X7"));
    /* dropped again, back within the coast: the track is ours again with its data */
    v2c_stop(x.raw[p1], tp_driver_now());
    x.has_own[p1] = 0;
    T_ASSERT(nx_tv(&x, D, tid2, tv_coast, "Phase1"));
    p1 = nx_raw(&x, V2_ROLE_PILOT, 1003, "EIN123", 0);
    T_ASSERT(nx_until(&x, &x.ev[p1].online, 1));
    nx_put(&x, p1, 53.4800, -6.1500, 5000, 90.0, 02000);
    T_ASSERT(nx_until(&x, &x.ev[p1].plans, 1)); /* the stored plan relinks */
    nas_hex64(tid, v2c_session(x.raw[p1]));
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_APP:@94835:IT:EIN123"));
    T_ASSERT(nx_track_owner(&x, D, tid, "EIDW_APP", "A"));
    T_ASSERT(nx_tv(&x, D, tid, tv_sp2, "X7"));
    T_ASSERT(nx_call_has(&x, D, "DeleteStarsTracks", tid2, (const char *)NULL));
    T_ASSERT(raw_owner_is(&x, v2atc, v2c_session(nas_v2c(x.eng[A])))); /* a plain v2 controller sees the owner */

    T_CASE("nas 6e: an engine stops dead: the automation runs on (the server's), no number changes");
    {
        long long t0, took = -1;
        nx_freeze(&x, A);
        t0 = loop_now_ms();
        p4 = nx_raw(&x, V2_ROLE_PILOT, 1014, "EIN789", 0);
        T_ASSERT(nx_until(&x, &x.ev[p4].online, 1));
        nx_ground(&x, p4, 53.4260, -6.2500, 1);
        nx_file(&x, p4, "I", "SUROX UL975 LAPEN", "PBN/A1B1");
        {
            int got = nx_lnum(&x, D, "EIN789", 0, NX_WAIT_MS);
            if (got > 0)
                took = loop_now_ms() - t0;
            T_ASSERT(got > 0 && got != n1 && got != n2 && got != nn);
        }
        T_ASSERT(took >= 0 && took <= 5000); /* the next pass: nothing waits for an engine */
        T_EQ_INT(nx_lnum(&x, D, "EIN123", n1, NX_WAIT_MS), n1);
        T_EQ_INT(nx_lnum(&x, D, "EIN456", n2, NX_WAIT_MS), n2);
        T_EQ_INT(nx_lnum(&x, D, "EIN200", nn, NX_WAIT_MS), nn);
    }

    for (i = 0; i < x.neng; i++) {
        nc_close(&x.hub[i]);
        x.hub_on[i] = 0;
    }
    for (i = 0; i < x.neng; i++)
        nas_free(x.eng[i]);
    x.neng = 0;
    memset(x.frozen, 0, sizeof x.frozen);
    for (i = 0; i < x.nraw; i++)
        v2c_free(x.raw[i]);
    x.nraw = 0;
    tc_close(&fsd);
    nx_stop(&x);
    nx_data_free(&x);
    buf_free(&a);
}

static int nx_rec_at(nx *x, const char *fac, uint8_t kind, const char *key, int present, uint8_t *val, size_t cap,
                     size_t *n);

/* ---- 6h: the automation with no engine online ------------------------------------------------ */

/* A record on the server: present (1) or gone (0) within the wait. With
 * val: its value (cap bytes; *n its length). */
static int nx_rec(nx *x, const char *fac, uint8_t kind, const char *key, int present, uint8_t *val, size_t cap,
                  size_t *n)
{
    return nx_rec_at(x, fac, kind, key, present, val, cap, n);
}

static int nx_rec_at(nx *x, const char *fac, uint8_t kind, const char *key, int present, uint8_t *val, size_t cap,
                     size_t *n)
{
    long long end = loop_now_ms() + NX_MOVE_MS; /* a target moved miles converges on its new place */
    uint64_t w;
    size_t k;
    for (;;) {
        int has = v2srv_facility_record(x->v, fac, kind, key, &w, val, cap, n ? n : &k) == 0;
        if (has == present)
            return 1;
        if (loop_now_ms() >= end)
            return 0;
        nx_pump(x, 2);
    }
}

/* A line number on the server (0 none within the wait). */
static int nx_srv_lnum(nx *x, const char *aid)
{
    uint8_t v[64];
    size_t n = 0;
    nas_linerec l;
    if (!nx_rec(x, "DUB", NAS_FK_STARS_LINE, aid, 1, v, sizeof v, &n) ||
        nas_read_linerec(slice_make((const char *)v, n < sizeof v ? n : sizeof v), &l) != 0)
        return 0;
    return l.number;
}

/* A plain v2 controller's ATC_DATA about target. */
static void raw_atc(nx *x, int i, uint8_t op, uint64_t target, const char *text)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_ATC_DATA);
    m.u.atc_data.to.kind = V2_DEST_ATC_NEARBY;
    m.u.atc_data.op = op;
    m.u.atc_data.target = target;
    if (text != NULL) {
        m.u.atc_data.argc = 1;
        m.u.atc_data.argv[0] = slice_cstr(text);
    }
    T_EQ_INT(v2c_send(x->raw[i], &m), 0);
}

static int raw_op_count(nx *x, int i, uint8_t op, int want)
{
    long long end = loop_now_ms() + NX_WAIT_MS;
    while (x->ev[i].atc_ops[op] < want && loop_now_ms() < end)
        nx_pump(x, 2);
    return x->ev[i].atc_ops[op] >= want;
}

/* STARS automation with no NAS-family client online: a plaintext and a
 * plain v2 controller on DUB's positions, the server's facility data. */
static void test_auto_noengine(void)
{
    nx x;
    fsd_config fc;
    v2srv_config vc;
    noise_keypair key;
    uint8_t priv[32];
    tclient fsd;
    char tid[17], tid2[17], ca[40];
    int p1, p2, dep, v2atc, i, n1, n2, nn, k;
    uint64_t me;
    double plat, plon;
    memset(&x, 0, sizeof x);

    T_CASE("nas 6h: no engine: a plaintext EIDW_APP and a plain v2 EIDW_F_APP on DUB");
    T_EQ_INT(nx_data(&x), 0);
    T_EQ_INT(nx_navdata(&x), 0);
    env_config(&fc);
    fc.auth = n_auth;
    T_EQ_INT(env_start_cfg(&x.e, &fc), 0);
    memset(priv, 7, sizeof priv);
    noise_keypair_from_private(&key, priv);
    v2srv_config_defaults(&vc);
    vc.listen = "127.0.0.1:0";
    vc.key = key;
    vc.auth = n_auth;
    vc.build_threads = 1;
    vc.max_per_ip = 0;
    vc.login_burst = 0;
    vc.facility_dir = x.dir;
    vc.stars_coast_list_ms = 3000;
    vc.stars_coast_keep_ms = 6000;
    vc.stars_line_hold_ms = 120000;
    x.v = nx_server(&x, &vc);
    T_ASSERT(x.v != NULL);
    if (x.v == NULL) {
        nx_stop(&x);
        nx_data_free(&x);
        return;
    }
    login_atc(&x.e, &fsd, "EIDW_APP", 1009, 5);
    pump(&x.e, 5);
    tc_send(&x.e, &fsd, "%EIDW_APP:21100:5:50:5:53.42130:-6.27010:0");
    p1 = nx_raw(&x, V2_ROLE_PILOT, 1003, "EIN123", 0);
    p2 = nx_raw(&x, V2_ROLE_PILOT, 1011, "EIN456", 0);
    dep = nx_raw(&x, V2_ROLE_PILOT, 1013, "EIN200", 0);
    v2atc = nx_raw(&x, V2_ROLE_ATC, 1004, "EIDW_F_APP", V2_CAP_ATC_TRACKS);
    for (i = 0; i < x.nraw; i++)
        T_ASSERT(nx_until(&x, &x.ev[i].online, 1));
    me = v2c_session(x.raw[v2atc]);
    {
        v2_msg m;
        v2_motion mo;
        v2_msg_init(&m, V2_MSG_ATC_CONFIG);
        m.u.atc_config.facility = 5;
        m.u.atc_config.range_nm = 50;
        m.u.atc_config.nfreq = 1;
        m.u.atc_config.freq_khz[0] = 119550;
        T_EQ_INT(v2c_send(x.raw[v2atc], &m), 0);
        memset(&mo, 0, sizeof mo);
        mo.kind = V2_MODEL_STATIC;
        mo.lat = deg_lat(53.4213);
        mo.lon = deg_lon(-6.2701);
        nx_own(&x, v2atc, &mo);
    }
    nx_ground(&x, p1, 53.4260, -6.2500, 1);
    nx_ground(&x, p2, 53.4262, -6.2500, 1);
    nx_ground(&x, dep, 53.4264, -6.2500, 1);
    x.own[p2].disc.xpdr_code = 02001;
    nx_own(&x, p2, &x.own[p2]);
    nx_file(&x, p1, "I", "N0450F350 SUROX UL975 LAPEN DCT", "PBN/A1B1");
    nx_file_alt(&x, p2, "I", "SUROX UL975 LAPEN", "PBN/A1B1", "FL240");
    nx_file(&x, dep, "I", "SUROX UL975 LAPEN", "PBN/A1B1");
    T_ASSERT(nx_expect(&x, &fsd, "$FPEIN123:"));
    T_ASSERT(nx_expect(&x, &fsd, "$FPEIN456:"));
    T_ASSERT(nx_expect(&x, &fsd, "$FPEIN200:"));
    nas_hex64(tid, v2c_session(x.raw[p1]));

    T_CASE("nas 6h: no engine: line numbers for the proposed departures, written by the server");
    n1 = nx_srv_lnum(&x, "EIN123");
    n2 = nx_srv_lnum(&x, "EIN456");
    nn = nx_srv_lnum(&x, "EIN200");
    T_ASSERT(n1 >= 1 && n1 <= 3 && n2 >= 1 && n2 <= 3 && nn >= 1 && nn <= 3);
    T_ASSERT(n1 != n2 && n1 != nn && n2 != nn);
    {
        uint64_t w = 1;
        T_EQ_INT(v2srv_facility_record(x.v, "DUB", NAS_FK_STARS_LINE, "EIN123", &w, NULL, 0, NULL), 0);
        T_ASSERT(w == 0);
    }

    T_CASE("nas 6h: no engine: a scratchpad rule fires as the plaintext controller who assigned the code");
    tc_send(&x.e, &fsd, "$CQEIDW_APP:@94835:BC:EIN456:2001");
    T_ASSERT(nx_line(&x, &fsd, "$CQEIDW_APP:@94835:SC:EIN456:", "SUR")); /* told too: it did not send it */
    T_ASSERT(raw_op_count(&x, v2atc, V2_ATC_SCRATCHPAD, 1));
    T_EQ_STR(x.ev[v2atc].sp_arg, "SUR");

    T_CASE("nas 6h: no engine: a departure is acquired by the plain v2 controller who assigned its code");
    raw_atc(&x, v2atc, V2_ATC_BEACON, v2c_session(x.raw[dep]), "4601");
    nx_spin(&x, 500);
    x.own[dep].disc.xpdr_code = 04601;
    nx_own(&x, dep, &x.own[dep]);
    nx_spin(&x, 1500);
    nx_ground(&x, dep, 53.4264, -6.2600, 0); /* lifts off */
    x.own[dep].disc.xpdr_code = 04601;
    nx_own(&x, dep, &x.own[dep]);
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_F_APP:@94835:IT:EIN200"));
    T_ASSERT(raw_owner_is(&x, v2atc, me));
    T_ASSERT(raw_op_count(&x, v2atc, V2_ATC_INIT_TRACK, 1)); /* told: it did not send it */

    T_CASE("nas 6h: no engine: a plain v2 controller's coasting track re-correlates");
    nx_put(&x, p1, 53.4800, -6.1500, 5000, 90.0, 02000);
    tc_send(&x.e, &fsd, "$CQEIDW_APP:@94835:BC:EIN123:2000");
    nx_spin(&x, 500);
    raw_atc(&x, v2atc, V2_ATC_INIT_TRACK, v2c_session(x.raw[p1]), NULL);
    raw_atc(&x, v2atc, V2_ATC_SCRATCHPAD2, v2c_session(x.raw[p1]), "X7");
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_F_APP:@94835:IT:EIN123"));
    nx_spin(&x, 1500);
    k = x.ev[v2atc].atc_ops[V2_ATC_INIT_TRACK];
    x.ev[v2atc].atc_ops[V2_ATC_SCRATCHPAD2] = 0;
    x.ev[v2atc].sp2_arg[0] = '\0';
    v2c_stop(x.raw[p1], tp_driver_now());
    x.has_own[p1] = 0;
    T_ASSERT(nx_rec(&x, "DUB", NAS_FK_STARS_COAST, tid, 1, NULL, 0, NULL));
    T_EQ_INT(nx_srv_lnum(&x, "EIN123"), n1); /* the coasting flight keeps its number */
    p1 = nx_raw(&x, V2_ROLE_PILOT, 1003, "EIN123", 0);
    T_ASSERT(nx_until(&x, &x.ev[p1].online, 1));
    nx_put(&x, p1, 53.4800, -6.1500, 5000, 90.0, 02000); /* the code assigned */
    nas_hex64(tid2, v2c_session(x.raw[p1]));
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_F_APP:@94835:IT:EIN123"));
    T_ASSERT(raw_op_count(&x, v2atc, V2_ATC_INIT_TRACK, k + 1));
    T_ASSERT(raw_owner_is(&x, v2atc, me));
    T_ASSERT(raw_op_count(&x, v2atc, V2_ATC_SCRATCHPAD2, 1));
    T_EQ_STR(x.ev[v2atc].sp2_arg, "X7");
    T_ASSERT(nx_rec(&x, "DUB", NAS_FK_STARS_COAST, tid, 0, NULL, 0, NULL)); /* its coast is over */
    T_EQ_INT(nx_srv_lnum(&x, "EIN123"), n1);

    T_CASE("nas 6h: no engine: a plaintext controller's coasting track re-correlates");
    nx_put(&x, p2, 53.6000, -6.0000, 9000, 90.0, 02001);
    nx_spin(&x, 500);
    tc_send(&x.e, &fsd, "$CQEIDW_APP:@94835:IT:EIN456");
    nx_spin(&x, 1500);
    nas_hex64(tid, v2c_session(x.raw[p2]));
    v2c_stop(x.raw[p2], tp_driver_now());
    x.has_own[p2] = 0;
    T_ASSERT(nx_rec(&x, "DUB", NAS_FK_STARS_COAST, tid, 1, NULL, 0, NULL));
    p2 = nx_raw(&x, V2_ROLE_PILOT, 1011, "EIN456", 0);
    T_ASSERT(nx_until(&x, &x.ev[p2].online, 1));
    nx_put(&x, p2, 53.6000, -6.0000, 9000, 90.0, 02001);
    T_ASSERT(nx_expect(&x, &fsd, "$CQEIDW_APP:@94835:IT:EIN456")); /* the server, as EIDW_APP: told too */
    T_ASSERT(nx_rec(&x, "DUB", NAS_FK_STARS_COAST, tid, 0, NULL, 0, NULL));

    T_CASE("nas 6h: no engine: a conflict alert between tracked targets, and it clears");
    nas_hex64(tid, v2c_session(x.raw[p1]));
    nas_hex64(tid2, v2c_session(x.raw[p2]));
    plat = 53.4800;
    plon = -6.1500 + 1.0 / (60.0 * cos(53.48 * 3.14159265358979323846 / 180.0));
    nx_put(&x, p2, plat, plon, 5200, 90.0, 02001);
    snprintf(ca, sizeof ca, "%s/%s", strcmp(tid, tid2) < 0 ? tid : tid2, strcmp(tid, tid2) < 0 ? tid2 : tid);
    T_ASSERT(nx_rec(&x, "DUB", NAS_FK_STARS_CA, ca, 1, NULL, 0, NULL));
    nx_put(&x, p2, plat, plon, 6500, 90.0, 02001);
    T_ASSERT(nx_rec(&x, "DUB", NAS_FK_STARS_CA, ca, 0, NULL, 0, NULL));

    T_CASE("nas 6h: no engine: a client cannot write the server's kinds");
    {
        v2_msg m;
        int before = x.ev[v2atc].fds;
        v2_msg_init(&m, V2_MSG_FACILITY_DATA);
        m.u.facdata.facility = slice_cstr("DUB");
        m.u.facdata.kind = NAS_FK_STARS_LINE;
        m.u.facdata.key = slice_cstr("EIN999");
        m.u.facdata.value = slice_cstr("x");
        (void)v2c_send(x.raw[v2atc], &m);
        nx_spin(&x, 1000);
        T_ASSERT(v2srv_facility_record(x.v, "DUB", NAS_FK_STARS_LINE, "EIN999", NULL, NULL, 0, NULL) != 0);
        (void)before;
    }

    for (i = 0; i < x.nraw; i++)
        v2c_free(x.raw[i]);
    x.nraw = 0;
    tc_close(&fsd);
    nx_stop(&x);
    nx_data_free(&x);
}

/* ---- 6h: the server's facility files ------------------------------------------------------------ */

typedef struct {
    int info, datas, errors, not_found;
    uint64_t caps;
    uint32_t req_id;
    uint8_t hash[32];
    uint64_t size, offset;
    buf got;
} ffetch;

static void ff_event(void *ud, v2c *c, const v2c_event *ev)
{
    ffetch *f = ud;
    (void)c;
    if (ev->type != V2C_EV_MESSAGE)
        return;
    if (ev->msg->type == V2_MSG_SERVER_INFO) {
        f->info++;
        f->caps = ev->msg->u.server_info.caps;
    } else if (ev->msg->type == V2_MSG_FILE_DATA) {
        const v2_file_data *d = &ev->msg->u.file_data;
        f->datas++;
        f->req_id = d->req_id;
        memcpy(f->hash, d->hash.p, 32);
        f->size = d->size;
        f->offset = d->offset;
        if (d->flags & V2_FILE_NOT_FOUND)
            f->not_found++;
        else
            buf_put(&f->got, d->data.p, d->data.n);
    } else if (ev->msg->type == V2_MSG_ERROR) {
        f->errors++;
    }
}

static int ff_req(v2c *c, uint32_t id, const uint8_t *hash, uint64_t off, uint32_t len)
{
    static const uint8_t zero[32];
    v2_msg m;
    v2_msg_init(&m, V2_MSG_FILE_REQUEST);
    m.u.file_request.req_id = id;
    m.u.file_request.hash = slice_make((const char *)(hash ? hash : zero), 32);
    m.u.file_request.offset = off;
    m.u.file_request.length = len;
    return v2c_send(c, &m);
}

static int nx_get(nx *x, int i, const char *path, buf *out)
{
    buf_reset(out);
    return nc_http(&x->hub[i], "GET", path, "", NULL, out);
}

/* The facility files: the server serves them before a login; an engine
 * with no data directory copies them and serves them to its client. */
static int real_read(const char *path, buf *out);

static void test_nas_sync(void)
{
    nx x;
    fsd_config fc;
    v2srv_config vc;
    noise_keypair key;
    uint8_t priv[32];
    char path[700], cache[600];
    buf b, want;
    ffetch f;
    v2c *fc_ = NULL;
    v2c_config cc;
    int A, B, i;
    memset(&x, 0, sizeof x);
    memset(&f, 0, sizeof f);
    buf_init(&b, 1u << 20);
    buf_init(&want, 1u << 20);
    buf_init(&f.got, 1u << 20);

    T_CASE("nas 6h: facility files: the server lists and serves them before a login");
    T_EQ_INT(nx_data(&x), 0);
    T_EQ_INT(nx_navdata(&x), 0);
    snprintf(path, sizeof path, "%s/VideoMaps", x.dir);
    T_EQ_INT(fs_mkdir(path), 0);
    snprintf(path, sizeof path, "%s/VideoMaps/EISN", x.dir);
    T_EQ_INT(fs_mkdir(path), 0);
    T_EQ_INT(nas_demo_video_map("eisn-radar", &want), 0);
    snprintf(path, sizeof path, "%s/VideoMaps/EISN/eisn-radar.geojson", x.dir);
    T_EQ_INT(write_file(path, want.p, want.len), 0);
    snprintf(path, sizeof path, "%s/Aliases", x.dir);
    T_EQ_INT(fs_mkdir(path), 0);
    snprintf(path, sizeof path, "%s/Aliases/EISN.txt", x.dir);
    T_EQ_INT(write_file(path, nas_demo_aliases(), strlen(nas_demo_aliases())), 0);
    snprintf(cache, sizeof cache, "%s-cache", x.dir);
    env_config(&fc);
    fc.auth = n_auth;
    T_EQ_INT(env_start_cfg(&x.e, &fc), 0);
    memset(priv, 7, sizeof priv);
    noise_keypair_from_private(&key, priv);
    v2srv_config_defaults(&vc);
    vc.listen = "127.0.0.1:0";
    vc.key = key;
    vc.auth = n_auth;
    vc.build_threads = 1;
    vc.max_per_ip = 0;
    vc.login_burst = 0;
    vc.facility_dir = x.dir;
    vc.facility_poll_ms = 300;
    x.v = nx_server(&x, &vc);
    T_ASSERT(x.v != NULL);
    if (x.v == NULL) {
        nx_stop(&x);
        nx_data_free(&x);
        buf_free(&b);
        buf_free(&want);
        buf_free(&f.got);
        return;
    }
    v2c_config_defaults(&cc);
    T_EQ_INT(v2c_config_link(&cc, v2srv_join_link(x.v)), 0);
    cc.no_login = 1;
    cc.reconnect = 0;
    cc.client_name = "test";
    cc.caps = V2_CAP_FACILITY_FILES;
    cc.on_event = ff_event;
    cc.ud = &f;
    fc_ = v2c_new(&cc, tp_driver_now());
    T_ASSERT(fc_ != NULL);
    T_EQ_INT(v2c_attach(fc_, x.e.l), 0);
    T_EQ_INT(v2c_start(fc_, tp_driver_now()), 0);
    x.raw[x.nraw++] = fc_; /* pumped with the rest */
    T_ASSERT(nx_until(&x, &f.info, 1));
    T_ASSERT((f.caps & V2_CAP_FACILITY_FILES) != 0);
    nx_spin(&x, 500); /* the first scan */
    T_EQ_INT(ff_req(fc_, 1, NULL, 0, V2_FILE_REQUEST_MAX), 0);
    {
        long long end = loop_now_ms() + NX_WAIT_MS;
        while ((f.size == 0 || f.got.len < f.size) && loop_now_ms() < end)
            nx_pump(&x, 2);
    }
    T_ASSERT(f.size > 0 && f.got.len == f.size);
    buf_putc(&f.got, '\0');
    T_ASSERT(strncmp(f.got.p, "openfsd-facility-files 1\n", 25) == 0);
    T_ASSERT(strstr(f.got.p, " ARTCCs/EISN.json\n") != NULL);
    T_ASSERT(strstr(f.got.p, " NavData.dat\n") != NULL);
    T_ASSERT(strstr(f.got.p, " VideoMaps/EISN/eisn-radar.geojson\n") != NULL);
    {
        /* one file by its hash, checked */
        const char *line = strstr(f.got.p, " VideoMaps/EISN/eisn-radar.geojson\n");
        uint8_t h[32], mine[32];
        int ok = 1, k;
        while (line > f.got.p && line[-1] != '\n')
            line--;
        for (k = 0; k < 32; k++) {
            unsigned v = 0;
            ok &= sscanf(line + 2 * k, "%2x", &v) == 1;
            h[k] = (uint8_t)v;
        }
        T_ASSERT(ok);
        buf_reset(&f.got);
        f.size = 0;
        T_EQ_INT(ff_req(fc_, 2, h, 0, 100000), 0);
        {
            long long end = loop_now_ms() + NX_WAIT_MS;
            while ((f.req_id != 2 || f.got.len < f.size) && loop_now_ms() < end)
                nx_pump(&x, 2);
        }
        T_EQ_INT((long long)f.got.len, (long long)want.len);
        sha256(f.got.p, f.got.len, mine);
        T_ASSERT(memcmp(mine, h, 32) == 0);
        T_ASSERT(f.got.len == want.len && memcmp(f.got.p, want.p, want.len) == 0);
        /* a part of it */
        buf_reset(&f.got);
        T_EQ_INT(ff_req(fc_, 3, h, 10, 5), 0);
        {
            long long end = loop_now_ms() + NX_WAIT_MS;
            while (f.req_id != 3 && loop_now_ms() < end)
                nx_pump(&x, 2);
        }
        T_EQ_INT((long long)f.offset, 10);
        T_ASSERT(f.got.len == 5 && memcmp(f.got.p, want.p + 10, 5) == 0);
        /* a hash the server does not have */
        memset(h, 0xab, sizeof h);
        T_EQ_INT(ff_req(fc_, 4, h, 0, 100), 0);
        T_ASSERT(nx_until(&x, &f.not_found, 1));
        /* five at a time is one too many */
        for (k = 0; k < 6; k++)
            (void)ff_req(fc_, (uint32_t)(10 + k), NULL, 0, V2_FILE_REQUEST_MAX);
        T_ASSERT(nx_until(&x, &f.errors, 1));
    }

    T_CASE("nas 6h: facility files: an engine with no data directory copies the server's and serves them");
    nx_cache = cache;
    A = nx_engine(&x, 1000);
    nx_cache = NULL;
    T_ASSERT(A >= 0);
    T_EQ_INT(nx_get(&x, A, "/api/artccs/EISN", &b), 0);
    T_ASSERT(strstr(body_of(&b), "\"id\":\"EISN\"") != NULL);
    T_EQ_INT(nx_get(&x, A, "/api/artccs/EGGX", &b), 0);
    T_ASSERT(strstr(body_of(&b), "\"id\":\"EGGX\"") != NULL);
    T_EQ_INT(nx_get(&x, A, "/videomaps/EISN/eisn-radar.geojson", &b), 0);
    T_ASSERT(strstr(body_of(&b), "FeatureCollection") != NULL);
    T_EQ_INT(nx_get(&x, A, "/aliases/EISN.txt", &b), 0);
    T_ASSERT(strstr(body_of(&b), nas_demo_aliases()) != NULL);
    snprintf(path, sizeof path, "%s/.openfsd-index", cache);
    {
        long long mt = 0;
        T_EQ_INT(fs_mtime(path, &mt), 0);
    }
    T_EQ_INT(nx_start(&x, A, "EISN", "DUB", "dub-app", "Controller", "Supervisor"), 3);

    T_CASE("nas 6h: facility files: a changed file reaches an engine that has the old copy");
    snprintf(path, sizeof path, "%s/Aliases/EISN.txt", x.dir);
    T_EQ_INT(write_file(path, ".newalias .msg hello\n", 21), 0);
    nx_spin(&x, 1000); /* the server's scan */
    nx_cache = cache;
    B = nx_engine(&x, 1007); /* starts on the cache, brings it up to date */
    nx_cache = NULL;
    {
        long long end = loop_now_ms() + NX_WAIT_MS;
        int ok = 0;
        while (!ok && loop_now_ms() < end) {
            if (nx_get(&x, B, "/aliases/EISN.txt", &b) == 0 && strstr(body_of(&b), ".newalias") != NULL)
                ok = 1;
            else
                nx_spin(&x, 200);
        }
        T_ASSERT(ok);
    }

    T_CASE("nas 6h-b: facility files: a changed ARTCC document is read again by a running engine");
    {
        char before[64] = "", after[64] = "";
        const char *at;
        buf d;
        int ok = 0;
        long long end;
        x.frozen[B] = 1; /* one engine per cache directory, as deployed */
        T_EQ_INT(nx_get(&x, A, "/api/artccs/EISN", &b), 0);
        if ((at = strstr(body_of(&b), "\"lastUpdatedAt\":\"")) != NULL)
            snprintf(before, sizeof before, "%.20s", at + 17);
        T_ASSERT(before[0] != '\0');
        T_ASSERT(strstr(body_of(&b), "Dublin Radar") == NULL);
        nx_spin(&x, 1100); /* a later second */
        snprintf(path, sizeof path, "%s/ARTCCs/EISN.json", x.dir);
        buf_init(&d, 1u << 20);
        T_EQ_INT(real_read(path, &d), 0);
        buf_putc(&d, '\0');
        {
            const char *w = strstr(d.p, "\"Dublin Approach\"");
            buf o;
            T_ASSERT(w != NULL);
            buf_init(&o, 1u << 20);
            if (w != NULL) {
                buf_put(&o, d.p, (size_t)(w - d.p));
                buf_puts(&o, "\"Dublin Radar\"");
                buf_puts(&o, w + strlen("\"Dublin Approach\""));
                {
                    char tmp[640]; /* in place at once, as an operator's copy would be */
                    snprintf(tmp, sizeof tmp, "%s.new", path);
                    T_EQ_INT(write_file(tmp, o.p, o.len), 0);
                    T_EQ_INT(rename(tmp, path), 0);
                }
            }
            buf_free(&o);
        }
        buf_free(&d);
        end = loop_now_ms() + NX_WAIT_MS;
        while (!ok && loop_now_ms() < end) {
            if (nx_get(&x, A, "/api/artccs/EISN", &b) == 0 && strstr(body_of(&b), "Dublin Radar") != NULL)
                ok = 1;
            else
                nx_spin(&x, 200);
        }
        T_ASSERT(ok); /* served without a restart */
        if ((at = strstr(body_of(&b), "\"lastUpdatedAt\":\"")) != NULL)
            snprintf(after, sizeof after, "%.20s", at + 17);
        T_ASSERT(after[0] != '\0' && strcmp(after, before) > 0); /* a newer date: clients fetch it again */
        T_EQ_STR(nas_callsign(x.eng[A]), "EIDW_APP"); /* the session goes on, on its position */
    }

    T_CASE("nas 6h-b: a withdrawn ARTCC and aliases disappear without a replacement download");
    {
        int gone = 0;
        long long end = loop_now_ms() + NX_WAIT_MS;
        snprintf(path, sizeof path, "%s/ARTCCs/EGGX.json", x.dir);
        T_EQ_INT(remove(path), 0);
        snprintf(path, sizeof path, "%s/Aliases/EISN.txt", x.dir);
        T_EQ_INT(remove(path), 0);
        while (!gone && loop_now_ms() < end) {
            nx_spin(&x, 200);
            gone = nx_get(&x, A, "/api/artccs/EGGX", &b) == 0 && bhas(&b, "404") &&
                   nx_get(&x, A, "/aliases/EISN.txt", &b) == 0 && bhas(&b, "404");
        }
        T_ASSERT(gone);
        T_EQ_STR(nas_callsign(x.eng[A]), "EIDW_APP");
    }

    for (i = 0; i < x.neng; i++) {
        nc_close(&x.hub[i]);
        x.hub_on[i] = 0;
    }
    for (i = 0; i < x.neng; i++)
        nas_free(x.eng[i]);
    x.neng = 0;
    for (i = 0; i < x.nraw; i++)
        v2c_free(x.raw[i]);
    x.nraw = 0;
    nx_stop(&x);
    {
        static const char *const files[] = {"VideoMaps/EISN/eisn-radar.geojson", "VideoMaps/EISN", "VideoMaps",
                                            "Aliases/EISN.txt", "Aliases", "ARTCCs/EISN.json", "ARTCCs/EGGX.json",
                                            "ARTCCs", "NavData.dat", ".openfsd-index", ""};
        size_t k;
        for (k = 0; k < sizeof files / sizeof files[0]; k++) {
            snprintf(path, sizeof path, "%s/%s", cache, files[k]);
            (void)remove(path);
        }
        (void)remove(cache);
        for (k = 0; k < 5; k++) {
            snprintf(path, sizeof path, "%s/%s", x.dir, files[k]);
            (void)remove(path);
        }
    }
    nx_data_free(&x);
    buf_free(&b);
    buf_free(&want);
    buf_free(&f.got);
}

/* ---- 6h: real facility data (skipped without a local copy) ------------------------------------- */

#define REAL_DIR ".research/crc-data" /* a developer's copy of real facility data: never committed */

static int real_read(const char *path, buf *out)
{
    FILE *f = fopen(path, "rb");
    char tmp[65536];
    size_t k;
    if (f == NULL)
        return -1;
    while ((k = fread(tmp, 1, sizeof tmp, f)) > 0)
        buf_put(out, tmp, k);
    fclose(f);
    return out->err ? -1 : 0;
}

/* A STARS facility of ARTCC a with an SSA airport and a position working
 * it: 0, or -1 (none). */
static int real_pick(const nas_artcc *a, const nas_navdata *nav, int *sf, const nas_pos **pos, const nas_airport **apt)
{
    size_t i, k, p;
    for (i = 0; i < a->narea; i++) {
        const nas_area *ar = &a->area[i];
        if (ar->fac < 0 || !a->fac[ar->fac].stars)
            continue;
        for (k = 0; k < ar->nssa; k++) {
            const nas_airport *ap = nas_navdata_airport(nav, a->ids[ar->ssa0 + k]);
            if (ap == NULL || !ap->has_loc)
                continue;
            for (p = 0; p < a->npos; p++) {
                const nas_pos *x = &a->pos[p];
                if (!x->has_stars || x->callsign[0] == '\0' || x->freq_hz == 0 ||
                    nas_artcc_stars_facility(a, x->fac) != ar->fac || strlen(x->callsign) > 10)
                    continue;
                *sf = ar->fac;
                *pos = x;
                *apt = ap;
                return 0;
            }
        }
    }
    return -1;
}

static void nx_move(nx *x, int i, double lat, double lon, int alt_ft, double trk, double gs, double vs, int on_ground,
                    unsigned code);

static int mem_has(const uint8_t *v, size_t n, const char *s)
{
    size_t k = strlen(s), i;
    for (i = 0; k && i + k <= n; i++)
        if (memcmp(v + i, s, k) == 0)
            return 1;
    return 0;
}

/* A tower facility of a with surface safety logic, its runway geometry
 * from NavData, and an arrival runway end of one of its configurations:
 * 0, or -1 (none). */
static int real_tower(const nas_artcc *a, const nas_navdata *nav, int *tf, const nas_rwy_cfg **cfg,
                      nas_sl_airport *g, int *rwy, int *end)
{
    size_t f, c, k;
    for (f = 0; f < a->nfac; f++) {
        const nas_fac *x = &a->fac[f];
        const nas_airport *apt;
        if (!x->has_asdex || !x->has_tower || (apt = nas_navdata_airport(nav, x->id)) == NULL || !apt->has_loc)
            continue;
        memset(g, 0, sizeof *g);
        if (nas_sl_from_navdata(g, nav, apt) != 0)
            continue;
        for (c = 0; c < x->nrcfg; c++) {
            const nas_rwy_cfg *r = &a->rcfg[x->rcfg0 + c];
            for (k = 0; k < r->narr; k++) {
                int e = -1, w = nas_sl_runway(g, a->ids[r->arr0 + k], &e);
                if (w >= 0 && e >= 0 && g->rwy[w].len_m > 1500.0) {
                    *tf = (int)f;
                    *cfg = r;
                    *rwy = w;
                    *end = e;
                    return 0;
                }
            }
        }
        nas_sl_free(g);
    }
    return -1;
}

/* An ERAM position of a a v2 controller can log in as: NULL, none. */
static const nas_pos *real_eram_pos(const nas_artcc *a)
{
    size_t p;
    for (p = 0; p < a->npos; p++)
        if (a->pos[p].has_eram && a->pos[p].callsign[0] && a->pos[p].freq_hz && strlen(a->pos[p].callsign) <= 10)
            return &a->pos[p];
    return NULL;
}

static void real_one(const char *id, const nas_navdata *nav)
{
    nx x;
    fsd_config fc;
    v2srv_config vc;
    noise_keypair key;
    uint8_t priv[32];
    char path[256], cs1[12], cs2[12], cs3[12], ca[40], t1[17], t2[17], fac[NAS_ID_MAX + 1];
    buf b;
    nas_artcc a;
    char err[200];
    int sf = -1, atc, p1, p2, p3, i;
    const nas_pos *pos = NULL;
    const nas_airport *ap = NULL;
    double elev, lat, lon, olat, olon;
    memset(&x, 0, sizeof x);
    memset(&a, 0, sizeof a);
    snprintf(path, sizeof path, "%s/ARTCCs/%s.json", REAL_DIR, id);
    buf_init(&b, 64u << 20);
    if (real_read(path, &b) != 0 || nas_artcc_parse(&a, b.p, b.len, err, sizeof err) != 0) {
        buf_free(&b);
        return; /* not in this copy */
    }
    buf_free(&b);
    if (real_pick(&a, nav, &sf, &pos, &ap) != 0) {
        fprintf(stderr, "nas 6h real data: %s: no STARS facility with an SSA airport and a position\n", id);
        nas_artcc_free(&a);
        return;
    }
    snprintf(fac, sizeof fac, "%s", a.fac[sf].id);
    fprintf(stderr, "nas 6h real data: %s: facility %s, %s (%s) on %.3f, airport %s\n", id, fac, pos->id,
            pos->callsign, pos->freq_hz / 1e6, ap->icao[0] ? ap->icao : ap->faa);
    T_CASE("nas 6h: real facility data: the server loads it and runs a STARS facility's automation");
    env_config(&fc);
    fc.auth = n_auth;
    T_EQ_INT(env_start_cfg(&x.e, &fc), 0);
    memset(priv, 7, sizeof priv);
    noise_keypair_from_private(&key, priv);
    v2srv_config_defaults(&vc);
    vc.listen = "127.0.0.1:0";
    vc.key = key;
    vc.auth = n_auth;
    vc.build_threads = 1;
    vc.max_per_ip = 0;
    vc.login_burst = 0;
    vc.facility_dir = REAL_DIR;
    x.v = nx_server(&x, &vc);
    T_ASSERT(x.v != NULL);
    if (x.v == NULL) {
        nx_stop(&x);
        nas_artcc_free(&a);
        return;
    }
    {
        long long end = loop_now_ms() + 60000;
        v2srv_stats st;
        memset(&st, 0, sizeof st);
        while (loop_now_ms() < end) {
            v2srv_get_stats(x.v, &st);
            if (st.facility_artccs > 0)
                break;
            nx_pump(&x, 2);
        }
        fprintf(stderr, "nas 6h real data: %lu files, %lu ARTCCs\n", (unsigned long)st.facility_files,
                (unsigned long)st.facility_artccs);
        T_ASSERT(st.facility_artccs > 0 && st.facility_files > 0);
    }
    elev = ap->elevation_ft;
    lat = ap->loc.lat;
    lon = ap->loc.lon;
    snprintf(cs1, sizeof cs1, "AAL%d", 100 + (int)(id[1] % 50));
    snprintf(cs2, sizeof cs2, "UAL%d", 200 + (int)(id[1] % 50));
    snprintf(cs3, sizeof cs3, "SWA%d", 300 + (int)(id[1] % 50));
    atc = nx_raw(&x, V2_ROLE_ATC, 1004, pos->callsign, V2_CAP_ATC_TRACKS);
    p1 = nx_raw(&x, V2_ROLE_PILOT, 1003, cs1, 0);
    p2 = nx_raw(&x, V2_ROLE_PILOT, 1011, cs2, 0);
    p3 = nx_raw(&x, V2_ROLE_PILOT, 1012, cs3, 0);
    for (i = 0; i < x.nraw; i++)
        T_ASSERT(nx_until(&x, &x.ev[i].online, 1));
    {
        v2_msg m;
        v2_motion mo;
        v2_msg_init(&m, V2_MSG_ATC_CONFIG);
        m.u.atc_config.facility = 5;
        m.u.atc_config.range_nm = 60;
        m.u.atc_config.nfreq = 1;
        m.u.atc_config.freq_khz[0] = pos->freq_hz / 1000u;
        T_EQ_INT(v2c_send(x.raw[atc], &m), 0);
        memset(&mo, 0, sizeof mo);
        mo.kind = V2_MODEL_STATIC;
        mo.lat = deg_lat(lat);
        mo.lon = deg_lon(lon);
        nx_own(&x, atc, &mo);
    }
    /* a proposed departure on the ground at the SSA airport: the TAB list */
    {
        v2_motion m;
        v2_msg fp;
        memset(&m, 0, sizeof m);
        m.kind = V2_MODEL_FULL;
        m.lat = deg_lat(lat);
        m.lon = deg_lon(lon);
        m.alt = (int32_t)lround(elev * 30.48);
        m.flags = V2_MF_ON_GROUND;
        m.disc.xpdr_code = 02000;
        m.disc.xpdr_mode = V2_XPDR_MODE_C;
        nx_own(&x, p1, &m);
        v2_msg_init(&fp, V2_MSG_FLIGHT_PLAN);
        fp.u.fp.op = V2_FP_FILE;
        fp.u.fp.to.kind = V2_DEST_SERVER;
        fp.u.fp.plan.rules = slice_cstr("I");
        fp.u.fp.plan.aircraft = slice_cstr("B738/L");
        fp.u.fp.plan.tas = slice_cstr("450");
        fp.u.fp.plan.dep = slice_cstr(ap->icao[0] ? ap->icao : ap->faa);
        fp.u.fp.plan.dep_time = slice_cstr("1200");
        fp.u.fp.plan.alt = slice_cstr("FL350");
        fp.u.fp.plan.dest = slice_cstr("KJFK");
        fp.u.fp.plan.hrs_enroute = slice_cstr("4");
        fp.u.fp.plan.min_enroute = slice_cstr("0");
        fp.u.fp.plan.hrs_fuel = slice_cstr("6");
        fp.u.fp.plan.min_fuel = slice_cstr("0");
        fp.u.fp.plan.alternate = slice_cstr("KBOS");
        fp.u.fp.plan.remarks = slice_cstr("/V/");
        fp.u.fp.plan.route = slice_cstr("DCT");
        T_EQ_INT(v2c_send(x.raw[p1], &fp), 0);
    }
    {
        uint8_t v[64];
        size_t n = 0;
        nas_linerec l;
        T_ASSERT(nx_rec_at(&x, fac, NAS_FK_STARS_LINE, cs1, 1, v, sizeof v, &n));
        T_ASSERT(n <= sizeof v && nas_read_linerec(slice_make((const char *)v, n), &l) == 0 && l.number == 1);
    }
    /* two airborne 20 nm out, a mile apart at one level, one tracked: a conflict alert */
    {
        double brg = 45.0 * 3.14159265358979323846 / 180.0;
        olat = lat + 20.0 * cos(brg) / 60.0;
        olon = lon + 20.0 * sin(brg) / (60.0 * cos(lat * 3.14159265358979323846 / 180.0));
    }
    /* above every approach zone (30 nm of glideslope plus 1,500 ft) */
    nx_put(&x, p2, olat, olon, (int)elev + 14000, 90.0, 02001);
    nx_put(&x, p3, olat, olon + 1.0 / (60.0 * cos(olat * 3.14159265358979323846 / 180.0)), (int)elev + 14000, 270.0,
           02002);
    nx_spin(&x, 1000);
    raw_atc(&x, atc, V2_ATC_INIT_TRACK, v2c_session(x.raw[p2]), NULL);
    nas_hex64(t1, v2c_session(x.raw[p2]));
    nas_hex64(t2, v2c_session(x.raw[p3]));
    snprintf(ca, sizeof ca, "%s/%s", strcmp(t1, t2) < 0 ? t1 : t2, strcmp(t1, t2) < 0 ? t2 : t1);
    T_ASSERT(nx_rec_at(&x, fac, NAS_FK_STARS_CA, ca, 1, NULL, 0, NULL));
    /* and the tracked flight has a line number too */
    T_ASSERT(nx_rec_at(&x, fac, NAS_FK_STARS_LINE, cs2, 1, NULL, 0, NULL));

    T_CASE("nas 6h-b: real facility data: the server's ERAM conflict alert and computer ids");
    {
        const nas_pos *ep = real_eram_pos(&a);
        int fl = 0, ea, p6, p7, fi = nas_artcc_facility(&a, a.id);
        char k[40], c6[12], c7[12];
        double brg = 225.0 * 3.14159265358979323846 / 180.0, elat, elon;
        if (fi >= 0 && a.fac[fi].ca_floor_ft > 0)
            fl = a.fac[fi].ca_floor_ft;
        T_ASSERT(ep != NULL);
        if (ep != NULL) {
            fprintf(stderr, "nas 6h-b real data: %s: ERAM position %s (%s), conflict alert floor %d ft\n", id,
                    ep->id, ep->callsign, fl);
            snprintf(c6, sizeof c6, "DAL%d", 600 + (int)(id[1] % 50));
            snprintf(c7, sizeof c7, "JBU%d", 700 + (int)(id[1] % 50));
            ea = nx_raw(&x, V2_ROLE_ATC, 1020, ep->callsign, V2_CAP_ATC_TRACKS);
            p6 = nx_raw(&x, V2_ROLE_PILOT, 1021, c6, 0);
            p7 = nx_raw(&x, V2_ROLE_PILOT, 1022, c7, 0);
            T_ASSERT(nx_until(&x, &x.ev[ea].online, 1) && nx_until(&x, &x.ev[p6].online, 1) &&
                     nx_until(&x, &x.ev[p7].online, 1));
            {
                v2_msg m;
                v2_motion mo;
                v2_msg_init(&m, V2_MSG_ATC_CONFIG);
                m.u.atc_config.facility = 6; /* centre */
                m.u.atc_config.range_nm = 300;
                m.u.atc_config.nfreq = 1;
                m.u.atc_config.freq_khz[0] = ep->freq_hz / 1000u;
                T_EQ_INT(v2c_send(x.raw[ea], &m), 0);
                memset(&mo, 0, sizeof mo);
                mo.kind = V2_MODEL_STATIC;
                mo.lat = deg_lat(lat);
                mo.lon = deg_lon(lon);
                nx_own(&x, ea, &mo);
            }
            /* 60 nm out, head on 3 nm apart at FL330 (above any floor) */
            elat = lat + 60.0 * cos(brg) / 60.0;
            elon = lon + 60.0 * sin(brg) / (60.0 * cos(lat * 3.14159265358979323846 / 180.0));
            nx_move(&x, p6, elat, elon, 33000, 90.0, 450.0, 0.0, 0, 03001);
            nx_move(&x, p7, elat, elon + 3.0 / (60.0 * cos(elat * 3.14159265358979323846 / 180.0)), 33000, 270.0,
                    450.0, 0.0, 0, 03002);
            nx_spin(&x, 1000);
            raw_atc(&x, ea, V2_ATC_INIT_TRACK, v2c_session(x.raw[p6]), NULL);
            snprintf(k, sizeof k, "%s/%s", strcmp(c6, c7) < 0 ? c6 : c7, strcmp(c6, c7) < 0 ? c7 : c6);
            T_ASSERT(nx_rec_at(&x, a.id, NAS_FK_ERAM_CA, k, 1, NULL, 0, NULL));
            /* every plan of the ARTCC has its computer id: the departure filed above */
            {
                char cidkey[5];
                uint8_t v[NAS_REC_VALUE_MAX];
                size_t n = 0;
                int found = 0;
                long long end2 = loop_now_ms() + NX_MOVE_MS;
                while (!found && loop_now_ms() < end2) {
                    int d;
                    for (d = 0; d < 10 && !found; d++) {
                        nas_cid_key(d, cidkey);
                        if (v2srv_facility_record(x.v, a.id, NAS_FK_CID, cidkey, NULL, v, sizeof v, &n) == 0 &&
                            n <= sizeof v && mem_has(v, n, cs1))
                            found = 1;
                    }
                    if (!found)
                        nx_pump(&x, 2);
                }
                T_ASSERT(found);
            }
        }
    }

    T_CASE("nas 6h-b: real facility data: a tower facility's safety logic alerts a landing on an occupied runway");
    {
        nas_sl_airport *g = calloc(1, sizeof *g);
        const nas_rwy_cfg *rc = NULL;
        int tf = -1, w = -1, e = -1;
        if (g != NULL && real_tower(&a, nav, &tf, &rc, g, &w, &e) == 0) {
            const char *tfac = a.fac[tf].id;
            const nas_sl_surface *r = &g->rwy[w];
            nas_sl_xy mid, out;
            nas_point pm, po;
            nas_sl_state st;
            char akey[64], c8[12], c9[12];
            int tc, p8, p9;
            buf sb;
            fprintf(stderr, "nas 6h-b real data: %s: tower %s, configuration %s, arrivals on %s\n", id, tfac, rc->id,
                    r->end[e]);
            snprintf(c8, sizeof c8, "ASA%d", 800 + (int)(id[1] % 50));
            snprintf(c9, sizeof c9, "SKW%d", 900 + (int)(id[1] % 50));
            mid.x = (r->thr[0].x + r->thr[1].x) / 2.0;
            mid.y = (r->thr[0].y + r->thr[1].y) / 2.0;
            out.x = r->thr[e].x - r->ux[e] * 1852.0; /* a mile before the threshold */
            out.y = r->thr[e].y - r->uy[e] * 1852.0;
            pm = nas_sl_point_of(g, mid);
            po = nas_sl_point_of(g, out);
            tc = nx_raw(&x, V2_ROLE_ATC, 1030, "XX_TWR", V2_CAP_ATC_TRACKS | V2_CAP_FACILITY_DATA);
            p8 = nx_raw(&x, V2_ROLE_PILOT, 1031, c8, 0);
            p9 = nx_raw(&x, V2_ROLE_PILOT, 1032, c9, 0);
            T_ASSERT(nx_until(&x, &x.ev[tc].online, 1) && nx_until(&x, &x.ev[p8].online, 1) &&
                     nx_until(&x, &x.ev[p9].online, 1));
            /* the facility's controller sets the runway configuration */
            nas_sl_state_init(&st);
            snprintf(st.config, sizeof st.config, "%s", rc->id);
            buf_init(&sb, 1024);
            nas_put_sl_state(&sb, &st);
            {
                v2_msg m;
                v2_msg_init(&m, V2_MSG_FACILITY_DATA);
                m.u.facdata.facility = slice_cstr(tfac);
                m.u.facdata.kind = NAS_FK_ASDEX_SAFETY;
                m.u.facdata.key = slice_cstr("");
                m.u.facdata.value = slice_make(sb.p, sb.len);
                T_EQ_INT(v2c_send(x.raw[tc], &m), 0);
            }
            buf_free(&sb);
            nx_move(&x, p8, pm.lat, pm.lon, (int)g->elev_ft, r->dir[e], 0.0, 0.0, 1, 03010); /* on the runway */
            nx_move(&x, p9, po.lat, po.lon, (int)g->elev_ft + 320, r->dir[e], 140.0, -700.0, 0, 03011);
            snprintf(akey, sizeof akey, "AO/%s/%s", c9, c8);
            T_ASSERT(nx_rec_at(&x, tfac, NAS_FK_ASDEX_ALERT, akey, 1, NULL, 0, NULL));
            nas_sl_free(g);
        } else {
            fprintf(stderr, "nas 6h-b real data: %s: no tower with safety logic and an arrival runway\n", id);
        }
        free(g);
    }

    T_CASE("nas 6h-b: real facility data: a departure's DCL entry carries the SID and transition its route selects");
    {
        size_t fi, ti;
        const nas_tdls_tr *want = NULL;
        const nas_airport *dap = NULL;
        for (fi = 0; fi < a.nfac && want == NULL; fi++) {
            const nas_fac *f = &a.fac[fi];
            if (!f->has_tdls || f->ntdls == 0 || strlen(f->id) != 3 || (dap = nas_navdata_airport(nav, f->id)) == NULL ||
                !dap->has_loc)
                continue;
            for (ti = f->tdls0; ti < f->tdls0 + f->ntdls && want == NULL; ti++)
                if (a.tdls[ti].first[0] != '\0' && a.tdls[ti].sid[0] != '\0')
                    want = &a.tdls[ti];
        }
        if (want != NULL) {
            const nas_tdls_tr *first = NULL;
            char cs[12], dep[8], route[96];
            uint8_t v[NAS_REC_VALUE_MAX];
            size_t n = 0, k;
            nas_tdlsrec r;
            int pd, ok = 0;
            /* what the list selects: its first transition from that point */
            for (ti = a.fac[want->fac].tdls0; ti < a.fac[want->fac].tdls0 + a.fac[want->fac].ntdls; ti++)
                if (a.tdls[ti].opc == want->opc && strcmp(a.tdls[ti].first, want->first) == 0) {
                    first = &a.tdls[ti];
                    break;
                }
            snprintf(cs, sizeof cs, "UAL%d", 700 + (int)(id[1] % 50));
            snprintf(dep, sizeof dep, "K%s", a.fac[want->fac].id);
            snprintf(route, sizeof route, "%s.%s J1 DCT", want->sid, want->first);
            fprintf(stderr, "nas 6h-b real data: %s: TDLS %s, route %s: %s.%s\n", id, dep, route, first->sid,
                    first->trans);
            pd = nx_raw(&x, V2_ROLE_PILOT, 1033, cs, 0);
            T_ASSERT(nx_until(&x, &x.ev[pd].online, 1));
            nx_move(&x, pd, dap->loc.lat, dap->loc.lon, (int)dap->elevation_ft, 90.0, 0.0, 0.0, 1, 03012);
            {
                v2_msg m;
                v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
                m.u.fp.op = V2_FP_FILE;
                m.u.fp.to.kind = V2_DEST_SERVER;
                m.u.fp.plan.rules = slice_cstr("I");
                m.u.fp.plan.aircraft = slice_cstr("B738/L");
                m.u.fp.plan.tas = slice_cstr("450");
                m.u.fp.plan.dep = slice_cstr(dep);
                m.u.fp.plan.dep_time = slice_cstr("1200");
                m.u.fp.plan.alt = slice_cstr("FL350");
                m.u.fp.plan.dest = slice_cstr("KJFK");
                m.u.fp.plan.route = slice_cstr(route);
                T_EQ_INT(v2c_send(x.raw[pd], &m), 0);
            }
            T_ASSERT(nx_rec_at(&x, a.id, NAS_FK_TDLS, cs, 1, v, sizeof v, &n));
            T_ASSERT(n <= sizeof v && nas_read_tdlsrec(slice_make((const char *)v, n), &r) == 0);
            for (k = 0; k < r.npick; k++)
                if (strcmp(r.pick[k].opc_id, want->opc_id) == 0)
                    ok = strcmp(r.pick[k].sid, first->sid) == 0 && strcmp(r.pick[k].trans, first->trans) == 0;
            T_ASSERT(ok);
        } else {
            fprintf(stderr, "nas 6h-b real data: %s: no TDLS facility with SID transitions\n", id);
        }
    }

    for (i = 0; i < x.nraw; i++)
        v2c_free(x.raw[i]);
    x.nraw = 0;
    nx_stop(&x);
    nas_artcc_free(&a);
}

static void test_real_data(void)
{
    char path[256];
    buf b;
    nas_navdata nav;
    char why[160];
    long long mt;
    snprintf(path, sizeof path, "%s/NavData.dat", REAL_DIR);
    if (fs_mtime(path, &mt) != 0) {
        fprintf(stderr, "nas 6h real data: no copy in %s: skipped\n", REAL_DIR);
        return;
    }
    memset(&nav, 0, sizeof nav);
    buf_init(&b, 256u << 20);
    if (real_read(path, &b) != 0 || nas_navdata_parse(&nav, (const uint8_t *)b.p, b.len, why, sizeof why) != 0) {
        T_CASE("nas 6h: real facility data");
        T_ASSERT(0); /* a copy that does not read */
        buf_free(&b);
        return;
    }
    buf_free(&b);
    real_one("ZAB", &nav);
    real_one("ZLA", &nav);
    nas_navdata_free(&nav);
}

/* A track or block of aid at engine i that passes ok. */
static int nx_eta(nx *x, int i, const char *aid, et_ok ok, const void *arg)
{
    long long end = loop_now_ms() + NX_WAIT_MS;
    etview v;
    while (loop_now_ms() < end)
        if (wait_etrack(&x->hub[i], aid, ok, arg, &v))
            return 1;
    return 0;
}

static int nx_eba(nx *x, int i, const char *aid, eb_ok ok, const void *arg)
{
    long long end = loop_now_ms() + NX_WAIT_MS;
    ebview v;
    while (loop_now_ms() < end)
        if (wait_eblock(&x->hub[i], aid, ok, arg, &v))
            return 1;
    return 0;
}

static void nx_sub_sector(nx *x, int i, const char *category, const char *sector)
{
    buf a;
    buf_init(&a, 256);
    topic_sector(&a, category, "EISN", sector);
    T_EQ_INT(nc_invoke(&x->hub[i], "Subscribe", &a, 1, 3000), 2);
    buf_free(&a);
}

/* An ERAM message at engine i; its second feedback line holds want2 (NULL: any). */
static int nx_ecmd2(nx *x, int i, const char *text, const char *pick, const char *want2)
{
    if (!nx_ecmd(x, i, text, pick, NULL))
        return 0;
    if (want2 != NULL && strstr(eram_line2, want2) == NULL) {
        fprintf(stderr, "ERAM \"%s\": second line \"%s\", want \"%s\"\n", text, eram_line2, want2);
        return 0;
    }
    return 1;
}

static const unsigned char WX_PNG[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00,
    0x00, 0x04, 0x00, 0x00, 0x00, 0x03, 0x08, 0x06, 0x00, 0x00, 0x00, 0xb4, 0xf4, 0xae, 0xc6, 0x00, 0x00, 0x00,
    0x0c, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0x60, 0x20, 0x19, 0x00, 0x00, 0x00, 0x33, 0x00, 0x01, 0x87,
    0x5e, 0x9c, 0x55, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};

/* The weather directory: a manifest naming EISN.png (n: no facilities). */
static void wx_files(const nx *x, int n, char *png, size_t len)
{
    char path[700], m[256];
    if (n) {
        snprintf(path, sizeof path, "%s/EISN.png", x->dir);
        (void)write_file(path, png, len);
        snprintf(m, sizeof m,
                 "{\"facilities\":[{\"id\":\"EISN\",\"image\":\"EISN.png\",\"top\":56.5,\"left\":-12.0,"
                 "\"time\":%lld}]}",
                 (long long)time(NULL));
    } else {
        snprintf(m, sizeof m, "{\"facilities\":[]}");
    }
    snprintf(path, sizeof path, "%s/weather.json", x->dir);
    (void)write_file(path, m, strlen(m));
}

/* A ReceiveNexradData at engine i whose picture is want (len 0: none). */
static int nx_nexrad(nx *x, int i, const char *want, size_t len)
{
    long long end = loop_now_ms() + NX_WAIT_MS;
    while (loop_now_ms() < end) {
        nc_call *k = nc_wait(&x->hub[i], "ReceiveNexradData", 200);
        mp_reader r;
        uint32_t n;
        slice d;
        double top, left;
        int64_t w, h;
        if (k == NULL)
            continue;
        mp_reader_init(&r, k->args.p, k->args.len);
        if (mp_read_array(&r, &n) != 0 || n != 2 || mp_skip(&r) != 0 || mp_read_array(&r, &n) != 0 || n != 4 ||
            mp_read_bin(&r, &d) != 0 || rd_geo(&r, &top, &left) != 0 || mp_read_i64(&r, &w) != 0 ||
            mp_read_i64(&r, &h) != 0)
            return 0;
        if (d.n == len && (len == 0 || (memcmp(d.p, want, len) == 0 && top == 56.5 && left == -12.0 && w == 4 && h == 3)))
            return 1;
    }
    return 0;
}

/* ERAM complete (phase 6f): three engines on two EISN sectors, a plaintext
 * and a plain v2 controller; everything one display does that others must
 * see, the server's ERAM automation, and an engine stopping. */
static void test_eram6f(void)
{
    nx x;
    fsd_config fc;
    v2srv_config vc;
    noise_keypair key;
    uint8_t priv[32];
    tclient fsd;
    buf a;
    int C, G, N, p1, p2, v2atc, i, one = 1, interim;
    uint64_t sc, sg, sn;
    char *png = malloc(13000);
    memset(&x, 0, sizeof x);
    buf_init(&a, 1u << 16);

    T_CASE("nas 6f: engines on EISN sectors 01 (two) and 02, a plaintext and a plain v2 controller");
    T_EQ_INT(nx_data(&x), 0);
    T_EQ_INT(nx_adapt(&x), 0);
    T_EQ_INT(nx_navdata(&x), 0);
    T_ASSERT(png != NULL);
    if (png == NULL)
        return;
    /* a weather picture of three chunks: the PNG, then bytes a decoder ignores */
    memset(png, 0, 13000);
    memcpy(png, WX_PNG, sizeof WX_PNG);
    wx_files(&x, 1, png, 13000);
    env_config(&fc);
    fc.auth = n_auth;
    T_EQ_INT(env_start_cfg(&x.e, &fc), 0);
    memset(priv, 8, sizeof priv);
    noise_keypair_from_private(&key, priv);
    v2srv_config_defaults(&vc);
    vc.listen = "127.0.0.1:0";
    vc.key = key;
    vc.auth = n_auth;
    vc.build_threads = 1;
    vc.max_per_ip = 0;
    vc.login_burst = 0;
    vc.weather_dir = x.dir;
    vc.weather_poll_ms = 500;
    vc.facility_dir = x.dir; /* the server runs the ARTCC's automation */
    vc.eram_route_ms = 5000;  /* route lines: 5 s (30 s by default) */
    vc.eram_coast_ms = 10000; /* coasting tracks: 10 s (5 minutes) */
    vc.eram_ca_ms = 1000;     /* conflict alert passes: 1 s (5 s) */
    x.v = nx_server(&x, &vc);
    T_ASSERT(x.v != NULL);
    if (x.v == NULL) {
        nx_stop(&x);
        nx_data_free(&x);
        buf_free(&a);
        free(png);
        return;
    }
    login_atc(&x.e, &fsd, "EIDW_DEL", 1009, 5);
    pump(&x.e, 5);
    tc_send(&x.e, &fsd, "%EIDW_DEL:21900:2:50:5:53.42130:-6.27010:0");
    p1 = nx_raw(&x, V2_ROLE_PILOT, 1003, "EIN123", 0);
    p2 = nx_raw(&x, V2_ROLE_PILOT, 1012, "RYR1", 0);
    v2atc = nx_raw(&x, V2_ROLE_ATC, 1004, "EIDW_X_DEL", V2_CAP_ATC_TRACKS);
    for (i = 0; i < x.nraw; i++)
        T_ASSERT(nx_until(&x, &x.ev[i].online, 1));
    {
        v2_msg m;
        v2_motion mo;
        v2_msg_init(&m, V2_MSG_ATC_CONFIG);
        m.u.atc_config.facility = 2;
        m.u.atc_config.range_nm = 50;
        m.u.atc_config.nfreq = 1;
        m.u.atc_config.freq_khz[0] = 121875;
        T_EQ_INT(v2c_send(x.raw[v2atc], &m), 0);
        memset(&mo, 0, sizeof mo);
        mo.kind = V2_MODEL_STATIC;
        mo.lat = deg_lat(53.4213);
        mo.lon = deg_lon(-6.2701);
        nx_own(&x, v2atc, &mo);
    }
    /* 3.6 nm apart, above the conflict alert floor: EIN123 at FL350, RYR1 at FL390 (assigned) */
    nx_put(&x, p1, 53.4800, -6.1500, 35000, 90.0, 02000);
    nx_put(&x, p2, 53.4800, -6.0500, 39000, 270.0, 02001);
    nx_file(&x, p1, "I", "SUROX UL975 LAPEN", "PBN/A1B1");
    nx_file_alt(&x, p2, "I", "SUROX UL975 LAPEN", "PBN/A1B1", "FL390");
    T_ASSERT(nx_expect(&x, &fsd, "$FPEIN123:"));
    T_ASSERT(nx_expect(&x, &fsd, "$FPRYR1:"));
    tc_send(&x.e, &fsd, "$CQEIDW_DEL:@94835:BC:EIN123:2000");
    tc_send(&x.e, &fsd, "$CQEIDW_DEL:@94835:BC:RYR1:2001");
    nx_eram_ms = 5000;
    C = nx_engine(&x, 1006);
    G = nx_engine(&x, 1001);
    N = nx_engine(&x, 1002);
    nx_eram_ms = 0;
    T_EQ_INT(nx_start(&x, C, "EISN", "EISN", "eisn-ctr", "Controller", "Controller1"), 3);
    T_EQ_INT(nx_start(&x, G, "EISN", "EISN", "eisn-ctr", "Controller", "Controller1"), 3);
    T_EQ_INT(nx_start(&x, N, "EISN", "EISN", "eisn-n", "Controller", "Controller1"), 3);
    T_EQ_STR(nas_callsign(x.eng[G]), "EISN_1_CTR");
    nx_activate(&x, C, 127500000);
    nx_activate(&x, G, 127500000);
    nx_activate(&x, N, 129100000);
    sc = v2c_session(nas_v2c(x.eng[C]));
    sg = v2c_session(nas_v2c(x.eng[G]));
    sn = v2c_session(nas_v2c(x.eng[N]));
    nx_sub(&x, G, "FlightPlans", "EISN");
    for (i = 0; i < 3; i++) {
        int e = i == 0 ? C : i == 1 ? G : N;
        const char *sec = e == N ? "02" : "01";
        nx_sub(&x, e, "EramTracks", "EISN");
        nx_sub(&x, e, "EramShortTermConflicts", "EISN");
        nx_sub_sector(&x, e, "EramDataBlocks", sec);
        nx_sub_sector(&x, e, "EramSectorConfiguration", sec);
        nx_sub_sector(&x, e, "EramRouteLines", sec);
        nx_sub_sector(&x, e, "EramCrrGroups", sec);
    }

    T_CASE("nas 6i: a neighbouring centre by sector and by its letter when only one is open");
    {
        tclient other;
        int ca;
        login_atc(&x.e, &other, "TOR_N_CTR", 1017, 5);
        pump(&x.e, 5);
        tc_send(&x.e, &other, "%TOR_N_CTR:23700:6:150:5:53.42130:-6.27010:0");
        nx_sub(&x, C, "OpenPositions", "EISN");
        T_ASSERT(nx_call_has(&x, C, "ReceiveOpenPositions", "YCE", (const char *)NULL));
        T_ASSERT(nx_ecmd2(&x, C, "QT EIN123", NULL, "TRACK START"));
        T_ASSERT(nx_eta(&x, G, "EIN123", et_level, "EISN_CTR"));
        T_ASSERT(nx_eta(&x, N, "EIN123", et_level, "EISN_CTR"));
        T_ASSERT(nx_ecmd2(&x, C, "Y EIN123", NULL, "HANDOFF"));
        T_ASSERT(nx_expect(&x, &other, "$HOEISN_CTR:TOR_N_CTR:EIN123"));
        T_ASSERT(nx_eta(&x, G, "EIN123", et_peer, "TOR_N_CTR"));
        T_ASSERT(nx_ecmd2(&x, C, "EIN123", NULL, "HANDOFF RECALLED"));
        ca = nx_raw(&x, V2_ROLE_ATC, 1018, "TOR_APP", V2_CAP_ATC_TRACKS);
        T_ASSERT(nx_until(&x, &x.ev[ca].online, 1));
        {
            v2_msg m;
            v2_msg_init(&m, V2_MSG_ATC_CONFIG);
            m.u.atc_config.facility = 5;
            m.u.atc_config.range_nm = 90;
            m.u.atc_config.nfreq = 1;
            m.u.atc_config.freq_khz[0] = 125000;
            T_EQ_INT(v2c_send(x.raw[ca], &m), 0);
            nx_own(&x, ca, &x.own[v2atc]);
        }
        T_ASSERT(nx_call_has(&x, C, "ReceiveOpenPositions", "YAN", (const char *)NULL));
        T_ASSERT(nx_ecmd(&x, C, "Y EIN123", NULL, "ILLEGAL SECTOR"));
        T_ASSERT(nx_ecmd2(&x, C, "YAN EIN123", NULL, "HANDOFF"));
        T_ASSERT(nx_eta(&x, N, "EIN123", et_peer, "TOR_APP"));
        T_ASSERT(nx_ecmd2(&x, C, "EIN123", NULL, "HANDOFF RECALLED"));
        T_ASSERT(nx_ecmd2(&x, C, "YCE EIN123", NULL, "HANDOFF"));
        T_ASSERT(nx_expect(&x, &other, "$HOEISN_CTR:TOR_N_CTR:EIN123"));
        T_ASSERT(nx_ecmd2(&x, C, "EIN123", NULL, "HANDOFF RECALLED"));
        T_ASSERT(nx_ecmd2(&x, C, "QX EIN123", NULL, "TRACK DROP"));
        T_ASSERT(nx_expect(&x, &fsd, "$CQEISN_CTR:@94835:DR:EIN123"));
        tc_close(&other);
    }

    T_CASE("nas 6f: the server's weather picture reaches the displays; withdrawn, it clears");
    nx_sub(&x, C, "NexradData", "EISN");
    T_ASSERT(nx_nexrad(&x, C, png, 13000));
    nx_sub(&x, N, "NexradData", "EISN");
    T_ASSERT(nx_nexrad(&x, N, png, 13000));
    wx_files(&x, 0, NULL, 0);
    T_ASSERT(nx_nexrad(&x, C, NULL, 0));
    T_ASSERT(nx_nexrad(&x, N, NULL, 0));

    T_CASE("nas 6f: QT starts track; /OK takes it from another sector (forced), as FSD and v2 see it");
    T_ASSERT(nx_ecmd2(&x, C, "QT EIN123", NULL, "TRACK START"));
    T_ASSERT(nx_expect(&x, &fsd, "$CQEISN_CTR:@94835:IT:EIN123"));
    T_ASSERT(nx_eta(&x, N, "EIN123", et_owner, "EISN_CTR"));
    T_ASSERT(nx_ecmd(&x, N, "QQ 110 EIN123", NULL, "TRACK NOT OWNED"));
    T_ASSERT(nx_ecmd2(&x, N, "/OK EIN123", NULL, "FORCED HANDOFF"));
    T_ASSERT(nx_expect(&x, &fsd, "$CQEISN_N_CTR:@94835:IT:EIN123"));
    T_ASSERT(nx_eta(&x, G, "EIN123", et_owner, "EISN_N_CTR"));
    T_ASSERT(nx_eta(&x, G, "EIN123", et_forced, &one)); /* field E: K */
    T_ASSERT(raw_owner_is(&x, v2atc, sn));
    T_ASSERT(nx_ecmd2(&x, N, "QT RYR1", NULL, "TRACK START"));
    T_ASSERT(nx_expect(&x, &fsd, "$CQEISN_N_CTR:@94835:IT:RYR1"));

    T_CASE("nas 6f: QQ for several flights at once; /// overrides the owner check");
    T_ASSERT(nx_ecmd(&x, N, "QQ 110 EIN123/RYR1", NULL, NULL));
    interim = 110;
    T_ASSERT(nx_eta(&x, C, "EIN123", et_interim, &interim));
    T_ASSERT(nx_eta(&x, G, "RYR1", et_interim, &interim));
    T_ASSERT(nx_line(&x, &fsd, "$CQEISN_N_CTR:", ":TA:EIN123:11000"));
    T_ASSERT(nx_line(&x, &fsd, "$CQEISN_N_CTR:", ":TA:RYR1:11000"));
    T_ASSERT(nx_ecmd(&x, C, "QQ 120 EIN123", NULL, "TRACK NOT OWNED"));
    T_ASSERT(nx_ecmd(&x, C, "QQ /// 120 EIN123", NULL, NULL));
    interim = 120;
    T_ASSERT(nx_eta(&x, N, "EIN123", et_interim, &interim));

    T_CASE("nas 6f: QU route lines are the sector's: both displays on 01 get them, and they go together");
    T_ASSERT(nx_ecmd2(&x, C, "QU 20 EIN123/RYR1", NULL, "EIN123/RYR1"));
    T_ASSERT(nx_call_has(&x, C, "ReceiveEramRouteLines", "EIN123", "RYR1", (const char *)NULL));
    T_ASSERT(nx_call_has(&x, G, "ReceiveEramRouteLines", "EIN123", "RYR1", (const char *)NULL));
    /* 5 s here (30 s by default), and a grace of 5 s at the server */
    T_ASSERT(nx_call_has(&x, G, "DeleteEramRouteLines", "EIN123", "RYR1", (const char *)NULL));
    T_ASSERT(nx_call_has(&x, C, "DeleteEramRouteLines", "EIN123", "RYR1", (const char *)NULL));
    T_ASSERT(nx_ecmd(&x, G, "QU /M EIN123", NULL, NULL));
    T_ASSERT(nx_call_has(&x, C, "ReceiveEramRouteLines", "EIN123", (const char *)NULL));
    T_ASSERT(nx_ecmd(&x, C, "QU EIN123", NULL, NULL)); /* cleared now */
    T_ASSERT(nx_call_has(&x, G, "DeleteEramRouteLines", "EIN123", (const char *)NULL));
    T_ASSERT(nx_ecmd(&x, C, "QU SUROX EIN123", NULL, "TRACK NOT OWNED"));
    T_ASSERT(nx_ecmd(&x, N, "QU DUBTS EIN123", NULL, "FIX NOT ON ROUTE"));
    T_ASSERT(nx_ecmd(&x, N, "QU LAPEN EIN123", NULL, NULL)); /* direct: the route from here */
    T_ASSERT(nx_line(&x, &fsd, "$AMEISN_N_CTR:", ":DUB"));
    T_ASSERT(nx_call_has(&x, G, "ReceiveFlightPlans", "EIN123", "LAPEN", (const char *)NULL));

    T_CASE("nas 6f: AM amends the plan for everyone; a plaintext controller's amendment reaches the displays");
    T_ASSERT(nx_ecmd(&x, N, "AM EIN123 ALT 330 RMK ++NEW PILOT++", NULL, NULL));
    {
        char line[1024] = "";
        long long end = loop_now_ms() + NX_WAIT_MS;
        while (strstr(line, "NEW PILOT") == NULL && loop_now_ms() < end)
            if (nx_take(&fsd, "$AMEISN_N_CTR:", line, sizeof line) != 0)
                nx_pump(&x, 2);
        T_ASSERT(strstr(line, "NEW PILOT") != NULL);
        T_ASSERT(strstr(line, ":FL330:") != NULL || strstr(line, ":33000:") != NULL);
        if (strstr(line, ":FL330:") == NULL && strstr(line, ":33000:") == NULL)
            fprintf(stderr, "AM line: %s\n", line);
    }
    T_ASSERT(nx_call_has(&x, G, "ReceiveFlightPlans", "EIN123", "NEW PILOT", (const char *)NULL));
    tc_send(&x.e, &fsd,
            "$AMEIDW_DEL:SERVER:RYR1:I:B738/L:450:EIDW:1200:0:39000:LEMD:2:30:4:0:LEBL:FROM FSD:SUROX UL975 LAPEN");
    T_ASSERT(nx_call_has(&x, G, "ReceiveFlightPlans", "RYR1", "FROM FSD", (const char *)NULL));
    /* a code from the ARTCC's banks: LEMD is outside, and with no external bank the internal one serves */
    T_ASSERT(nx_ecmd(&x, N, "QB RYR1", NULL, NULL));
    T_ASSERT(nx_line(&x, &fsd, "$CQEISN_N_CTR:", ":BC:RYR1:22"));

    T_CASE("nas 6f: quick look, CRR groups and halos are the sector's too");
    T_ASSERT(nx_eba(&x, G, "EIN123", eb_format, "PairedLdb"));
    T_ASSERT(nx_ecmd(&x, C, "QL 02", NULL, NULL));
    T_ASSERT(nx_eba(&x, G, "EIN123", eb_format, "Fdb"));
    T_ASSERT(nx_eba(&x, C, "RYR1", eb_format, "Fdb"));
    T_ASSERT(nx_ecmd(&x, G, "LF //SUROX WX1 EIN123", NULL, NULL));
    T_ASSERT(nx_call_has(&x, C, "ReceiveEramCrrGroups", "WX1", (const char *)NULL));
    T_ASSERT(nx_eba(&x, C, "EIN123", eb_crr, "WX1"));
    buf_reset(&a);
    mp_str(&a, "WX1");
    mp_str(&a, "Coral");
    T_EQ_INT(nc_invoke(&x.hub[C], "SetEramCrrGroupColor", &a, 2, 3000), 2);
    T_ASSERT(nx_call_has(&x, G, "ReceiveEramCrrGroups", "WX1", "Coral", (const char *)NULL));
    T_ASSERT(nx_ecmd(&x, C, "LF WX1 EIN123", NULL, NULL)); /* it leaves the group */
    T_ASSERT(nx_eba(&x, G, "EIN123", eb_crr, ""));
    T_ASSERT(nx_ecmd(&x, C, "LF WX9 EIN123", NULL, "ILLEGAL LABEL"));
    buf_reset(&a);
    mp_str(&a, "WX1");
    T_EQ_INT(nc_invoke(&x.hub[G], "ClearOrDeleteEramCrrGroup", &a, 1, 3000), 2); /* empty: deleted */
    T_ASSERT(nx_call_has(&x, C, "DeleteEramCrrGroups", "WX1", (const char *)NULL));
    T_ASSERT(nx_ecmd(&x, C, "QP J EIN123", NULL, NULL));
    T_ASSERT(nx_eba(&x, G, "EIN123", eb_halo, "Standard"));
    T_ASSERT(nx_ecmd(&x, G, "QP J EIN123", NULL, NULL));
    T_ASSERT(nx_eba(&x, C, "EIN123", eb_halo, "None"));
    T_ASSERT(nx_ecmd(&x, C, "QP T EIN123", NULL, "NOT ELIGIBLE")); /* FL350: no reduced separation */
    T_ASSERT(nx_ecmd(&x, C, "QL", NULL, NULL)); /* quick look off */
    T_ASSERT(nx_eba(&x, G, "EIN123", eb_format, "PairedLdb"));

    T_CASE("nas 6f: conflict alert: the server's pass on data block altitudes, at every display");
    /* RYR1 cleared down to 110 (above) passes through EIN123's level: in conflict until now */
    T_ASSERT(nx_ecmd(&x, N, "QQ EIN123/RYR1", NULL, NULL)); /* interims gone: FL330 below, FL390 above */
    T_ASSERT(nx_call_has(&x, G, "DeleteEramShortTermConflicts", "EIN123", (const char *)NULL));
    T_ASSERT(nx_eba(&x, N, "EIN123", eb_conflict, "NoConflict"));
    T_ASSERT(nx_ecmd(&x, N, "QQ 350 RYR1", NULL, NULL)); /* down to EIN123's level */
    T_ASSERT(nx_call_has(&x, C, "ReceiveEramShortTermConflicts", "EIN123", "RYR1", (const char *)NULL));
    T_ASSERT(nx_call_has(&x, N, "ReceiveEramShortTermConflicts", "EIN123", "RYR1", (const char *)NULL));
    T_ASSERT(nx_eba(&x, N, "EIN123", eb_conflict, "ControlledControlled"));
    T_ASSERT(nx_ecmd(&x, N, "QQ 390 RYR1", NULL, NULL));
    T_ASSERT(nx_call_has(&x, G, "DeleteEramShortTermConflicts", "EIN123", (const char *)NULL));
    T_ASSERT(nx_eba(&x, N, "EIN123", eb_conflict, "NoConflict"));

    T_CASE("nas 6f: QH freezes a track where it is put, for every display; QT starts it again");
    T_ASSERT(nx_ecmd(&x, C, "QH F //SUROX EIN123", NULL, "TRACK NOT OWNED"));
    T_ASSERT(nx_ecmd2(&x, N, "QH F //SUROX EIN123", NULL, "TRACK FROZEN"));
    T_ASSERT(nx_eta(&x, C, "EIN123", et_status, "Frozen"));
    {
        double at[2] = {53.2667, -5.5333};
        T_ASSERT(nx_eta(&x, G, "EIN123", et_near, at));
    }
    T_ASSERT(nx_ecmd2(&x, N, "QT EIN123", NULL, "TRACK START"));
    T_ASSERT(nx_eta(&x, G, "EIN123", et_status, "Normal"));

    T_CASE("nas 6f: a pilot who drops off coasts; back on the assigned code, the track associates again");
    T_ASSERT(nx_ecmd(&x, N, "QQ 120 EIN123", NULL, NULL));
    interim = 120;
    T_ASSERT(nx_eta(&x, G, "EIN123", et_interim, &interim));
    v2c_stop(x.raw[p1], tp_driver_now());
    x.has_own[p1] = 0;
    {
        const char *w[2] = {"Coasting", "EISN_N_CTR"};
        T_ASSERT(nx_eta(&x, C, "EIN123", et_status_owner, w));
        T_ASSERT(nx_eta(&x, G, "EIN123", et_status_owner, w));
    }
    T_ASSERT(nx_ecmd(&x, C, "QX EIN123", NULL, "TRACK NOT OWNED"));
    p1 = nx_raw(&x, V2_ROLE_PILOT, 1003, "EIN123", 0);
    T_ASSERT(nx_until(&x, &x.ev[p1].online, 1));
    nx_put(&x, p1, 53.4800, -6.1500, 35000, 90.0, 02000);
    T_ASSERT(nx_expect(&x, &fsd, "$CQEISN_N_CTR:@94835:IT:EIN123"));
    {
        const char *w[2] = {"Normal", "EISN_N_CTR"};
        T_ASSERT(nx_eta(&x, C, "EIN123", et_status_owner, w));
    }
    interim = 120;
    T_ASSERT(nx_eta(&x, G, "EIN123", et_interim, &interim)); /* what it had comes back */
    /* a coasting track nobody finds is dropped (10 s here, 5 minutes by default) */
    v2c_stop(x.raw[p1], tp_driver_now());
    x.has_own[p1] = 0;
    T_ASSERT(nx_eta(&x, G, "EIN123", et_status, "Coasting"));
    nc_clear(&x.hub[G]);
    T_ASSERT(nx_call_has(&x, G, "DeleteEramTracks", "EIN123", (const char *)NULL));
    p1 = nx_raw(&x, V2_ROLE_PILOT, 1003, "EIN123", 0);
    T_ASSERT(nx_until(&x, &x.ev[p1].online, 1));
    nx_put(&x, p1, 53.4800, -6.1500, 35000, 90.0, 02000);
    nx_file(&x, p1, "I", "SUROX UL975 LAPEN", "PBN/A1B1");

    T_CASE("nas 6f: an engine stops dead: the others still get the server's conflict alert and route line expiry");
    {
        uint64_t lo = sc < sg ? (sc < sn ? sc : sn) : (sg < sn ? sg : sn);
        int stopped = lo == sc ? C : lo == sg ? G : N;
        int s1 = stopped == C ? G : C, s2 = stopped == N ? G : N;
        const char *s1cs = nas_callsign(x.eng[s1]);
        char line[64];
        int got = 0, k;
        /* s1 owns both, so that nothing of them depends on the engine that stops */
        {
            /* the target back on the network, and its plan, at s1 first */
            long long end = loop_now_ms() + NX_WAIT_MS;
            char fb[64];
            while (eram_cmd(&x.hub[s1], "QT EIN123", NULL, fb, sizeof fb, NULL, 0) != 1 && loop_now_ms() < end)
                nx_spin(&x, 250);
            T_ASSERT(loop_now_ms() < end);
        }
        T_ASSERT(nx_ecmd(&x, s1, "/OK RYR1", NULL, NULL));
        T_ASSERT(nx_eta(&x, s2, "RYR1", et_owner, s1cs));
        T_ASSERT(nx_eta(&x, s2, "EIN123", et_owner, s1cs));
        nx_freeze(&x, stopped);
        T_ASSERT(nx_ecmd(&x, s1, "QQ 350 RYR1", NULL, NULL));
        for (k = 0; k < 3 && !got; k++)
            got = nx_call_has(&x, s2, "ReceiveEramShortTermConflicts", "EIN123", "RYR1", (const char *)NULL);
        T_ASSERT(got);
        T_ASSERT(nx_call_has(&x, s1, "ReceiveEramShortTermConflicts", "EIN123", "RYR1", (const char *)NULL));
        snprintf(line, sizeof line, "$CQ%s:@94835:IT:RYR1", s1cs);
        T_ASSERT(nx_saw(&fsd, line) || nx_expect(&x, &fsd, line));
        T_ASSERT(nx_ecmd(&x, s1, "QU 10 EIN123", NULL, NULL));
        T_ASSERT(nx_call_has(&x, s1, "ReceiveEramRouteLines", "EIN123", (const char *)NULL));
        T_ASSERT(nx_call_has(&x, s1, "DeleteEramRouteLines", "EIN123", (const char *)NULL));
    }

    for (i = 0; i < x.neng; i++) {
        nc_close(&x.hub[i]);
        x.hub_on[i] = 0;
    }
    for (i = 0; i < x.neng; i++)
        nas_free(x.eng[i]);
    x.neng = 0;
    memset(x.frozen, 0, sizeof x.frozen);
    for (i = 0; i < x.nraw; i++)
        v2c_free(x.raw[i]);
    x.nraw = 0;
    tc_close(&fsd);
    nx_stop(&x);
    {
        char path[700];
        snprintf(path, sizeof path, "%s/weather.json", x.dir);
        (void)remove(path);
        snprintf(path, sizeof path, "%s/EISN.png", x.dir);
        (void)remove(path);
    }
    nx_data_free(&x);
    buf_free(&a);
    free(png);
}

/* ---- 6g: the tower remainder -------------------------------------------------------------- */

/* A target moving gs knots on course trk, climbing vs ft/min. */
static void nx_move(nx *x, int i, double lat, double lon, int alt_ft, double trk, double gs, double vs, int on_ground,
                    unsigned code)
{
    v2_motion m;
    double r = trk * 3.14159265358979323846 / 180.0, cms = gs * 51.4444;
    memset(&m, 0, sizeof m);
    m.kind = V2_MODEL_FULL;
    m.lat = deg_lat(lat);
    m.lon = deg_lon(lon);
    m.alt = (int32_t)lround(alt_ft * 30.48);
    m.hdg = (uint16_t)lround(fmod(trk, 360.0) * 65536.0 / 360.0);
    m.vn = (int32_t)lround(cms * cos(r));
    m.ve = (int32_t)lround(cms * sin(r));
    m.vu = (int32_t)lround(vs * 30.48 / 60.0);
    m.flags = on_ground ? V2_MF_ON_GROUND : 0;
    m.disc.xpdr_code = (uint16_t)code;
    m.disc.xpdr_mode = V2_XPDR_MODE_C;
    nx_own(x, i, &m);
}

/* EIDW 10R - 28L as a safety logic file, with 16 - 34 across it and a hold
 * bar on 16 - 34 short of 10R - 28L. */
static const char SL_EIDW[] =
    "{\"type\":\"FeatureCollection\",\"features\":["
    "{\"type\":\"Feature\",\"properties\":{\"id\":\"10R - 28L\"},\"geometry\":{\"type\":\"Polygon\",\"coordinates\":[["
    "[-6.2898,53.4211025],[-6.2898,53.4206975],[-6.2505,53.4210975],[-6.2505,53.4215025],[-6.2898,53.4211025]]]}},"
    "{\"type\":\"Feature\",\"properties\":{\"id\":\"16 - 34\"},\"geometry\":{\"type\":\"Polygon\",\"coordinates\":[["
    "[-6.2696603,53.43],[-6.2703397,53.43],[-6.2703397,53.412],[-6.2696603,53.412],[-6.2696603,53.43]]]}},"
    "{\"type\":\"Feature\",\"properties\":{\"runwayId\":\"10R - 28L\",\"crossRunwayId\":\"16 - 34\"},"
    "\"geometry\":{\"type\":\"LineString\",\"coordinates\":[[-6.2703397,53.4218],[-6.2696603,53.4218]]}}]}";

/* A plan arriving at EIDW. */
static void nx_file_arr(nx *x, int i)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
    m.u.fp.op = V2_FP_FILE;
    m.u.fp.to.kind = V2_DEST_SERVER;
    m.u.fp.plan.rules = slice_cstr("I");
    m.u.fp.plan.aircraft = slice_cstr("B738/M-SDE2E3FGHIJ1RWY/LB1");
    m.u.fp.plan.tas = slice_cstr("440");
    m.u.fp.plan.dep = slice_cstr("EGLL");
    m.u.fp.plan.dep_time = slice_cstr("1100");
    m.u.fp.plan.alt = slice_cstr("FL330");
    m.u.fp.plan.dest = slice_cstr("EIDW");
    m.u.fp.plan.hrs_enroute = slice_cstr("1");
    m.u.fp.plan.min_enroute = slice_cstr("10");
    m.u.fp.plan.hrs_fuel = slice_cstr("3");
    m.u.fp.plan.min_fuel = slice_cstr("0");
    m.u.fp.plan.alternate = slice_cstr("EINN");
    m.u.fp.plan.remarks = slice_cstr("/V/");
    m.u.fp.plan.route = slice_cstr("BUCGO UL9 LIFFY");
    T_EQ_INT(v2c_send(x->raw[i], &m), 0);
}

static void nx_safety(nx *x, int i, const char *config, const char *inhibit)
{
    buf a;
    buf_init(&a, 256);
    mp_str(&a, "EIDW");
    mp_array(&a, 3);
    mp_array(&a, 0);
    mp_str(&a, config);
    mp_array(&a, inhibit != NULL);
    if (inhibit != NULL)
        mp_str(&a, inhibit);
    T_EQ_INT(nc_invoke(&x->hub[i], "UpdateAsdexSafetyLogicConfiguration", &a, 2, 3000), 2);
    buf_free(&a);
}

/* A data file of the test's directory. */
static void nx_put_file(nx *x, const char *rel, const void *p, size_t n)
{
    char path[800];
    snprintf(path, sizeof path, "%s/%s", x->dir, rel);
    T_EQ_INT(write_file(path, p, n), 0);
}

/* A track call of either engine that holds every needle, for both. */
static int nx_both(nx *x, int a, int b, const char *target, const char *n1, const char *n2)
{
    return nx_call_has(x, a, target, n1, n2, (const char *)NULL) &&
           nx_call_has(x, b, target, n1, n2, (const char *)NULL);
}

/* The strip and departure windows share the radar's session. */
static int nx_browser(nx *x, int i, const char *action, int status, const char *needle)
{
    buf resp;
    char headers[96], line[32];
    int ok;
    buf_init(&resp, 1u << 20);
    snprintf(headers, sizeof headers, "X-Display-Key: %s\r\n", nas_browser_key(x->eng[i]));
    snprintf(line, sizeof line, "HTTP/1.1 %d", status);
    ok = nc_http(&x->hub[i], action ? "POST" : "GET", action ? "/display/action" : "/display/state",
                 headers, action, &resp) == 0 && bhas(&resp, line) && bhas(&resp, needle);
    if (!ok)
        fprintf(stderr, "browser %s, wanted %s (%s), got %.240s\n", action ? action : "state", needle, line, body_of(&resp));
    buf_free(&resp);
    return ok;
}

static void test_tower6g(void)
{
    nx x;
    fsd_config fc;
    v2srv_config vc;
    noise_keypair key;
    uint8_t priv[32], jpg[512];
    tclient fsd, atis;
    buf a, resp;
    char k1[17], path[800];
    int A, B, p1, p2, p3, v2atc, i, live;
    uint64_t sa, sb;
    size_t jn;
    memset(&x, 0, sizeof x);
    buf_init(&a, 1u << 16);
    buf_init(&resp, 1u << 20);

    T_CASE("nas 6g: two Dublin Tower engines, a plaintext and a plain v2 controller");
    T_EQ_INT(nx_data(&x), 0);
    T_EQ_INT(nx_navdata(&x), 0);
    {
        const char *at;
        buf doc;
        buf_init(&doc, 1u << 20);
        nas_demo_artcc(&doc);
        buf_putc(&doc, 0);
        at = strstr(doc.p, "\"towerCabConfiguration\":");
        T_ASSERT(at != NULL);
        if (at) {
            buf_put(&a, doc.p, (size_t)(at - doc.p));
            buf_puts(&a, "\"tdlsConfiguration\":{\"depFreqs\":[{\"value\":\"125.50\"}]},");
            buf_puts(&a, at);
            nx_put_file(&x, "ARTCCs/EISN.json", a.p, a.len);
            buf_reset(&a);
        }
        buf_free(&doc);
    }
    snprintf(path, sizeof path, "%s/SafetyLogic", x.dir);
    T_EQ_INT(fs_mkdir(path), 0);
    snprintf(path, sizeof path, "%s/SafetyLogic/EISN", x.dir);
    T_EQ_INT(fs_mkdir(path), 0);
    nx_put_file(&x, "SafetyLogic/EISN/EIDW.geojson", SL_EIDW, sizeof SL_EIDW - 1u);
    snprintf(path, sizeof path, "%s/TowerCabImages", x.dir);
    T_EQ_INT(fs_mkdir(path), 0);
    snprintf(path, sizeof path, "%s/TowerCabImages/EISN", x.dir);
    T_EQ_INT(fs_mkdir(path), 0);
    jn = t_cab_jpeg(jpg, 0);
    nx_put_file(&x, "TowerCabImages/EISN/EIDW-HighRes.jpg", jpg, jn);
    jn = t_cab_jpeg(jpg, 0x16); /* no top right longitude: the client could not place it */
    nx_put_file(&x, "TowerCabImages/EISN/EIDW-LowRes.jpg", jpg, jn);
    env_config(&fc);
    fc.auth = n_auth;
    T_EQ_INT(env_start_cfg(&x.e, &fc), 0);
    memset(priv, 9, sizeof priv);
    noise_keypair_from_private(&key, priv);
    v2srv_config_defaults(&vc);
    vc.listen = "127.0.0.1:0";
    vc.key = key;
    vc.auth = n_auth;
    vc.build_threads = 1;
    vc.max_per_ip = 0;
    vc.login_burst = 0;
    vc.facility_dir = x.dir;     /* the server runs the tower's automation */
    vc.asdex_coast_ms = 6000;    /* coasted and dropped tracks: 6 s (45 s by default) */
    vc.asdex_suspend_ms = 12000; /* suspended tracks: 12 s (an hour) */
    vc.asdex_inhibit_ms = 12000; /* arrival alert inhibits: 12 s (3 minutes) */
    x.v = nx_server(&x, &vc);
    T_ASSERT(x.v != NULL);
    if (x.v == NULL) {
        nx_stop(&x);
        nx_data_free(&x);
        buf_free(&a);
        buf_free(&resp);
        return;
    }
    login_atc(&x.e, &fsd, "EIDW_DEL", 1009, 5);
    pump(&x.e, 5);
    tc_send(&x.e, &fsd, "%EIDW_DEL:21900:2:50:5:53.42130:-6.27010:0");
    p1 = nx_raw(&x, V2_ROLE_PILOT, 1003, "EIN123", 0);
    p2 = nx_raw(&x, V2_ROLE_PILOT, 1012, "RYR1", 0);
    p3 = nx_raw(&x, V2_ROLE_PILOT, 1014, "EIN9", 0);
    v2atc = nx_raw(&x, V2_ROLE_ATC, 1004, "EIDW_X_GND", V2_CAP_ATC_TRACKS);
    for (i = 0; i < x.nraw; i++)
        T_ASSERT(nx_until(&x, &x.ev[i].online, 1));
    {
        v2_msg m;
        v2_motion mo;
        v2_msg_init(&m, V2_MSG_ATC_CONFIG);
        m.u.atc_config.facility = 3;
        m.u.atc_config.range_nm = 50;
        m.u.atc_config.nfreq = 1;
        m.u.atc_config.freq_khz[0] = 121800;
        T_EQ_INT(v2c_send(x.raw[v2atc], &m), 0);
        memset(&mo, 0, sizeof mo);
        mo.kind = V2_MODEL_STATIC;
        mo.lat = deg_lat(53.4213);
        mo.lon = deg_lon(-6.2701);
        nx_own(&x, v2atc, &mo);
    }
    /* EIN123 on 28L, 300 m in; RYR1 a mile out on final to it */
    nx_move(&x, p1, 53.42125, -6.2550, 242, 269.4, 0.0, 0.0, 1, 02001);
    nx_move(&x, p2, 53.42158, -6.2226, 542, 269.4, 140.0, -700.0, 0, 02002);
    nx_move(&x, p3, 53.4280, -6.2600, 242, 90.0, 0.0, 0.0, 1, 02003); /* on the apron */
    nx_file(&x, p1, "I", "SUROX UL975 LAPEN", "PBN/A1B1");
    nx_file_arr(&x, p2);
    nx_file(&x, p3, "I", "SUROX UL975 LAPEN", "PBN/A1B1");
    T_ASSERT(nx_expect(&x, &fsd, "$FPEIN123:"));
    T_ASSERT(nx_expect(&x, &fsd, "$FPRYR1:"));
    T_ASSERT(nx_expect(&x, &fsd, "$FPEIN9:"));
    tc_send(&x.e, &fsd, "$CQEIDW_DEL:@94835:BC:EIN123:2001");
    tc_send(&x.e, &fsd, "$CQEIDW_DEL:@94835:BC:RYR1:2002");
    tc_send(&x.e, &fsd, "$CQEIDW_DEL:@94835:BC:EIN9:2003");
    nx_asdex_ms = 6000;
    A = nx_engine(&x, 1001);
    B = nx_engine(&x, 1002);
    nx_asdex_ms = 0;
    T_EQ_INT(nx_start(&x, A, "EISN", "EIDW", "eidw-twr", "Controller", "Controller1"), 3);
    T_EQ_INT(nx_start(&x, B, "EISN", "EIDW", "eidw-twr", "Controller", "Controller1"), 3);
    T_CASE("nas 6i: browser pages require the local key and a writable position");
    T_EQ_INT(nc_http(&x.hub[A], "GET", "/display/strips", "", NULL, &resp), 0);
    T_ASSERT(bhas(&resp, "browser.js") && !bhas(&resp, nas_browser_key(x.eng[A])));
    T_EQ_INT(nc_http(&x.hub[A], "GET", "/display/state", "", NULL, &resp), 0);
    T_ASSERT(bhas(&resp, "403"));
    T_ASSERT(nx_browser(&x, A, "[\"blank\",\"EIDW\"]", 400, "read only"));
    nx_activate(&x, A, 118600000);
    nx_activate(&x, B, 118600000);
    sa = v2c_session(nas_v2c(x.eng[A]));
    sb = v2c_session(nas_v2c(x.eng[B]));
    nas_hex64(k1, v2c_session(x.raw[p1]));
    for (i = 0; i < 2; i++) {
        int e = i == 0 ? A : B;
        nx_sub(&x, e, "AsdexSafetyLogicConfiguration", "EIDW");
        nx_sub(&x, e, "AsdexHoldBars", "EIDW");
        nx_sub(&x, e, "AsdexAlerts", "EIDW");
        nx_sub(&x, e, "AsdexTracks", "EIDW");
        nx_sub(&x, e, "SaabSaidTracks", "EIDW");
    }
    T_ASSERT(nx_both(&x, A, B, "ReceiveAsdexTracks", "EIN123", "Associated"));
    T_ASSERT(nx_both(&x, A, B, "ReceiveAsdexTracks", "EIN9", "Associated"));
    T_ASSERT(nx_both(&x, A, B, "ReceiveSaabSaidTracks", "EIN9", "Associated"));

    T_CASE("nas 6i: a browser moves a strip and sends a departure clearance seen on both displays");
    T_ASSERT(nx_browser(&x, A, "[\"new\",[[\"sep1\",\"\",false,4,false,[\"RELEASES\"]],[\"EIDW\",\"eidw-cd\",1,0]]]", 200, "OK"));
    T_ASSERT(nx_browser(&x, A, "[\"move\",[\"EIDW\",\"sep1\",[\"EIDW\",\"eidw-gc\",0,0]]]", 200, "OK"));
    T_ASSERT(nx_browser(&x, A, "[\"config\",\"EIDW\",[\"\",\"125.50\"]]", 200, "OK"));
    nx_spin(&x, 400);
    T_ASSERT(nx_browser(&x, B, NULL, 200, "RELEASES"));
    T_ASSERT(nx_browser(&x, B, NULL, 200, "eidw-gc"));
    T_ASSERT(nx_browser(&x, B, NULL, 200, "125.50"));
    T_ASSERT(nx_browser(&x, B, "[\"remove\",[\"EIDW\",\"sep1\"]]", 200, "OK"));
    T_ASSERT(nx_browser(&x, B, "[\"send\",\"EIN9\",[null,null,null,null,null,null,null,null,\"125.50\"]]", 200, "OK"));
    nx_spin(&x, 1400);
    T_ASSERT(nx_browser(&x, A, NULL, 200, "PDC EIN9"));
    T_ASSERT(nx_browser(&x, B, NULL, 200, "PDC EIN9"));
    T_ASSERT(nx_browser(&x, A, "[\"send\",\"EIN9\",[]]", 400, "no longer"));
    T_ASSERT(nx_browser(&x, A, "[", 400, "Invalid action"));
    T_ASSERT(nx_browser(&x, A, "[\"move\",null]", 400, "Malformed"));

    T_CASE("nas 6g: LIMITED: no alert for an occupied runway; a configuration both engines get");
    T_ASSERT(!nx_call_has(&x, A, "ReceiveAsdexAlerts", "AO/", (const char *)NULL));
    nx_safety(&x, A, "west", NULL);
    T_ASSERT(nx_both(&x, A, B, "ReceiveAsdexSafetyLogicConfiguration", "west", "16 - 34"));

    T_CASE("nas 6g: landing on an occupied runway: one alert, the same at both engines; a hold bar lights");
    T_ASSERT(nx_both(&x, A, B, "ReceiveAsdexAlerts", "AO/RYR1/EIN123", "LANDING OCCUPIED RWY"));
    T_ASSERT(nx_both(&x, A, B, "ReceiveAsdexHoldBars", "hb1", "Active"));

    T_CASE("nas 6g: MIL from a plaintext and a plain v2 controller's scratchpads ends it");
    tc_send(&x.e, &fsd, "$CQEIDW_DEL:@94835:SC:EIN123:MIL");
    {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_ATC_DATA);
        m.u.atc_data.to.kind = V2_DEST_ATC_NEARBY;
        m.u.atc_data.op = V2_ATC_SCRATCHPAD;
        m.u.atc_data.target = v2c_session(x.raw[p2]);
        m.u.atc_data.argc = 1;
        m.u.atc_data.argv[0] = slice_cstr("MIL");
        T_EQ_INT(v2c_send(x.raw[v2atc], &m), 0);
    }
    T_ASSERT(nx_both(&x, A, B, "DeleteAsdexAlerts", "AO/RYR1/EIN123", NULL));
    tc_send(&x.e, &fsd, "$CQEIDW_DEL:@94835:SC:EIN123:ABC");
    T_ASSERT(nx_both(&x, A, B, "ReceiveAsdexAlerts", "AO/RYR1/EIN123", NULL));

    T_CASE("nas 6g: arrival alerts inhibited at the position, until the inhibit runs out");
    nx_safety(&x, B, "west", "eidw-asdex-lc");
    T_ASSERT(nx_both(&x, A, B, "DeleteAsdexAlerts", "AO/RYR1/EIN123", NULL));
    T_ASSERT(nx_both(&x, A, B, "ReceiveAsdexSafetyLogicConfiguration", "eidw-asdex-lc", NULL));
    T_ASSERT(nx_both(&x, A, B, "ReceiveAsdexAlerts", "AO/RYR1/EIN123", NULL)); /* 12 s later */

    T_CASE("nas 6g: a target lost on the surface coasts under one id at both; an arrival is dropped");
    {
        char k2[17], k3[17];
        nas_hex64(k2, v2c_session(x.raw[p2]));
        nas_hex64(k3, v2c_session(x.raw[p3]));
        v2c_stop(x.raw[p2], tp_driver_now()); /* RYR1, landing here, drops */
        x.has_own[p2] = 0;
        T_ASSERT(nx_both(&x, A, B, "ReceiveAsdexTracks", "Dropped", "001"));
        T_ASSERT(nx_both(&x, A, B, "DeleteAsdexAlerts", "AO/RYR1/EIN123", NULL));
        T_ASSERT(nx_both(&x, A, B, "DeleteAsdexTracks", k2, NULL)); /* 6 s */
        v2c_stop(x.raw[p3], tp_driver_now()); /* EIN9 on the apron drops: coasted, the id free again */
        x.has_own[p3] = 0;
        T_ASSERT(nx_both(&x, A, B, "ReceiveAsdexTracks", "CoastingVisible", "001"));
        T_ASSERT(nx_both(&x, A, B, "ReceiveSaabSaidTracks", "CoastingVisible", "001"));
        T_ASSERT(nx_both(&x, A, B, "DeleteAsdexTracks", k3, NULL));
    }

    T_CASE("nas 6g: a suspended track is lettered at both, and ends after its time");
    T_EQ_INT(fac_call(&x.hub[A], "SuspendAsdexTrack", "EIDW", k1), 2);
    T_ASSERT(nx_both(&x, A, B, "ReceiveAsdexTracks", "Suspended", k1));
    T_ASSERT(nx_both(&x, A, B, "DeleteAsdexTracks", k1, NULL)); /* 12 s */
    T_EQ_INT(fac_call(&x.hub[B], "TagAsdexTarget", "EIDW", "EIN123"), 2);
    T_ASSERT(nx_both(&x, A, B, "ReceiveAsdexTracks", "Associated", k1));

    T_CASE("nas 6g: one engine stops; the other still gets the server's next alert");
    {
        int stopped = sa < sb ? A : B, other = stopped == A ? B : A, got = 0, k, p4;
        live = other;
        nx_freeze(&x, stopped);
        p4 = nx_raw(&x, V2_ROLE_PILOT, 1013, "RYR7", 0);
        T_ASSERT(nx_until(&x, &x.ev[p4].online, 1));
        nx_move(&x, p4, 53.42158, -6.2226, 542, 269.4, 140.0, -700.0, 0, 02004);
        for (k = 0; k < 4 && !got; k++)
            got = nx_call_has(&x, other, "ReceiveAsdexAlerts", "AO/RYR7/EIN123", (const char *)NULL);
        T_ASSERT(got);
    }

    T_CASE("nas 6g: tower cab images: served with their corners, Last-Modified and 304");
    {
        const char *lm;
        char ims[80];
        nc *c = &x.hub[live];
        buf_reset(&resp);
        T_EQ_INT(nc_http(c, "GET", "/towercab/EISN/EIDW-HighRes.jpg", NULL, NULL, &resp), 0);
        buf_putc(&resp, '\0');
        T_ASSERT(strncmp(resp.p, "HTTP/1.1 200", 12) == 0 && strstr(resp.p, "image/jpeg") != NULL);
        lm = strstr(resp.p, "Last-Modified: ");
        T_ASSERT(lm != NULL);
        if (lm != NULL) {
            const char *eol = strstr(lm, "\r\n");
            snprintf(ims, sizeof ims, "If-Modified-Since: %.*s\r\n", (int)(eol - lm - 15), lm + 15);
            buf_reset(&resp);
            T_EQ_INT(nc_http(c, "HEAD", "/towercab/EISN/EIDW-HighRes.jpg", ims, NULL, &resp), 0);
            T_ASSERT(resp.len > 12 && strncmp(resp.p, "HTTP/1.1 304", 12) == 0);
        }
        buf_reset(&resp);
        T_EQ_INT(nc_http(c, "HEAD", "/towercab/EISN/EIDW-HighRes.jpg",
                         "If-Modified-Since: Sun, 06 Nov 1994 08:49:37 GMT\r\n", NULL, &resp), 0);
        T_ASSERT(resp.len > 12 && strncmp(resp.p, "HTTP/1.1 200", 12) == 0);
        buf_reset(&resp);
        T_EQ_INT(nc_http(c, "GET", "/towercab/EISN/EIDW-LowRes.jpg", NULL, NULL, &resp), 0);
        T_ASSERT(resp.len > 12 && strncmp(resp.p, "HTTP/1.1 404", 12) == 0); /* no corners */
        buf_reset(&resp);
        T_EQ_INT(nc_http(c, "GET", "/towercab/EISN/EINN-HighRes.jpg", NULL, NULL, &resp), 0);
        T_ASSERT(resp.len > 12 && strncmp(resp.p, "HTTP/1.1 404", 12) == 0);
        buf_reset(&resp);
        T_EQ_INT(nc_http(c, "GET", "/towercab/EISN/..%2FEIDW-HighRes.jpg", NULL, NULL, &resp), 0);
        T_ASSERT(resp.len > 12 && strncmp(resp.p, "HTTP/1.1 404", 12) == 0);
    }

    T_CASE("nas 6g: a newer aliases file raises the ARTCC's date in the summary and the document alike");
    {
        nc *c = &x.hub[live];
        json_tok t[64];
        char before[48] = "", after[48] = "", doc[48] = "", al[48] = "";
        int n, k;
        buf_reset(&resp);
        T_EQ_INT(nc_http(c, "GET", "/api/artcc-summaries", NULL, NULL, &resp), 0);
        n = json_parse(slice_cstr(body_of(&resp)), t, 64);
        k = n > 0 ? json_at(t, 0, 0) : -1;
        T_ASSERT(k >= 0 && json_string(&t[json_get(t, k, "lastUpdatedAt")], before, sizeof before) == 0);
        snprintf(path, sizeof path, "%s/Aliases", x.dir);
        T_EQ_INT(fs_mkdir(path), 0);
        nx_put_file(&x, "Aliases/EISN.txt", ".hello Hello\n", 13);
        buf_reset(&resp);
        T_EQ_INT(nc_http(c, "GET", "/api/artcc-summaries", NULL, NULL, &resp), 0);
        n = json_parse(slice_cstr(body_of(&resp)), t, 64);
        k = n > 0 ? json_at(t, 0, 0) : -1;
        T_ASSERT(k >= 0 && json_string(&t[json_get(t, k, "lastUpdatedAt")], after, sizeof after) == 0);
        T_ASSERT(strcmp(after, before) > 0);
        buf_reset(&resp);
        T_EQ_INT(nc_http(c, "GET", "/api/artccs/EISN", NULL, NULL, &resp), 0);
        {
            const char *body = body_of(&resp), *p = strstr(body, "\"lastUpdatedAt\":\""),
                       *q = strstr(body, "\"aliasesLastUpdatedAt\":\"");
            T_ASSERT(p != NULL && q != NULL);
            if (p != NULL && q != NULL) {
                snprintf(doc, sizeof doc, "%.20s", p + 17);
                snprintf(al, sizeof al, "%.20s", q + 24);
            }
        }
        T_EQ_STR(doc, after);
        T_EQ_STR(al, after);
        snprintf(path, sizeof path, "%s/Aliases/EISN.txt", x.dir);
        (void)remove(path);
    }

    T_CASE("nas 6g: an ATIS station's new letter reaches the client as an ATIS update");
    login_atc(&x.e, &atis, "EIDW_ATIS", 1010, 5);
    pump(&x.e, 5);
    tc_send(&x.e, &atis, "%EIDW_ATIS:24725:4:50:5:53.42130:-6.27010:0");
    {
        int got = 0, k;
        /* until the station is in the engine's view */
        for (k = 0; k < 4 && !got; k++) {
            nx_spin(&x, 2000);
            tc_send(&x.e, &atis, "$CQEIDW_ATIS:@94835:NEWATIS:ATIS B:  27010KT - Q1013");
            got = nx_call_has(&x, live, "ReceivePrivateMessage", "EIDW_ATIS", "*** ATIS B 27010KT - Q1013",
                              (const char *)NULL);
        }
        T_ASSERT(got);
    }

    for (i = 0; i < x.neng; i++) {
        nc_close(&x.hub[i]);
        x.hub_on[i] = 0;
    }
    for (i = 0; i < x.neng; i++)
        nas_free(x.eng[i]);
    x.neng = 0;
    memset(x.frozen, 0, sizeof x.frozen);
    for (i = 0; i < x.nraw; i++)
        v2c_free(x.raw[i]);
    x.nraw = 0;
    tc_close(&fsd);
    tc_close(&atis);
    nx_stop(&x);
    {
        static const char *const files[] = {"SafetyLogic/EISN/EIDW.geojson", "SafetyLogic/EISN", "SafetyLogic",
                                            "TowerCabImages/EISN/EIDW-HighRes.jpg",
                                            "TowerCabImages/EISN/EIDW-LowRes.jpg", "TowerCabImages/EISN",
                                            "TowerCabImages", "Aliases"};
        size_t f;
        for (f = 0; f < sizeof files / sizeof files[0]; f++) {
            snprintf(path, sizeof path, "%s/%s", x.dir, files[f]);
            (void)remove(path);
        }
    }
    nx_data_free(&x);
    buf_free(&a);
    buf_free(&resp);
}

void suite_nas_engine(void)
{
    test_nasrec();
    test_facility();
    test_records();
    test_stars_records();
    test_eram_records();
    test_posrec();
    test_engine();
    test_stars();
    test_eram();
    test_shared();
    test_shared6c();
    test_stars6d();
    test_eram6f();
}

/* The facility automation on the server (phase 6h): STARS with two engines,
 * with none, the server's facility files, and real facility data if there is
 * a copy. */
/* A raw controller writes a facility record (as a client of the NAS family would). */
static void raw_rec(nx *x, int i, const char *fac, uint8_t kind, const char *key, uint64_t subject, const void *v,
                    size_t n)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_FACILITY_DATA);
    m.u.facdata.facility = slice_cstr(fac);
    m.u.facdata.kind = kind;
    m.u.facdata.key = slice_cstr(key);
    m.u.facdata.subject = subject;
    m.u.facdata.value = slice_make((const char *)v, n);
    T_EQ_INT(v2c_send(x->raw[i], &m), 0);
}

/* Is label in one of the ARTCC's computer id records? */
static int nx_has_cid(nx *x, const char *artcc, const char *label)
{
    long long end = loop_now_ms() + NX_WAIT_MS;
    static uint8_t v[NAS_REC_VALUE_MAX];
    for (;;) {
        int d;
        for (d = 0; d < 10; d++) {
            char k[5];
            size_t n = 0;
            nas_cid_key(d, k);
            if (v2srv_facility_record(x->v, artcc, NAS_FK_CID, k, NULL, v, sizeof v, &n) == 0 && n <= sizeof v &&
                mem_has(v, n, label))
                return 1;
        }
        if (loop_now_ms() >= end)
            return 0;
        nx_pump(x, 2);
    }
}

static void raw_clearance(nx *x, int twr, uint64_t subject)
{
    char key[17];
    buf b;
    nas_hex64(key, subject);
    buf_init(&b, 512);
    buf_putc(&b, 0); /* not dumped */
    mp_array(&b, 9);
    mp_str(&b, "FL350 10 MIN AFT DP");
    mp_str(&b, "SUROX1A");
    mp_nil(&b);
    mp_nil(&b);
    mp_str(&b, "CLIMB VIA SID");
    mp_str(&b, "5000");
    mp_nil(&b);
    mp_nil(&b);
    mp_str(&b, "119.550");
    raw_rec(x, twr, "EISN", NAS_FK_CLEARANCE, key, subject, b.p, b.len);
    buf_free(&b);
}

/* 6h-b: the server's ERAM, tower, strips and clearance automation with no
 * engine online: a plaintext centre controller, a plain v2 tower
 * controller and their pilots. */
static void test_auto_noengine_6hb(void)
{
    nx x;
    fsd_config fc;
    v2srv_config vc;
    noise_keypair key;
    uint8_t priv[32];
    tclient fsd;
    char path[600], k9[17], pdc[64];
    int p1, p2, p3, p4, twr, i;
    memset(&x, 0, sizeof x);

    T_CASE("nas 6h-b: no engine: a plaintext EISN_CTR, a plain v2 EIDW_TWR and their pilots");
    T_EQ_INT(nx_data(&x), 0);
    T_EQ_INT(nx_navdata(&x), 0);
    snprintf(path, sizeof path, "%s/SafetyLogic", x.dir);
    T_EQ_INT(fs_mkdir(path), 0);
    snprintf(path, sizeof path, "%s/SafetyLogic/EISN", x.dir);
    T_EQ_INT(fs_mkdir(path), 0);
    nx_put_file(&x, "SafetyLogic/EISN/EIDW.geojson", SL_EIDW, sizeof SL_EIDW - 1u);
    env_config(&fc);
    fc.auth = n_auth;
    T_EQ_INT(env_start_cfg(&x.e, &fc), 0);
    memset(priv, 11, sizeof priv);
    noise_keypair_from_private(&key, priv);
    v2srv_config_defaults(&vc);
    vc.listen = "127.0.0.1:0";
    vc.key = key;
    vc.auth = n_auth;
    vc.build_threads = 1;
    vc.max_per_ip = 0;
    vc.login_burst = 0;
    vc.facility_dir = x.dir;
    vc.eram_coast_ms = 20000;
    vc.eram_ca_ms = 1000;
    vc.asdex_coast_ms = 6000;
    x.v = nx_server(&x, &vc);
    T_ASSERT(x.v != NULL);
    if (x.v == NULL) {
        nx_stop(&x);
        nx_data_free(&x);
        return;
    }
    login_atc(&x.e, &fsd, "EISN_CTR", 1009, 5);
    pump(&x.e, 5);
    tc_send(&x.e, &fsd, "%EISN_CTR:27500:6:300:5:53.42130:-6.27010:0");
    p1 = nx_raw(&x, V2_ROLE_PILOT, 1003, "EIN123", 0);
    p2 = nx_raw(&x, V2_ROLE_PILOT, 1012, "RYR1", 0);
    p3 = nx_raw(&x, V2_ROLE_PILOT, 1014, "EIN9", 0);
    p4 = nx_raw(&x, V2_ROLE_PILOT, 1013, "RYR7", 0);
    twr = nx_raw(&x, V2_ROLE_ATC, 1004, "EIDW_TWR", V2_CAP_ATC_TRACKS | V2_CAP_FACILITY_DATA);
    for (i = 0; i < x.nraw; i++)
        T_ASSERT(nx_until(&x, &x.ev[i].online, 1));
    {
        v2_msg m;
        v2_motion mo;
        v2_msg_init(&m, V2_MSG_ATC_CONFIG);
        m.u.atc_config.facility = 4;
        m.u.atc_config.range_nm = 50;
        m.u.atc_config.nfreq = 1;
        m.u.atc_config.freq_khz[0] = 118600;
        T_EQ_INT(v2c_send(x.raw[twr], &m), 0);
        memset(&mo, 0, sizeof mo);
        mo.kind = V2_MODEL_STATIC;
        mo.lat = deg_lat(53.4213);
        mo.lon = deg_lon(-6.2701);
        nx_own(&x, twr, &mo);
    }
    /* two in the cruise, 3.6 nm apart at FL350; two at Dublin */
    nx_put(&x, p1, 53.4800, -6.1500, 35000, 90.0, 02000);
    nx_put(&x, p2, 53.4800, -6.0500, 35000, 270.0, 02001);
    nx_move(&x, p3, 53.4280, -6.2600, 242, 90.0, 0.0, 0.0, 1, 02003); /* on the apron */
    nx_file(&x, p1, "I", "SUROX UL975 LAPEN", "PBN/A1B1");
    nx_file(&x, p2, "I", "SUROX UL975 LAPEN", "PBN/A1B1");
    nx_file(&x, p3, "I", "SUROX UL975 LAPEN", "PBN/A1B1");
    T_ASSERT(nx_expect(&x, &fsd, "$FPEIN123:"));
    T_ASSERT(nx_expect(&x, &fsd, "$FPRYR1:"));
    T_ASSERT(nx_expect(&x, &fsd, "$FPEIN9:"));

    T_CASE("nas 6h-b: no engine: every plan of the ARTCC gets a computer id from the server");
    T_ASSERT(nx_has_cid(&x, "EISN", "EIN123"));
    T_ASSERT(nx_has_cid(&x, "EISN", "RYR1"));
    T_ASSERT(nx_has_cid(&x, "EISN", "EIN9"));

    T_CASE("nas 6i: the server remembers an assigned altitude reached without a display");
    {
        char id[17];
        uint8_t val[16];
        size_t n = 0;
        nas_hex64(id, v2c_session(x.raw[p1]));
        T_ASSERT(nx_rec(&x, "EISN", NAS_FK_ERAM_LEVEL, id, 1, val, sizeof val, &n));
        T_ASSERT(n == 3 && val[0] == 0xcd && val[1] == 0x88 && val[2] == 0xb8);
    }

    T_CASE("nas 6h-b: no engine: a conflict alert for the plaintext controller's track");
    tc_send(&x.e, &fsd, "$CQEISN_CTR:@94835:BC:EIN123:2000");
    tc_send(&x.e, &fsd, "$CQEISN_CTR:@94835:IT:EIN123");
    T_ASSERT(nx_rec(&x, "EISN", NAS_FK_ERAM_CA, "EIN123/RYR1", 1, NULL, 0, NULL));
    {
        uint64_t w = 1;
        T_EQ_INT(v2srv_facility_record(x.v, "EISN", NAS_FK_ERAM_CA, "EIN123/RYR1", &w, NULL, 0, NULL), 0);
        T_ASSERT(w == 0); /* the server's */
    }
    nx_file_alt(&x, p2, "I", "SUROX UL975 LAPEN", "PBN/A1B1", "FL390"); /* climbs to FL390 */
    nx_put(&x, p2, 53.4800, -6.0500, 39000, 270.0, 02001);
    T_ASSERT(nx_rec(&x, "EISN", NAS_FK_ERAM_CA, "EIN123/RYR1", 0, NULL, 0, NULL));

    T_CASE("nas 6h-b: no engine: the plaintext controller's track coasts, and comes back to it");
    v2c_stop(x.raw[p1], tp_driver_now());
    x.has_own[p1] = 0;
    {
        uint8_t v[512];
        size_t n = 0;
        nas_etrkrec r;
        T_ASSERT(nx_rec(&x, "EISN", NAS_FK_ERAM_TRK, "EIN123", 1, v, sizeof v, &n));
        T_ASSERT(n <= sizeof v && nas_read_etrkrec(slice_make((const char *)v, n), &r) == 0 &&
                 r.mode == NAS_ETRK_COAST && r.code == 02000);
    }
    p1 = nx_raw(&x, V2_ROLE_PILOT, 1003, "EIN123", 0);
    T_ASSERT(nx_until(&x, &x.ev[p1].online, 1));
    nx_put(&x, p1, 53.4800, -6.1300, 35000, 90.0, 02000);
    T_ASSERT(nx_expect(&x, &fsd, "$CQEISN_CTR:@94835:IT:EIN123")); /* acted for it: told */
    T_ASSERT(nx_rec(&x, "EISN", NAS_FK_ERAM_TRK, "EIN123", 0, NULL, 0, NULL));
    T_ASSERT(nx_has_cid(&x, "EISN", "EIN123")); /* the same flight: its id kept */

    T_CASE("nas 6h-b: no engine: the plain v2 tower controller's runway configuration; a landing on an occupied runway");
    {
        nas_sl_state st;
        buf b;
        nas_sl_state_init(&st);
        snprintf(st.config, sizeof st.config, "west");
        buf_init(&b, 1024);
        nas_put_sl_state(&b, &st);
        raw_rec(&x, twr, "EIDW", NAS_FK_ASDEX_SAFETY, "", 0, b.p, b.len);
        buf_free(&b);
    }
    nx_move(&x, p3, 53.42125, -6.2550, 242, 269.4, 0.0, 0.0, 1, 02003);       /* on runway 28 */
    nx_move(&x, p4, 53.42158, -6.2226, 542, 269.4, 140.0, -700.0, 0, 02004); /* on short final */
    T_ASSERT(nx_rec(&x, "EIDW", NAS_FK_ASDEX_ALERT, "AO/RYR7/EIN9", 1, NULL, 0, NULL));
    nx_move(&x, p3, 53.4280, -6.2600, 242, 90.0, 0.0, 0.0, 1, 02003); /* vacates */
    T_ASSERT(nx_rec(&x, "EIDW", NAS_FK_ASDEX_ALERT, "AO/RYR7/EIN9", 0, NULL, 0, NULL));

    T_CASE("nas 6h-b: no engine: EIN9's departure strip prints at Dublin");
    T_ASSERT(nx_rec(&x, "EIDW", NAS_FK_STRIP, "EIN9-D0", 1, NULL, 0, NULL));
    T_ASSERT(nx_rec(&x, "EIDW", NAS_FK_STRIP_PLAN, "EIN9", 1, NULL, 0, NULL));
    nx_file_alt(&x, p3, "I", "SUROX UL975 LAPEN", "PBN/A1B1", "FL330"); /* an amendment: revision 1 */
    T_ASSERT(nx_rec(&x, "EIDW", NAS_FK_STRIP, "EIN9-D1", 1, NULL, 0, NULL));
    T_ASSERT(nx_rec(&x, "EIDW", NAS_FK_STRIP, "EIN9-D0", 0, NULL, 0, NULL)); /* the outdated one leaves the printer */

    T_CASE("nas 6h-b: no engine: a clearance the tower controller writes reaches the pilot as a PDC, and again on reconnect");
    nas_hex64(k9, v2c_session(x.raw[p3]));
    raw_clearance(&x, twr, v2c_session(x.raw[p3]));
    T_ASSERT(nx_until(&x, &x.ev[p3].texts, 1));
    snprintf(pdc, sizeof pdc, "PDC EIN9 CLRD TO LEMD OFF EIDW VIA SUROX1A");
    T_ASSERT(strncmp(x.ev[p3].text, pdc, strlen(pdc)) == 0);
    T_ASSERT(nx_rec(&x, "EISN", NAS_FK_TDLS, "EIN9", 1, NULL, 0, NULL));
    v2c_stop(x.raw[p3], tp_driver_now()); /* drops, still on the ground */
    x.has_own[p3] = 0;
    nx_spin(&x, 1500);
    p3 = nx_raw(&x, V2_ROLE_PILOT, 1014, "EIN9", 0);
    T_ASSERT(nx_until(&x, &x.ev[p3].online, 1));
    nx_move(&x, p3, 53.4280, -6.2600, 242, 90.0, 0.0, 0.0, 1, 02003);
    T_ASSERT(nx_until(&x, &x.ev[p3].plans, 1)); /* relink with the amendment */
    T_ASSERT(nx_line(&x, &fsd, "$FPEIN9:", ":FL330:"));
    T_ASSERT(nx_until(&x, &x.ev[p3].texts, 1));
    T_ASSERT(strncmp(x.ev[p3].text, pdc, strlen(pdc)) == 0);
    nas_hex64(k9, v2c_session(x.raw[p3]));
    T_ASSERT(nx_rec(&x, "EISN", NAS_FK_CLEARANCE, k9, 1, NULL, 0, NULL)); /* the clearance is its again */

    T_CASE("nas 6h-b: no engine: a plan kept for a callsign not connected gets a code, and the pilot gets it");
    T_EQ_INT(nx_kept_plan(&x, twr, "EIN777"), 0);
    {
        uint8_t v[128];
        size_t n = 0;
        nas_plancoderec pc;
        char want[32];
        int k;
        memset(&pc, 0, sizeof pc);
        T_ASSERT(nx_rec(&x, "EISN", NAS_FK_PLAN_CODE, "EIN777", 1, v, sizeof v, &n));
        T_ASSERT(n <= sizeof v && nas_read_plancoderec(slice_make((const char *)v, n), &pc) == 0);
        T_ASSERT(pc.code >= 0101 && pc.code <= 07777);
        {
            v2_msg q;
            uint64_t kept = x.ev[twr].fp_subject;
            T_EQ_STR(x.ev[twr].fp_label, "EIN777");
            v2_msg_init(&q, V2_MSG_CODE_REQUEST);
            q.u.code_request.req_id = 1;
            q.u.code_request.nranges = 1;
            q.u.code_request.r[0].first = q.u.code_request.r[0].last = pc.code;
            q.u.code_request.target = v2c_session(x.raw[p3]);
            T_EQ_INT(v2c_send(x.raw[twr], &q), 0);
            T_ASSERT(nx_until(&x, &x.ev[twr].code_results, 1));
            T_EQ_INT(x.ev[twr].code, V2_CODE_NONE); /* another plan holds the only code */
            q.u.code_request.req_id++;
            q.u.code_request.target = kept;
            q.u.code_request.r[0].first = 0101; /* prefer its held code over a lower free one */
            T_EQ_INT(v2c_send(x.raw[twr], &q), 0);
            T_ASSERT(nx_until(&x, &x.ev[twr].code_results, 2));
            T_EQ_INT(x.ev[twr].code, pc.code); /* can keep its own reservation */
            raw_clearance(&x, twr, kept); /* the pilot connects before the next automation pass */
        }
        k = nx_raw(&x, V2_ROLE_PILOT, 1015, "EIN777", 0);
        T_ASSERT(nx_until(&x, &x.ev[k].online, 1));
        nx_move(&x, k, 53.4285, -6.2610, 242, 90.0, 0.0, 0.0, 1, 02000);
        snprintf(want, sizeof want, ":BC:EIN777:%04o", (unsigned)pc.code);
        T_ASSERT(nx_line(&x, &fsd, "$CQEIDW_TWR:", want)); /* as the controller who made the plan */
        T_ASSERT(nx_until(&x, &x.ev[k].texts, 1));
        T_ASSERT(strstr(x.ev[k].text, "PDC EIN777 CLRD TO LEMD OFF EIDW VIA SUROX1A") != NULL);
        nx_spin(&x, 1100);
        T_EQ_INT(x.ev[k].texts, 1);
    }

    for (i = 0; i < x.nraw; i++)
        v2c_free(x.raw[i]);
    x.nraw = 0;
    tc_close(&fsd);
    nx_stop(&x);
    snprintf(path, sizeof path, "%s/SafetyLogic/EISN/EIDW.geojson", x.dir);
    (void)remove(path);
    snprintf(path, sizeof path, "%s/SafetyLogic/EISN", x.dir);
    (void)remove(path);
    snprintf(path, sizeof path, "%s/SafetyLogic", x.dir);
    (void)remove(path);
    nx_data_free(&x);
}

void suite_nas_server(void)
{
    test_nas_sync();
    test_auto_noengine();
    test_auto_noengine_6hb();
    test_stars6e();
    test_real_data();
}

/* The tower: records, one engine, then two with the server's surface automation. */
void suite_nas_tower(void)
{
    test_tower_records();
    test_tower();
    test_tower6g();
}
