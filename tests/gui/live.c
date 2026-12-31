/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox window against a real server: the real screens (bench.h) on
 * the session code the window has (gui/session.h), without a display. An
 * instructor brings an airport and a scenario from files, gets an aircraft
 * from its stand into the air by clicking, saves the session, closes it and
 * goes on with it.
 *
 *   sbxlive LINK CID AIRPORT SCENARIO [PICTURES]
 *
 * with the password in the environment variable PW. live.sh starts the server:
 * make clients-check. Nothing waits for an aircraft to taxi: the session skips
 * forward. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bench.h"
#include "core/slice.h"
#include "desk.h"
#include "gui/sbxcanvas.h"
#include "gui/session.h"
#include "gui/ui_sbxctl.h"
#include "text/gui.h"

#define PATIENCE_MS 10000 /* for any answer: the machine may be busy */

/* ---- the server's side of the bench: a real one ---- */

int desk_retries;
static gs *session;

static void on_event(void *ud, v2c *c, const v2c_event *ev)
{
    (void)ud;
    sbw_event(bn_w, c, ev);
}

void desk_reset(void) { desk_retries = 0; }
v2c *desk_client(void) { return session != NULL ? gs_client(session) : NULL; }
uint32_t desk_net_ms(void) { return session != NULL ? gs_net_ms(session) : 0; }

/* As sbxwin.c does before a frame. */
void desk_step(sbw *w, int first)
{
    (void)w;
    (void)first;
    CHECK(gs_pump(session, 5) == 0);
    gs_frame(session, NULL);
}

/* ---- the test ---- */

static const char *shots;

static void shot(const char *name)
{
    char z[600];
    if (shots == NULL)
        return;
    snprintf(z, sizeof z, "%s/live-%s.png", shots, name);
    (void)bn_shot(z);
}

static ctl *tab(void) { return sbw_tab_state(bn_w, SBW_CONTROL); }
static const sbxc *box(void) { return sbw_box(bn_w); }

/* Frames until it is so; what is not so after PATIENCE_MS is a failure. */
#define UNTIL(x)                                                        \
    do {                                                                \
        long long end_ = loop_now_ms() + PATIENCE_MS;                   \
        while (!(x) && loop_now_ms() < end_)                            \
            bn_frames(1);                                               \
        bn_check((x) != 0, __FILE__, __LINE__, "in time: " #x);         \
        if (!(x))                                                       \
            gave_up();                                                  \
        bn_frames(3);                                                   \
    } while (0)

/* What the conversation said last, and an end: what follows would only fail too. */
static void gave_up(void)
{
    const sbxc_line *l[SBXC_LINES];
    size_t n = sbxc_lines(box(), 0, l, SBXC_LINES), i;
    for (i = n > 12 ? n - 12 : 0; i < n; i++)
        fprintf(stderr, "  %d %s: %s\n", l[i]->kind, l[i]->callsign, l[i]->text);
    shot("gave-up");
    exit(1);
}

static void line(const char *z)
{
    ctl_write(tab(), z);
    bn_frames(2);
    bn_key(NK_KEY_ENTER);
}

static const v2_sbx_aircraft *ac(const char *cs) { return sbxc_by_callsign(box(), cs); }
static int is(const char *cs, int st) { return ac(cs) != NULL && ac(cs)->st == st; }
static int files(int kind, const char *name)
{
    const sbxc_view *v = sbxc_get(box());
    size_t i;
    for (i = 0; i < v->nfiles; i++)
        if (v->files[i].kind == kind && strcmp(v->files[i].name, name) == 0)
            return 1;
    return 0;
}

static int answered(const char *begins)
{
    const sbxc_line *l[32];
    uint64_t from = 0;
    size_t n, i;
    int yes = 0;
    while ((n = sbxc_lines(box(), from, l, 32)) > 0)
        for (i = 0; i < n; i++) {
            from = l[i]->seq;
            yes |= strncmp(l[i]->text, begins, strlen(begins)) == 0;
        }
    return yes;
}

static void from_file(const char *page, const char *path)
{
    if (tab()->desk == DESK_SHUT)
        bn_chord('D', GK_MOD_CMD);
    CHECK(bn_click_on(page));
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_desk_from_file))));
    bn_type(path);
    bn_key(NK_KEY_ENTER);
}

static void click_at(sbx_pt p)
{
    double x, y;
    sbv_screen(sbc_view(tab()->c), sbc_xy(tab()->c, p), &x, &y);
    bn_click((float)x, (float)y);
}

static double across_nm(void) { return (double)sbc_view(tab()->c)->w / sbc_view(tab()->c)->ppf / SBV_FT_PER_NM; }

int main(int argc, char **argv)
{
    char err[200];
    uint64_t cid;
    gs_config c;
    long long began;
    sbx_pt at;
    if (argc < 5 || slice_to_u64(slice_cstr(argv[2]), 10, &cid) != 0 || cid > 0x7FFFFFFFu) {
        fputs("usage: sbxlive LINK CID AIRPORT SCENARIO [PICTURES]\n", stderr);
        return 2;
    }
    shots = argc > 5 ? argv[5] : NULL;
    bn_open(1360, 860, 1.0f, "");
    bn_net(SBW_CONNECTING, "");
    gs_config_defaults(&c);
    c.link = argv[1];
    c.cid = (uint32_t)cid;
    c.password = getenv("PW");
    c.label = "SBX1";
    c.real_name = "Jane Doe";
    c.on_event = on_event;
    c.caps = V2_CAP_SWEATBOX;
    session = gs_new(&c, bn_model, err, sizeof err);
    if (session == NULL) {
        fprintf(stderr, "sbxlive: %s\n", err);
        return 1;
    }
    began = loop_now_ms();
    while (!gs_online(session) && loop_now_ms() - began < PATIENCE_MS)
        (void)gs_pump(session, 10);
    CHECK(gs_online(session));
    if (!gs_online(session)) {
        fprintf(stderr, "sbxlive: %s\n", bn_model->st.reason);
        return 1;
    }
    bn_net(SBW_ONLINE, NULL);
    UNTIL(sbxc_get(box())->state != SBXC_UNKNOWN);
    CHECK(sbxc_get(box())->state == SBXC_READY);
    bn_wait(0.5); /* the page came by itself, and is read first */
    shot("sessions");

    /* an airport from a file: sent, and a session with it */
    bn_chord('3', GK_MOD_CMD);
    sbw_open(bn_w, argv[3]);
    bn_wait(0.3);
    CHECK(bn_click_on(T(gui_edit_bar_file)));
    bn_wait(0.3);
    CHECK(bn_click_on(T(gui_edit_menu_use)));
    UNTIL(tab()->s != NULL && tab()->s->mine && strcmp(tab()->s->icao, "EIDW") == 0);
    CHECK(files(V2_SBX_F_AIRPORT, "EIDW"));
    from_file(T(gui_sweatbox_desk_nav_scenarios), argv[4]);
    UNTIL(ac("EIN123") != NULL);
    UNTIL(bn_sees("Morning departures"));
    CHECK(tab()->desk == DESK_SHUT && tab()->side == SIDE_AIRCRAFT); /* not the form that the empty airport opened */
    UNTIL(bn_sees(T(gui_sweatbox_desk_sessions_briefing)) && bn_says("RYR45P asks for the full length."));
    UNTIL(tab()->apt != NULL && tab()->apt->ns > 0);
    CHECK(is("EIN123", SBX_ST_PARKED));
    bn_wait(0.5);
    shot("loaded");
    CHECK(tab()->s->paused); /* to look at first */
    /* its first arrival comes in two minutes: the form knows already where it will land */
    CHECK(bn_click_on(T(gui_sweatbox_control_add)));
    CHECK(bn_click_on(T(gui_sweatbox_add_on_final)));
    CHECK(strcmp(tab()->add.runway, "28L") == 0);
    bn_chord(GK_ESC, 0);
    CHECK(tab()->side == SIDE_AIRCRAFT);
    CHECK(bn_click_on(T(gui_sweatbox_control_go_on)));
    UNTIL(!tab()->s->paused);

    /* from the stand to the runway, by clicking */
    bn_chord(GK_ESC, 0);
    CHECK(bn_click_on("EIN123"));
    bn_wait(0.5);
    shot("selected");
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_taxi))));
    CHECK(bn_click_on("28L")); /* its number on the map */
    CHECK(strcmp(tab()->line, "taxi f b b7 28l") == 0);
    /* or a way of one's own, as in the manual: the taxiway first */
    bn_chord(GK_ESC, 0);
    if (tab()->sel == 0)
        CHECK(bn_click_on("EIN123"));
    bn_wait(0.6);
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_taxi))));
    at.lat = 53.42220; /* on B4 */
    at.lon = -6.27018;
    click_at(at);
    at.lat = 53.42024; /* runway 28L, at its beginning */
    at.lon = -6.24986;
    click_at(at);
    CHECK(strcmp(tab()->line, "taxi f b4 28l") == 0);
    shot("taxi");
    CHECK(tab()->planned == 1);
    bn_key(NK_KEY_ENTER);
    UNTIL(is("EIN123", SBX_ST_TAXI));
    line("skip 300");
    UNTIL(is("EIN123", SBX_ST_HOLD_SHORT));
    bn_wait(0.6); /* a press right after the buttons have changed is not taken */
    /* the server says that it waits, and since when; so it is under the first heading of the list */
    CHECK(ac("EIN123")->waits == V2_SBX_WAITS_YOU && ac("EIN123")->waits_s > 0 && ac("EIN123")->waits_s <= (int32_t)tab()->s->elapsed_s);
    {
        const int i = sct_list_find(&tab()->list, ac("EIN123")->session); /* an arrival without a clearance can wait longer */
        CHECK(bn_sees(T(gui_sweatbox_list_waiting)) && i >= 0 && tab()->list.row[i].group == SCT_WAITING &&
              tab()->list.row[0].group == SCT_WAITING);
    }
    shot("holding");

    /* onto it, and up */
    CHECK(bn_click_on(T(gui_sweatbox_action_line_up)));
    UNTIL(is("EIN123", SBX_ST_POSITION));
    line("skip 60");
    UNTIL(ac("EIN123")->gs_kt == 0 && bn_sees("In position on 28L"));
    bn_wait(0.6);
    CHECK(bn_click_on(bn_fill(T(gui_sweatbox_action_take_off), "28L")));
    UNTIL(!is("EIN123", SBX_ST_POSITION));
    UNTIL(ac("EIN123")->waits == V2_SBX_WAITS_NO && ac("EIN123")->waits_s == -1);
    line("skip 60");
    UNTIL(ac("EIN123") != NULL && !ac("EIN123")->on_ground);
    bn_wait(0.6);
    CHECK(bn_click_on(T(gui_sweatbox_aircraft_altitude)));
    bn_type("5000");
    bn_key(NK_KEY_ENTER);
    UNTIL(bn_sees("Climb to 5000 ft"));
    line("skip 60");
    UNTIL(ac("EIN123") != NULL && !ac("EIN123")->on_ground && ac("EIN123")->alt_ft > 1500);
    bn_wait(0.5);
    shot("airborne");
    { /* the map has it where the session says it is */
        const ctl_pose *p = ctl_pose_of(tab(), ac("EIN123")->session);
        sbx_pt said;
        said.lat = ac("EIN123")->lat_e7 * 1e-7;
        said.lon = ac("EIN123")->lon_e7 * 1e-7;
        CHECK(p != NULL && sbx_dist_nm(p->at, said) < 0.15);
    }

    /* one on final, and a minute back: it is not there any more */
    {
        size_t was = sbxc_get(box())->nac;
        bn_text x;
        CHECK(bn_click_on(T(gui_sweatbox_control_add)));
        CHECK(bn_click_on(T(gui_sweatbox_add_on_final)));
        CHECK(bn_find(T(gui_sweatbox_add_runway), 1, 0, &x));
        bn_click(x.r.x + 120.0f, x.r.y + 8.0f);
        bn_type("28r");
        bn_key(NK_KEY_ENTER);
        CHECK(strcmp(tab()->add.runway, "28R") == 0);
        shot("adding");
        CHECK(bn_find(T(gui_sweatbox_add_add), 1, bn_count(T(gui_sweatbox_add_add)) - 1, &x)); /* the one of the form */
        bn_click(x.r.x + 4.0f, x.r.y + 4.0f);
        UNTIL(sbxc_get(box())->nac == was + 1);
        UNTIL(ctl_sel(tab()) != NULL && ctl_sel(tab())->st == SBX_ST_FINAL); /* it is selected, and the form is gone */
        CHECK(tab()->side == SIDE_AIRCRAFT);
        bn_chord(GK_ESC, 0);
        CHECK(bn_click_on(bn_fill(T(gui_sweatbox_control_back), 30)));
        UNTIL(tab()->s->paused);
        UNTIL(sbxc_get(box())->nac == was);
        shot("back");
        CHECK(bn_click_on(T(gui_sweatbox_control_go_on)));
        UNTIL(!tab()->s->paused);
    }

    /* one of the airports of the world is a circle: from far away in on it with the wheel, and it is loaded */
    UNTIL(tab()->dots.list != NULL);
    {
        const char *to = getenv("ZOOM_TO") != NULL ? getenv("ZOOM_TO") : "ZZMA";
        const sbxc_airport *a;
        sdt_dot one;
        double score, said = 0.0;
        size_t i;
        slice rest;
        v2_sbx_place p;
        int seen = 0;
        CHECK(v2_sbx_places_open(slice_make(sbxc_get(box())->places, sbxc_get(box())->places_len), &rest) == 0);
        while (v2_sbx_places_next(&rest, &p) == 1 && strcmp(p.code, to) != 0) {}
        CHECK(strcmp(p.code, to) == 0);
        at.lat = p.lat_e7 / 1e7;
        at.lon = p.lon_e7 / 1e7;
        CHECK(sdt_looks_at(tab()->dots.list, at, 1.0, 1.0, &one, &score) && strcmp(one.code, to) == 0);
        sbc_look(tab()->c, at, 900.0);
        bn_wait(1.0);
        for (i = 0; i < tab()->dots.nseen; i++)
            seen += strcmp(tab()->dots.seen[i].code, to) == 0;
        CHECK(seen == 1);
        shot("circles");
        {
            double x, y;
            sbv_screen(sbc_view(tab()->c), sbc_xy(tab()->c, at), &x, &y);
            bn_move((float)x, (float)y);
        }
        for (i = 0; i < 60 && ((a = sbxc_airport_of(box(), to)) == NULL || a->file == NULL); i++) {
            if (across_nm() > 8.0)
                bn_wheel(1.0f);
            bn_wait(0.1);
            if (bn_sees(bn_fill(T(gui_sweatbox_wait_airport), to)) || bn_says(T(gui_sweatbox_wait_airport_part))) {
                if (said <= 0.0)
                    shot("circles-loading");
                said = said > 0.0 ? said : (double)loop_now_ms();
            }
        }
        CHECK(said > 0.0);
        UNTIL((a = sbxc_airport_of(box(), to)) != NULL && a->file != NULL && !a->r.worked);
        printf("%s was loaded %.1f s after the window began to say so\n", to, ((double)loop_now_ms() - said) / 1000.0);
        bn_wait(0.5);
        CHECK(!bn_sees(bn_fill(T(gui_sweatbox_wait_airport), to)));
        shot("circles-there");
        ctl_ground_fit(tab());
        bn_wait(0.5);
    }

    /* kept on the server, closed, and gone on with */
    line("save exam 4");
    UNTIL(answered("Saved as exam 4"));
    began = loop_now_ms();
    UNTIL(files(V2_SBX_F_SAVED, "exam 4"));
    CHECK(loop_now_ms() - began < 500); /* the list follows the answer: before a hand can be there */
    line("close");
    UNTIL(tab()->s == NULL);
    shot("closed");
    /* what was just stored is on the first page, for the next click */
    bn_wait(0.6);
    CHECK(bn_sees(T(gui_sweatbox_place_start_title)) && bn_sees(T(gui_sweatbox_desk_nav_saved)) && bn_sees("exam 4"));
    shot("saved");
    CHECK(bn_click_on(T(gui_sweatbox_desk_saved_go_on)));
    UNTIL(tab()->s != NULL && ac("EIN123") != NULL && !ac("EIN123")->on_ground);
    UNTIL(strcmp(tab()->s->icao, "EIDW") == 0 && tab()->apt != NULL);
    bn_wait(0.5);
    shot("resumed");
    line("close");
    UNTIL(tab()->s == NULL && sbxc_get(box())->nsessions == 0);
    gs_free(session);
    session = NULL;
    printf("sbxlive: %d checks, %d failures\n", bn_checks, bn_fails);
    return bn_fails != 0;
}
