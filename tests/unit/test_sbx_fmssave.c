/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Aircraft that fly by a plan (sweatbox/fms.h) in a saved session and in the past
 * of one: at any moment, exactly, and whatever a file says. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "fms_fly.h"
#include "suites.h"

static sbx_pt off(const sbx_sim *s, const char *fix, double brg, double nm) { return sbx_offset(fly_pt(s, fix).pos, brg, nm); }

static ac *lined_up(sbx_sim *s, const char *type, const char *rw)
{
    ac *c = fly_ac(s, type, off(s, "XDB", 0, 1), 5000, 0, 0);
    rwview v;
    T_EQ_INT(rw_find(&s->f->g, rw, &v), 0);
    c->pub.on_ground = 1;
    ac_place(s, c, sbx_from_xy(&s->f->g.pl, rw_at(&v, v.thr + 50.0, 0.0)), sim_field(s), v.course, 0);
    c->surf = c->rw_surf = v.surf;
    c->rw_end = v.end;
    c->pub.st = SBX_ST_POSITION;
    c->hold_alt = 0;
    ac_refresh(s, c);
    return c;
}

#define DOES(call)                                                                                 \
    do {                                                                                           \
        fms_answer a;                                                                              \
        memset(&a, 0, sizeof a);                                                                   \
        t_checks++;                                                                                \
        if ((call) != 0)                                                                           \
            t_fail(__FILE__, __LINE__, "%s: %s", #call, a.err);                                    \
    } while (0)

/* Aircraft in every part of flying by a plan at once. */
static sbx_sim *sky(void)
{
    sbx_sim *s = fly_world();
    fms_holding h;
    uint32_t id;
    size_t i;
    ac *c;
    memset(&h, 0, sizeof h);
    c = lined_up(s, "A320", "28L");
    id = c->pub.id;
    DOES(fms_route(s, c, "LUMI1A.LUMIX UX14 BANOR", "XXDB", NULL, &a));
    OK(id, "cto");
    c = fly_ac(s, "B744", off(s, "LUMIX", 280, 25), 19000, 100, 300);
    DOES(fms_route(s, c, "LUMIX.LUMI2R/28L XXDB", NULL, NULL, &a));
    DOES(fms_approach(s, c, "ils28l", NULL, 1, &a));
    DOES(fms_via(s, c, 0, -1, &a));
    c = fly_ac(s, "DH8D", off(s, "LODNI", 300, 12), 7000, 120, 210);
    DOES(fms_approach(s, c, "H16", "LODNI", 1, &a));
    c = fly_ac(s, "C172", off(s, "XB", 100, 8), 3000, 275, 110);
    DOES(fms_approach(s, c, "ndb28l", "XB", 1, &a));
    c = fly_ac(s, "A320", off(s, "KUGAN", 200, 12), 9000, 20, 250);
    h.inbound = 60;
    h.turn = -1;
    h.minutes = 1.5;
    DOES(fms_hold(s, c, "KUGAN", &h, &a));
    DOES(fms_hold_until(s, c, 1200000, &a));
    c = fly_ac(s, "A320", off(s, "FF28L", 105, 12), 2500, 305, 210);
    DOES(fms_approach(s, c, "ils28l", "vectors", 1, &a));
    DOES(fms_sidestep(s, c, "28R", &a));
    c = fly_ac(s, "B744", off(s, "XDB", 60, 18), 6000, 200, 230);
    DOES(fms_arc(s, c, "XDB", 12, 1, 200, &a));
    DOES(fms_then(s, c, NULL, "CAV KUGAN", &a));
    c = fly_ac(s, "DH8D", off(s, "BANOR", 90, 40), 16000, 270, 260);
    DOES(fms_route(s, c, "BANOR UX14 CAV X7 XDB", NULL, NULL, &a));
    DOES(fms_cross(s, c, "CAV", 10, SBX_ALT_AT, 9000, SBX_SPD_MOST, 230, &a));
    DOES(fms_offset(s, c, -4, &a));
    DOES(fms_speed(s, c, FSPD_LEAST, 250, "BANOR", 0, &a));
    c = fly_ac(s, "A320", off(s, "XDB", 180, 30), 35000, 0, 430);
    DOES(fms_direct(s, c, "XDB", 40, &a));
    DOES(fms_mach(s, c, 0.76, &a));
    for (i = 0; i < s->st.n; i++) /* as after every command */
        ac_refresh(s, &s->st.a[i]);
    sim_waits(s);
    return s;
}

static void saved(const sbx_sim *s, buf *b)
{
    buf_init(b, 1u << 24);
    T_EQ_INT(sbx_sim_save(s, b), 0);
}

static void differ(const char *what, double t, const buf *a, const buf *b)
{
    size_t i = 0, from;
    t_checks++;
    if (slice_eq(buf_slice(a), buf_slice(b)))
        return;
    while (i < a->len && i < b->len && a->p[i] == b->p[i])
        i++;
    from = i > 60u ? i - 60u : 0;
    t_fail(__FILE__, __LINE__, "%s at %.1f s: %.*s | %.*s", what, t, (int)(a->len - from < 110u ? a->len - from : 110u), a->p + from,
           (int)(b->len - from < 110u ? b->len - from : 110u), b->p + from);
}

/* Saved and opened again, a session goes on as the one that was not. */
static void on_from_a_file(void)
{
    sbx_sim *s = sky();
    int k, i;
    for (k = 0; k < 70; k++) {
        sbx_sim *t = fly_world();
        char err[200] = "";
        buf x, y;
        double at = s->st.ms / 1000.0;
        if (k == 20) { /* around, and off the plan and back */
            for (i = 0; i < (int)s->st.n; i++) {
                fms_answer a;
                memset(&a, 0, sizeof a);
                if (fms_can_miss(&s->st.a[i]))
                    fms_missed(s, &s->st.a[i], &a);
                else if (i % 3 == 0 && !s->st.a[i].pub.on_ground)
                    play_cmd(s, s->st.a[i].pub.id, "fh 200");
            }
        }
        if (k == 26)
            for (i = 0; i < (int)s->st.n; i++) {
                fms_answer a;
                memset(&a, 0, sizeof a);
                if (s->st.a[i].plan != NULL && s->st.a[i].nav == NAV_HEADING)
                    fms_rejoin(s, &s->st.a[i], NULL, &a);
            }
        saved(s, &x);
        T_EQ_INT(sbx_sim_load(t, buf_slice(&x), err, sizeof err), 0);
        T_EQ_STR(err, "");
        T_ASSERT(sbx_sim_nav(t) != NULL);
        saved(t, &y);
        differ("saved again", at, &x, &y);
        buf_free(&x);
        buf_free(&y);
        sbx_sim_set_paused(t, 0);
        for (i = 0; i < 97; i++) {
            sbx_sim_step(t);
            play_step(s);
        }
        saved(s, &x);
        saved(t, &y);
        differ("and on", at, &x, &y);
        buf_free(&x);
        buf_free(&y);
        for (i = 0; i < 40; i++)
            play_step(s);
        sbx_sim_free(t);
    }
    snaps_clear(s);
    T_EQ_INT((long long)s->past, 0);
    sbx_sim_free(s);
}

/* Without the numbers that say that it was moved: they are meant to be different. */
static void plain(buf *b)
{
    char *p = b->p, *end = p + b->len, *q = p;
    while (p < end) {
        char *e = p;
        while (e < end && *e != ' ' && *e != '\n')
            e++;
        if (!(e - p > 6 && memcmp(p, "jumps=", 6) == 0)) {
            memmove(q, p, (size_t)(e - p));
            q += e - p;
            if (e < end)
                *q++ = *e;
        }
        p = e < end ? e + 1 : e;
    }
    b->len = (size_t)(q - b->p);
}

static void back_and_again(void)
{
    enum { TIMES = 80 };
    static buf was[TIMES];
    sbx_sim *s = sky();
    int k, round;
    for (k = 0; k < TIMES; k++) {
        while (s->st.ms < (uint32_t)(k + 1) * 10000u)
            play_step(s);
        saved(s, &was[k]);
        plain(&was[k]);
    }
    for (round = 0; round < 4; round++) {
        static const int BACK[] = {30, 170, 400, 700};
        int went = sbx_sim_rewind(s, BACK[round]);
        T_ASSERT(went >= BACK[round] - 10 && went <= BACK[round] + 10);
        sbx_sim_set_paused(s, 0);
        for (;;) {
            if (s->st.ms % 10000u == 0) {
                buf now;
                k = (int)(s->st.ms / 10000u) - 1;
                saved(s, &now);
                plain(&now);
                differ("after going back", s->st.ms / 1000.0, &was[k], &now);
                buf_free(&now);
                if (k + 1 >= TIMES)
                    break;
            }
            sbx_sim_step(s);
        }
    }
    for (k = 0; k < TIMES; k++)
        buf_free(&was[k]);
    /* removed aircraft leave their plans to the past, and that ends too */
    while (s->st.n > 0)
        OK(s->st.a[0].pub.id, "del");
    sbx_sim_step(s);
    snaps_clear(s);
    T_EQ_INT((long long)s->past, 0);
    sbx_sim_free(s);
}

/* ---- files that are not as they should be -------------------------------------------------------- */

static uint32_t dice(uint32_t *seed, uint32_t n)
{
    *seed = *seed * 1664525u + 1013904223u;
    return (*seed >> 12) % n;
}

static int all_finite(const sbx_sim *s)
{
    size_t i;
    for (i = 0; i < s->st.n; i++) {
        const ac *c = &s->st.a[i];
        if (!isfinite(c->pub.pos.lat) || !isfinite(c->pub.pos.lon) || !isfinite(c->pub.alt_ft) || !isfinite(c->pub.hdg) || !isfinite(c->pub.gs_kt) ||
            c->fms.leg < 0 || c->fms.seg < 0 || c->fms.way.n > FSEG_MAX || (c->plan != NULL && c->plan->n > FMS_LEGS_MAX))
            return 0;
    }
    return 1;
}

static void damaged(void)
{
    static const char *const WILD[] = {"-1", "0", "1e300", "nan", "inf", "-1e300", "99999", "4294967295", "", "x", "7", "360", "-0.00001", "1e-300", "250", "3"};
    sbx_sim *s = sky();
    buf x;
    uint32_t seed = 5;
    int k, opened = 0, refused = 0;
    for (k = 0; k < 1500; k++)
        play_step(s);
    saved(s, &x);
    for (k = 0; k < 1500; k++) {
        sbx_sim *t;
        char err[300] = "";
        buf y;
        const char *p = x.p, *end = x.p + x.len;
        size_t lines = 0, pick, times = 1u + dice(&seed, 3);
        if (k % 500 == 499) { /* another moment */
            int i;
            for (i = 0; i < 900; i++)
                play_step(s);
            buf_free(&x);
            saved(s, &x);
            p = x.p;
            end = x.p + x.len;
        }
        t = fly_world();
        buf_init(&y, 1u << 24);
        while (p < end) { /* the lines that say how they fly by plans */
            const char *e = memchr(p, '\n', (size_t)(end - p));
            e = e != NULL ? e + 1 : end;
            lines += strncmp(p, "leg ", 4) == 0 || strncmp(p, "plan ", 5) == 0 || strncmp(p, "place ", 6) == 0 || strncmp(p, "aircraft ", 9) == 0;
            p = e;
        }
        T_ASSERT(lines > 50);
        pick = dice(&seed, (uint32_t)lines);
        for (p = x.p; p < end;) {
            const char *e = memchr(p, '\n', (size_t)(end - p));
            int ours = strncmp(p, "leg ", 4) == 0 || strncmp(p, "plan ", 5) == 0 || strncmp(p, "place ", 6) == 0 || strncmp(p, "aircraft ", 9) == 0;
            e = e != NULL ? e + 1 : end;
            if (ours && pick-- == 0) {
                uint32_t how = dice(&seed, 12), at, n = 0;
                const char *q;
                pick = lines;
                if (how == 0) { /* gone */
                    p = e;
                    continue;
                }
                if (how == 1) /* twice */
                    buf_put(&y, p, (size_t)(e - p));
                for (q = p; q < e; q++)
                    n += *q == '=' && (*p != 'a' || (q - p > 12 && memcmp(q - 3, "fms", 3) != 0));
                at = n > 0 ? dice(&seed, n) : 0;
                for (q = p; q < e;) {
                    int here = *q == '=' && (*p != 'a' || (q - p > 12 && memcmp(q - 3, "fms", 3) != 0));
                    buf_put(&y, q, 1);
                    q++;
                    if (here && at-- == 0) {
                        const char *w = WILD[dice(&seed, sizeof WILD / sizeof WILD[0])];
                        while (q < e && *q != ' ' && *q != '\n' && *q != ',')
                            q++;
                        buf_put(&y, w, strlen(w));
                    }
                }
                if (--times > 0)
                    pick = dice(&seed, 40);
            } else
                buf_put(&y, p, (size_t)(e - p));
            p = e;
        }
        T_ASSERT(!y.err);
        t_checks++;
        if (sbx_sim_load(t, buf_slice(&y), err, sizeof err) == 0) {
            int i;
            sbx_fms *o = malloc(sizeof *o);
            opened++;
            sbx_sim_set_paused(t, 0);
            for (i = 0; i < 60; i++)
                sbx_sim_step(t);
            if (!all_finite(t))
                t_fail(__FILE__, __LINE__, "file %d was opened, and an aircraft is nowhere", k);
            for (i = 0; i < (int)t->st.n; i++)
                sbx_sim_fms(t, t->st.a[i].pub.id, o);
            free(o);
        } else {
            refused++;
            if (err[0] == '\0')
                t_fail(__FILE__, __LINE__, "file %d was refused without a reason", k);
        }
        buf_free(&y);
        sbx_sim_free(t);
    }
    T_ASSERT(opened > 200 && refused > 200);
    buf_free(&x);
    sbx_sim_free(s);
}

/* Legs are written once and named by their numbers: which of these lists are one? */
static void lists_of_legs(void)
{
    static const struct {
        const char *list;
        int good;
    } V[] = {{"1", 1}, {"1-3", 1}, {"3,1,1-2", 1}, {"1-1", 1}, {"", 0}, {"0", 0}, {"0-3", 0}, {"3-1", 0}, {"4", 0}, {"1-4", 0}, {"1,", 0}, {",1", 0}, {"1,,2", 0}, {"-", 0},
             {"1-", 0}, {"-1", 0}, {"1-2-3", 0}, {"1 2", 1}, {"x", 0}, {"99999999999999999999", 0}, {"1-18446744073709551615", 0}};
    static const char *const LEG[] = {"\nplace kind=1 id=ONE lat=404ab00000000000 lon=c018000000000000", "\nleg term=1 fix=1", "\nleg term=3 fix=1", "\nleg term=3 fix=1"};
    size_t i, k;
    for (i = 0; i <= sizeof V / sizeof V[0]; i++) {
        sbx_sim *s = fly_world(), *t = fly_world();
        char err[300] = "";
        buf x, y;
        const char *cut;
        saved(s, &x);
        buf_putc(&x, '\0');
        cut = strstr(x.p, "\nend\n");
        T_ASSERT(cut != NULL);
        buf_init(&y, 1u << 24);
        buf_put(&y, x.p, (size_t)(cut - x.p));
        for (k = 0; k < sizeof LEG / sizeof LEG[0]; k++)
            buf_puts(&y, LEG[k]);
        buf_puts(&y, "\nplan legs=");
        if (i < sizeof V / sizeof V[0])
            buf_puts(&y, V[i].list);
        else /* 251 of them */
            for (k = 0; k < 251; k++)
                buf_puts(&y, k == 0 ? "1" : ",1");
        buf_puts(&y, "\nend\n");
        t_checks++;
        if ((sbx_sim_load(t, buf_slice(&y), err, sizeof err) == 0) != (i < sizeof V / sizeof V[0] && V[i].good))
            t_fail(__FILE__, __LINE__, "\"%s\": %s", i < sizeof V / sizeof V[0] ? V[i].list : "251 legs", err);
        buf_free(&x);
        buf_free(&y);
        sbx_sim_free(s);
        sbx_sim_free(t);
    }
}

/* Opened by somebody whose data is another: the plans are in the file, all of them, and are flown. */
static void other_data(void)
{
    sbx_sim *s = sky(), *t = fly_world();
    char err[200] = "";
    buf x;
    int i;
    sbx_fms *o = malloc(sizeof *o);
    play_run(s, 300);
    saved(s, &x);
    sbx_sim_set_nav(t, NULL, "");
    T_EQ_INT(sbx_sim_load(t, buf_slice(&x), err, sizeof err), 0);
    T_ASSERT(sbx_sim_nav(t) == NULL);
    T_EQ_STR(sbx_sim_nav_name(t), sbx_sim_nav_name(s));
    sbx_sim_set_paused(t, 0);
    for (i = 0; i < 3000; i++) {
        sbx_sim_step(t);
        play_step(s);
    }
    for (i = 0; i < (int)s->st.n; i++) {
        const ac *a = &s->st.a[i], *b = sim_get(t, a->pub.id);
        T_ASSERT(b != NULL && sbx_dist_nm(a->pub.pos, b->pub.pos) < 0.5);
        T_ASSERT(b == NULL || (a->plan != NULL) == (b->plan != NULL));
        if (b != NULL && b->plan != NULL)
            T_ASSERT(sbx_sim_fms(t, b->pub.id, o));
    }
    free(o);
    buf_free(&x);
    sbx_sim_free(s);
    sbx_sim_free(t);
}

void suite_sbx_fmssave(void)
{
    on_from_a_file();
    back_and_again();
    lists_of_legs();
    damaged();
    other_data();
}
