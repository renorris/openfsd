/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox in the adapter library: what a client's window sees and may
 * call (src/adapter/sbxhub.h, hub.h), and the help with commands
 * (sbxhelp.h). The whole way to a server and back is in test_adapter.c. */
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "adapter/adapter.h"
#include "adapter/hub.h"
#include "adapter/sbxhelp.h"
#include "adapter/sbxhub.h"
#include "adapter/sbxlink.h"
#include "sweatbox/cmd.h"
#include "text/adapter.h"

static uint64_t plus_100(void *ud, uint64_t sid)
{
    (void)ud;
    return sid + 100u;
}

static void put(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    T_ASSERT(n < cap);
    memcpy(dst, src, n + 1u);
}

/* Two sessions, two aircraft and two files, as sbxc has them. */
typedef struct {
    sbxc_view v;
    v2_sbx_session s[2];
    v2_sbx_aircraft ac[2];
    v2_sbx_file f[2];
} world;

static void world_init(world *w)
{
    memset(w, 0, sizeof *w);
    w->v.state = SBXC_READY;
    w->v.server.enabled = w->v.server.may_operate = 1;
    w->v.server.min_rating = 8;
    w->v.server.max_aircraft = 200;
    w->v.sessions = w->s;
    w->v.nsessions = 2;
    w->v.current = 2;
    w->s[0].id = 1;
    put(w->s[0].name, sizeof w->s[0].name, "Mine");
    w->s[1].id = 2;
    put(w->s[1].name, sizeof w->s[1].name, "Evening\nclass"); /* nothing a server should send */
    put(w->s[1].icao, sizeof w->s[1].icao, "EIDW");
    put(w->s[1].owner, sizeof w->s[1].owner, "EIDW_I");
    w->s[1].mine = 1;
    w->s[1].freq_khz = 199997;
    w->s[1].elapsed_s = 75;
    w->v.ac = w->ac;
    w->v.nac = 2;
    w->ac[0].session = 11;
    put(w->ac[0].callsign, sizeof w->ac[0].callsign, "EIN123");
    put(w->ac[0].type, sizeof w->ac[0].type, "A320");
    put(w->ac[0].status, sizeof w->ac[0].status, "Holding short of 28L");
    put(w->ac[0].hold_short, sizeof w->ac[0].hold_short, "28L");
    put(w->ac[0].runway, sizeof w->ac[0].runway, "28L");
    w->ac[0].st = OA_SBX_ST_HOLD_SHORT;
    w->ac[0].lat_e7 = 534200000;
    w->ac[0].lon_e7 = -62700000;
    w->ac[0].alt_ft = 242;
    w->ac[0].engine = 'J';
    w->ac[0].want_hdg = -1;
    w->ac[0].squawk = 0xffffffffu;
    w->ac[1].session = 12;
    put(w->ac[1].callsign, sizeof w->ac[1].callsign, "GBOZI");
    w->ac[1].st = 200; /* of a later server */
    w->v.files = w->f;
    w->v.nfiles = 2;
    w->f[0].kind = V2_SBX_F_AIRPORT;
    put(w->f[0].name, sizeof w->f[0].name, "EIDW Dublin");
    put(w->f[0].icao, sizeof w->f[0].icao, "EIDW");
    w->f[0].size = 70000;
    w->f[1].kind = V2_SBX_F_SCENARIO;
    put(w->f[1].name, sizeof w->f[1].name, "Morning");
    w->f[1].aircraft = 9;
}

static void view(hub *h, const world *w)
{
    sbxsnap *s = sbxsnap_make(&w->v, plus_100, NULL);
    T_ASSERT(s != NULL);
    hub_sbx_view(h, s);
}

static void login(hub *h)
{
    oa_login l;
    memset(&l, 0, sizeof l);
    l.size = sizeof l;
    l.role = OA_ATC;
    l.callsign = "EIDW_I";
    l.password = "pw";
    l.cid = 1000;
    T_EQ_INT(hub_connect(h, &l), 0);
    hub_cmd_free(h, hub_take(h));
    hub_session(h, OA_EV_CONNECTING, 0, 0, "");
    hub_session(h, OA_EV_ONLINE, 0, 5, "");
}

static int next(hub *h, oa_event *ev)
{
    ev->size = sizeof *ev;
    return hub_next(h, 1000, ev);
}

static void line(hub *h, uint32_t cmd, int kind, const char *text)
{
    oa_sbx_line l;
    memset(&l, 0, sizeof l);
    l.cmd = cmd;
    l.kind = kind;
    put(l.text, sizeof l.text, text);
    hub_sbx_line(h, &l);
}

static int progress(hub *h, uint32_t cmd)
{
    oa_sbx_progress p;
    memset(&p, 0xa5, sizeof p);
    p.size = sizeof p;
    hub_sbx_progress(h, cmd, &p);
    return p.state;
}

static void test_lists(void)
{
    hub *h = hub_new(NULL, NULL);
    world w;
    oa_sbx_status st, was;
    oa_sbx_session s[4];
    oa_sbx_aircraft ac[4];
    oa_sbx_file f[4];
    oa_event ev;
    T_CASE("adapter sweatbox: nothing before it is asked for");
    world_init(&w);
    memset(&st, 0xa5, sizeof st);
    st.size = sizeof st;
    hub_sbx_status(h, &st);
    T_ASSERT(st.state == OA_SBX_UNKNOWN && st.gen == 0 && st.last_line == 0 && st.size == sizeof st);
    login(h);
    T_EQ_INT(hub_sbx_wanted(h), 0);
    view(h, &w);
    T_ASSERT(hub_sbx_sessions(h, s, sizeof s[0], 4) == 0 && hub_sbx_command(h, 0, "who") == 0);
    T_ASSERT(next(h, &ev) && next(h, &ev) && !next(h, &ev)); /* CONNECTING, ONLINE */

    T_CASE("adapter sweatbox: the state and one event for each change of it");
    hub_sbx_enable(h, 1);
    T_EQ_INT(hub_sbx_wanted(h), 1);
    w.v.state = SBXC_UNKNOWN;
    view(h, &w);
    T_ASSERT(!next(h, &ev));
    w.v.state = SBXC_OFF;
    w.v.server.may_admin = 1;
    view(h, &w);
    w.v.state = SBXC_READY;
    view(h, &w); /* before the client took the first: it hears the newest, once */
    T_ASSERT(next(h, &ev) && ev.type == OA_EV_SWEATBOX && ev.code == OA_SBX_READY &&
             ev.flags == (OA_SBX_MAY_OPERATE | OA_SBX_MAY_ADMIN));
    T_ASSERT(!next(h, &ev));
    w.ac[0].alt_ft = 243;
    view(h, &w);
    w.v.state = SBXC_UNKNOWN; /* reconnecting */
    view(h, &w);
    w.v.state = SBXC_READY;
    view(h, &w);
    T_ASSERT(!next(h, &ev));

    T_CASE("adapter sweatbox: the lists");
    hub_sbx_status(h, &st);
    T_ASSERT(st.state == OA_SBX_READY && st.may_operate == 1 && st.may_admin == 1 && st.min_rating == 8);
    T_ASSERT(st.session == 2 && st.sessions == 2 && st.aircraft == 2 && st.files == 2 && st.max_aircraft == 200);
    memset(s, 0xa5, sizeof s);
    T_EQ_INT(hub_sbx_sessions(h, s, sizeof s[0], 4), 2);
    T_EQ_STR(s[1].name, "Eveningclass");
    T_ASSERT(s[1].id == 2 && s[1].mine == 1 && s[1].elapsed_s == 75 && s[1].freq_khz == 199997 && s[1].reserved == 0);
    memset(ac, 0xa5, sizeof ac);
    T_EQ_INT(hub_sbx_aircraft(h, ac, sizeof ac[0], 1), 2);
    T_ASSERT(ac[0].session == 111 && ac[0].lat > 53.41 && ac[0].lat < 53.43 && ac[0].want_hdg == -1);
    T_ASSERT(ac[0].engine[0] == 'J' && ac[0].engine[1] == '\0' && ac[0].squawk == 0x7fffffff && ac[0].alt_ft == 243);
    T_EQ_STR(ac[0].status, "Holding short of 28L");
    T_EQ_INT((unsigned char)ac[1].callsign[0], 0xa5); /* cap */
    T_EQ_INT(hub_sbx_files(h, f, sizeof f[0], 4), 2);
    T_ASSERT(f[0].kind == OA_SBX_AIRPORT && f[0].bytes == 70000 && f[1].aircraft == 9);
    T_EQ_INT(hub_sbx_files(h, NULL, 0, 0), 2);

    T_CASE("adapter sweatbox: callers with a longer struct");
    {
        const size_t size = sizeof(oa_sbx_file) + 16u;
        unsigned char *big = malloc(2u * size), zero[16];
        T_ASSERT(big != NULL);
        memset(zero, 0, sizeof zero);
        memset(big, 0xa5, 2u * size);
        T_EQ_INT(hub_sbx_files(h, (oa_sbx_file *)(void *)big, size, 2), 2);
        T_ASSERT(memcmp(big, &f[0], sizeof f[0]) == 0 && memcmp(big + size, &f[1], sizeof f[1]) == 0);
        T_ASSERT(memcmp(big + sizeof f[0], zero, 16) == 0);
        free(big);
    }

    T_CASE("adapter sweatbox: what changed");
    was = st;
    view(h, &w);
    hub_sbx_status(h, &st);
    T_ASSERT(st.gen == was.gen && st.gen_aircraft == was.gen_aircraft);
    w.ac[1].gs_kt = 90;
    view(h, &w);
    hub_sbx_status(h, &st);
    T_ASSERT(st.gen != was.gen && st.gen_aircraft != was.gen_aircraft && st.gen_files == was.gen_files &&
             st.gen_sessions == was.gen_sessions);
    was = st;
    w.v.nfiles = 1;
    view(h, &w);
    hub_sbx_status(h, &st);
    T_ASSERT(st.gen != was.gen && st.gen_files != was.gen_files && st.gen_aircraft == was.gen_aircraft);

    T_CASE("adapter sweatbox: a logoff ends it, and an event nobody took goes with it");
    w.v.server.may_admin = 0;
    view(h, &w);
    hub_end(h, 1, OA_OFF_REQUESTED, 0, "");
    T_ASSERT(next(h, &ev) && ev.type == OA_EV_OFFLINE && !next(h, &ev));
    hub_sbx_status(h, &st);
    T_ASSERT(st.state == OA_SBX_UNKNOWN && st.sessions == 0 && st.aircraft == 0 && st.session == 0);
    login(h);
    view(h, &w);
    T_ASSERT(next(h, &ev) && next(h, &ev) && next(h, &ev));
    T_ASSERT(ev.type == OA_EV_SWEATBOX && ev.flags == OA_SBX_MAY_OPERATE);
    w.v.state = SBXC_FORBIDDEN;
    view(h, &w); /* left in the queue */
    hub_free(h);
}

static void test_conversation(void)
{
    hub *h = hub_new(NULL, NULL);
    world w;
    oa_sbx_line l[8];
    oa_sbx_status st;
    uint32_t n[4], first;
    hub_cmd *c;
    char longest[OA_SBX_LINE_MAX + 2];
    size_t i;
    memset(&st, 0, sizeof st);
    st.size = sizeof st;
    world_init(&w);
    hub_sbx_enable(h, 1);
    T_CASE("adapter sweatbox: commands get a number and an end");
    T_EQ_INT(hub_sbx_command(h, 0, "who"), 0); /* offline */
    login(h);
    T_EQ_INT(hub_sbx_command(h, 0, "who"), 0); /* the server has not said */
    w.v.state = SBXC_UNSUPPORTED;
    view(h, &w);
    T_EQ_INT(hub_sbx_command(h, 0, "who"), 0);
    w.v.state = SBXC_OFF;
    view(h, &w);
    n[0] = hub_sbx_command(h, 0, "  sweatbox on ");
    T_ASSERT(n[0] != 0);
    c = hub_take(h);
    T_ASSERT(c != NULL && c->type == HUB_SBX_COMMAND && c->num == n[0] && c->aircraft == 0);
    T_EQ_STR((const char *)c->bytes, "sweatbox on");
    hub_cmd_free(h, c);
    T_EQ_INT(progress(h, n[0]), OA_SBX_P_RUNNING);
    line(h, n[0], OA_SBX_L_SENT, "sweatbox on");
    line(h, n[0], OA_SBX_L_TEXT, "It was off.");
    T_EQ_INT(progress(h, n[0]), OA_SBX_P_RUNNING);
    line(h, n[0], OA_SBX_L_OK, "");
    T_EQ_INT(progress(h, n[0]), OA_SBX_P_DONE);
    T_EQ_INT(progress(h, 999), OA_SBX_P_UNKNOWN);
    T_EQ_INT(progress(h, 0), OA_SBX_P_UNKNOWN);
    memset(l, 0xa5, sizeof l);
    T_EQ_INT(hub_sbx_lines(h, 0, l, sizeof l[0], 8), 3);
    T_ASSERT(l[0].seq == 1 && l[2].seq == 3 && l[1].cmd == n[0] && l[2].text[0] == '\0' && l[2].text[1000] == '\0');
    T_EQ_STR(l[1].text, "It was off.");
    T_EQ_INT(hub_sbx_lines(h, 1, l, sizeof l[0], 1), 1);
    T_ASSERT(l[0].seq == 2);
    T_EQ_INT(hub_sbx_lines(h, 3, l, sizeof l[0], 8), 0);
    T_EQ_INT(hub_sbx_lines(h, 0, NULL, 0, 8), 0);

    T_CASE("adapter sweatbox: what is no command line");
    memset(longest, 'x', sizeof longest);
    longest[sizeof longest - 1u] = '\0';
    T_ASSERT(hub_sbx_command(h, 0, "") == 0 && hub_sbx_command(h, 0, "   ") == 0 && hub_sbx_command(h, 0, NULL) == 0);
    T_ASSERT(hub_sbx_command(h, 0, longest) == 0 && hub_sbx_command(h, 0, "say a\nb") == 0 &&
             hub_sbx_command(h, 0, "say \xff") == 0);
    longest[OA_SBX_LINE_MAX] = '\0';
    n[1] = hub_sbx_command(h, 7, longest);
    T_ASSERT(n[1] != 0);

    T_CASE("adapter sweatbox: a limited number under way, however long one takes");
    first = n[1];
    for (i = 1; i < SBXHUB_NUMBERS; i++) {
        uint32_t x = hub_sbx_command(h, 0, "who");
        T_ASSERT(x != 0);
        line(h, x, OA_SBX_L_OK, "");
    }
    T_EQ_INT(hub_sbx_command(h, 0, "who"), 0);
    line(h, first, OA_SBX_L_ERROR, "No.");
    T_EQ_INT(progress(h, first), OA_SBX_P_REFUSED);
    T_ASSERT(hub_sbx_command(h, 0, "who") != 0);
    T_EQ_INT(progress(h, first), OA_SBX_P_UNKNOWN); /* its place is taken */

    T_CASE("adapter sweatbox: the newest lines are kept");
    for (i = 0; i < SBXHUB_LINES + 20u; i++)
        line(h, 0, OA_SBX_L_REPORT, i % 2u ? "Short final." : "");
    hub_sbx_status(h, &st);
    T_EQ_INT(hub_sbx_lines(h, 0, l, sizeof l[0], 1), 1);
    T_ASSERT(l[0].seq == st.last_line - SBXHUB_LINES + 1u && l[0].seq > 20);
    T_EQ_INT(hub_sbx_lines(h, st.last_line - 3u, l, sizeof l[0], 8), 3);

    T_CASE("adapter sweatbox: a new login has a new conversation, and the numbers go on");
    n[2] = hub_sbx_command(h, 0, "who");
    hub_end(h, 1, OA_OFF_ERROR, 0, "");
    T_EQ_INT(hub_sbx_lines(h, st.last_line - 1u, l, sizeof l[0], 8), 1); /* still there to read */
    for (c = hub_take(h); c != NULL;) {
        hub_cmd *q = c->next;
        hub_cmd_free(h, c);
        c = q;
    }
    login(h);
    T_EQ_INT(hub_sbx_lines(h, 0, l, sizeof l[0], 8), 0);
    T_EQ_INT(progress(h, n[2]), OA_SBX_P_REFUSED);
    view(h, &w);
    n[3] = hub_sbx_command(h, 0, "who");
    T_ASSERT(n[3] == n[2] + 1u);
    line(h, n[3], OA_SBX_L_OK, "");
    T_ASSERT(hub_sbx_lines(h, 0, l, sizeof l[0], 8) == 1 && l[0].seq == st.last_line + 1u);
    hub_free(h);
}

static char *text_of(const char *s)
{
    char *p = malloc(strlen(s) + 1u);
    T_ASSERT(p != NULL);
    memcpy(p, s, strlen(s) + 1u);
    return p;
}

static void test_files(void)
{
    hub *h = hub_new(NULL, NULL);
    world w;
    uint32_t up[SBXHUB_UPLOADS], down[SBXHUB_TAKE + 1u];
    hub_cmd *c, *q;
    oa_sbx_progress p;
    char got[32];
    size_t i, n = 0;
    char *big = calloc(1, OA_SBX_FILE_MAX + 1u);
    T_ASSERT(big != NULL);
    world_init(&w);
    hub_sbx_enable(h, 1);
    login(h);
    view(h, &w);
    T_CASE("adapter sweatbox: what is no file");
    T_ASSERT(hub_sbx_upload(h, 0, "EIDW", "x", 1) == 0 && hub_sbx_upload(h, 4, "EIDW", "x", 1) == 0);
    T_ASSERT(hub_sbx_upload(h, 1, "../EIDW", "x", 1) == 0 && hub_sbx_upload(h, 1, "", "x", 1) == 0);
    T_ASSERT(hub_sbx_upload(h, 1, NULL, "x", 1) == 0 && hub_sbx_upload(h, 1, "EIDW", "", 0) == 0);
    T_ASSERT(hub_sbx_upload(h, 1, "EIDW", NULL, 5) == 0);
    T_EQ_INT(hub_sbx_upload(h, 1, "EIDW", big, OA_SBX_FILE_MAX + 1u), 0);
    T_EQ_INT(hub_sbx_download(h, 1, "a/b"), 0);

    T_CASE("adapter sweatbox: files on their way");
    for (i = 0; i < SBXHUB_UPLOADS; i++)
        T_ASSERT((up[i] = hub_sbx_upload(h, OA_SBX_AIRPORT, "EIDW", big, OA_SBX_FILE_MAX)) != 0);
    T_EQ_INT(hub_sbx_upload(h, OA_SBX_AIRPORT, "EIDW", "x", 1), 0);
    c = hub_take(h);
    T_ASSERT(c != NULL && c->type == HUB_SBX_PUT && c->num == up[0] && c->kind == 1 && c->n == OA_SBX_FILE_MAX);
    T_EQ_STR(c->name, "EIDW");
    for (; c != NULL; c = q) {
        q = c->next;
        hub_cmd_free(h, c);
    }
    p.size = sizeof p;
    hub_sbx_moved(h, up[0], 1000, OA_SBX_FILE_MAX);
    hub_sbx_progress(h, up[0], &p);
    T_ASSERT(p.state == OA_SBX_P_RUNNING && p.done == 1000 && p.all == OA_SBX_FILE_MAX);
    line(h, up[0], OA_SBX_L_OK, "Stored.");
    hub_sbx_progress(h, up[0], &p);
    T_ASSERT(p.state == OA_SBX_P_DONE && p.done == p.all);
    hub_sbx_moved(h, up[0], 5, 6);
    hub_sbx_progress(h, up[0], &p);
    T_ASSERT(p.done == p.all && p.all == OA_SBX_FILE_MAX);

    T_CASE("adapter sweatbox: only a file under way can be given up");
    hub_sbx_cancel(h, up[0]);
    hub_sbx_cancel(h, 0);
    i = hub_sbx_command(h, 0, "who");
    q = hub_take(h);
    hub_cmd_free(h, q);
    hub_sbx_cancel(h, (uint32_t)i);
    T_ASSERT(hub_take(h) == NULL);
    hub_sbx_cancel(h, up[1]);
    c = hub_take(h);
    T_ASSERT(c != NULL && c->type == HUB_SBX_CANCEL && c->num == up[1]);
    hub_cmd_free(h, c);

    T_CASE("adapter sweatbox: fetched files are handed over once");
    for (i = 0; i < SBXHUB_TAKE + 1u; i++) {
        T_ASSERT((down[i] = hub_sbx_download(h, OA_SBX_SCENARIO, "Morning")) != 0);
        hub_sbx_fetched(h, down[i], text_of("scenario"), 8);
        line(h, down[i], OA_SBX_L_OK, "");
    }
    T_EQ_INT(hub_sbx_take(h, down[0], got, sizeof got, &n), 0); /* the oldest made room */
    T_ASSERT(hub_sbx_take(h, down[1], got, 7, &n) == -1 && n == 8);
    T_ASSERT(hub_sbx_take(h, down[1], got, sizeof got, &n) == 1 && n == 8 && memcmp(got, "scenario", 8) == 0);
    T_EQ_INT(hub_sbx_take(h, down[1], got, sizeof got, &n), 0);
    T_EQ_INT(hub_sbx_take(h, down[2], got, sizeof got, NULL), 1);
    hub_free(h); /* with two of them */
    free(big);
}

/* ---- help with commands ---------------------------------------------------------- */

static const oa_sbx_action *action(const oa_sbx_action *a, size_t n, const char *cmd)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (strcmp(a[i].line, cmd) == 0)
            return &a[i];
    return NULL;
}

static void test_actions(void)
{
    oa_sbx_aircraft ac;
    oa_sbx_action a[SBXHELP_ACTIONS_MAX];
    char label[96];
    size_t n, i, k;
    int st;
    T_CASE("adapter sweatbox: every button is a command there is");
    for (st = -1; st <= OA_SBX_ST_CLEAR + 1; st++)
        for (k = 0; k < 64; k++) {
            memset(&ac, 0, sizeof ac);
            ac.st = st;
            ac.helo = (k & 1u) != 0;
            ac.cleared_takeoff = (k & 2u) != 0;
            ac.landing = (int)(k >> 2 & 3u);
            ac.on_ground = (k & 16u) != 0;
            if (k & 32u)
                put(ac.runway, sizeof ac.runway, "28L");
            put(ac.hold_short, sizeof ac.hold_short, "16");
            n = sbxhelp_actions(&ac, a);
            T_ASSERT(n >= 2 && n <= SBXHELP_ACTIONS_MAX);
            for (i = 0; i < n; i++) {
                const char *l = a[i].line;
                const sbx_cmd *c = sbx_cmd_find(l, strcspn(l, " "));
                T_ASSERT(c != NULL && (c->flags & SBX_C_AIRCRAFT) != 0);
                T_ASSERT(a[i].label[0] != '\0' && a[i].tip[0] != '\0');
                T_EQ_INT(a[i].more, l[strlen(l) - 1u] == ' ');
                T_EQ_INT(a[i].danger, strcmp(l, "del") == 0);
                T_ASSERT(action(a, n, l) == &a[i]); /* once */
            }
            T_ASSERT(action(a, n, "del") == &a[n - 1u]);
        }

    T_CASE("adapter sweatbox: the ones that fit");
    memset(&ac, 0, sizeof ac);
    ac.st = OA_SBX_ST_HOLD_SHORT;
    put(ac.hold_short, sizeof ac.hold_short, "16");
    put(ac.runway, sizeof ac.runway, "28L");
    n = sbxhelp_actions(&ac, a);
    T_EQ_STR(a[0].line, "cross 16");
    (void)text_snprintf(label, sizeof label, T(adapter_button_cross), "16");
    T_EQ_STR(a[0].label, label);
    T_ASSERT(action(a, n, "cto") != NULL && action(a, n, "ctoc") == NULL);
    put(ac.hold_short, sizeof ac.hold_short, "28L"); /* its own runway: nothing to cross */
    n = sbxhelp_actions(&ac, a);
    T_EQ_STR(a[0].line, "pos");
    T_ASSERT(action(a, n, "cross 28L") == NULL);
    ac.cleared_takeoff = 1;
    n = sbxhelp_actions(&ac, a);
    T_ASSERT(action(a, n, "ctoc") != NULL && action(a, n, "cto") == NULL);
    memset(&ac, 0, sizeof ac);
    ac.st = OA_SBX_ST_FINAL;
    ac.landing = 1;
    n = sbxhelp_actions(&ac, a);
    T_EQ_STR(a[0].line, "ga");
    T_ASSERT(action(a, n, "fs") != NULL && action(a, n, "tg") == NULL);
    T_ASSERT(action(a, n, "exit ") != NULL);
    T_ASSERT(action(a, n, "taxi ") == NULL); /* it flies on after a touch-and-go */
    ac.landing = 0;
    n = sbxhelp_actions(&ac, a);
    T_ASSERT(action(a, n, "taxi ") != NULL && action(a, n, "exit ") != NULL);
}

static oa_sbx_completion comp[16];
static size_t complete(const sbxsnap *s, int have_aircraft, const char *l)
{
    sbxhelp_ctx x;
    memset(&x, 0, sizeof x);
    x.sessions = s->sessions;
    x.nsessions = s->nsessions;
    x.ac = s->ac;
    x.nac = s->nac;
    x.files = s->files;
    x.nfiles = s->nfiles;
    x.have_aircraft = have_aircraft;
    memset(comp, 0, sizeof comp);
    return sbxhelp_complete(&x, l, strlen(l), comp, 16);
}

static const oa_sbx_completion *offered(size_t n, const char *text)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (strcmp(comp[i].text, text) == 0)
            return &comp[i];
    return NULL;
}

static void test_complete(void)
{
    world w;
    sbxsnap *s;
    size_t n;
    world_init(&w);
    s = sbxsnap_make(&w.v, plus_100, NULL);
    T_CASE("adapter sweatbox: a command, and aircraft");
    T_EQ_INT(complete(s, 0, ""), 0);
    n = complete(s, 1, "ta");
    T_ASSERT(n >= 1 && comp[0].kind == 0 && comp[0].at == 0 && comp[0].hint[0] != '\0');
    T_EQ_STR(comp[0].text, "taxi ");
    n = complete(s, 1, "TAX");
    T_ASSERT(offered(n, "taxi ") != NULL);
    n = complete(s, 1, "ph"); /* under the name it was typed */
    T_ASSERT(offered(n, "ph") != NULL);
    n = complete(s, 0, "ein");
    T_ASSERT(offered(n, "EIN123, ") != NULL && offered(n, "EIN123, ")->kind == 1);
    T_ASSERT(strstr(offered(n, "EIN123, ")->hint, "A320") != NULL);
    n = complete(s, 0, "EIN123, ho");
    T_ASSERT(offered(n, "hold ") != NULL && offered(n, "hold ")->at == 8 && offered(n, "EIN123, ") == NULL);
    n = complete(s, 0, "EIN123, hold; t"); /* still for that aircraft */
    T_ASSERT(n > 1 && strcmp(comp[0].text, "taxi ") == 0);
    n = complete(s, 0, "EIN123, giveway gb"); /* who goes first */
    T_ASSERT(n == 1 && comp[0].kind == 1 && comp[0].at == 16);
    T_EQ_STR(comp[0].text, "GBOZI ");
    n = complete(s, 1, "follow gb");
    T_ASSERT(n == 1 && strcmp(comp[0].text, "GBOZI ") == 0);
    n = complete(s, 0, "wat");
    T_EQ_INT(n, 0); /* for programs */
    n = complete(s, 1, "hold; cro");
    T_ASSERT(offered(n, "cross ") != NULL && offered(n, "cross ")->at == 6);

    T_CASE("adapter sweatbox: files, sessions and words");
    n = complete(s, 0, "airport ei");
    T_ASSERT(n == 1 && comp[0].at == 8 && comp[0].kind == 2);
    T_EQ_STR(comp[0].text, "EIDW Dublin");
    n = complete(s, 0, "airport EIDW D"); /* names have blanks */
    T_ASSERT(n == 1 && comp[0].at == 8);
    n = complete(s, 0, "scenario ");
    T_ASSERT(n == 1 && strcmp(comp[0].text, "Morning") == 0);
    n = complete(s, 0, "join e");
    T_ASSERT(n == 1 && comp[0].kind == 3);
    n = complete(s, 0, "rm sc");
    T_ASSERT(n == 1 && comp[0].at == 3 && strcmp(comp[0].text, "scenario") == 0);
    n = complete(s, 0, "rm scenario mo");
    T_ASSERT(n == 1 && comp[0].at == 12 && strcmp(comp[0].text, "Morning") == 0);
    n = complete(s, 0, "spacing o");
    T_ASSERT(offered(n, "on") != NULL && offered(n, "off") != NULL);
    T_ASSERT(offered(complete(s, 0, "files a"), "airports") != NULL);
    n = complete(s, 0, "sweatbox ");
    T_ASSERT(n == 1 && strcmp(comp[0].text, "status") == 0); /* not an administrator */
    n = complete(s, 0, "spacing on ");
    T_ASSERT(n == 1 && comp[0].kind == 5);
    n = complete(s, 1, "taxi a b"); /* only what is expected */
    T_ASSERT(n == 1 && comp[0].kind == 5 && comp[0].text[0] == '\0' && strncmp(comp[0].hint, "taxi ", 5) == 0);
    T_EQ_INT(complete(s, 1, "nonsense a"), 0);
    sbxsnap_free(s);

    T_CASE("adapter sweatbox: the table of commands");
    {
        oa_sbx_command c;
        memset(&c, 0, sizeof c);
        T_EQ_INT(oa_sweatbox_help(0, &c, sizeof c), 0);
        T_ASSERT(c.name[0] != '\0' && c.help[0] != '\0' && c.group_name[0] != '\0');
        for (n = 0; oa_sweatbox_help(n, &c, sizeof c) == 0; n++)
            T_ASSERT(c.name[0] != '\0' && strcmp(c.name, "watch") != 0 && strcmp(c.name, "find") != 0 && (c.flags & ~15) == 0);
        T_EQ_INT(n, sbx_cmd_count() - 2u); /* without those that only programs send */
        T_EQ_INT(oa_sweatbox_help(0, NULL, sizeof c), -1);
    }
}

void suite_adapter_sweatbox(void)
{
    test_lists();
    test_conversation();
    test_files();
    test_actions();
    test_complete();
}
