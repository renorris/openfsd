/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The active runway: which one the wind, the traffic and the instructor make it, and that everything calls runways after it. At the
 * example airport (10L/28R is the longest, 10R/28L beside it, 16/34 across) and in the worlds of sbx_worlds.h. */
#include <math.h>
#include <string.h>

#include "sbx_play.h"
#include "sbx_worlds.h"
#include "suites.h"
#include "sweatbox/internal.h"

/* The ends in use are these, for that reason. */
static void is(const sbx_sim *s, const char *icao, const char *ends, int from, const char *file, int line)
{
    char got[96];
    int why = sbx_sim_active(s, icao, got, sizeof got);
    t_checks++;
    if (strcmp(got, ends) != 0 || why != from)
        t_fail(file, line, "the runways in use are \"%s\" (%d), want \"%s\" (%d)", got, why, ends, from);
}
#define IS(ends, from) is(s, "", (ends), (from), __FILE__, __LINE__)

static void by_wind(void)
{
    sbx_sim *s = play_start(3);
    T_CASE("the wind makes it");
    IS("28R 28L 34", SBX_ACTIVE_CALM); /* nothing says anything: the longest, to the west */
    OK(0, "wind 100/12");
    IS("10L 10R 16", SBX_ACTIVE_WIND);
    OK(0, "active");
    T_EQ_STR(play_said, play_text(TE(sweatbox_answer_active_wind), "EIDW", "10L"));
    OK(0, "wind 160/20"); /* across the long ones */
    IS("16 10L 10R", SBX_ACTIVE_WIND);
    OK(0, "wind 340/20");
    IS("34 28R 28L", SBX_ACTIVE_WIND);
    OK(0, "wind 280/6");
    IS("28R 28L 34", SBX_ACTIVE_WIND);
    OK(0, "wind 100/4"); /* so little does not turn it round */
    IS("28R 28L 34", SBX_ACTIVE_CALM);
    OK(0, "active");
    T_EQ_STR(play_said, play_text(TE(sweatbox_answer_active_calm), "EIDW", "28R"));
    OK(0, "wind 100/5");
    IS("10L 10R 16", SBX_ACTIVE_WIND);
    T_CASE("one that is only a little better does not take over");
    OK(0, "wind 130/12"); /* 30 degrees off for both */
    IS("10L 10R 16", SBX_ACTIVE_WIND);
    OK(0, "wind none");
    sbx_sim_free(s);

    T_CASE("an instructor hears that it has turned, and going back in time turns it back");
    s = play_start(3);
    OK(0, "wind 280/12");
    play_run(s, 30);
    play_heard[0] = '\0';
    OK(0, "wind 100/12");
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_notice_active_turns), "EIDW", "10L")));
    play_run(s, 20);
    IS("10L 10R 16", SBX_ACTIVE_WIND);
    T_ASSERT(sbx_sim_rewind(s, 40) >= 40);
    IS("28R 28L 34", SBX_ACTIVE_WIND);
    sbx_sim_free(s);
}

static void by_traffic(void)
{
    sbx_sim *s = play_start(4);
    uint32_t a, b;
    T_CASE("in a light wind the traffic makes it");
    IS("28R 28L 34", SBX_ACTIVE_CALM);
    a = play_add(s, "i l j 10R 8 A320");
    play_run(s, 6);
    IS("10L 10R 16", SBX_ACTIVE_TRAFFIC); /* the longest in that direction */
    OK(0, "active");
    T_EQ_STR(play_said, play_text(TE(sweatbox_answer_active_traffic), "EIDW", "10L"));
    b = play_add(s, "i l j 28L 12 A320");
    play_run(s, 6);
    IS("10L 10R 16", SBX_ACTIVE_TRAFFIC); /* as many each way: it stays */
    OK(a, "del");
    play_run(s, 6);
    IS("28R 28L 34", SBX_ACTIVE_TRAFFIC);
    OK(0, "wind 100/15");
    IS("10L 10R 16", SBX_ACTIVE_WIND); /* the wind goes before it */
    OK(b, "del");
    OK(0, "wind none");
    play_run(s, 6);
    IS("10L 10R 16", SBX_ACTIVE_CALM); /* and now nobody asks for another one */
    sbx_sim_free(s);
}

/* The runway is looked at every 5 s: a session that is saved between two looks, as at every restart of the server, does not turn. */
static void saved_between(void)
{
    sbx_sim *s = play_start(7), *t;
    sbx_sim_config cfg;
    char err[200] = "";
    buf x, y;
    T_CASE("a session that is loaded has the runways that it was saved with, and the reason");
    play_run(s, 6);
    (void)play_add(s, "i l j 10R 8 A320");
    IS("28R 28L 34", SBX_ACTIVE_CALM); /* nobody has looked since */
    buf_init(&x, 1u << 22);
    buf_init(&y, 1u << 22);
    T_EQ_INT(sbx_sim_save(s, &x), 0);
    memset(&cfg, 0, sizeof cfg);
    t = sbx_sim_new(&cfg);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&x), err, sizeof err), 0);
    is(t, "", "28R 28L 34", SBX_ACTIVE_CALM, __FILE__, __LINE__);
    T_EQ_INT(sbx_sim_save(t, &y), 0);
    T_ASSERT(x.len == y.len && memcmp(x.p, y.p, x.len) == 0);
    sbx_sim_free(t);
    buf_free(&x);
    buf_free(&y);
    play_run(s, 6);
    IS("10L 10R 16", SBX_ACTIVE_TRAFFIC); /* the next look */
    sbx_sim_free(s);
}

static void by_hand(void)
{
    sbx_sim *s = play_start(5), *t;
    sbx_sim_config cfg;
    char err[200] = "";
    buf x;
    T_CASE("the instructor makes it, whatever the wind is");
    OK(0, "wind 280/20");
    OK(0, "active 10r");
    T_EQ_STR(play_said, play_text(TE(sweatbox_answer_active_hand), "EIDW", "10R"));
    IS("10R 10L 34", SBX_ACTIVE_HAND); /* the one across lies in the wind */
    OK(0, "wind 280/30");
    play_run(s, 12);
    IS("10R 10L 34", SBX_ACTIVE_HAND);
    OK(0, "active runway 34");
    IS("34 28R 28L", SBX_ACTIVE_HAND);
    NO(0, "active 09", play_text(TE(sweatbox_refused_no_runway), "09"));
    NO(0, "active 28l 28r", TE(sweatbox_refused_active));
    IS("34 28R 28L", SBX_ACTIVE_HAND);
    T_CASE("it is saved");
    buf_init(&x, 1u << 22);
    T_EQ_INT(sbx_sim_save(s, &x), 0);
    memset(&cfg, 0, sizeof cfg);
    t = sbx_sim_new(&cfg);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&x), err, sizeof err), 0);
    is(t, "", "34 28R 28L", SBX_ACTIVE_HAND, __FILE__, __LINE__);
    sbx_sim_free(t);
    buf_free(&x);
    T_CASE("and gives it back");
    OK(0, "active auto");
    IS("28R 28L 34", SBX_ACTIVE_WIND);
    sbx_sim_free(s);
}

static void names(void)
{
    sbx_sim *s;
    uint32_t id, no;
    sbx_way w;
    sbx_apt a;
    T_CASE("what is crossed is called after it, also when it turns");
    play_manual_airport(&a);
    s = play_start_on(&a, 6);
    sbx_apt_free(&a);
    id = play_add(s, "i l j @618r");
    OK(id, "taxi @311l");
    T_ASSERT(strstr(play_at(s, id)->todo, "34") != NULL);
    UNTIL(id, SBX_ST_HOLD_SHORT, 400);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_holding_short), "34")));
    T_EQ_STR(play_at(s, id)->hold_short, "34");
    no = sbx_sim_names(s);
    OK(0, "active 16");
    T_ASSERT(sbx_sim_names(s) != no);
    T_EQ_STR(play_at(s, id)->hold_short, "16"); /* at once */
    T_ASSERT(strstr(play_at(s, id)->todo, "16") != NULL && strstr(play_at(s, id)->todo, "34") == NULL);
    T_EQ_INT(sbx_sim_way(s, id, &w), 1);
    T_ASSERT(w.nhold >= 1u);
    T_EQ_STR(w.hold[0].name, "16");
    OK(id, "cross 34"); /* either name is that runway */
    UNTIL(id, SBX_ST_PARKED, 900);

    T_CASE("an aircraft that is told no runway takes the active one");
    OK(0, "active 10r");
    id = play_add(s, "v s p -90 12 3000 C172");
    OK(id, "eld");
    T_EQ_STR(play_at(s, id)->runway, "10R");
    OK(0, "active 28r");
    T_EQ_STR(play_at(s, id)->runway, "10R"); /* what it was told stays */
    OK(id, "ef");
    T_EQ_STR(play_at(s, id)->runway, "28R");
    OK(id, "erb 28l");
    T_EQ_STR(play_at(s, id)->runway, "28L");
    T_CASE("one that comes back goes to it");
    id = play_add(s, "v s p -100 14 4000 C172");
    OK(0, "active 10l");
    OK(id, "return");
    T_EQ_STR(play_at(s, id)->runway, "10L");
    sbx_sim_free(s);
}

static void two_airports(void)
{
    sbx_sim *s = worlds_one(8, 1);
    char here[96], there[96], now[96];
    T_CASE("each airport has its own");
    T_ASSERT(sbx_sim_active(s, "", here, sizeof here) != 0);
    T_ASSERT(sbx_sim_active(s, "XXDC", there, sizeof there) != 0);
    OK(0, "active xxdc 10L");
    is(s, "", here, SBX_ACTIVE_CALM, __FILE__, __LINE__);
    T_EQ_INT(sbx_sim_active(s, "XXDC", now, sizeof now), SBX_ACTIVE_HAND);
    T_ASSERT(strncmp(now, "10L", 3) == 0);
    OK(0, "active xxdc auto");
    T_EQ_INT(sbx_sim_active(s, "XXDC", now, sizeof now), SBX_ACTIVE_CALM);
    T_EQ_INT(sbx_sim_active(s, "XXZZ", now, sizeof now), 0);
    T_EQ_STR(now, "");
    T_EQ_INT(sbx_sim_active(s, "", now, 4), SBX_ACTIVE_CALM); /* there is room for one */
    T_ASSERT(strchr(now, ' ') == NULL && now[0] != '\0');
    sbx_sim_free(s);
}

void suite_sbx_active(void)
{
    by_wind();
    by_traffic();
    saved_between();
    by_hand();
    names();
    two_airports();
}
