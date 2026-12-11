/* FSD abuse cases: each test drives a real server over loopback the way a
 * hostile client would, and checks the server's defence. */
#include <stdlib.h>
#include <string.h>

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

    tc_close(&f.p1);
    tc_close(&f.p2);
    tc_close(&f.a1);
    env_stop(&f.e);
}

void suite_fsd_sec(void)
{
    relay_cases();
}
