/* FSD abuse cases: each test drives a real server over loopback the way a
 * hostile client would, and checks the server's defence. */
#include <stdlib.h>
#include <string.h>

#include "core/thread.h"
#include "fsd/control.h"
#include "fsd_client.h"
#include "harness.h"
#include "suites.h"

/* ---- helpers ---- */

/* Exact bytes, no CRLF appended. */
static void raw(env *e, tclient *c, const char *p, size_t n)
{
    size_t off = 0;
    while (off < n) {
        long w = sock_send(c->s, p + off, n - off);
        if (w > 0)
            off += (size_t)w;
        else
            pump(e, 1);
    }
    pump(e, 3);
}

static int online(env *e, tclient *c, const char *cs)
{
    char want[64];
    snprintf(want, sizeof want, "#TMserver:%s:", cs);
    return tc_expect(e, c, want, NULL, 0) == 0;
}

/* Pump, then count (and consume) every buffered line starting with prefix. */
static int count_lines(env *e, tclient *c, const char *prefix, int rounds)
{
    size_t i, start = 0, plen = strlen(prefix);
    int n = 0;
    pump(e, rounds);
    tc_drain(c);
    for (i = 0; i + 1 < c->n; i++) {
        if (c->in[i] == '\r' && c->in[i + 1] == '\n') {
            if (i - start >= plen && memcmp(c->in + start, prefix, plen) == 0)
                n++;
            start = i + 2;
        }
    }
    memmove(c->in, c->in + start, c->n - start);
    c->n -= start;
    return n;
}

/* A gate the worker-side callbacks block on, and call counters. */
static mutex_t gate, counter_mu;
static int metar_calls;

static int read_counter(int *v)
{
    int n;
    mutex_lock(&counter_mu);
    n = *v;
    mutex_unlock(&counter_mu);
    return n;
}

static int gated_metar(void *ctx, const char *icao, char *out, size_t cap)
{
    (void)ctx;
    (void)cap;
    mutex_lock(&counter_mu);
    metar_calls++;
    mutex_unlock(&counter_mu);
    mutex_lock(&gate);
    mutex_unlock(&gate);
    memcpy(out, icao, 5);
    return 0;
}

/* ---- relay, permission and framing cases (default limits) ---- */

/* Two pilots far apart (p1 near 10N 10E, p2 near 40S 100W) and, from the
 * relay stage on, a C1 controller near p2. */
typedef struct {
    env e;
    tclient p1, p2, a1;
} fixture;

static void case_cr_nul(fixture *f)
{
    static const char cr_line[] = "#TMCRA1:CRB1:hi\r$!!SERVER:CRB1:forged\r$XXSERVER:CRB1:evil.example\r\n";
    static const char nul_line[] = "#TMCRA1:CRB1:a\0$!!SERVER:CRB1:x\r\n";
    static const char trailing_nul[] = "#TMCRA1:CRB1:still fine\0\r\n";

    T_CASE("sec: bare CR inside a line is refused, not relayed");
    raw(&f->e, &f->p1, cr_line, sizeof cr_line - 1);
    T_ASSERT(tc_expect(&f->e, &f->p1, "$ERserver:CRA1:004:", NULL, 0) == 0);
    T_ASSERT(tc_none(&f->e, &f->p2, "#TMCRA1"));
    T_ASSERT(tc_none(&f->e, &f->p2, "$!!"));
    T_ASSERT(tc_none(&f->e, &f->p2, "$XX"));

    T_CASE("sec: NUL inside a line is refused; one trailing NUL still tolerated");
    raw(&f->e, &f->p1, nul_line, sizeof nul_line - 1);
    T_ASSERT(tc_expect(&f->e, &f->p1, "$ERserver:CRA1:004:", NULL, 0) == 0);
    T_ASSERT(tc_none(&f->e, &f->p2, "#TMCRA1"));
    raw(&f->e, &f->p1, trailing_nul, sizeof trailing_nul - 1);
    T_ASSERT(tc_expect(&f->e, &f->p2, "#TMCRA1:CRB1:still fine", NULL, 0) == 0);
}

static void case_relay(fixture *f)
{
    T_CASE("sec: a pilot's $CQ to * is refused; a controller's NEWINFO to * is relayed");
    tc_send(&f->e, &f->p1, "$CQCRA1:*:ACC:{\"config\":{\"lights\":1}}");
    T_ASSERT(tc_expect(&f->e, &f->p1, "$ERserver:CRA1:014:", NULL, 0) == 0);
    T_ASSERT(tc_none(&f->e, &f->p2, "$CQCRA1:*"));
    login_atc(&f->e, &f->a1, "SEC_CTR", 1000, 5);
    T_ASSERT(online(&f->e, &f->a1, "SEC_CTR"));
    tc_send(&f->e, &f->a1, "$CQSEC_CTR:*:NEWINFO");
    T_ASSERT(tc_expect(&f->e, &f->p2, "$CQSEC_CTR:*:NEWINFO", NULL, 0) == 0);

    T_CASE("sec: ATC and IP answers are not relayed between clients");
    tc_send(&f->e, &f->p1, "$CRCRA1:CRB1:ATC:Y:FAKE_CTR");
    tc_send(&f->e, &f->p1, "$CRCRA1:CRB1:IP:203.0.113.9");
    tc_send(&f->e, &f->p1, "$CQCRA1:CRB1:ATC:FAKE_CTR");
    T_ASSERT(tc_none(&f->e, &f->p2, "$CRCRA1"));
    T_ASSERT(tc_none(&f->e, &f->p2, "$CQCRA1"));
    tc_send(&f->e, &f->p1, "$CQCRA1:CRB1:RN"); /* ordinary relays still work */
    T_ASSERT(tc_expect(&f->e, &f->p2, "$CQCRA1:CRB1:RN", NULL, 0) == 0);

    T_CASE("sec: controllers' fast positions are not relayed");
    tc_send(&f->e, &f->a1, "%SEC_CTR:28550:6:100:5:-40.00000:-100.00000:0");
    T_ASSERT(tc_expect(&f->e, &f->p2, "%SEC_CTR", NULL, 0) == 0);
    tc_send(&f->e, &f->a1, "^SEC_CTR:-40.0:-100.0:100.00:0.00:0:0:0:0:0:0:0:0.00");
    T_ASSERT(tc_none(&f->e, &f->p2, "^SEC_CTR"));
}

static void case_frequency(fixture *f)
{
    fsd_online v;
    T_CASE("sec: a five-character frequency must be digits");
    T_ASSERT(fsd_find(f->e.srv, slice_cstr("SEC_CTR"), &v) == 0);
    T_ASSERT(strcmp(v.frequency, "128.550") == 0);
    tc_send(&f->e, &f->a1, "%SEC_CTR:1<b>2:6:100:5:-40.00000:-100.00000:0");
    T_ASSERT(fsd_find(f->e.srv, slice_cstr("SEC_CTR"), &v) == 0);
    T_ASSERT(strcmp(v.frequency, "") == 0);
}

static void case_names(fixture *f)
{
    fsd_online v;
    tclient t;
    T_CASE("sec: control bytes are dropped from the client name and real name");
    tc_connect(&f->e, &t);
    T_ASSERT(tc_expect(&f->e, &t, "$DI", NULL, 0) == 0);
    tc_send(&f->e, &t, "$IDNAM1:SERVER:de1e:Bad\x1b[2JClient:1:0:1000:1");
    tc_send(&f->e, &t, "#APNAM1:SERVER:1000:pw:1:101:2:Real\x07 Name\x1b");
    T_ASSERT(online(&f->e, &t, "NAM1"));
    T_ASSERT(fsd_find(f->e.srv, slice_cstr("NAM1"), &v) == 0);
    T_ASSERT(strcmp(v.client_name, "Bad[2JClient") == 0);
    T_ASSERT(strcmp(v.real_name, "Real Name") == 0);
    T_ASSERT(tc_expect(&f->e, &f->p1, "#APNAM1:SERVER:1000::1:101:2:Real Name", NULL, 0) == 0);
    tc_close(&t);
}

static void case_vis_range(fixture *f)
{
    fsd_online v;
    T_CASE("sec: ATC visibility range is clamped to max_vis_range_nm");
    tc_send(&f->e, &f->a1, "%SEC_CTR:28550:6:4000:5:-40.00000:-100.00000:0");
    T_ASSERT(fsd_find(f->e.srv, slice_cstr("SEC_CTR"), &v) == 0);
    T_EQ_INT(v.vis_range_nm, 1500);
    tc_send(&f->e, &f->a1, "%SEC_CTR:28550:6:600:5:-40.00000:-100.00000:0");
    T_ASSERT(fsd_find(f->e.srv, slice_cstr("SEC_CTR"), &v) == 0);
    T_EQ_INT(v.vis_range_nm, 600);
}

static void case_oversize(fixture *f)
{
    static char big[9001];
    T_CASE("sec: a server message too long to build is dropped whole");
    memset(big, 'A', sizeof big - 1);
    T_EQ_INT(fsd_message(f->e.srv, slice_cstr("CRA1"), big), 0);
    tc_send(&f->e, &f->p1, "$PICRA1:SERVER:after");
    T_ASSERT(tc_expect(&f->e, &f->p1, "$POSERVER:CRA1:after", NULL, 0) == 0);
    T_ASSERT(tc_none(&f->e, &f->p1, "#TMserver:CRA1:"));
}

static void case_metar_no_backend(fixture *f)
{
    T_CASE("sec: METAR without a backend answers $ER 009 at once");
    tc_send(&f->e, &f->p1, "$AXCRA1:SERVER:METAR:KSAN");
    T_ASSERT(tc_expect(&f->e, &f->p1, "$ERserver:CRA1:009:KSAN:", NULL, 0) == 0);
}

static void relay_cases(void)
{
    fixture f;
    T_CASE("sec: start");
    memset(&f, 0, sizeof f);
    if (env_start(&f.e) != 0) {
        T_ASSERT(0);
        return;
    }
    login_pilot(&f.e, &f.p1, "CRA1", 1000, 101);
    login_pilot(&f.e, &f.p2, "CRB1", 1000, 101);
    T_ASSERT(online(&f.e, &f.p1, "CRA1"));
    T_ASSERT(online(&f.e, &f.p2, "CRB1"));
    tc_send(&f.e, &f.p1, "@N:CRA1:1200:1:10.00000:10.00000:100:0:0:0");
    tc_send(&f.e, &f.p2, "@N:CRB1:1200:1:-40.00000:-100.00000:100:0:0:0");

    case_cr_nul(&f);
    case_relay(&f);
    case_frequency(&f);
    case_names(&f);
    case_vis_range(&f);
    case_oversize(&f);
    case_metar_no_backend(&f);

    tc_close(&f.p1);
    tc_close(&f.p2);
    tc_close(&f.a1);
    env_stop(&f.e);
}

/* ---- METAR job bound ---- */

static void metar_cases(void)
{
    env e;
    fsd_config c;
    tclient p;
    int i, er, ar;
    char lines[12 * 32];
    size_t n = 0;

    mutex_init(&gate);
    mutex_init(&counter_mu);
    T_CASE("sec: at most 8 METAR lookups per client; the rest answered at once");
    env_config(&c);
    c.metar = gated_metar;
    metar_calls = 0;
    if (env_start_cfg(&e, &c) != 0) {
        T_ASSERT(0);
        return;
    }
    login_pilot(&e, &p, "MET1", 1000, 101);
    T_ASSERT(online(&e, &p, "MET1"));
    mutex_lock(&gate);
    for (i = 0; i < 12; i++) {
        memcpy(lines + n, "$AXMET1:SERVER:METAR:KSAN\r\n", 27);
        n += 27;
    }
    raw(&e, &p, lines, n);
    er = count_lines(&e, &p, "$ERserver:MET1:009:KSAN:", 20);
    T_EQ_INT(er, 4);
    tc_close(&p); /* close with lookups in flight (checked by ASan) */
    pump(&e, 5);
    mutex_unlock(&gate);
    for (i = 0; i < 200 && read_counter(&metar_calls) < 8; i++)
        pump(&e, 1);
    T_EQ_INT(read_counter(&metar_calls), 8);
    login_pilot(&e, &p, "MET2", 1000, 101);
    T_ASSERT(online(&e, &p, "MET2"));
    tc_send(&e, &p, "$AXMET2:SERVER:METAR:KJFK");
    ar = 0;
    for (i = 0; i < 100 && ar == 0; i++)
        ar = count_lines(&e, &p, "$ARserver:MET2:METAR:KJFK", 2);
    T_EQ_INT(ar, 1);
    tc_close(&p);
    env_stop(&e);
    mutex_destroy(&gate);
    mutex_destroy(&counter_mu);
}

void suite_fsd_sec(void)
{
    relay_cases();
    metar_cases();
}
