/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Pushed back over taxiways and junctions, and pulled forward at the end: the words of `push`, and that it is driven as it
 * is drawn (src/sweatbox/route.c, way.c, ground.c). sbx_check.c looks at every step: that nothing turns tighter than it can. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "crypto_util.h"
#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/internal.h"
#include "sweatbox/native.h"

#define TUG_KT 3.1  /* tail first */
#define PULL_KT 4.9 /* and forward */

static int plan(const sbx_apt *a, const char *stand, const char *type, const char *path, sbx_route *r, char *err, size_t cap)
{
    int i = sbx_apt_find(a, SBX_PARKING, stand, NULL);
    sbx_route_ac who;
    memset(&who, 0, sizeof who);
    who.from = a->s[i].pt[0];
    who.hdg_true = a->s[i].have_heading ? a->s[i].heading : 0.0;
    who.type = type;
    who.on = stand;
    who.parked = 1;
    return sbx_route_plan(a, who.from, &who, 1, path, r, TEXT_ENGLISH, err, cap);
}

/* The airport of the tests in openfsd's own format: its stands have their noses at the terminals. */
static void the_tests(sbx_apt *a)
{
    size_t n = 0;
    char *z = t_read_file("tests/fixtures/sweatbox/EIDW.airport.json", &n);
    sbx_issues is;
    sbx_issues_init(&is);
    T_ASSERT(z != NULL && sbx_airport_read(slice_make(z, n), a, &is, NULL) == 0);
    sbx_issues_free(&is);
    free(z);
}

static double last_heading(const sbx_route *r)
{
    size_t i = r->npt - 1u;
    while (i > 0 && sbx_dist_ft(r->pt[i - 1u], r->pt[r->npt - 1u]) < 1.0)
        i--;
    return sbx_bearing(r->pt[i - 1u], r->pt[r->npt - 1u]);
}

/* Each line says the same as the first one. */
static void test_words(void)
{
    static const char *const SAME[][8] = {
        {"b facing west", "onto b, facing west", "B TAIL EAST", "back onto taxiway b tail to the east", "b 278", "to b nose west", "b, face w"},
        {"b facing east", "b tail west", "b nose e", "b 98", "b facing 098", "b facing heading 98"},
        {"b f facing south", "via b onto f, tail north", "b then f facing s", "b f 180", "b and f, nose south"},
        {"b facing north-west", "b facing northwest", "b facing north west", "b facing nw"},
        {"b facing west pull forward abeam 201", "onto b, tail east, pull forward to abeam 201", "b, facing west, pull up abeam @201",
         "b tail east pull it forward to @201"},
        {"b facing west abeam 204", "onto b abeam 204, tail east"},
    };
    sbx_apt a;
    size_t i, k, n;
    the_tests(&a);
    T_CASE("push: the words that people say");
    for (i = 0; i < sizeof SAME / sizeof SAME[0]; i++) {
        sbx_route first, r;
        char err[400] = "";
        t_checks++;
        if (plan(&a, "203", "A320", SAME[i][0], &first, err, sizeof err) != 0) {
            t_fail(__FILE__, __LINE__, "\"%s\": %s", SAME[i][0], err);
            continue;
        }
        for (k = 1; k < 8 && SAME[i][k] != NULL; k++) {
            double off = 0.0;
            t_checks++;
            if (plan(&a, "203", "A320", SAME[i][k], &r, err, sizeof err) != 0) {
                t_fail(__FILE__, __LINE__, "\"%s\": %s", SAME[i][k], err);
                continue;
            }
            for (n = 0; n < r.npt && n < first.npt; n++)
                off = fmax(off, sbx_dist_ft(r.pt[n], first.pt[n]));
            if (r.npt != first.npt || r.back != first.back || off > 0.1 || strcmp(r.todo, first.todo) != 0)
                t_fail(__FILE__, __LINE__, "\"%s\" is \"%s\", and \"%s\" is \"%s\", %.0f ft beside it", SAME[i][k], r.todo, SAME[i][0], first.todo, off);
            sbx_route_free(&r);
        }
        sbx_route_free(&first);
    }

    T_CASE("push: what is none");
    {
        static const struct { const char *path, *why; } NO_WAY[] = {
            {"b facing", TXE_sweatbox_route_push_facing},
            {"b tail up", TXE_sweatbox_route_push_facing},
            {"b facing east facing west", TXE_sweatbox_route_push_facing},
            {"b pull forward", TXE_sweatbox_route_push_how},
            {"b abeam", TXE_sweatbox_route_push_how},
            {"b hs f", TXE_sweatbox_route_push_how},
            {"53.42552/-6.26446", TXE_sweatbox_route_push_beside},
            {"b 53.4270/-6.2500", TXE_sweatbox_route_push_beside},
        };
        sbx_route r;
        char err[400];
        for (i = 0; i < sizeof NO_WAY / sizeof NO_WAY[0]; i++) {
            t_checks++;
            if (plan(&a, "203", "A320", NO_WAY[i].path, &r, err, sizeof err) == 0) {
                t_fail(__FILE__, __LINE__, "\"%s\" is \"%s\"", NO_WAY[i].path, r.todo);
                sbx_route_free(&r);
            } else if (!play_like(err, NO_WAY[i].why))
                t_fail(__FILE__, __LINE__, "\"%s\": \"%s\"", NO_WAY[i].path, err);
        }
        T_ASSERT(plan(&a, "203", "A320", "b 10l", &r, err, sizeof err) != 0 && play_like(err, play_text(TE(sweatbox_route_push_runway), "10L")));
        T_ASSERT(plan(&a, "203", "A320", "b 28l", &r, err, sizeof err) != 0 && play_like(err, play_text(TE(sweatbox_route_push_runway), "28L")));
        T_ASSERT(plan(&a, "103", "A320", "b", &r, err, sizeof err) == 0); /* no further than a tug goes, and then too far */
        sbx_route_free(&r);
        T_ASSERT(plan(&a, "103", "A320", "b7", &r, err, sizeof err) != 0 && play_like(err, TE(sweatbox_route_push_long)));
    }
    sbx_apt_free(&a);
}

/* Feet from p to that line. */
static double from_line(const net *g, const sbx_pt *pt, size_t n, xy p)
{
    double best = 1e9;
    size_t i;
    for (i = 0; i + 1u < n; i++)
        best = fmin(best, seg_dist(p, sbx_to_xy(&g->pl, pt[i]), sbx_to_xy(&g->pl, pt[i + 1u]), NULL));
    return best;
}

/* What a push did until it stood again. */
typedef struct {
    int done;             /* it stands, and said so once */
    double secs, off;     /* so long, and so far beside what was drawn before it was sent */
    double back_kt, pull_kt;
    int wrong_way;        /* steps in which it did not go tail first, or not forward */
    int pulls;            /* steps in which it said that it is pulled forward */
} pushed;

static pushed push_it(sbx_sim *s, uint32_t id, const sbx_route *drawn, double most_s)
{
    pushed r;
    int i, said = 0;
    memset(&r, 0, sizeof r);
    play_heard[0] = '\0';
    for (i = 0; i < (int)(5.0 * most_s); i++) {
        const sbx_ac *a = play_at(s, id);
        const ac *c = (const ac *)(const void *)a;
        int back = c->way != NULL && c->s < c->way->back - 0.1;
        if (a->st == SBX_ST_HOLD && !c->stop)
            break;
        r.off = fmax(r.off, from_line(&s->f->g, drawn->pt, drawn->npt, c->p));
        if (back)
            r.back_kt = fmax(r.back_kt, a->gs_kt);
        else
            r.pull_kt = fmax(r.pull_kt, a->gs_kt);
        r.wrong_way += a->gs_kt > 0.5 && fabs(sbx_angle(a->track, a->hdg)) > 90.0 ? !back : back && a->gs_kt > 0.5;
        r.pulls += play_like(a->status, TE(sweatbox_status_pulling));
        said += play_was_heard(TE(sweatbox_report_pushed)) && c->way != NULL;
        play_step(s);
    }
    r.secs = i / 5.0;
    r.done = play_at(s, id)->st == SBX_ST_HOLD && said == 0 && play_was_heard(TE(sweatbox_report_pushed));
    return r;
}

static void test_along(void)
{
    static const struct {
        const char *stand, *type, *path, *on, *via;
        double nose;      /* true */
        int pulls;
    } t[] = {
        {"203", "A320", "b facing west", "B", NULL, 277.0, 0},
        {"203", "A320", "b facing east", "B", NULL, 97.0, 0},
        {"204", "A320", "b f", "F", "B", 178.0, 0},
        {"201", "B77W", "b f facing south", "F", "B", 178.0, 0},
        {"103", "A320", "k f m", "M", "K F", 281.0, 0},
        {"103", "B77W", "k f b facing east", "B", "K F", 97.0, 0},
        {"101", "A320", "k f l facing east", "F", "K F", 87.0, 0},
        {"203", "A320", "b, tail east, pull forward abeam 203", "B", NULL, 277.0, 1},
        {"203", "A320", "b facing west pull forward abeam f", "B", NULL, 277.0, 1},
        {"203", "B77W", "b facing east abeam 204", "B", NULL, 97.0, 1},
        {"104", "A320", "pull forward abeam 106", "K", NULL, 89.0, 1},
        {"203", "A320", "b pull forward f 53.4255/-6.26889", "F", "B", 358.0, 1},
    };
    size_t i;
    sbx_apt a;
    the_tests(&a);
    T_CASE("push: over taxiways and junctions, tail first, as it was drawn");
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        sbx_sim *s = play_start_on(&a, 3);
        char line[200], err[400];
        uint32_t id;
        sbx_route r;
        pushed p;
        const sbx_ac *c;
        snprintf(line, sizeof line, "i l j @%s %s", t[i].stand, t[i].type);
        id = play_add(s, line);
        t_checks++;
        if (plan(&a, t[i].stand, t[i].type, t[i].path, &r, err, sizeof err) != 0) {
            t_fail(__FILE__, __LINE__, "%s, \"%s\": %s", t[i].stand, t[i].path, err);
            sbx_sim_free(s);
            continue;
        }
        snprintf(line, sizeof line, "push %s", t[i].path);
        OK(id, line);
        T_EQ_STR(play_at(s, id)->todo, r.todo);
        T_ASSERT(strstr(r.todo, t[i].via != NULL ? t[i].via : t[i].on) != NULL);
        T_ASSERT((r.back < r.npt - 1u) == t[i].pulls);
        p = push_it(s, id, &r, 1500.0);
        c = play_at(s, id);
        t_checks++;
        if (!p.done || p.off > 3.0 || p.wrong_way > 0 || p.back_kt > TUG_KT || p.back_kt < 2.0 || p.pull_kt > PULL_KT || (p.pulls > 0) != t[i].pulls ||
            strcmp(c->on, t[i].on) != 0 || fabs(sbx_angle(c->hdg, t[i].nose)) > 6.0 || sbx_dist_ft(c->pos, r.pt[r.npt - 1u]) > 3.0)
            t_fail(__FILE__, __LINE__, "%s, \"%s\": %s after %.0f s, on \"%s\" heading %.0f, %.0f ft from the end; at most %.0f ft beside what was drawn, "
                   "%.1f and %.1f kt, %d steps the wrong way, %d pulled", t[i].stand, t[i].path, c->status, p.secs, c->on, c->hdg,
                   sbx_dist_ft(c->pos, r.pt[r.npt - 1u]), p.off, p.back_kt, p.pull_kt, p.wrong_way, p.pulls);
        sbx_route_free(&r);
        sbx_sim_free(s);
    }
    sbx_apt_free(&a);
}

/* Abeam a stand is where the line into it leaves the taxiway; and the last place that was said is where it stands. */
static void test_ends_there(void)
{
    sbx_apt a;
    sbx_route r;
    char err[400] = "";
    sbx_pt at;
    size_t i;
    static const char *const WHERE[] = {"b 53.42291/-6.26900", "b 53.42291/-6.26900 facing west", "b 53.42291/-6.26900 facing east",
                                        "b, facing west, pull forward to 53.42291/-6.26900"};
    the_tests(&a);
    T_CASE("push: it ends where it was told to, facing that way");
    at.lat = 53.42291;
    at.lon = -6.26900;
    for (i = 0; i < 4; i++) {
        t_checks++;
        if (plan(&a, "203", "A320", WHERE[i], &r, err, sizeof err) != 0) {
            t_fail(__FILE__, __LINE__, "\"%s\": %s", WHERE[i], err);
            continue;
        }
        t_checks++;
        if (sbx_dist_ft(r.pt[r.npt - 1u], at) > 30.0)
            t_fail(__FILE__, __LINE__, "\"%s\" ends %.0f ft from there", WHERE[i], sbx_dist_ft(r.pt[r.npt - 1u], at));
        if (i == 1 || i == 3) { /* forward at the end */
            T_ASSERT(r.back < r.npt - 1u && fabs(sbx_angle(last_heading(&r), 277.0)) < 6.0);
        } else
            T_ASSERT(r.back == r.npt - 1u && fabs(sbx_angle(last_heading(&r), 277.0)) < 6.0); /* tail first to the west */
        sbx_route_free(&r);
    }
    T_ASSERT(plan(&a, "203", "A320", "b facing west pull forward abeam 201", &r, err, sizeof err) == 0);
    i = (size_t)sbx_apt_find(&a, SBX_PARKING, "201", NULL);
    T_ASSERT(fabs(sbx_angle(sbx_bearing(r.pt[r.npt - 1u], a.s[i].pt[0]), a.s[i].heading)) < 3.0);
    sbx_route_free(&r);
    sbx_apt_free(&a);

    T_CASE("push: onto one taxiway, and pulled forward onto the next");
    play_airport("tests/fixtures/sweatbox/EIDW.apt", &a);
    for (i = 0; i < 2; i++) {
        T_ASSERT(plan(&a, "104", "A320", i ? "m facing west, pull forward f" : "m pull forward f", &r, err, sizeof err) == 0);
        T_ASSERT(r.back > 1 && r.back < r.npt - 1u && fabs(sbx_angle(sbx_bearing(r.pt[r.back], r.pt[r.back - 1u]), 277.0)) < 10.0);
        T_ASSERT(fabs(sbx_angle(r.nose, 355.0)) < 10.0);
        sbx_route_free(&r);
    }
    T_ASSERT(plan(&a, "104", "A320", "m facing east, pull forward f", &r, err, sizeof err) != 0); /* its nose would point away from there */
    /* never onto a taxiway and back the way it came */
    T_ASSERT(plan(&a, "104", "A320", "k b", &r, err, sizeof err) != 0);
    T_EQ_STR(err, play_text(TE(sweatbox_route_push_room), "K"));
    /* a place is on the taxiway under it, not on the next one: this one is on S4, 90 ft behind S */
    sbx_apt_free(&a);
    play_manual_airport(&a);
    at.lat = 53.42250;
    at.lon = -6.27050;
    T_ASSERT(plan(&a, "617C", "A320", "53.42250/-6.27050", &r, err, sizeof err) == 0);
    T_ASSERT(sbx_dist_ft(r.pt[r.npt - 1u], at) < 10.0);
    sbx_route_free(&r);
    T_ASSERT(plan(&a, "414", "B77W", "t 53.42192/-6.24728", &r, err, sizeof err) == 0); /* T is on the way there */
    at.lat = 53.42192;
    at.lon = -6.24728;
    T_ASSERT(sbx_dist_ft(r.pt[r.npt - 1u], at) < 60.0 && strstr(r.todo, "T onto LINK6") != NULL);
    sbx_route_free(&r);
    sbx_apt_free(&a);
}

/* It waits for who stands in its way, and goes on when the way is free; and the taxi route behind it begins where it ends. */
static void test_waits(void)
{
    sbx_apt a;
    sbx_sim *s;
    uint32_t id, other;
    sbx_way w, then;
    double d = 1e9;
    int i;
    the_tests(&a);
    T_CASE("push: behind somebody who stands on the taxiway it holds");
    s = play_start_on(&a, 3);
    id = play_add(s, "i l j @203 A320");
    other = play_add(s, "i l j @201 A320");
    OK(other, "push b f facing south");
    UNTIL(other, SBX_ST_HOLD, 900);
    OK(id, "push b f facing south");
    for (i = 0; i < 5 * 600 && play_at(s, id)->st != SBX_ST_FOLLOW; i++)
        play_step(s);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_FOLLOW);
    play_run(s, 60);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_FOLLOW);
    T_ASSERT(play_at(s, id)->gs_kt < 0.01);
    d = sbx_dist_ft(play_at(s, id)->pos, play_at(s, other)->pos);
    T_ASSERT(d > 120.0 && d < 500.0);
    OK(id, "taxi 28l"); /* waiting, it is told where it goes next */
    T_ASSERT(sbx_sim_way(s, id, &w) == 1 && sbx_sim_then(s, id, &then) == 1 && w.push);
    T_ASSERT(sbx_dist_ft(w.pt[w.npt - 1u], then.pt[0]) < 5.0);
    OK(other, "del");
    UNTIL(id, SBX_ST_TAXI, 20);
    T_ASSERT(play_like(play_at(s, id)->status, TE(sweatbox_status_pushing_back)));
    UNTIL(id, SBX_ST_HOLD_SHORT, 2500);
    sbx_sim_free(s);

    T_CASE("push: over a runway, never");
    s = play_start_on(&a, 3);
    id = play_add(s, "i l j @GA3 C172");
    NO(id, "push m f", play_text(TE(sweatbox_route_push_runway), "%s"));
    sbx_sim_free(s);
    sbx_apt_free(&a);
}

/* Saved while the tug pulls it, and by a server that would have pushed it in another way. */
static void test_saved(void)
{
    sbx_apt a;
    sbx_sim *s, *b;
    uint32_t id;
    buf x;
    char err[200];
    size_t i, changed = 0;
    int k;
    the_tests(&a);
    T_CASE("push: saved in the middle of the pull");
    s = play_start_on(&a, 3);
    id = play_add(s, "i l j @203 A320");
    OK(id, "push b facing west pull forward abeam 201");
    for (k = 0; k < 5 * 600 && !play_like(play_at(s, id)->status, TE(sweatbox_status_pulling)); k++)
        play_step(s);
    play_run(s, 20);
    T_ASSERT(play_like(play_at(s, id)->status, TE(sweatbox_status_pulling)) && play_at(s, id)->gs_kt > 2.0);
    b = play_start_on(&a, 4);
    buf_init(&x, 1u << 24);
    T_EQ_INT(sbx_sim_save(s, &x), 0);
    T_EQ_INT(sbx_sim_load(b, buf_slice(&x), err, sizeof err), 0);
    sbx_sim_set_paused(b, 0);
    for (k = 0; k < 5 * 200; k++) {
        sbx_sim_step(s);
        sbx_sim_step(b);
    }
    T_EQ_INT(play_at(s, id)->st, SBX_ST_HOLD);
    T_EQ_INT(play_at(b, id)->st, SBX_ST_HOLD);
    T_ASSERT(sbx_dist_ft(play_at(b, id)->pos, play_at(s, id)->pos) < 1.0);
    sbx_sim_free(b);
    buf_free(&x);
    sbx_sim_free(s);

    T_CASE("push: saved, and it would be another way now: from where it is it goes on");
    s = play_start_on(&a, 3);
    id = play_add(s, "i l j @203 A320");
    OK(id, "push b");
    play_run(s, 60);
    buf_init(&x, 1u << 24);
    T_EQ_INT(sbx_sim_save(s, &x), 0);
    for (i = 0; i + 24u < x.len; i++)
        if (memcmp(x.p + i, "way.len=", 8) == 0) {
            x.p[i + 12u] = x.p[i + 12u] == '0' ? '1' : '0';
            changed++;
        }
    T_EQ_INT(changed, 1);
    b = play_start_on(&a, 4);
    T_EQ_INT(sbx_sim_load(b, buf_slice(&x), err, sizeof err), 0);
    sbx_sim_set_paused(b, 0);
    T_EQ_INT(play_at(b, id)->st, SBX_ST_TAXI);
    T_ASSERT(sbx_dist_ft(play_at(b, id)->pos, play_at(s, id)->pos) < 1.0);
    for (k = 0; k < 5 * 500 && play_at(b, id)->st != SBX_ST_HOLD; k++)
        sbx_sim_step(b);
    T_EQ_INT(play_at(b, id)->st, SBX_ST_HOLD);
    T_EQ_STR(play_at(b, id)->on, "B");
    sbx_sim_free(b);
    buf_free(&x);
    sbx_sim_free(s);
    sbx_apt_free(&a);
}

/* ---- every stand, anything ---- */

static uint32_t any(uint32_t *seed, uint32_t n)
{
    *seed ^= *seed << 13;
    *seed ^= *seed >> 17;
    *seed ^= *seed << 5;
    return *seed % n;
}

/* Feet from the nearest taxiway. name: only that one. */
static double off_taxiways(const net *g, xy p)
{
    double best = 1e9;
    size_t i, k;
    for (i = 0; i < g->apt->ns; i++)
        for (k = g->first[i]; g->apt->s[i].kind == SBX_TAXIWAY && k + 1u < g->first[i + 1]; k++)
            best = fmin(best, seg_dist(p, g->p[k], g->p[k + 1u], NULL));
    return best;
}

/* Does the line behind that stand lead to a taxiway within 600 ft, with no other stand on it? Else a tug has to turn it round beside them. */
static int leads_out(const net *g, xy p, double h)
{
    xy back = xy_go(p, h, -600.0);
    size_t i, k;
    double at, best = 2.0;
    for (i = 0; i < g->apt->ns; i++)
        for (k = g->first[i]; g->apt->s[i].kind == SBX_TAXIWAY && k + 1u < g->first[i + 1]; k++)
            if (seg_cross(p, back, g->p[k], g->p[k + 1u], &at))
                best = fmin(best, at);
    for (i = 0; best <= 1.0 && i < g->apt->ns; i++)
        if (g->apt->s[i].kind == SBX_PARKING && g->apt->s[i].npt > 0 && sbx_xy_dist(g->p[g->first[i]], p) > SAME_STAND_FT &&
            seg_dist(g->p[g->first[i]], p, xy_go(p, h, -600.0 * best), NULL) < OVER_STAND_FT)
            return 0;
    return best <= 1.0;
}

typedef struct {
    unsigned done, refused, not_so, flown, over, over_led; /* not_so: that way round there is no room; over: another stand; led: though the line behind it is free */
    double longest;
} tally;

/* The line of that way: beside the taxiways and the line behind the stand at the worst place, and over how many other stands. */
static void look_at(const net *g, const way *w, double *beside, unsigned *over)
{
    xy from = w->req.from.p, back = xy_go(from, w->req.from.h, -1500.0);
    size_t wi = 0, i;
    double s;
    unsigned char *was = calloc(g->apt->ns + 1u, 1);
    *beside = 0.0;
    *over = 0;
    for (s = 0.0; s <= w->len; s += 10.0) {
        xy p = way_xy(w, s, &wi);
        double line = seg_dist(p, from, back, NULL);
        if (line > *beside)
            *beside = fmax(*beside, fmin(line, off_taxiways(g, p)));
        for (i = 0; i < g->apt->ns; i++) {
            xy q;
            if (g->apt->s[i].kind != SBX_PARKING || g->apt->s[i].npt == 0 || was[i])
                continue;
            q = g->p[g->first[i]];
            if (sbx_xy_dist(p, q) < 40.0 && sbx_xy_dist(q, from) > SAME_STAND_FT && seg_dist(q, from, back, NULL) > 25.0) {
                was[i] = 1;
                (*over)++;
            }
        }
    }
    free(was);
}

/* A place on a taxiway somewhere around that stand. */
static int a_place(const net *g, xy from, uint32_t *seed, char *out, size_t cap, char *name, size_t ncap)
{
    int tries;
    for (tries = 0; tries < 200; tries++) {
        size_t i = any(seed, (uint32_t)g->apt->ns), k;
        double t = any(seed, 101u) / 100.0;
        xy q;
        sbx_pt at;
        if (g->apt->s[i].kind != SBX_TAXIWAY || g->first[i + 1] - g->first[i] < 2u)
            continue;
        k = g->first[i] + any(seed, (uint32_t)(g->first[i + 1] - g->first[i]) - 1u);
        q.x = g->p[k].x + t * (g->p[k + 1u].x - g->p[k].x);
        q.y = g->p[k].y + t * (g->p[k + 1u].y - g->p[k].y);
        if (sbx_xy_dist(q, from) > 1500.0)
            continue;
        at = sbx_from_xy(&g->pl, q);
        snprintf(out, cap, "%.5f/%.5f", at.lat, at.lon);
        copy_str(name, ncap, g->apt->s[i].name);
        return 1;
    }
    return 0;
}

static void test_every_stand(void)
{
    static const char *const TYPE[] = {"A320", "B77W", "C172"};
    static const char *const WAY[] = {"", "facing north", "facing 090", "tail north", "tail east"};
    static sbx_apt a[3];
    size_t n, i;
    uint32_t seed = 20261229u;
    tally all;
    memset(&all, 0, sizeof all);
    play_airport(EIDW, &a[0]);
    the_tests(&a[1]);
    play_manual_airport(&a[2]);
    T_CASE("push: from every stand of every airport, anywhere: along taxiways, never stuck, and as it is drawn");
    for (n = 0; n < 3; n++) {
        net g;
        T_EQ_INT(net_make(&g, &a[n]), 0);
        for (i = 0; i < a[n].ns; i++) {
            unsigned k;
            if (a[n].s[i].kind != SBX_PARKING || a[n].s[i].npt == 0 || a[n].s[i].name[0] == '\0')
                continue;
            for (k = 0; k < 9; k++) {
                const char *type = TYPE[k < 5 ? k % 2u : any(&seed, 3u)], *what = WAY[any(&seed, 5u)];
                char path[SBX_LINE_MAX + 1] = "", at[40], name[SBX_NAME_MAX + 1], err[400] = "";
                wayreq r;
                way *w;
                long work = WAY_WORK_MAX;
                double beside, most;
                unsigned over;
                int led;
                memset(&r, 0, sizeof r);
                r.kind = W_PUSH;
                r.surf = r.rw_surf = r.rw_end = -1;
                r.parked = 1;
                r.from.p = g.p[g.first[i]];
                r.from.h = a[n].s[i].have_heading ? sbx_norm360(a[n].s[i].heading) : 0.0;
                copy_str(r.type, sizeof r.type, type);
                if (k == 2 || k == 3)
                    snprintf(path, sizeof path, "%s", what);
                else if (k > 3 && a_place(&g, r.from.p, &seed, at, sizeof at, name, sizeof name))
                    snprintf(path, sizeof path, k < 6 ? "%s %s %s" : "%s %s", name, at, what);
                copy_str(r.path, sizeof r.path, path);
                w = way_plan(&g, &r, &work, TEXT_ENGLISH, err, sizeof err);
                t_checks++;
                if (w == NULL) {
                    all.refused++;
                    all.not_so += k == 2 || k == 3;
                    if (path[0] == '\0' || err[0] == '\0') /* onto the best taxiway it always goes */
                        t_fail(__FILE__, __LINE__, "%s, stand %s, %s, \"push %s\": %s", a[n].icao, a[n].s[i].name, type, path, err);
                    continue;
                }
                all.done++;
                all.longest = fmax(all.longest, w->len);
                look_at(&g, w, &beside, &over);
                led = a[n].s[i].have_heading && leads_out(&g, r.from.p, r.from.h);
                all.over += over > 0;
                all.over_led += over > 0 && led;
                if (over > 0 && led && getenv("SBX_PUSH_TALLY") != NULL)
                    fprintf(stderr, "over: %s, stand %s, %s, \"push %s\": %u\n", a[n].icao, a[n].s[i].name, type, path, over);
                most = led ? 60.0 : 60.0 + off_taxiways(&g, r.from.p) + 2.0 * PUSH_TURN * turn_radius_ft(sbx_type_like(type, 'J', 'L'));
                if (beside > most)
                    t_fail(__FILE__, __LINE__, "%s, stand %s, %s, \"push %s\": %.0f ft beside the taxiways", a[n].icao, a[n].s[i].name, type, path, beside);
                if (any(&seed, 4u) == 0) { /* and drive it */
                    sbx_sim *s = play_start_on(&a[n], 9);
                    char line[SBX_LINE_MAX + 40];
                    uint32_t id;
                    sbx_route drawn;
                    pushed p;
                    snprintf(line, sizeof line, "i l j @%s %s", a[n].s[i].name, type);
                    id = play_add(s, line);
                    if (play_at(s, id)->st == SBX_ST_PARKED && fabs(sbx_angle(play_at(s, id)->hdg, r.from.h)) < 0.1 &&
                        plan(&a[n], a[n].s[i].name, type, path, &drawn, err, sizeof err) == 0) {
                        snprintf(line, sizeof line, "push %s", path);
                        OK(id, line);
                        p = push_it(s, id, &drawn, w->len / 4.0 + 60.0);
                        all.flown++;
                        t_checks++;
                        if (!p.done || p.off > 3.0 || p.wrong_way > 0 || p.back_kt > TUG_KT || p.pull_kt > PULL_KT)
                            t_fail(__FILE__, __LINE__, "%s, stand %s, %s, \"push %s\": %s after %.0f s of %.0f ft, %.0f ft beside what was drawn, %.1f and %.1f kt, "
                                   "%d steps the wrong way", a[n].icao, a[n].s[i].name, type, path, play_at(s, id)->status, p.secs, w->len, p.off, p.back_kt,
                                   p.pull_kt, p.wrong_way);
                        sbx_route_free(&drawn);
                    }
                    sbx_sim_free(s);
                }
                way_drop(w);
            }
        }
        net_free(&g);
        sbx_apt_free(&a[n]);
    }
    if (getenv("SBX_PUSH_TALLY") != NULL)
        fprintf(stderr, "done %u, refused %u, not that way round %u, flown %u, over another stand %u (%u), longest %.0f ft\n", all.done, all.refused, all.not_so, all.flown, all.over, all.over_led, all.longest);
    T_ASSERT(all.done > 1700 && all.flown > 350);
    T_ASSERT(all.not_so < 25u && all.over < all.done / 20u && all.over_led == 0);
}

void suite_sbx_push(void)
{
    test_words();
    test_along();
    test_ends_there();
    test_waits();
    test_saved();
    test_every_stand();
}
