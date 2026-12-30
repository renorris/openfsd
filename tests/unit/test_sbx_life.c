/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Whole scenarios, from beginning to end: a controller who never gets tired
 * takes every aircraft from where the scenario puts it to a runway, once
 * round the pattern, down again and to a free stand. Nobody may be left
 * standing somewhere, and after every step the checks of sbx_check.h hold.
 *
 * OPENFSD_SWEATBOX_CORPUS=DIR flies every .air below DIR with its airport
 * and prints a table; SBX_LIFE=TEXT only those with TEXT in their path;
 * SBX_LIFE_TELL=CALLSIGN prints what happens to that aircraft. */
#include <dirent.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "sbx_check.h"
#include "sbx_play.h"
#include "suites.h"

#define EVERY_S 60.0      /* one more is sent off that often */
#define GIVE_UP_S 3600.0  /* without getting any further */

typedef struct {
    uint32_t id;
    char callsign[SBX_CALLSIGN_MAX + 1];
    int sent, off, landed, parked, stuck, gone;
    double since;         /* the last time it got on */
    double tried;
    sbx_status was_st;
    uint32_t was_jumps;
    xy was_p;
    char why[200];        /* the last refusal, or how it ended */
} life;

typedef struct {
    sbx_sim *s;
    life v[SBX_SIM_MAX_AIRCRAFT];
    size_t n;
    double course;        /* the direction in use */
    double now;
    unsigned passes, arounds, refused;
    const char *tell;
    /* the search */
    double *d;
    int64_t *from;
    char *done;
    sbx_check *k;
} tower;

static life *of(tower *w, uint32_t id)
{
    size_t i;
    for (i = 0; i < w->n; i++)
        if (w->v[i].id == id)
            return &w->v[i];
    return NULL;
}

static int told_of(const tower *w, const life *l)
{
    return w->tell != NULL && (strcmp(w->tell, l->callsign) == 0 || strcmp(w->tell, "all") == 0);
}

static void heard(void *ud, int kind, uint32_t id, uint32_t khz, const char *text)
{
    tower *w = ud;
    life *l = of(w, id);
    (void)kind;
    (void)khz;
    if (l == NULL)
        return;
    if (told_of(w, l))
        printf("    %7.1f %s: %s\n", w->now, l->callsign, text);
    if (play_like(text, TE(sweatbox_notice_deleted_parked)))
        l->parked = l->gone = 1;
    else if (play_like(text, TE(sweatbox_notice_deleted_far))) {
        l->gone = 1;
        if (!l->parked)
            snprintf(l->why, sizeof l->why, "%.180s", text);
    }
}

static void answered(void *ctx, const char *line)
{
    snprintf(ctx, 200, "%.190s", line);
}

static int say_to(tower *w, life *l, const char *line)
{
    char a[200] = "";
    int rc = sbx_sim_command(w->s, l->id, line, answered, a);
    if (told_of(w, l))
        printf("    %7.1f %s < %s%s%s\n", w->now, l->callsign, line, a[0] != '\0' ? " > " : "", a);
    if (rc != 0) {
        snprintf(l->why, sizeof l->why, "\"%.80s\": %.100s", line, a);
        w->refused++;
    } else {
        sbx_check_text(w->k, w->s, l->id); /* before any step */
    }
    return rc;
}

/* ---- the way there ------------------------------------------------------------- */

/* Distances from the aircraft to all points, over what is paved. */
static void spread(tower *w, const ac *c)
{
    const net *g = &w->s->f->g;
    size_t i, k;
    double near = 1e18;
    size_t at = 0;
    for (i = 0; i < g->np; i++) {
        w->d[i] = 1e18;
        w->from[i] = -1;
        w->done[i] = 0;
    }
    for (i = 0; i < g->np; i++) {
        int kind = (int)g->apt->s[g->surf[i]].kind;
        double q = sbx_xy_dist(c->p, g->p[i]);
        if (kind != SBX_TAXIWAY && kind != SBX_RUNWAY)
            continue;
        if (c->surf >= 0) {
            if (g->head[g->surf[i]] == g->head[c->surf])
                w->d[i] = q;
        } else if (kind == SBX_TAXIWAY && q < near) {
            near = q;
            at = i;
        }
    }
    if (c->surf < 0)
        w->d[at] = near;
    for (;;) {
        double best = 1e17;
        size_t p = g->np;
        for (i = 0; i < g->np; i++)
            if (!w->done[i] && w->d[i] < best) {
                best = w->d[i];
                p = i;
            }
        if (p == g->np)
            return;
        w->done[p] = 1;
        for (k = 0; k < 2; k++) {
            size_t q = k == 0 ? p - 1u : p + 1u;
            double f = g->apt->s[g->surf[p]].kind == SBX_RUNWAY ? 6.0 : 1.0; /* not along runways */
            if ((k == 0 && p == g->first[g->surf[p]]) || q >= g->first[g->surf[p] + 1])
                continue;
            if (best + f * sbx_xy_dist(g->p[p], g->p[q]) < w->d[q]) {
                w->d[q] = best + f * sbx_xy_dist(g->p[p], g->p[q]);
                w->from[q] = (int64_t)p;
            }
        }
        for (k = g->lat[p]; k < g->lat[p + 1]; k++) {
            size_t q = g->link[k].to;
            int kind = (int)g->apt->s[g->surf[q]].kind;
            if ((kind == SBX_TAXIWAY || kind == SBX_RUNWAY) && best + g->link[k].ft + 150.0 < w->d[q]) {
                w->d[q] = best + g->link[k].ft + 150.0;
                w->from[q] = (int64_t)p;
            }
        }
    }
}

/* "taxi A B C": what is passed on the way to that point. */
static void say_way(tower *w, const ac *c, size_t to, char *out, size_t cap)
{
    const net *g = &w->s->f->g;
    int steps[64], last = -1;
    size_t n = 0, k;
    int64_t p;
    for (p = (int64_t)to; p >= 0 && n < 64; p = w->from[p]) {
        int h = g->head[g->surf[p]];
        if (h != last)
            steps[n++] = h;
        last = h;
    }
    if (n > 1 && c->surf >= 0 && steps[n - 1] == g->head[c->surf])
        n--; /* it is there */
    k = (size_t)snprintf(out, cap, "taxi");
    while (n > 0 && k < cap)
        k += (size_t)snprintf(out + k, cap - k, " %s", g->apt->s[steps[--n]].name);
}

/* To the runway in use that is nearest and long enough. 0, or -1. */
static int to_runway(tower *w, life *l, const ac *c)
{
    const net *g = &w->s->f->g;
    int pass, e, end = 0;
    size_t i, k, at = 0;
    char line[400];
    spread(w, c);
    for (pass = 0; pass < 2; pass++) { /* those in use, any */
        double best = 1e17;
        for (i = 0; i < g->nrw; i++)
            for (e = 0; e < 2; e++) {
                rwview rv;
                if (rw_view(g, g->rw[i].surf, e, &rv) != 0 || (pass == 0 && fabs(sbx_angle(rv.course, w->course)) > 45.0))
                    continue;
                for (k = g->first[rv.surf]; k < g->first[rv.surf + 1]; k++) {
                    double u = rw_u(&rv, g->p[k]);
                    int64_t f = w->from[k];
                    if (rv.len - u < needs_ft(c->t) || f < 0 || g->surf[f] == rv.surf || w->d[k] + 3.0 * u >= best)
                        continue;
                    best = w->d[k] + 3.0 * u;
                    at = k;
                    end = e;
                }
            }
        if (best < 1e17) {
            size_t n;
            say_way(w, c, (size_t)w->from[at], line, sizeof line);
            n = strlen(line);
            snprintf(line + n, sizeof line - n, " %s", rw_name(g, g->surf[at], end));
            return say_to(w, l, line);
        }
    }
    snprintf(l->why, sizeof l->why, "no way to a runway of %.0f ft", needs_ft(c->t));
    return -1;
}

static int to_stand(tower *w, life *l, const ac *c)
{
    const net *g = &w->s->f->g;
    const sbx_sim *s = w->s;
    size_t i, k, at = 0;
    int stand = -1;
    double best = 1e17;
    char line[400];
    spread(w, c);
    for (i = 0; i < g->apt->ns; i++) {
        const sbx_surface *q = &g->apt->s[i];
        xy p = g->p[g->first[i]];
        double near = 1e18;
        size_t foot = 0;
        if (q->kind != SBX_PARKING || (q->size != 0 && sbx_type_size(c->t) > q->size))
            continue;
        for (k = 0; k < s->st.n; k++) {
            const ac *o = &s->st.a[k];
            if (o != c && o->pub.on_ground &&
                ((o->way == NULL && sbx_xy_dist(o->p, p) < 0.5 * (o->t->span_ft + c->t->span_ft)) || (o->way != NULL && o->way->park == (int)i)))
                break;
        }
        if (k < s->st.n)
            continue;
        for (k = 0; k < g->np; k++)
            if (g->apt->s[g->surf[k]].kind == SBX_TAXIWAY && w->d[k] < 1e17 && sbx_xy_dist(p, g->p[k]) < near) {
                near = sbx_xy_dist(p, g->p[k]);
                foot = k;
            }
        if (near < 1e18 && w->d[foot] + 3.0 * near < best) {
            best = w->d[foot] + 3.0 * near;
            at = foot;
            stand = (int)i;
        }
    }
    if (stand < 0) {
        snprintf(l->why, sizeof l->why, "no free stand");
        return -1;
    }
    say_way(w, c, at, line, sizeof line);
    k = strlen(line);
    snprintf(line + k, sizeof line - k, " @%s", g->apt->s[stand].name);
    return say_to(w, l, line);
}

/* ---- the controller ------------------------------------------------------------- */

/* Nobody else on it, taking off from it or about to land there. */
static int runway_free(const tower *w, int surf, const ac *but, double final_nm)
{
    const sbx_sim *s = w->s;
    size_t i;
    rwview rv, on;
    if (rw_view(&s->f->g, surf, 0, &rv) != 0)
        return 1;
    for (i = 0; i < s->st.n; i++) {
        const ac *o = &s->st.a[i];
        double u;
        if (o == but)
            continue;
        u = rw_u(&rv, o->p);
        if (o->pub.on_ground && fabs(rw_w(&rv, o->p)) < rv.half + 40.0 && u > -100.0 && u < rv.len + 100.0)
            return 0;
        if (!o->pub.on_ground && o->pub.st == SBX_ST_FINAL && o->rw_surf == surf && ground_rolling_view(s, o, &on) == 0 &&
            on.thr - rw_u(&on, o->p) < final_nm * NM_FT)
            return 0;
        if (!o->pub.on_ground && !o->going_around && (o->pub.st == SBX_ST_DEPARTING || o->pub.st == SBX_ST_UPWIND) && o->rw_surf == surf && u > 0.0 && u < rv.len)
            return 0;
    }
    return 1;
}

static void look_after(tower *w, life *l, ac *c)
{
    char line[80];
    rwview rv;
    int h;
    if (c->pub.st != l->was_st || c->pub.jumps != l->was_jumps || sbx_xy_dist(c->p, l->was_p) > 300.0) {
        l->since = w->now;
        l->was_st = c->pub.st;
        l->was_p = c->p;
        l->was_jumps = c->pub.jumps;
    }
    if (c->counted & 2)
        l->off = 1;
    if (c->pub.on_ground && (c->pub.st == SBX_ST_LANDING || c->pub.st == SBX_ST_CLEAR || c->pub.st == SBX_ST_CLEARING))
        l->landed = 1;
    if (w->now < l->tried + 10.0)
        return;
    l->tried = w->now;
    switch (c->pub.st) {
    case SBX_ST_FLYING:
    case SBX_ST_DEPARTING: {
        /* the longest runway in use */
        const net *g = &w->s->f->g;
        size_t i;
        double best = 0.0;
        int e;
        const char *name = NULL;
        for (i = 0; i < g->nrw; i++)
            for (e = 0; e < 2; e++)
                if (rw_view(g, g->rw[i].surf, e, &rv) == 0 && fabs(sbx_angle(rv.course, w->course)) < 45.0 && rv.len - rv.thr > best) {
                    best = rv.len - rv.thr;
                    name = rw_name(g, rv.surf, e);
                }
        if (name == NULL) {
            snprintf(l->why, sizeof l->why, "no runway");
            return;
        }
        snprintf(line, sizeof line, "ef %s", name);
        if (say_to(w, l, line) == 0)
            say_to(w, l, "fs");
        return;
    }
    case SBX_ST_DOWNWIND:
        if (c->pub.landing != SBX_LAND_FULL_STOP)
            say_to(w, l, "fs");
        return;
    case SBX_ST_FINAL:
        if (ground_rolling_view(w->s, c, &rv) == 0) {
            double nm = (rv.thr - rw_u(&rv, c->p)) / NM_FT;
            if (nm > 0.3 && nm < 0.8 && !runway_free(w, c->rw_surf, c, 0.0)) {
                w->arounds++;
                say_to(w, l, "ga");
            }
        }
        return;
    case SBX_ST_PARKED:
    case SBX_ST_HOLD:
    case SBX_ST_CLEAR:
        if (c->way != NULL && c->stop)
            say_to(w, l, "res");
        else if (l->landed)
            to_stand(w, l, c);
        else
            to_runway(w, l, c);
        return;
    case SBX_ST_POSITION:
        if (runway_free(w, c->rw_surf, c, 2.0))
            say_to(w, l, "ctomlt");
        return;
    case SBX_ST_HOLD_SHORT:
        h = at_hold(c);
        if (h < 0)
            return;
        if (c->way->hold[h].flags & H_DEPARTURE) {
            if (runway_free(w, c->way->dep_surf, c, 2.0) && say_to(w, l, "ctomlt") == 0)
                say_to(w, l, "fs");
        } else if (w->s->f->g.apt->s[c->way->hold[h].surf].kind != SBX_RUNWAY || runway_free(w, c->way->hold[h].surf, c, 1.0)) {
            snprintf(line, sizeof line, "cross %s", c->way->hold[h].name);
            say_to(w, l, line);
        }
        return;
    case SBX_ST_FOLLOW:
        if (c->told_stuck) { /* nose to nose: the pilot said so */
            w->passes++;
            say_to(w, l, "pass");
        }
        return;
    default:
        return;
    }
}

static void fly(const char *name, const sbx_apt *a, const sbx_air *air, int table)
{
    static tower w;
    static sbx_check k;
    sbx_sim_config cfg;
    sbx_issues is;
    char err[200];
    size_t i, sent = 0;
    int added, entries = 0, off = 0, landed = 0, parked = 0, stuck = 0, aloft = 0, low = 0;
    double next = 0.0, best = -1.0;
    memset(&w, 0, sizeof w);
    memset(&cfg, 0, sizeof cfg);
    cfg.seed = 1;
    cfg.say = heard;
    cfg.ud = &w;
    w.k = &k;
    w.tell = getenv("SBX_LIFE_TELL");
    w.s = sbx_sim_new(&cfg);
    T_EQ_INT(sbx_sim_set_airport(w.s, a, err, sizeof err), 0);
    sbx_issues_init(&is);
    T_EQ_INT(sbx_sim_command(w.s, 0, "autodel on", NULL, NULL), 0); /* who has parked makes room, and is counted by it */
    added = sbx_sim_add_scenario(w.s, air, &is);
    for (i = 0; i < air->n; i++)
        entries += air->e[i].is_ac;
    w.d = calloc(w.s->f->g.np + 1u, sizeof *w.d);
    w.from = calloc(w.s->f->g.np + 1u, sizeof *w.from);
    w.done = calloc(w.s->f->g.np + 1u, 1);
    if (w.d == NULL || w.from == NULL || w.done == NULL)
        return;
    T_ASSERT(added >= 0 && added <= entries);
    T_ASSERT(added == entries || is.n > 0); /* with a reason */
    sbx_sim_set_paused(w.s, 0);
    sbx_check_init(&k);
    /* The direction in use: where most of those in the air are going. */
    for (i = 0; i < w.s->f->g.nrw * 2u; i++) {
        rwview rv;
        size_t j;
        double sum = w.s->f->g.rw[i / 2u].len / 1e6;
        rw_view(&w.s->f->g, w.s->f->g.rw[i / 2u].surf, (int)(i % 2u), &rv);
        for (j = 0; j < w.s->st.n; j++)
            sum += !w.s->st.a[j].pub.on_ground && fabs(sbx_angle(w.s->st.a[j].pub.hdg, rv.course)) < 30.0;
        if (sum > best) {
            best = sum;
            w.course = rv.course;
        }
    }
    for (; w.now < 14.0 * 3600.0; w.now += DT) {
        for (i = 0; i < w.s->st.n; i++) { /* those who joined just now */
            const ac *c = &w.s->st.a[i];
            life *l = of(&w, c->pub.id);
            if (l != NULL || w.n >= SBX_SIM_MAX_AIRCRAFT)
                continue;
            l = &w.v[w.n++];
            memset(l, 0, sizeof *l);
            l->id = c->pub.id;
            snprintf(l->callsign, sizeof l->callsign, "%s", c->pub.callsign);
            if (c->pub.on_ground) {
                low += c->pub.alt_ft != sim_field(w.s);
            } else {
                aloft++;
                if (c->pub.st == SBX_ST_FLYING)
                    say_to(&w, l, "orbit r");
            }
        }
        if (w.now >= next && sent < w.n) {
            w.v[sent].sent = 1;
            w.v[sent++].since = w.now;
            next = w.now + EVERY_S;
        }
        sbx_sim_step(w.s);
        sbx_check_step(&k, w.s);
        for (i = 0; i < w.n; i++) {
            life *l = &w.v[i];
            ac *c;
            if (l->gone || !l->sent)
                continue;
            c = sim_get(w.s, l->id);
            if (c == NULL)
                continue;
            look_after(&w, l, c);
            if (w.now > l->since + (c->pub.on_ground ? GIVE_UP_S : 4.0 * GIVE_UP_S)) {
                char was[200];
                snprintf(was, sizeof was, "%s, %.100s", c->pub.status, l->why);
                say_to(&w, l, "del");
                snprintf(l->why, sizeof l->why, "%s", was);
                l->gone = l->stuck = 1;
                stuck++;
                t_fail(__FILE__, __LINE__, "%s: %s is stuck: %s", name, l->callsign, l->why);
            }
        }
        if (sent == w.n && w.s->st.n == 0 && w.s->st.nw == 0)
            break;
    }
    for (i = 0; i < w.n; i++) {
        off += w.v[i].off;
        landed += w.v[i].landed;
        parked += w.v[i].parked;
        if (!w.v[i].parked && !w.v[i].stuck)
            t_fail(__FILE__, __LINE__, "%s: %s: %s", name, w.v[i].callsign, w.v[i].why);
    }
    for (i = 0; i < w.s->st.n; i++) /* nobody is left */
        t_fail(__FILE__, __LINE__, "%s: %s is still there: %s, %s", name, w.s->st.a[i].pub.callsign, w.s->st.a[i].pub.status, w.s->st.a[i].pub.todo);
    if (k.bad > 0)
        t_fail(__FILE__, __LINE__, "%s: %u times: %s", name, k.bad, k.first);
    T_EQ_INT(low, 0);
    T_EQ_INT(parked + stuck, added);
    if (table) {
        for (i = 0; i < is.n; i++)
            printf("    %s\n", is.v[i].text);
        printf("  %-34.34s %4s %3d %5d %7d %6d %7d %6d %6d %5d %6.1f %5u %6u %7u\n", name, a->icao, entries, added, entries - added, aloft,
               off, landed, parked, stuck, w.now / 3600.0, w.passes, w.arounds, w.refused);
    }
    sbx_issues_free(&is);
    free(w.d);
    free(w.from);
    free(w.done);
    sbx_sim_free(w.s);
}

/* ---- files ---------------------------------------------------------------------- */

static buf slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    char b[8192];
    size_t n;
    buf out;
    buf_init(&out, SBX_FILE_MAX);
    while (f != NULL && (n = fread(b, 1, sizeof b, f)) > 0)
        buf_put(&out, b, n);
    if (f != NULL)
        fclose(f);
    return out;
}

typedef struct {
    char path[256][512];
    size_t n;
} files;

static int ends(const char *s, const char *with)
{
    size_t a = strlen(s), b = strlen(with);
    return a >= b && strcmp(s + a - b, with) == 0;
}

static void find(files *f, const char *top)
{
    static char todo[256][512];
    size_t n = 0, i;
    snprintf(todo[n++], sizeof todo[0], "%s", top);
    for (i = 0; i < n; i++) {
        DIR *d = opendir(todo[i]);
        struct dirent *e;
        while (d != NULL && (e = readdir(d)) != NULL) {
            char path[512];
            DIR *sub;
            if (e->d_name[0] == '.' || (size_t)snprintf(path, sizeof path, "%s/%s", todo[i], e->d_name) >= sizeof path)
                continue;
            if ((ends(path, ".apt") || ends(path, ".air")) && f->n < 256)
                memcpy(f->path[f->n++], path, sizeof path);
            else if (n < 256 && (sub = opendir(path)) != NULL) {
                closedir(sub);
                memcpy(todo[n++], path, sizeof path);
            }
        }
        if (d != NULL)
            closedir(d);
    }
}

static int by_path(const void *a, const void *b) { return strcmp(a, b); }

static void test_corpus(const char *top)
{
    static files f;
    const char *only = getenv("SBX_LIFE");
    size_t i, j, k;
    f.n = 0;
    find(&f, top);
    qsort(f.path, f.n, sizeof f.path[0], by_path);
    printf("  %-34s %4s %3s %5s %7s %6s %7s %6s %6s %5s %6s %5s %6s %7s\n", "scenario", "", "of", "added", "refused", "flying", "tookoff",
           "landed", "parked", "stuck", "hours", "pass", "around", "cmd no");
    for (i = 0; i < f.n; i++) {
        buf t;
        sbx_air air;
        sbx_issues is;
        size_t best = f.n;
        double near = 1e18;
        if (!ends(f.path[i], ".air") || (only != NULL && strstr(f.path[i], only) == NULL))
            continue;
        t = slurp(f.path[i]);
        sbx_issues_init(&is);
        T_EQ_INT(sbx_air_read(buf_slice(&t), &air, &is), 0);
        for (j = 0; j < f.n; j++) { /* the airport one of them is nearest to */
            buf u;
            sbx_apt a;
            if (!ends(f.path[j], ".apt"))
                continue;
            u = slurp(f.path[j]);
            T_EQ_INT(sbx_apt_read(buf_slice(&u), &a, NULL), 0);
            for (k = 0; k < air.n; k++)
                if (air.e[k].is_ac && a.ns > 0 && a.s[0].npt > 0 && sbx_dist_ft(air.e[k].ac.pos, a.s[0].pt[0]) < near - 1.0) {
                    near = sbx_dist_ft(air.e[k].ac.pos, a.s[0].pt[0]);
                    best = j;
                }
            sbx_apt_free(&a);
            buf_free(&u);
        }
        if (best < f.n) {
            buf u = slurp(f.path[best]);
            sbx_apt a;
            T_EQ_INT(sbx_apt_read(buf_slice(&u), &a, NULL), 0);
            fly(strrchr(f.path[i], '/') + 1, &a, &air, 1);
            sbx_apt_free(&a);
            buf_free(&u);
        } else if (sbx_air_count(&air) > 0)
            t_fail(__FILE__, __LINE__, "%s: no airport for it", f.path[i]);
        sbx_air_free(&air);
        sbx_issues_free(&is);
        buf_free(&t);
    }
}

void suite_sbx_life(void)
{
    const char *top = getenv("OPENFSD_SWEATBOX_CORPUS");
    buf t = slurp("tests/fixtures/sweatbox/EIDW.airport.json"), u = slurp("tests/fixtures/sweatbox/EIDW.scenario.json");
    sbx_apt a;
    sbx_air air;
    T_CASE("the example scenario, everyone to a stand");
    T_EQ_INT(sbx_airport_read(buf_slice(&t), &a, NULL, NULL), 0);
    T_EQ_INT(sbx_scenario_read(buf_slice(&u), &air, NULL, NULL), 0);
    fly("EIDW", &a, &air, 0);
    sbx_air_free(&air);
    sbx_apt_free(&a);
    buf_free(&t);
    buf_free(&u);
    if (top != NULL && top[0] != '\0') {
        T_CASE("the reference scenarios");
        test_corpus(top);
    }
}
