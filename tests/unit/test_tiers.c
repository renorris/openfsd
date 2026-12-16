/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Fast-position tiers: the per-line rule (tier_mask), the --fsd-tiers
 * setting, the registry's distance filter, and the server end to end (a near
 * receiver gets every line, a far one a thinned subset, both in order). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fsd_client.h"
#include "harness.h"
#include "suites.h"

#include "fsd/internal.h"

static const tier_sample LEVEL = {90.0, 2.0, 0.0, 120.0, 0.0, 30.0, 0};

static size_t default_tiers(fsd_tier *t)
{
    size_t n = 0;
    T_EQ_INT(fsd_tiers_parse("default", t, &n), 0);
    return n;
}

static int popcount(unsigned v)
{
    int n = 0;
    for (; v; v &= v - 1u)
        n++;
    return n;
}

/* A steady 5 Hz stream of identical lines: count what each tier gets. */
static void steady(const fsd_tier *t, size_t n, uint32_t phase, long long start, int lines, int got[FSD_MAX_TIERS])
{
    tier_state st;
    int i;
    size_t k;
    memset(&st, 0, sizeof st);
    memset(got, 0, FSD_MAX_TIERS * sizeof *got);
    for (i = 0; i < lines; i++) {
        unsigned m = tier_mask(t, n, &st, start + 200LL * i, phase, &LEVEL);
        T_ASSERT((m & (m + 1u)) == 0); /* contiguous from bit 0 */
        for (k = 0; k < n; k++)
            got[k] += (int)(m >> k & 1u);
    }
}

static void test_rule(void)
{
    fsd_tier t[FSD_MAX_TIERS];
    size_t n = default_tiers(t);
    tier_state st;
    tier_sample smp;
    int got[FSD_MAX_TIERS];
    unsigned m;
    int i;

    T_CASE("tiers: the default list");
    T_EQ_INT(n, 4);
    T_ASSERT(t[0].max_nm == 2.0 && t[1].max_nm == 5.0 && t[2].max_nm == 15.0);
    T_ASSERT(t[0].interval_ms == 0 && t[1].interval_ms == 400 && t[2].interval_ms == 1200 &&
             t[3].interval_ms == 2400);

    T_CASE("tiers: a steady 5 Hz stream, per tier");
    /* 50 lines = 10 s. The first line goes everywhere, then each tier gets
     * the first line of each of its slots. */
    steady(t, n, 0, 1000000, 50, got);
    T_EQ_INT(got[0], 50);
    T_EQ_INT(got[1], 25);
    T_EQ_INT(got[2], 9);
    T_EQ_INT(got[3], 5);
    steady(t, n, 12345, 1000037, 50, got); /* any phase and start: the same within one */
    T_EQ_INT(got[0], 50);
    T_ASSERT(got[1] >= 25 && got[1] <= 26);
    T_ASSERT(got[2] >= 9 && got[2] <= 10);
    T_ASSERT(got[3] >= 5 && got[3] <= 6);

    T_CASE("tiers: the phase moves where a sender's slots begin");
    {
        tier_state a, b;
        long long when_a = -1, when_b = -1, now;
        memset(&a, 0, sizeof a);
        memset(&b, 0, sizeof b);
        (void)tier_mask(t, n, &a, 1000000, 0, &LEVEL);
        (void)tier_mask(t, n, &b, 1000000, 1000, &LEVEL);
        for (now = 1000200; now < 1004000; now += 200) {
            if (when_a < 0 && tier_mask(t, n, &a, now, 0, &LEVEL) == 15u)
                when_a = now;
            if (when_b < 0 && tier_mask(t, n, &b, now, 1000, &LEVEL) == 15u)
                when_b = now;
        }
        T_EQ_INT(when_a, 1000800);
        T_EQ_INT(when_b, 1002200);
    }

    T_CASE("tiers: the first line of a stream, and after a silence, goes everywhere");
    memset(&st, 0, sizeof st);
    T_EQ_INT(tier_mask(t, n, &st, 5000, 0, &LEVEL), 15);
    T_EQ_INT(tier_mask(t, n, &st, 5100, 0, &LEVEL), 1); /* same slots */
    T_EQ_INT(tier_mask(t, n, &st, 8100, 0, &LEVEL), 15); /* 3 s later */

    /* Each check starts from a full line at a multiple of 2400 ms; the lines
     * after it stay inside its slots, so only a change can widen the mask. */
#define FRESH(at) (memset(&st, 0, sizeof st), (void)tier_mask(t, n, &st, (at), 0, &LEVEL))
    T_CASE("tiers: heading past 5 degrees from the last full line goes everywhere");
    FRESH(24000);
    smp = LEVEL;
    smp.heading = 94.9;
    T_EQ_INT(tier_mask(t, n, &st, 24050, 0, &smp), 1);
    smp.heading = 95.5;
    T_EQ_INT(tier_mask(t, n, &st, 24060, 0, &smp), 15);
    smp.heading = 99.0; /* compared with 95.5 now, not 90 */
    T_EQ_INT(tier_mask(t, n, &st, 24070, 0, &smp), 1);
    memset(&st, 0, sizeof st);
    smp = LEVEL;
    smp.heading = 2.0;
    (void)tier_mask(t, n, &st, 48000, 0, &smp);
    smp.heading = 358.0; /* the short way round: 4 degrees */
    T_EQ_INT(tier_mask(t, n, &st, 48050, 0, &smp), 1);
    smp.heading = 356.0;
    T_EQ_INT(tier_mask(t, n, &st, 48060, 0, &smp), 15);

    T_CASE("tiers: pitch, bank, velocity, on-ground and NaN");
    FRESH(72000);
    smp = LEVEL;
    smp.bank = 9.9;
    T_EQ_INT(tier_mask(t, n, &st, 72010, 0, &smp), 1);
    smp.bank = 10.5;
    T_EQ_INT(tier_mask(t, n, &st, 72020, 0, &smp), 15);
    FRESH(96000);
    smp = LEVEL;
    smp.pitch = LEVEL.pitch + 4.9;
    T_EQ_INT(tier_mask(t, n, &st, 96010, 0, &smp), 1);
    smp.pitch = LEVEL.pitch + 5.5;
    T_EQ_INT(tier_mask(t, n, &st, 96020, 0, &smp), 15);
    FRESH(120000);
    smp = LEVEL;
    smp.vy = 2.0; /* 2 m/s: under */
    T_EQ_INT(tier_mask(t, n, &st, 120010, 0, &smp), 1);
    smp.vy = 0.0;
    smp.vx = LEVEL.vx + 2.0;
    smp.vz = LEVEL.vz + 2.0; /* 2.83 m/s together: over */
    T_EQ_INT(tier_mask(t, n, &st, 120020, 0, &smp), 15);
    FRESH(144000);
    smp = LEVEL;
    smp.on_ground = 1;
    T_EQ_INT(tier_mask(t, n, &st, 144010, 0, &smp), 15);
    FRESH(168000);
    smp = LEVEL;
    smp.vx = NAN;
    T_EQ_INT(tier_mask(t, n, &st, 168010, 0, &smp), 15);
    T_EQ_INT(tier_mask(t, n, &st, 168020, 0, &smp), 15); /* NaN is never "the same" */
    T_EQ_INT(tier_mask(t, n, &st, 168030, 0, &LEVEL), 15);
    T_EQ_INT(tier_mask(t, n, &st, 168040, 0, &LEVEL), 1);

    T_CASE("tiers: an aircraft that stops or pauses sends a full line");
    FRESH(192000);
    smp = LEVEL;
    smp.vx = smp.vy = smp.vz = 0.0;
    T_EQ_INT(tier_mask(t, n, &st, 192050, 0, &smp), 15);
    T_EQ_INT(tier_mask(t, n, &st, 192100, 0, &smp), 1);
#undef FRESH

    T_CASE("tiers: a custom list with no every-line tier");
    T_EQ_INT(fsd_tiers_parse("1:100,*:300", t, &n), 0);
    T_EQ_INT(n, 2);
    memset(&st, 0, sizeof st);
    T_EQ_INT(tier_mask(t, n, &st, 100000, 0, &LEVEL), 3);
    T_EQ_INT(tier_mask(t, n, &st, 100050, 0, &LEVEL), 0);
    T_EQ_INT(tier_mask(t, n, &st, 100100, 0, &LEVEL), 1);
    T_EQ_INT(tier_mask(t, n, &st, 100300, 0, &LEVEL), 3);
    for (i = 0, m = 0; i < 30; i++)
        m += (unsigned)popcount(tier_mask(t, n, &st, 100400 + 10LL * i, 0, &LEVEL));
    T_EQ_INT(m, 4); /* 100 ms slots at 400, 500 and 600; a 300 ms one at 500 */
}

static void test_parse(void)
{
    fsd_tier t[FSD_MAX_TIERS];
    size_t n = 99;
    T_CASE("tiers: --fsd-tiers values");
    T_EQ_INT(fsd_tiers_parse("off", t, &n), 0);
    T_EQ_INT(n, 0);
    T_EQ_INT(fsd_tiers_parse("on", t, &n), 0);
    T_EQ_INT(n, 4);
    T_EQ_INT(fsd_tiers_parse("*:0", t, &n), 0);
    T_EQ_INT(n, 1);
    T_EQ_INT(fsd_tiers_parse("0.5:0,2:200,5:400,15:1000,30:2000,*:5000", t, &n), 0);
    T_EQ_INT(n, 6);
    T_ASSERT(t[0].max_nm == 0.5 && t[5].interval_ms == 5000);
    n = 77;
    T_EQ_INT(fsd_tiers_parse("", t, &n), -1);
    T_EQ_INT(fsd_tiers_parse("2:0,5:400", t, &n), -1);          /* no "*" */
    T_EQ_INT(fsd_tiers_parse("*:0,5:400", t, &n), -1);          /* "*" not last */
    T_EQ_INT(fsd_tiers_parse("5:0,2:400,*:1000", t, &n), -1);   /* distances fall */
    T_EQ_INT(fsd_tiers_parse("2:0,2:400,*:1000", t, &n), -1);   /* and must rise */
    T_EQ_INT(fsd_tiers_parse("2:400,5:0,*:1000", t, &n), -1);   /* intervals fall */
    T_EQ_INT(fsd_tiers_parse("2:0,*:60001", t, &n), -1);
    T_EQ_INT(fsd_tiers_parse("-1:0,*:100", t, &n), -1);
    T_EQ_INT(fsd_tiers_parse("2:0,5:x,*:100", t, &n), -1);
    T_EQ_INT(fsd_tiers_parse("2,*:100", t, &n), -1);
    T_EQ_INT(fsd_tiers_parse("2:0,*:100,", t, &n), -1);
    T_EQ_INT(fsd_tiers_parse("1:0,2:0,3:0,4:0,5:0,6:0,7:0,8:0,*:0", t, &n), -1); /* 9 tiers */
    T_EQ_INT(fsd_tiers_parse("1:0,2:0,3:0,4:0,5:0,6:0,7:0,*:0", t, &n), 0);
    T_EQ_INT(n, 8);
}

/* ---- the registry's filter -------------------------------------------------- */

typedef struct {
    int seen[8];
} seen_set;

static void mark(session *from, session *to, void *ctx)
{
    (void)from;
    ((seen_set *)ctx)->seen[to->cid]++;
}

static session *mk(registry *r, int id, int is_atc, double lat, double lon, double alt_ft)
{
    session *s = calloc(1, sizeof *s);
    s->callsign[0] = is_atc ? 'A' : 'P';
    s->callsign[1] = (char)('0' + id);
    s->callsign_len = 2;
    s->is_atc = (unsigned char)is_atc;
    s->proto_rev = FSD_PROTO_REV_VATSIM2022;
    s->rating = 1;
    s->state = SESS_ONLINE;
    s->cid = id;
    s->range_m = (is_atc ? 300.0 : 50.0) * METERS_PER_NM;
    T_EQ_INT(registry_add(r, s), 0);
    T_EQ_INT(registry_update_position(r, s, lat, lon, s->range_m), 0);
    registry_set_point(r, s, lat, lon, alt_ft);
    return s;
}

static void test_filter(void)
{
    registry *r = registry_new();
    fsd_tier t[FSD_MAX_TIERS];
    size_t n = default_tiers(t), i;
    session *s[7];
    seen_set ss;
    tier_query tq;
    const double nm = 1.0 / 60.0; /* degrees of latitude per nm */

    T_CASE("tiers: the registry leaves out far pilots by tier, never controllers");
    s[0] = mk(r, 0, 0, 40.0, -73.0, 5000);           /* sender */
    s[1] = mk(r, 1, 0, 40.0 + 1.0 * nm, -73.0, 5000); /* 1 nm: tier 0 */
    s[2] = mk(r, 2, 0, 40.0 + 3.0 * nm, -73.0, 5000); /* 3 nm: tier 1 */
    s[3] = mk(r, 3, 0, 40.0, -73.0 + 10.0 * nm / cos(40.0 * 3.14159265358979 / 180.0), 5000); /* 10 nm east: 2 */
    s[4] = mk(r, 4, 0, 40.0 + 30.0 * nm, -73.0, 5000); /* 30 nm: tier 3 */
    s[5] = mk(r, 5, 1, 40.0 + 30.0 * nm, -73.0, 0);    /* controller, 30 nm */
    s[6] = mk(r, 6, 0, 40.0, -73.0, 5000 + 18228);    /* 3 nm straight up: tier 1 */
    tq.tiers = t;
    tq.n = n;
    tq.lat = 40.0;
    tq.lon = -73.0;
    tq.alt_ft = 5000;
    {
        static const unsigned masks[] = {15, 7, 3, 1, 0};
        static const int want[5][7] = {
            {0, 1, 1, 1, 1, 1, 1},
            {0, 1, 1, 1, 0, 1, 1},
            {0, 1, 1, 0, 0, 1, 1},
            {0, 1, 0, 0, 0, 1, 0},
            {0, 0, 0, 0, 0, 1, 0},
        };
        static const int dropped[5] = {0, 1, 2, 4, 5}; /* never the sender */
        size_t m;
        for (m = 0; m < 5; m++) {
            memset(&ss, 0, sizeof ss);
            tq.mask = masks[m];
            tq.dropped = 0;
            registry_each_in_range_tiers(r, s[0], 0, &tq, mark, &ss);
            for (i = 0; i < 7; i++)
                T_EQ_INT(ss.seen[i], want[m][i]);
            T_EQ_INT(tq.dropped, dropped[m]);
        }
    }

    T_CASE("tiers: a receiver's point follows registry_set_point");
    registry_set_point(r, s[4], 40.0 + 1.0 * nm, -73.0, 5000); /* now 1 nm (still filed at 30) */
    memset(&ss, 0, sizeof ss);
    tq.mask = 1;
    registry_each_in_range_tiers(r, s[0], 0, &tq, mark, &ss);
    T_EQ_INT(ss.seen[4], 1);

    for (i = 0; i < 7; i++) {
        registry_remove(r, s[i]);
        free(s[i]);
    }
    T_EQ_INT(registry_check(r), 0);
    registry_free(r);
}

/* ---- end to end --------------------------------------------------------------- */

/* Every ^AAL1 line that arrives at c within a few rounds: the number in its
 * last field, in arrival order. Returns how many. */
static int collect(env *e, tclient *c, int *idx, int cap)
{
    int n = 0, round;
    size_t start = 0, i;
    for (round = 0; round < 40; round++)
        pump(e, 1);
    tc_drain(c);
    for (i = 0; i + 1 < c->n; i++) {
        if (c->in[i] == '\r' && c->in[i + 1] == '\n') {
            if (i - start > 5 && memcmp(c->in + start, "^AAL1", 5) == 0 && n < cap) {
                size_t j = i;
                while (j > start && c->in[j - 1] != ':')
                    j--;
                idx[n++] = atoi(c->in + j);
            }
            start = i + 2;
        }
    }
    c->n = 0;
    return n;
}

static void burst(tclient *c, int first, int count, int heading_bits)
{
    char line[256];
    int i;
    for (i = first; i < first + count; i++) {
        snprintf(line, sizeof line,
                 "^AAL1:32.7300%03d:-117.1900000:5000.00:4800.00:%d:120.0000:0.0000:30.0000:0.0000:0.0000:0.0000:%d\r\n",
                 i, heading_bits, i);
        sock_send(c->s, line, strlen(line));
    }
}

static int ascending(const int *v, int n)
{
    int i;
    for (i = 1; i < n; i++)
        if (v[i] <= v[i - 1])
            return 0;
    return 1;
}

static void login_observer101(env *e, tclient *c, const char *cs)
{
    char line[256];
    tc_connect(e, c);
    T_ASSERT(tc_expect(e, c, "$DISERVER:CLIENT:openfsd-test:", NULL, 0) == 0);
    snprintf(line, sizeof line, "$ID%s:SERVER:88e4:vPilot:3:12:1000:12345", cs);
    tc_send(e, c, line);
    snprintf(line, sizeof line, "#AA%s:SERVER:Test Observer:1000:pw:1:101", cs);
    tc_send(e, c, line);
}

static void end_to_end(const char *spec)
{
    env e;
    fsd_config cfg;
    tclient snd, near_c, far_c, obs;
    int got_near[64], got_far[64], got_obs[64], nn, nf, no, i;
    fsd_stats st0, st1;
    /* Heading 90 (256 << 2), and 100 degrees for the change. */
    const int hdg90 = 256 << 2, hdg100 = 284 << 2;
    int tiered = strcmp(spec, "off") != 0;

    env_config(&cfg);
    T_EQ_INT(fsd_tiers_parse(spec, cfg.tiers, &cfg.n_tiers), 0);
    if (env_start_cfg(&e, &cfg) != 0) {
        T_ASSERT(0);
        return;
    }
    login_pilot(&e, &snd, "AAL1", 1000, 101);
    login_pilot(&e, &near_c, "NEAR", 1000, 101);
    login_pilot(&e, &far_c, "FAR", 1000, 101);
    login_observer101(&e, &obs, "OBS_OBS");
    T_ASSERT(tc_expect(&e, &snd, "#TMserver:AAL1:Welcome", NULL, 0) == 0);
    T_ASSERT(tc_expect(&e, &near_c, "#TMserver:NEAR:Welcome", NULL, 0) == 0);
    T_ASSERT(tc_expect(&e, &far_c, "#TMserver:FAR:Welcome", NULL, 0) == 0);
    T_ASSERT(tc_expect(&e, &obs, "#TMserver:OBS_OBS:Welcome", NULL, 0) == 0);
    tc_send(&e, &snd, "@N:AAL1:1200:1:32.73000:-117.19000:5000:250:1024:0");
    tc_send(&e, &near_c, "@N:NEAR:1200:1:32.74000:-117.19000:5000:250:1024:0");   /* 0.6 nm */
    tc_send(&e, &far_c, "@N:FAR:1200:1:33.06000:-117.19000:5000:250:1024:0");     /* 19.8 nm */
    tc_send(&e, &obs, "%OBS_OBS:99998:0:300:1:33.06000:-117.19000:0");          /* 19.8 nm */
    collect(&e, &near_c, got_near, 64);
    collect(&e, &far_c, got_far, 64);
    collect(&e, &obs, got_obs, 64);

    /* Ten lines at once (well inside one 2 s slot, so at most one slot edge
     * falls among them), then one with a new heading. */
    fsd_get_stats(e.srv, &st0);
    burst(&snd, 1, 10, hdg90);
    nn = collect(&e, &near_c, got_near, 64);
    nf = collect(&e, &far_c, got_far, 64);
    no = collect(&e, &obs, got_obs, 64);
    fsd_get_stats(e.srv, &st1);
    /* /metrics: every line left out for FAR is counted, the rest relayed */
    T_EQ_INT((int)(st1.thinned - st0.thinned), 10 - nf);
    T_EQ_INT((int)(st1.relayed - st0.relayed), nn + nf + no);
    T_EQ_INT(nn, 10);
    T_ASSERT(ascending(got_near, nn));
    T_EQ_INT(no, 10); /* controllers are never thinned */
    if (tiered) {
        T_ASSERT(nf >= 1 && nf <= 2);
        T_EQ_INT(got_far[0], 1); /* the first of a stream goes everywhere */
    } else {
        T_EQ_INT(nf, 10);
    }
    T_ASSERT(ascending(got_far, nf));
    for (i = 0; i < nf; i++)
        T_ASSERT(got_far[i] >= 1 && got_far[i] <= 10);

    burst(&snd, 11, 1, hdg100);
    burst(&snd, 12, 3, hdg100);
    nn = collect(&e, &near_c, got_near, 64);
    nf = collect(&e, &far_c, got_far, 64);
    T_EQ_INT(nn, 4);
    T_ASSERT(nf >= 1);
    T_EQ_INT(got_far[0], 11); /* a 10-degree turn goes everywhere */
    if (tiered)
        T_ASSERT(nf <= 2);
    T_ASSERT(ascending(got_far, nf));

    tc_close(&snd);
    tc_close(&near_c);
    tc_close(&far_c);
    tc_close(&obs);
    env_stop(&e);
}

void suite_tiers(void)
{
    test_rule();
    test_parse();
    test_filter();
    T_CASE("tiers: through the server, tiers on");
    end_to_end("default");
    T_CASE("tiers: through the server, tiers off");
    end_to_end("off");
}
