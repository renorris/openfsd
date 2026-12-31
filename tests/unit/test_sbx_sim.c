/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox's simulation: every command, whole flights, what is refused
 * and why. Random flying is in test_sbx_fly.c. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "harness.h"
#include "sbx_play.h"
#include "suites.h"

/* ---- the table -------------------------------------------------------------- */

static void test_table(void)
{
    size_t i;
    sbx_sim *s = play_start(1);
    uint32_t id;
    T_CASE("every command of the table is known");
    id = play_add(s, "v s p @GA1");
    for (i = 0; i < sbx_cmd_count(); i++) {
        const sbx_cmd *c = sbx_cmd_at(i);
        char word[40];
        const char *p = c->aliases;
        int first = 1;
        if (strcmp(c->name, "del") == 0 || strcmp(c->name, "delall") == 0)
            continue;
        copy_str(word, sizeof word, c->name);
        for (;;) {
            size_t n;
            play_cmd(s, id, word);
            if (c->flags & SBX_C_DESK) {
                if (!play_like(play_said, TE(sweatbox_refused_not_simulation)))
                    t_fail(__FILE__, __LINE__, "%s: %s", word, play_said);
            } else if (play_like(play_said, TE(sweatbox_refused_command)) ||
                       play_like(play_said, TE(sweatbox_refused_not_simulation)))
                t_fail(__FILE__, __LINE__, "%s: %s", word, play_said);
            t_checks++;
            if (first && (c->flags & SBX_C_AIRCRAFT) && !(c->flags & SBX_C_DESK))
                NO(0, word, play_text(TE(sweatbox_refused_needs_aircraft), c->name));
            first = 0;
            if (*p == '\0')
                break;
            n = strcspn(p, " ");
            memcpy(word, p, n);
            word[n] = '\0';
            p += n + (p[n] == ' ');
        }
        /* the example is a whole command: the simulation knows all of its words */
        play_cmd(s, id, c->example);
        if (!(c->flags & SBX_C_DESK) && play_like(play_said, TE(sweatbox_refused_command)))
            t_fail(__FILE__, __LINE__, "%s: %s", c->example, play_said);
    }
    NO(id, "fly", play_text(TE(sweatbox_refused_command), "fly"));
    NO(id, "", play_text(TE(sweatbox_refused_command), ""));
    sbx_sim_free(s);
}

/* ---- a whole flight ------------------------------------------------------------ */

static void test_flight(void)
{
    sbx_sim *s = play_start(3);
    uint32_t id, jet;
    double dist;
    int i;
    rwview rv;
    const ac *c;
    T_CASE("taxi, closed traffic, touch and go, full stop, to a stand");
    id = play_add(s, "v s p @GA1 C172");
    T_EQ_INT(play_at(s, id)->st, SBX_ST_PARKED);
    T_EQ_STR(play_at(s, id)->on, "GA1");
    OK(id, "taxi g1 m f b b7 28l cross 16");
    UNTIL(id, SBX_ST_HOLD_SHORT, 600);
    T_EQ_STR(play_at(s, id)->hold_short, "28L");
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_holding_short), "28L")));
    c = sim_get(s, id);
    T_EQ_INT(rw_find(&s->f->g, "28L", &rv), 0);
    dist = fabs(rw_w(&rv, c->p)) - c->t->length_ft / 2.0;
    T_ASSERT(dist > 60.0 && dist < 400.0); /* the nose, from the middle of the runway */
    NO(id, "res", TE(sweatbox_refused_at_departure_runway));
    NO(id, "cross 28L", TE(sweatbox_refused_at_departure_runway));
    OK(id, "pos");
    UNTIL(id, SBX_ST_POSITION, 30);
    play_run(s, 40);
    c = sim_get(s, id);
    T_ASSERT(c->way == NULL && fabs(rw_w(&rv, c->p)) < 3.0 && fabs(sbx_angle(c->pub.hdg, rv.course)) < 1.0);
    OK(id, "ctomlt");
    UNTIL(id, SBX_ST_TAKEOFF, 5);
    UNTIL(id, SBX_ST_UPWIND, 60);
    T_EQ_INT(play_at(s, id)->traffic, -1);
    OK(id, "tg");
    UNTIL(id, SBX_ST_CROSSWIND, 200);
    UNTIL(id, SBX_ST_DOWNWIND, 200);
    play_run(s, 90);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_midfield), "28L")));
    T_ASSERT(fabs(play_at(s, id)->alt_ft - 1200.0) < 20.0);
    UNTIL(id, SBX_ST_BASE, 300);
    UNTIL(id, SBX_ST_FINAL, 200);
    UNTIL(id, SBX_ST_LANDING, 300);
    c = sim_get(s, id);
    T_ASSERT(rw_u(&rv, c->p) - rv.thr > 0.0 && rw_u(&rv, c->p) - rv.thr < 1500.0); /* the touchdown zone */
    UNTIL(id, SBX_ST_UPWIND, 60);
    OK(id, "fs");
    UNTIL(id, SBX_ST_LANDING, 900);
    UNTIL(id, SBX_ST_CLEAR, 200);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_clear_on), "28L", "B4")));
    c = sim_get(s, id);
    T_ASSERT(fabs(rw_w(&rv, c->p)) - c->t->length_ft / 2.0 > 60.0);
    OK(id, "taxi b4 b f m g1 @GA2");
    UNTIL(id, SBX_ST_HOLD_SHORT, 400);
    T_EQ_STR(play_at(s, id)->hold_short, "34");
    OK(id, "cross 34");
    OK(0, "autodel on");
    for (i = 0; i < 2000 && sbx_sim_get(s, id) != NULL; i++)
        play_step(s);
    T_ASSERT(sbx_sim_get(s, id) == NULL); /* deleted at the stand */
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_notice_deleted_parked), "GA2")));
    {
        sbx_sim_state st;
        sbx_sim_get_state(s, &st);
        T_EQ_INT(st.arrivals, 2);
        T_EQ_INT(st.departures, 2);
    }

    T_CASE("an arrival and a departure on a heading");
    jet = play_add(s, "i m j 28R 12 C56X");
    T_EQ_INT(play_at(s, jet)->st, SBX_ST_FINAL);
    UNTIL(jet, SBX_ST_LANDING, 500);
    UNTIL(jet, SBX_ST_CLEAR, 200);
    NO(jet, "taxi q 10l", play_text(TE(sweatbox_route_no_taxiway), "Q"));
    OK(jet, "taxi n4 n n1 10l cross 16");
    OK(jet, "cto 250");
    UNTIL(jet, SBX_ST_DEPARTING, 900);
    play_run(s, 200);
    T_ASSERT(fabs(play_at(s, jet)->alt_ft - 4000.0) < 30.0);
    T_ASSERT(fabs(sbx_angle(play_at(s, jet)->hdg, to_true(s, 250.0))) < 1.0);
    sbx_sim_free(s);
}

/* ---- saved, loaded, back in time ------------------------------------------------ */

/* Generated aircraft: types of today, with the airlines that fly them. */
static void test_types(void)
{
    static const char *const old[] = {"B732", "DC93", "B722", "MD82", "B712", "DC10", "B742", "L101"};
    const char *types, *line;
    sbx_sim *s;
    sbx_apt a;
    size_t i, k, n = 0, narrow = 0;
    T_CASE("the airlines' types are in the table");
    for (i = 0; (line = fleet_at(i, &types)) != NULL; i++) {
        slice rest = slice_cstr(types), w;
        T_EQ_INT(strlen(line), 3);
        for (k = 0; k < i; k++) {
            const char *none;
            T_ASSERT(strcmp(fleet_at(k, &none), line) != 0);
        }
        while (rest.n > 0) {
            char one[16], *colon;
            const sbx_type *t;
            for (k = 0; k < rest.n && rest.p[k] != ' '; k++) {}
            w = slice_make(rest.p, k);
            rest = slice_make(rest.p + k + (k < rest.n), rest.n - k - (k < rest.n));
            snprintf(one, sizeof one, "%.*s", (int)w.n, w.p);
            colon = strchr(one, ':');
            T_ASSERT(colon != NULL);
            if (colon != NULL)
                *colon = '\0';
            t = sbx_type_find(one);
            if (t == NULL || strcmp(t->icao, one) != 0 || sbx_type_share(line, t) == 0)
                t_fail(__FILE__, __LINE__, "%s of %s", one, line);
        }
    }
    T_CASE("what is generated flies today, for an airline that has it");
    s = play_start(9);
    for (i = 0; i < 40; i++) {
        sbx_sim_delete_all(s);
        OK(0, i % 2u == 0 ? "arrivals 28R 12 jjjt" : "departures 8 jjtp");
        for (k = 0; k < sbx_sim_count(s); k++) {
            const sbx_ac *c = sbx_sim_at(s, k);
            const sbx_type *t = sbx_type_find(c->type);
            char al[4];
            size_t j;
            T_ASSERT(t != NULL && strcmp(t->icao, c->type) == 0); /* no "/L" in Europe */
            if (t == NULL)
                continue;
            for (j = 0; j < sizeof old / sizeof old[0]; j++)
                T_ASSERT(strcmp(old[j], t->icao) != 0);
            snprintf(al, sizeof al, "%.3s", c->callsign);
            n++;
            narrow += strcmp(t->icao, "A320") == 0 || strcmp(t->icao, "B738") == 0;
            if (t->engine == 'J' || t->engine == 'T')
                T_ASSERT(sbx_type_share(al, t) > 0 && !type_private(t));
        }
    }
    T_ASSERT(n > 200 && narrow > n / 8u);
    sbx_sim_delete_all(s);
    T_EQ_STR(play_at(s, play_add(s, "i l j 28R 8 b732"))->type, "B732"); /* as it was named */
    T_EQ_STR(play_at(s, play_add(s, "i h j 28R 20 H/B742/A"))->type, "H/B742/A");
    k = 0;
    for (i = 0; i < 20; i++) /* who flies that type? */
        k += strncmp(play_at(s, play_add(s, "i l j -90 30 9000 b38m"))->callsign, "RYR", 3) != 0;
    T_EQ_INT(k, 0);
    T_EQ_INT(strcspn(play_at(s, play_add(s, "i s j -90 40 9000"))->callsign, "0123456789"), 5); /* no airline has those: a registration */
    OK(0, "setairline ein");
    T_ASSERT(strncmp(play_at(s, play_add(s, "i h j -90 50 9000"))->type, "A33", 3) == 0);
    sbx_sim_free(s);

    T_CASE("the equipment after the type is American");
    play_airport(EIDW, &a);
    snprintf(a.icao, sizeof a.icao, "KDUB");
    s = play_start_on(&a, 4);
    sbx_apt_free(&a);
    for (i = 0; i < 10; i++) {
        const char *type = play_at(s, play_add(s, "i h j -90 50 9000"))->type;
        T_ASSERT(strncmp(type, "H/", 2) == 0 && strlen(type) == 8 && type[6] == '/');
    }
    sbx_sim_free(s);
}

static int nobody_free(void *ud, const char *callsign)
{
    (void)ud;
    return strcmp(callsign, "TAKEN") != 0;
}

static void saved(const sbx_sim *s, buf *b)
{
    buf_init(b, 1u << 24);
    T_EQ_INT(sbx_sim_save(s, b), 0);
}

static int same_text(const buf *a, const buf *b)
{
    return slice_eq(buf_slice(a), buf_slice(b));
}

/* A session with something of everything in it. */
static sbx_sim *busy(void)
{
    sbx_sim *s = play_start(11);
    sbx_air air;
    sbx_acdef d;
    sbx_issues is;
    char err[200];
    uint32_t a, b;
    a = play_add(s, "v s p @GA1 C172");
    b = play_add(s, "i l j 28R 9");
    play_add(s, "i m t -200 12 4000");
    OK(a, "taxi g1 m f b b7 28l cross 16 hs b4");
    OK(a, "in 200 cross b4");
    OK(b, "in 30 el");
    OK(0, "seed 99");
    sbx_air_init(&air);
    sbx_issues_init(&is);
    sbx_acdef_init(&d);
    copy_str(d.callsign, sizeof d.callsign, "EIWAIT");
    copy_str(d.remarks, sizeof d.remarks, "100% \"late\" =x");
    T_EQ_INT(sbx_place_final(&d, sbx_sim_airport(s), "16", 5.0, TEXT_ENGLISH, err, sizeof err), 0);
    d.delay_s = 400;
    sbx_acdef_add_cmd(&d, "tg");
    T_EQ_INT(sbx_air_insert(&air, 0, &d), 0);
    sbx_acdef_free(&d);
    sbx_acdef_init(&d); /* nobody said how high this one is */
    copy_str(d.callsign, sizeof d.callsign, "EIOPEN");
    d.pos = sbx_sim_airport(s)->s[0].pt[0];
    d.delay_s = 86000;
    sbx_acdef_leave_open(&d, SBX_AC_UNSAID_ALT | SBX_AC_UNSAID_SPEED);
    T_EQ_INT(sbx_air_insert(&air, 1, &d), 0);
    T_EQ_INT(sbx_sim_add_scenario(s, &air, &is), 2);
    T_EQ_INT(is.n, 0);
    sbx_issues_free(&is);
    sbx_air_free(&air);
    sbx_sim_set_paused(s, 0);
    return s;
}

/* An airport without its file is written anew, and its surfaces have other numbers then: every runway that an aircraft keeps
 * the number of has to be the same one afterwards. */
static void test_save_renumbers(void)
{
    sbx_apt a;
    sbx_sim *s, *t;
    sbx_sim_config cfg;
    uint32_t down, up;
    const ac *c, *d;
    const net *g, *h;
    buf x;
    char err[200] = "";
    size_t i;
    T_CASE("saved with other numbers of the runways");
    play_airport(EIDW, &a);
    for (i = 0; i < a.ns / 2u; i++) { /* the last first */
        sbx_surface q = a.s[i];
        a.s[i] = a.s[a.ns - 1u - i];
        a.s[a.ns - 1u - i] = q;
    }
    s = play_start_on(&a, 5);
    sbx_apt_free(&a);
    up = play_add(s, "v s p 16 1 C172");
    OK(up, "tg");
    UNTIL(up, SBX_ST_DEPARTING, 600);
    down = play_add(s, "v s p 10r 5 C172");
    OK(down, "cl 10r");
    OK(down, "lahso 34");
    play_run(s, 1);
    T_EQ_INT(play_at(s, down)->cleared_land, 1);
    memset(&cfg, 0, sizeof cfg);
    t = sbx_sim_new(&cfg);
    saved(s, &x);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&x), err, sizeof err), 0);
    T_ASSERT(t->st.n == 2u);
    g = &s->f->g;
    h = &t->f->g;
    c = sim_get(s, up);
    d = sim_get(t, up);
    T_ASSERT(d != NULL && c->from_rw > 0 && d->from_rw > 0 && c->from_rw != d->from_rw);
    if (d != NULL && d->from_rw > 0)
        T_EQ_STR(rw_name(h, (d->from_rw - 1) / 2, (d->from_rw - 1) % 2), rw_name(g, (c->from_rw - 1) / 2, (c->from_rw - 1) % 2));
    T_EQ_INT(sbx_sim_command(t, up, "fh rh", NULL, NULL), 0); /* as it was when it took off */
    OK(up, "fh rh");
    T_ASSERT(d != NULL && fabs(sbx_angle(c->want, d->want)) < 0.1);
    c = sim_get(s, down);
    d = sim_get(t, down);
    T_ASSERT(d != NULL && c->land_rw > 0 && d->land_rw > 0);
    if (d != NULL) {
        T_EQ_INT(d->pub.cleared_land, 1);
        T_EQ_STR(d->pub.status, c->pub.status);
        T_EQ_STR(d->pub.runway, c->pub.runway);
        T_EQ_STR(rw_name(h, d->lahso, 0), rw_name(g, c->lahso, 0));
    }
    buf_free(&x);
    sbx_sim_free(t);
    sbx_sim_free(s);
}

static void test_save(void)
{
    sbx_sim *s = busy(), *t;
    sbx_sim_config cfg;
    sbx_sim_state st;
    sbx_air air;
    buf x, y, z;
    char err[200], *p;
    size_t i, n;
    int next, k;
    T_CASE("saved and loaded, it goes on as it was");
    memset(&cfg, 0, sizeof cfg);
    cfg.callsign_free = nobody_free;
    t = sbx_sim_new(&cfg);
    for (k = 0; k < 8; k++) { /* at the hold, on final, waiting, on the way to the stand... */
        play_run(s, 70);
        saved(s, &x);
        if (sbx_sim_load(t, buf_slice(&x), err, sizeof err) != 0) {
            t_fail(__FILE__, __LINE__, "%s", err);
            break;
        }
        sbx_sim_get_state(t, &st);
        T_ASSERT(st.paused);
        T_EQ_INT(sbx_sim_count(t), sbx_sim_count(s));
        T_EQ_INT(sbx_sim_waiting(t, &next), sbx_sim_waiting(s, NULL));
        T_EQ_STR(sbx_sim_airport(t)->icao, "EIDW");
        T_EQ_INT(sbx_apt_equal(sbx_sim_airport(t), sbx_sim_airport(s)), 1);
        T_EQ_INT(sbx_sim_to_scenario(t, &air), 0);
        T_EQ_INT(sbx_acdef_unsaid(&air.e[air.n - 1u].ac, SBX_AC_UNSAID), SBX_AC_UNSAID_ALT | SBX_AC_UNSAID_SPEED);
        T_EQ_INT(air.e[air.n - 1u].ac.alt_ft, sbx_sim_airport(s)->field_ft);
        sbx_air_free(&air);
        T_EQ_INT(sbx_sim_rewind(t, 10), -1); /* it has no past */
        if (k == 0) { /* a fresh simulation keeps the ids, a used one gives new ones */
            T_EQ_INT(sbx_sim_at(t, 0)->id, sbx_sim_at(s, 0)->id);
            saved(t, &y);
            T_ASSERT(same_text(&x, &y));
            buf_free(&y);
        } else
            T_ASSERT(sbx_sim_at(t, 0)->id > sbx_sim_at(s, 0)->id);
        T_EQ_STR(sbx_sim_at(t, 0)->status, sbx_sim_at(s, 0)->status);
        sbx_sim_set_paused(t, 0);
        for (i = 0; i < 200; i++) {
            play_step(s);
            sbx_sim_step(t);
            for (n = 0; n < sbx_sim_count(s) && n < sbx_sim_count(t); n++) {
                const sbx_ac *a = sbx_sim_at(s, n), *b = sbx_sim_at(t, n);
                if (a->pos.lat != b->pos.lat || a->pos.lon != b->pos.lon || a->alt_ft != b->alt_ft || a->hdg != b->hdg ||
                    strcmp(a->status, b->status) != 0 || strcmp(a->todo, b->todo) != 0) {
                    t_fail(__FILE__, __LINE__, "%s: %s, %s is %s, %s", a->callsign, a->status, a->todo, b->status, b->todo);
                    i = 200;
                }
            }
        }
        T_EQ_INT(sbx_sim_count(t), sbx_sim_count(s));
        buf_free(&x);
    }

    T_CASE("what is not a session changes nothing");
    saved(s, &x);
    saved(t, &y);
    T_EQ_INT(sbx_sim_load(t, slice_make("", 0), err, sizeof err), -1);
    T_EQ_STR(err, TE(sweatbox_load_not_session));
    T_EQ_INT(sbx_sim_load(t, slice_cstr("openfsd sweatbox session 4\n"), err, sizeof err), -1);
    T_EQ_STR(err, TE(sweatbox_load_too_new));
    T_EQ_INT(sbx_sim_load(t, slice_cstr("openfsd sweatbox session 1\n"), err, sizeof err), -1);
    T_EQ_STR(err, TE(sweatbox_load_too_old));
    T_EQ_INT(sbx_sim_load(t, slice_cstr("openfsd sweatbox session 2\nairport bytes=99999\n{}\n"), err, sizeof err), -1);
    T_EQ_STR(err, TE(sweatbox_load_no_airport));
    for (n = x.len - 2u; n > 0; n -= n > 400u ? 397u : n) /* cut off anywhere */
        if (sbx_sim_load(t, slice_make(x.p, n), err, sizeof err) == 0)
            t_fail(__FILE__, __LINE__, "%u of %u bytes are a session", (unsigned)n, (unsigned)x.len);
    buf_putc(&x, '\0');
    x.len--;
    p = strstr(x.p, " hdg=");
    T_ASSERT(p != NULL);
    memcpy(p + 5, "7ff8000000000000", 16); /* not a number */
    T_EQ_INT(sbx_sim_load(t, buf_slice(&x), err, sizeof err), -1);
    T_ASSERT(play_like(err, TE(sweatbox_load_damaged)) && strstr(err, " aircraft hdg ") != NULL);
    saved(t, &z);
    T_ASSERT(same_text(&y, &z));
    buf_free(&x);
    buf_free(&y);
    buf_free(&z);
    sbx_sim_free(t);

    T_CASE("a callsign that is somebody else's now");
    OK(sbx_sim_at(s, 0)->id, "rename TAKEN");
    n = sbx_sim_count(s);
    saved(s, &x);
    cfg.say = play_hear;
    t = sbx_sim_new(&cfg);
    play_heard[0] = '\0';
    T_EQ_INT(sbx_sim_load(t, buf_slice(&x), err, sizeof err), 0);
    T_EQ_INT(sbx_sim_count(t), n - 1u);
    T_ASSERT(sbx_sim_find(t, "TAKEN") == NULL && play_was_heard(play_text(TE(sweatbox_notice_left_out), "TAKEN")));
    buf_free(&x);
    sbx_sim_free(t);
    sbx_sim_free(s);
}

/* The airport by itself: from a file, or prepared elsewhere. */
static void test_airport(void)
{
    static const char *const files[] = {EIDW, "tests/fixtures/sweatbox/EIDW.airport.json"};
    sbx_sim_config cfg;
    sbx_sim *s, *from, *t;
    sbx_apt a;
    buf text, x;
    char err[200] = "", b[4096];
    size_t i, n, k;
    uint32_t id;
    memset(&cfg, 0, sizeof cfg);
    cfg.seed = 5;
    T_CASE("an airport prepared in another simulation");
    sbx_check_init(&play_check);
    s = sbx_sim_new(&cfg);
    from = sbx_sim_new(&cfg);
    T_EQ_INT(sbx_sim_take_airport(s, from, err, sizeof err), -1);
    T_EQ_STR(err, TE(sweatbox_refused_no_airport));
    T_EQ_INT(sbx_sim_take_airport(s, s, err, sizeof err), -1);
    T_EQ_INT(sbx_sim_set_airport_file(from, slice_cstr("hello"), err, sizeof err), -1);
    T_EQ_STR(err, TE(sweatbox_load_not_airport));
    for (i = 0; i < 4; i++) { /* again and again, into one that had one */
        FILE *f = fopen(files[i % 2u], "rb");
        buf_init(&text, SBX_FILE_MAX);
        while (f != NULL && (n = fread(b, 1, sizeof b, f)) > 0)
            buf_put(&text, b, n);
        if (f != NULL)
            fclose(f);
        T_EQ_INT(sbx_sim_set_airport_file(from, buf_slice(&text), err, sizeof err), 0);
        sbx_sim_command(from, 0, "add v s p @GA1", NULL, NULL);
        sbx_sim_command(s, 0, "spacing off", NULL, NULL);
        T_EQ_INT(sbx_sim_take_airport(s, from, err, sizeof err), 0);
        T_ASSERT(sbx_sim_airport(from) == NULL && sbx_sim_count(from) == 0);
        T_EQ_STR(sbx_sim_airport(s)->icao, "EIDW");
        T_ASSERT(!s->st.spacing);
        id = play_add(s, "v s p @GA1 C172");
        OK(id, "taxi g1 m f b b7 28l cross 16");
        play_run(s, 20);
        T_EQ_INT(sbx_sim_set_airport(from, sbx_sim_airport(s), err, sizeof err), 0);
        T_EQ_INT(sbx_sim_take_airport(s, from, err, sizeof err), -1);
        T_EQ_STR(err, TE(sweatbox_load_aircraft_there));
        T_ASSERT(sbx_sim_airport(from) != NULL && sbx_sim_airport(s) != NULL);
        saved(s, &x); /* with the file's own bytes */
        {
            slice rest = buf_slice(&x), line;
            T_ASSERT(slice_next_line(&rest, &line) && slice_next_line(&rest, &line) && slice_has_prefix(line, "airport bytes="));
            T_ASSERT(rest.n > text.len && text.len > 0 && memcmp(rest.p, text.p, text.len) == 0);
        }
        buf_free(&x);
        buf_free(&text);
        play_run(s, 20);
        sbx_sim_delete_all(s);
    }
    sbx_sim_free(from);
    sbx_sim_free(s);

    T_CASE("saved without the airport's file");
    play_airport(EIDW, &a);
    for (i = 0; i < a.ns; i++) /* more digits than a file has */
        for (k = 0; k < a.s[i].npt; k++) {
            a.s[i].pt[k].lat += 3e-8 * (double)((i * 7u + k) % 3u);
            a.s[i].pt[k].lon -= 3e-8 * (double)((i + k * 5u) % 3u);
        }
    sbx_apt_move(&a, 0, a.ns - 1u);
    s = play_start_on(&a, 3);
    sbx_apt_free(&a);
    id = play_add(s, "v s p @GA1 C172");
    OK(id, "taxi g1 m f b b7 28l cross 16");
    id = play_add(s, "i l j 28R 3");
    t = sbx_sim_new(&cfg);
    for (i = 0; i < 6; i++) {
        play_run(s, 40);
        saved(s, &x);
        T_EQ_INT(sbx_sim_load(t, buf_slice(&x), err, sizeof err), 0);
        buf_free(&x);
        sbx_sim_set_paused(t, 0);
        for (k = 0; k < 100; k++) {
            play_step(s);
            sbx_sim_step(t);
        }
        T_EQ_INT(sbx_sim_count(t), 2);
        for (k = 0; k < 2 && k < sbx_sim_count(t); k++) {
            T_ASSERT(sbx_dist_ft(sbx_sim_at(s, k)->pos, sbx_sim_at(t, k)->pos) < 0.5);
            T_EQ_STR(sbx_sim_at(t, k)->status, sbx_sim_at(s, k)->status);
            T_EQ_STR(sbx_sim_at(t, k)->todo, sbx_sim_at(s, k)->todo);
            T_EQ_STR(sbx_sim_at(t, k)->on, sbx_sim_at(s, k)->on);
        }
    }
    sbx_sim_free(t);
    sbx_sim_free(s);
}

/* What openfsd's own airport format has beyond TWRTrainer's: hold lines that
 * are drawn, parts of a taxiway, stands that say where the nose points. */
static void test_drawn(void)
{
    sbx_apt a;
    sbx_sim *s;
    uint32_t id;
    const ac *c;
    rwview rv;
    xy nose, line;
    int i;
    buf text;
    FILE *f = fopen("tests/fixtures/sweatbox/EIDW.airport.json", "rb");
    char b[4096];
    size_t n;
    buf_init(&text, SBX_FILE_MAX);
    while (f != NULL && (n = fread(b, 1, sizeof b, f)) > 0)
        buf_put(&text, b, n);
    if (f != NULL)
        fclose(f);
    T_CASE("holds at the line that is drawn");
    T_EQ_INT(sbx_airport_read(buf_slice(&text), &a, NULL, NULL), 0);
    buf_free(&text);
    s = play_start_on(&a, 6);
    id = play_add(s, "v s p @GA1 C172");
    OK(id, "taxi g1 m f b b7 28l cross 16");
    UNTIL(id, SBX_ST_HOLD_SHORT, 700);
    c = sim_get(s, id);
    T_EQ_INT(rw_find(&s->f->g, "28L", &rv), 0);
    nose = xy_go(c->p, c->pub.hdg, c->t->length_ft / 2.0);
    i = sbx_apt_find(&a, SBX_HOLD, "HB7", NULL);
    line = s->f->g.p[s->f->g.first[i]];
    T_ASSERT(fabs(rw_w(&rv, line)) > 250.0); /* further away than without a line */
    if (!(fabs(rw_w(&rv, nose)) > fabs(rw_w(&rv, line)) - 1.0 && fabs(rw_w(&rv, nose)) < fabs(rw_w(&rv, line)) + 40.0))
        t_fail(__FILE__, __LINE__, "the nose is %.0f ft from the runway's middle, the line %.0f", rw_w(&rv, nose), rw_w(&rv, line));
    OK(id, "ctomlt");
    OK(id, "fs");
    UNTIL(id, SBX_ST_CLEAR, 1500);

    T_CASE("over both parts of a taxiway, onto a stand");
    T_ASSERT(sbx_apt_next_part(&a, sbx_apt_find(&a, SBX_TAXIWAY, "F", NULL)) >= 0);
    OK(0, "autodel off");
    sbx_sim_delete_all(s);
    sbx_check_init(&play_check);
    for (i = 0; i < 3; i++) {
        static const struct {
            const char *add, *stand, *path;
            double hdg;
        } to[] = {{"v s p 28L 4 C172", "101", "taxi b4 b f @101", 176.0},
                  {"v s p 28L 4 C172", "204", "taxi b4 b f m @204 cross 16", 355.0},
                  {"v s p 28R 4 C172", "102", "taxi n f @102 cross 16", 176.0}}; /* F's second part comes from N */
        int k;
        id = play_add(s, to[i].add);
        UNTIL(id, SBX_ST_CLEAR, 500);
        OK(id, to[i].path);
        UNTIL(id, SBX_ST_PARKED, 900);
        c = sim_get(s, id);
        k = sbx_apt_find(&a, SBX_PARKING, to[i].stand, NULL);
        T_EQ_INT(c->at_park, k);
        T_ASSERT(sbx_xy_dist(c->p, s->f->g.p[s->f->g.first[k]]) < 5.0);
        if (!(fabs(sbx_angle(c->pub.hdg, to[i].hdg)) < 1.0))
            t_fail(__FILE__, __LINE__, "%s: heading %.1f, want %.0f", to[i].stand, c->pub.hdg, to[i].hdg);
    }
    sbx_sim_free(s);
    sbx_apt_free(&a);
}

static void test_same(void)
{
    sbx_sim *s, *t;
    buf x, y;
    T_CASE("the same commands, the same flight");
    s = busy();
    t = busy();
    play_run(s, 0);
    OK(0, "arrivals 28R 6 jjtp");
    sbx_sim_command(t, 0, "arrivals 28R 6 jjtp", NULL, NULL);
    sbx_check_init(&play_check);
    play_run(s, 900);
    while (t->st.ms < s->st.ms)
        sbx_sim_step(t);
    saved(s, &x);
    saved(t, &y);
    T_ASSERT(same_text(&x, &y));
    buf_free(&x);
    buf_free(&y);
    sbx_sim_free(s);
    sbx_sim_free(t);
}

#if defined(__SANITIZE_ADDRESS__)
#define SLOW 10.0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define SLOW 10.0
#endif
#endif
#ifndef SLOW
#define SLOW 1.0
#endif

/* The server steps every session in its loop: that has to stay cheap. */
#define GROUPS 15u
static void test_cost(void)
{
    sbx_sim *s = play_start(8);
    char line[64];
    unsigned i;
    double ms[GROUPS];
    T_CASE("a step of 200 aircraft takes less than a millisecond");
    OK(0, "arrivals 28R 40 3 jt");
    OK(0, "arrivals 28L 40 3 jt");
    OK(0, "departures 16");
    for (i = 0; sbx_sim_count(s) < 200; i++) {
        snprintf(line, sizeof line, "v s p -%u %u %u C172", i * 37u % 360u, 3u + i % 20u, 1500u + i % 9u * 500u);
        play_add(s, line);
        if (i % 2u)
            OK(sbx_sim_at(s, sbx_sim_count(s) - 1u)->id, i % 4u == 1 ? "eld 28L" : "erd 10R");
    }
    for (i = 0; i < sbx_sim_count(s); i++)
        if (sbx_sim_at(s, i)->on_ground)
            sbx_sim_command(s, sbx_sim_at(s, i)->id, "taxi f b b7 28l", NULL, NULL);
    /* the middle one of several measurements: on Windows clock() goes on while other programs have the processor */
    for (i = 0; i < GROUPS; i++) {
        const clock_t t = clock();
        double one;
        unsigned k;
        for (k = 0; k < 100; k++)
            sbx_sim_step(s);
        one = (double)(clock() - t) * 1000.0 / CLOCKS_PER_SEC / 100.0;
        for (k = i; k > 0 && ms[k - 1u] > one; k--)
            ms[k] = ms[k - 1u];
        ms[k] = one;
    }
    if (ms[GROUPS / 2u] > SLOW)
        t_fail(__FILE__, __LINE__, "%.3f ms, from %.3f to %.3f", ms[GROUPS / 2u], ms[0], ms[GROUPS - 1u]);
    T_ASSERT(sbx_sim_count(s) > 150);
    sbx_sim_free(s);
}

static void test_back(void)
{
    sbx_sim *s = busy();
    buf x, y;
    uint32_t id;
    char err[200];
    int went;
    T_CASE("back to the beginning, however near that is");
    play_run(s, 3.4);
    saved(s, &x);
    T_EQ_INT(sbx_sim_load(s, buf_slice(&x), err, sizeof err), 0);
    buf_free(&x);
    NO(0, "back 20", TE(sweatbox_refused_nothing_before));
    sbx_sim_set_paused(s, 0);
    sbx_check_init(&play_check);
    play_run(s, 4);
    OK(0, "back 30");
    T_EQ_INT(s->st.ms, 3400);
    sbx_sim_free(s);
    s = busy();
    id = sbx_sim_at(s, 0)->id;
    T_CASE("back in time, and the same again");
    NO(0, "back 20", "");
    play_run(s, 100);
    OK(id, "hold");
    play_run(s, 25);
    went = sbx_sim_rewind(s, 20);
    T_ASSERT(went >= 15 && went <= 25);
    T_EQ_INT(play_at(s, id)->jumps, 1);
    T_ASSERT(s->st.paused);
    sbx_sim_set_paused(s, 0);
    OK(id, "res");
    play_run(s, 200);
    saved(s, &x);
    went = sbx_sim_rewind(s, 185);
    T_ASSERT(went >= 180 && went <= 190);
    sbx_sim_set_paused(s, 0);
    play_run(s, went);
    saved(s, &y);
    /* only that it was put somewhere is another: jumps */
    {
        char *a = x.p, *b = y.p;
        size_t i = 0, j = 0;
        unsigned other = 0;
        while (i < x.len && j < y.len) {
            size_t e = i, f = j;
            while (e < x.len && x.p[e] != ' ' && x.p[e] != '\n')
                e++;
            while (f < y.len && y.p[f] != ' ' && y.p[f] != '\n')
                f++;
            if (strncmp(b + j, "jumps=", 6) == 0) {
                if (strncmp(a + i, "jumps=", 6) != 0) {
                    j = f + 1u; /* it was 0 */
                    continue;
                }
            } else if (e - i != f - j || memcmp(a + i, b + j, e - i) != 0) {
                if (other++ == 0)
                    t_fail(__FILE__, __LINE__, "%.*s is %.*s", (int)(e - i), a + i, (int)(f - j), b + j);
            }
            i = e + 1u;
            j = f + 1u;
        }
        T_EQ_INT(other, 0);
    }
    buf_free(&x);
    buf_free(&y);
    sbx_sim_free(s);
}

/* Told a speed that nobody lands with, in every part of a circuit: it slows down for base and final, or goes around. */
static void test_fast_circuits(void)
{
    static const char *const TYPE[] = {"JS32", "BE58", "PC12", "C56X", "A320", "C172"}, *const RUNWAY[] = {"34", "16", "28r"};
    static const sbx_status WHEN[] = {SBX_ST_UPWIND, SBX_ST_CROSSWIND, SBX_ST_DOWNWIND, SBX_ST_BASE};
    unsigned i, landed = 0;
    T_CASE("a speed told in the circuit");
    for (i = 0; i < 6u * 3u * 4u * 2u; i++) {
        const char *type = TYPE[i % 6u];
        double most = sbx_type_find(type)->final_kt * 1.2 + 5.0;
        sbx_sim *s = play_start(3);
        char z[80];
        const sbx_ac *c;
        uint32_t id;
        int k, touched = 0;
        snprintf(z, sizeof z, "v l t %s 4 %s", RUNWAY[i / 6u % 3u], type);
        id = play_add(s, z);
        OK(id, i / 72u != 0 ? "mlt" : "mrt");
        OK(id, "ga");
        for (k = 0; k < 5 * 1500 && !touched; k++) {
            sbx_status st = play_at(s, id)->st;
            double kt = play_at(s, id)->gs_kt, bank = play_at(s, id)->bank;
            if (st == WHEN[i / 18u % 4u] && k > 0) {
                snprintf(z, sizeof z, "spd %u", 200u + 40u * (i % 4u));
                (void)play_cmd(s, id, z); /* more than it can fly: the most it can */
                k = -5 * 3000;            /* once */
            }
            play_step(s);
            c = play_at(s, id);
            if (c->on_ground && st == SBX_ST_FINAL) {
                touched = 1;
                t_checks++;
                if (kt > most || bank > 6.0 || bank < -6.0)
                    t_fail(__FILE__, __LINE__, "%s on %s, %s when at %u: touches down with %.0f kt and a bank of %.0f", type, RUNWAY[i / 6u % 3u], z,
                           (unsigned)WHEN[i / 18u % 4u], kt, bank);
            }
        }
        landed += (unsigned)touched;
        sbx_sim_free(s);
    }
    T_ASSERT(landed > 120u);
}

/* Who has parked stays, unless the session was told otherwise; and a saved one goes on as it was. */
static void test_parked_stay(void)
{
    sbx_sim *s = play_start(43), *o = play_start(44);
    sbx_sim_state st;
    uint32_t id, other;
    char err[200];
    size_t i, k, n;
    buf b;
    T_CASE("an arrival stays where it has parked, and nobody else is put there");
    sbx_sim_get_state(s, &st);
    T_EQ_INT(st.delete_parked, 0);
    id = play_add(s, "v s p 28L 4 C172");
    UNTIL(id, SBX_ST_CLEAR, 600);
    OK(id, "taxi b4 b f m g1 @GA2 cross 16");
    UNTIL(id, SBX_ST_PARKED, 900);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_parked), "GA2")));
    play_run(s, 60);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_PARKED);
    NO(0, "add v s p @GA2 C172", play_text(TE(sweatbox_refused_stand_taken), "GA2", play_at(s, id)->callsign));
    for (k = 0; k < 40 && sbx_sim_command(s, 0, "departures 5 jp", NULL, NULL) == 0; k++) /* until all stands are full */
        play_run(s, 5);
    n = sbx_sim_count(s);
    T_ASSERT(n > 2);
    for (i = 0; i < n; i++)
        for (k = 0; k < i; k++)
            T_ASSERT(sbx_dist_ft(sbx_sim_at(s, i)->pos, sbx_sim_at(s, k)->pos) > 20.0);

    T_CASE("a session keeps its own setting when it is saved, whatever the other one had");
    for (i = 0; i < 2; i++) {
        OK(0, i == 0 ? "autodel on" : "autodel off");
        T_EQ_INT(sbx_sim_command(o, 0, i == 0 ? "autodel off" : "autodel on", NULL, NULL), 0);
        buf_init(&b, 8u << 20);
        T_EQ_INT(sbx_sim_save(s, &b), 0);
        T_EQ_INT(sbx_sim_load(o, buf_slice(&b), err, sizeof err), 0);
        sbx_sim_get_state(o, &st);
        T_EQ_INT(st.delete_parked, i == 0);
        buf_free(&b);
    }
    sbx_sim_free(o);

    T_CASE("one that is on its way to its stand when that is switched on goes, who stands there stays");
    other = play_add(s, "v s p 28L 4 C172");
    UNTIL(other, SBX_ST_CLEAR, 900);
    sbx_sim_delete(s, id);
    id = sbx_sim_at(s, 0)->id;
    OK(other, "taxi b4 b f m g1 @GA2 cross 16");
    OK(0, "autodel on");
    for (i = 0; i < 6000 && sbx_sim_get(s, other) != NULL; i++)
        play_step(s);
    T_ASSERT(sbx_sim_get(s, other) == NULL && sbx_sim_get(s, id) != NULL);
    sbx_sim_free(s);
}

void suite_sbx_sim(void)
{
    test_table();
    test_flight();
    test_types();
    test_save();
    test_save_renumbers();
    test_airport();
    test_drawn();
    test_same();
    test_cost();
    test_back();
    test_fast_circuits();
    test_parked_stay();
}
