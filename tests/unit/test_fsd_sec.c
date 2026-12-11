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

    tc_close(&f.p1);
    tc_close(&f.p2);
    env_stop(&f.e);
}

void suite_fsd_sec(void)
{
    relay_cases();
}
