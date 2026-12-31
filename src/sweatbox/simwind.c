/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The wind of a simulation: where it comes from, what it still needs, and the command `wind`. What blows where is wind.c's. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/aptdat.h"
#include "sweatbox/navdata.h"
#include "sweatbox/nformat.h"
#include "sweatbox/obey.h"
#include "text/sweatbox.h"

/* ---- one for many states ------------------------------------------------------------- */

void wind_drop(windbox *b)
{
    if (b == NULL || --b->by.refs > 0)
        return;
    sbx_windgrid_drop(b->w.g[0]);
    sbx_windgrid_drop(b->w.g[1]);
    free(b);
}

sbx_wind *wind_edit(sbx_sim *s)
{
    windbox *b = s->st.wind, *n;
    if (b != NULL && b->by.refs == 1)
        return &b->w;
    n = calloc(1, sizeof *n);
    if (n == NULL)
        return NULL;
    if (b != NULL)
        n->w = b->w;
    n->by.refs = 1;
    (void)sbx_windgrid_keep(n->w.g[0]);
    (void)sbx_windgrid_keep(n->w.g[1]);
    wind_drop(b);
    s->st.wind = n;
    return &n->w;
}

void wind_edited(sbx_sim *s)
{
    windbox *b = s->st.wind;
    unsigned i;
    if (b == NULL)
        return;
    b->blows = b->w.have_all || b->w.nlevel > 0 || (b->w.real && (b->w.g[0] != NULL || b->w.g[1] != NULL));
    for (i = 0; i < b->w.nst && !b->blows; i++)
        b->blows = (b->w.st[i].have & SBX_BLOW_HAND) || (b->w.real && b->w.st[i].have != 0);
    use_all(s);
}

int wind_here(const sbx_sim *s, sbx_pt p, double alt, sbx_air_now *out)
{
    if (s->st.wind != NULL && s->st.wind->blows) {
        sbx_wind_at(&s->st.wind->w, p, alt, s->st.ms, out);
        return 1;
    }
    memset(out, 0, sizeof *out);
    out->temp_c = sbx_isa_c(alt);
    return 0;
}

int sbx_sim_wind_at(const sbx_sim *s, sbx_pt p, double alt, sbx_air_now *out) { return wind_here(s, p, alt, out); }

/* ---- real weather ---------------------------------------------------------------------- */

void sbx_sim_wind_source(sbx_sim *s, int there) { s->has_weather = there != 0; }

/* Nothing is by hand any more. */
static void by_itself(sbx_wind *w)
{
    unsigned i;
    w->have_all = 0;
    w->all_ft = 0.0;
    w->nlevel = 0;
    for (i = 0; i < w->nst; i++)
        w->st[i].have &= (unsigned char)~(SBX_BLOW_HAND | SBX_BLOW_FREE);
}

void sbx_sim_wind_real(sbx_sim *s)
{
    sbx_wind *w = wind_edit(s);
    if (w == NULL)
        return;
    by_itself(w);
    if (!w->real)
        w->t0 = 0; /* the weather of now, and on from there */
    w->real = 1;
    wind_edited(s);
}

void sbx_sim_wind_everywhere(sbx_sim *s, double dir, double kt)
{
    sbx_wind *w = wind_edit(s);
    if (w == NULL)
        return;
    sbx_wind_everywhere(w, sbx_uv_from(dir, kt), sim_field(s));
    wind_edited(s);
}

/* An airport that has a report, or could have one. */
static int is_station(const char *icao) { return strlen(icao) == 4u; }

static void wants(sbx_sim *s, sbx_wind_need *n, const char *icao, sbx_pt pos, double ft)
{
    sbx_wind *w;
    size_t i;
    if (!is_station(icao) || n->nstation == sizeof n->station / sizeof n->station[0])
        return;
    for (i = 0; i < n->nstation; i++)
        if (strcmp(n->station[i], icao) == 0)
            return;
    if (sbx_wind_find(&s->st.wind->w, icao) == NULL) {
        w = wind_edit(s);
        if (w == NULL || sbx_wind_station_at(w, icao, pos, ft) == NULL)
            return;
        wind_edited(s);
    }
    copy_str(n->station[n->nstation++], sizeof n->station[0], icao);
}

#define ARRIVES_NM 60.0 /* so near to where it goes the wind on the ground there begins to matter */

static int airport_at(const sbx_sim *s, const sbx_field *f, char icao[8], sbx_pt *pos)
{
    if (!sim_have(s) || sbx_apt_centre(&f->apt, pos) != 0)
        return 0;
    copy_upper(icao, 8, f->apt.icao);
    return 1;
}

/* All of them, the first one before the others: number k, or NULL behind the last. */
static const sbx_field *field_no(const sbx_sim *s, unsigned k)
{
    unsigned i, slot;
    for (i = 0; i < SBX_SIM_FIELDS; i++) {
        slot = (s->primary + i) % SBX_SIM_FIELDS;
        if (s->slot[slot].f != NULL && k-- == 0)
            return s->slot[slot].f;
    }
    return NULL;
}

/* Is there a forecast before (after: behind) t, not farther away than the one for `at`, which comes else? That of a saved session has only
 * a part of the world: then it comes all the same. Those of sbx_wind_catch_up are for other times. */
static int has_forecast(const sbx_wind *w, int64_t at, int64_t t, int after)
{
    int k;
    for (k = 0; k < 2; k++) {
        int64_t v = w->g[k] != NULL ? sbx_windgrid_valid(w->g[k]) : 0;
        if (v != 0 && (after ? v > t && v - t <= SBX_WIND_STEP_S : v <= t && t - v < SBX_WIND_STEP_S) && !(v == at && sbx_windgrid_part(w->g[k])))
            return 1;
    }
    return 0;
}

/* The same of those that it goes on with after a long time. */
static int has_next(sbx_sim *s, int k, int64_t at)
{
    if (s->next[k] != NULL && sbx_windgrid_valid(s->next[k]) == at)
        return 1;
    sbx_windgrid_drop(s->next[k]);
    s->next[k] = NULL;
    return 0;
}

int sbx_sim_wind_need(sbx_sim *s, int64_t now, sbx_wind_need *out)
{
    const windbox *b = s->st.wind;
    int64_t t;
    char icao[8];
    const sbx_field *f;
    sbx_pt pos;
    size_t i, n = 0;
    unsigned j;
    int k;
    memset(out, 0, sizeof *out);
    if (b == NULL || !b->w.real || now <= 0)
        return 0;
    s->late = b->w.t0 != 0 && now - sbx_wind_time(&b->w, s->st.ms) > SBX_WIND_BEHIND_S ? now : 0;
    if (s->late != 0 && s->st.paused)
        return 0; /* when it goes on */
    if (b->w.t0 == 0 || (s->late != 0 && b->w.g[0] == NULL && b->w.g[1] == NULL)) {
        sbx_wind *w = wind_edit(s);
        if (w == NULL)
            return 0;
        w->t0 = now - s->st.ms / 1000u;
        s->late = 0;
        b = s->st.wind;
    }
    t = s->late != 0 ? now : sbx_wind_time(&b->w, s->st.ms);
    for (k = 0; k < 2; k++) {
        int64_t at = sbx_wind_step(t) + k * SBX_WIND_STEP_S;
        if (!(s->late != 0 ? has_next(s, k, at) : has_forecast(&b->w, at, t, k)) && at - now <= SBX_WIND_AHEAD_S)
            out->at[n++] = at;
    }
    for (j = 0; (f = field_no(s, j)) != NULL; j++)
        if (airport_at(s, f, icao, &pos))
            wants(s, out, icao, pos, f->apt.field_ft);
    for (i = 0; i < s->st.n; i++) {
        const ac *c = &s->st.a[i];
        if (!c->dead && !c->pub.on_ground && fms_elsewhere(s, c, c->plan) && sim_slot(s, c->plan->arr) < 0 && c->plan->there.kind != 0 &&
            sbx_dist_nm(c->pub.pos, c->plan->there.pos) < ARRIVES_NM)
            wants(s, out, c->plan->arr, c->plan->there.pos, (double)c->plan->there.elev_ft);
    }
    return 1;
}

/* It has what there is of the weather of now. */
static void goes_on(sbx_sim *s)
{
    sbx_wind *w = wind_edit(s);
    if (w == NULL || sbx_wind_catch_up(w, s->next[0], s->next[1], s->late, s->st.ms) != 0)
        return; /* no memory: a second later again */
    s->late = 0;
    wind_edited(s);
}

void sbx_sim_wind_grid(sbx_sim *s, const sbx_windgrid *g)
{
    sbx_wind *w;
    if (s->st.wind == NULL || !s->st.wind->w.real)
        return;
    if (s->late != 0) {
        int k = sbx_windgrid_valid(g) > s->late;
        sbx_windgrid_drop(s->next[k]);
        s->next[k] = sbx_windgrid_keep(g);
        if (s->next[0] != NULL && s->next[1] != NULL)
            goes_on(s);
        return;
    }
    if ((w = wind_edit(s)) == NULL)
        return;
    sbx_wind_grid(w, g, s->st.ms);
    s->no_forecast = 0;
    wind_edited(s);
}

void sbx_sim_wind_report(sbx_sim *s, const char *icao, slice metar, int64_t now)
{
    sbx_wind_report r;
    sbx_blow b;
    sbx_wind *w;
    if (s->st.wind == NULL || !s->st.wind->w.real || sbx_wind_metar(metar, &r) != 0 || !r.known ||
        sbx_wind_find(&s->st.wind->w, icao) == NULL || (w = wind_edit(s)) == NULL)
        return;
    b = sbx_blow_of(&r);
    sbx_wind_reported(sbx_wind_find(w, icao), &b, sbx_wind_metar_time(metar, now), s->st.ms);
    wind_edited(s);
}

void sbx_sim_wind_missing(sbx_sim *s)
{
    const windbox *b = s->st.wind;
    if (s->late != 0 && (s->next[0] != NULL || s->next[1] != NULL))
        goes_on(s); /* one of the two has to do */
    if (s->no_forecast || b == NULL || !b->w.real || b->w.g[0] != NULL || b->w.g[1] != NULL)
        return;
    s->no_forecast = 1;
    sim_say(s, SBX_SAY_NOTICE, NULL, "%s", TL(s->cfg.lang, sweatbox_notice_no_forecast));
}

/* ---- in a saved session ------------------------------------------------------------------- */

static unsigned tile_add(unsigned *tile, unsigned n, sbx_pt p)
{
    unsigned t = sbx_windgrid_tile(p), i;
    for (i = 0; i < n && tile[i] != t; i++) {
    }
    if (i == n && n < WIND_TILES_MAX)
        tile[n++] = t;
    return n;
}

/* The place and what is around it: an hour of flight or two. */
static unsigned tiles_near(unsigned *tile, unsigned n, sbx_pt p)
{
    double north = 6.0, east = north / fmax(cos(p.lat * RAD), 0.3);
    int i;
    n = tile_add(tile, n, p);
    for (i = 0; i < 4; i++) {
        sbx_pt q = p;
        q.lat += i < 2 ? north : -north;
        q.lon += i % 2 != 0 ? east : -east;
        n = tile_add(tile, n, q);
    }
    return n;
}

unsigned wind_tiles(const sbx_sim *s, unsigned tile[WIND_TILES_MAX])
{
    unsigned n = 0, j;
    size_t i;
    const sbx_field *f;
    sbx_pt p;
    char icao[8];
    for (j = 0; (f = field_no(s, j)) != NULL; j++)
        if (airport_at(s, f, icao, &p))
            n = tiles_near(tile, n, p);
    for (i = 0; i < s->st.n; i++) /* where they are is more important than what is around */
        if (!s->st.a[i].dead)
            n = tile_add(tile, n, s->st.a[i].pub.pos);
    for (i = 0; i < s->st.n && n < WIND_TILES_MAX; i++)
        if (!s->st.a[i].dead && !s->st.a[i].pub.on_ground)
            n = tiles_near(tile, n, s->st.a[i].pub.pos);
    return n;
}

/* ---- the command `wind` ---------------------------------------------------------------------- */

#define NO(k, key) obey_no(k, TR(key))
#define LANG(k) ((k)->s->cfg.lang)
#define SURFACE_KT 99
#define ALOFT_KT 250
#define ALOFT_FT 60000.0

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
static void tell(call *k, const char *fmt, ...)
{
    char text[SAY_MAX];
    va_list ap;
    va_start(ap, fmt);
    text_vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    sbxt_mend(text, sizeof text);
    obey_say(k, text);
}

/* West positive, as sbx_apt.magvar: near an airport its own, elsewhere the model's. */
static double variation(const sbx_sim *s, sbx_pt p)
{
    const sbx_field *f, *near = NULL;
    double nm = ARRIVES_NM;
    sbx_pt here;
    char icao[8];
    unsigned j;
    for (j = 0; (f = field_no(s, j)) != NULL; j++)
        if (airport_at(s, f, icao, &here) && sbx_dist_nm(here, p) < nm) {
            nm = sbx_dist_nm(here, p);
            near = f;
        }
    return near != NULL ? near->apt.magvar : sbx_magvar_west(p.lat, p.lon, 0.0, NF_MODEL_YEAR);
}

/* "270/15G25", "VRB/5", "0 kt", magnetic. step: directions are said to so many degrees. */
static void put_wind(char *out, size_t cap, const sbx_blow *b, double var, int step)
{
    double dir, kt;
    int d;
    char gust[12] = "";
    sbx_uv_say(b->w, &dir, &kt);
    if (b->vrb) {
        snprintf(out, cap, "VRB/%d", (int)(b->gust + 0.5));
        return;
    }
    if (kt < 0.5) {
        copy_str(out, cap, "0 kt");
        return;
    }
    if (b->gust >= 0.5)
        snprintf(gust, sizeof gust, "G%d", (int)(kt + b->gust + 0.5));
    d = (int)floor(sbx_norm360(dir + var) / step + 0.5) * step % 360;
    snprintf(out, cap, "%03d/%d%s", d == 0 ? 360 : d, (int)(kt + 0.5), gust);
}

static void put_altitude(char *out, size_t cap, double ft)
{
    if (ft >= 18000.0)
        snprintf(out, cap, "FL%03d", (int)(ft / 100.0 + 0.5));
    else
        snprintf(out, cap, "%d ft", (int)(ft / 100.0 + 0.5) * 100);
}

/* On the ground at an airport, in words, and why it blows so: SBX_BLOW_*, 0 nothing is known. *g: the same, true. */
static int ground_text(const sbx_sim *s, const char *icao, sbx_pt pos, double ft, sbx_blow *g, char *text, size_t cap)
{
    const windbox *b = s->st.wind;
    sbx_wind none;
    const sbx_wind *w = b != NULL ? &b->w : &none;
    sbx_wind_station t;
    int have, i, n = b != NULL ? (int)w->nst : 0;
    memset(&none, 0, sizeof none);
    memset(&t, 0, sizeof t);
    for (i = 0; i < n; i++)
        if (strcmp(w->st[i].icao, icao) == 0)
            t = w->st[i];
    t.pos = pos;
    t.ft = ft;
    have = sbx_wind_ground(w, &t, s->st.ms, g);
    put_wind(text, cap, g, variation(s, pos), have == SBX_BLOW_HAND ? 1 : 10);
    return have;
}

/* That airport, else the first one. */
static const sbx_field *field_named(const sbx_sim *s, const char *icao)
{
    int k = sim_slot(s, icao);
    return sim_field_of(s, k >= 0 ? (unsigned)k : s->primary);
}

void sbx_sim_wind_text(const sbx_sim *s, const char *at, char *out, size_t cap)
{
    const sbx_field *f = field_named(s, at);
    char icao[8];
    sbx_pt pos;
    sbx_blow g;
    out[0] = '\0';
    if (s->st.wind == NULL || !s->st.wind->blows || !airport_at(s, f, icao, &pos) || ground_text(s, icao, pos, f->apt.field_ft, &g, out, cap) == 0 ||
        (!g.vrb && hypot(g.w.u, g.w.v) < 0.5))
        out[0] = '\0';
}

/* The standard altitudes above that ground and those set by hand, from low to high, and what blows there. */
static size_t rows(const sbx_sim *s, sbx_pt pos, double ft, sbx_wind_row out[SBX_WIND_ROWS])
{
    const sbx_wind *w = &s->st.wind->w;
    double var = variation(s, pos), kt;
    size_t n = 0, i, k = 0;
    while (k < SBX_WIND_SHOWN && sbx_wind_standard_ft[k] <= ft + 1000.0)
        k++;
    for (i = 0; i < w->nlevel || k < SBX_WIND_SHOWN;) {
        double std = k < SBX_WIND_SHOWN ? sbx_wind_standard_ft[k] : 1e9, hand = i < w->nlevel ? w->level[i].ft : 1e9, d;
        sbx_wind_row *r = &out[n++];
        sbx_air_now a;
        int step;
        r->hand = hand < std + 50.0;
        r->ft = (int)((r->hand ? hand : std) + 0.5);
        i += r->hand != 0;
        k += std < hand + 50.0;
        (void)wind_here(s, pos, r->ft, &a);
        sbx_uv_say(a.w, &d, &kt);
        r->kt = (int)(kt + 0.5);
        step = r->hand ? 1 : 10;
        r->dir = (int)floor(sbx_norm360(d + var) / step + 0.5) * step % 360;
        r->dir = r->kt == 0 ? 0 : r->dir == 0 ? 360 : r->dir;
    }
    return n;
}

/* Why it has no real weather: SBX_WIND_*. */
static int lacks(const sbx_sim *s)
{
    const windbox *b = s->st.wind;
    if (b == NULL || !b->w.real || b->w.g[0] != NULL || b->w.g[1] != NULL)
        return SBX_WIND_THERE;
    return !s->has_weather ? SBX_WIND_NO_SOURCE : s->no_forecast ? SBX_WIND_LOST : SBX_WIND_COMING;
}

void sbx_sim_wind_view(const sbx_sim *s, const char *at, sbx_wind_view *out)
{
    const windbox *b = s->st.wind;
    const sbx_field *f = field_named(s, at);
    char icao[8], text[24];
    sbx_pt pos;
    sbx_blow g;
    unsigned i;
    int k;
    memset(out, 0, sizeof *out);
    if (b == NULL)
        return;
    out->real = b->w.real;
    out->lack = lacks(s);
    for (k = 0; k < 2 && b->w.real; k++)
        if (b->w.g[k] != NULL && sbx_windgrid_made(b->w.g[k]) > out->made)
            out->made = sbx_windgrid_made(b->w.g[k]);
    if (!airport_at(s, f, icao, &pos))
        return;
    out->ground = ground_text(s, icao, pos, f->apt.field_ft, &g, text, sizeof text);
    for (i = 0; i < b->w.nst && b->w.real; i++)
        if (strcmp(b->w.st[i].icao, icao) == 0 && (b->w.st[i].have & SBX_BLOW_REPORT))
            out->report = b->w.st[i].at;
    out->nrow = rows(s, pos, f->apt.field_ft, out->row);
}

/* Of an airport: what blows on the ground there, and why. */
static void tell_ground(call *k, const char *icao, sbx_pt pos, double ft)
{
    sbx_blow g;
    char text[24];
    int have = ground_text(k->s, icao, pos, ft, &g, text, sizeof text);
    if (have == SBX_BLOW_HAND)
        tell(k, TL(LANG(k), sweatbox_answer_wind_by_hand), icao, text);
    else if (have == SBX_BLOW_REPORT)
        tell(k, TL(LANG(k), sweatbox_answer_wind_report), icao, text);
    else if (have == SBX_BLOW_ESTIMATE)
        tell(k, TL(LANG(k), sweatbox_answer_wind_estimate), icao, text);
    else
        switch (lacks(k->s)) {
        case SBX_WIND_NO_SOURCE: tell(k, TL(LANG(k), sweatbox_answer_wind_no_weather), icao); break;
        case SBX_WIND_COMING: tell(k, TL(LANG(k), sweatbox_answer_wind_not_yet), icao); break;
        case SBX_WIND_LOST: tell(k, TL(LANG(k), sweatbox_answer_wind_lost), icao); break;
        default: tell(k, TL(LANG(k), sweatbox_answer_wind_calm), icao); break;
        }
}

/* And above it: what is forecast, and what is by hand. */
static void tell_aloft(call *k, const char *icao, sbx_pt pos, double ft)
{
    const windbox *b = k->s->st.wind;
    sbx_wind_row r[SBX_WIND_ROWS];
    size_t i, n, len[2] = {0, 0};
    char list[2][300] = {"", ""}, when[24];
    int lack = lacks(k->s);
    if (b == NULL || !b->blows)
        return;
    n = rows(k->s, pos, ft, r);
    for (i = 0; i < n; i++) {
        char alt[16], text[16];
        int h = r[i].hand != 0;
        if (!h && (!b->w.real || lack != SBX_WIND_THERE))
            continue; /* calm */
        put_altitude(alt, sizeof alt, r[i].ft);
        if (r[i].kt == 0)
            copy_str(text, sizeof text, "0 kt");
        else
            snprintf(text, sizeof text, "%03d/%d", r[i].dir, r[i].kt);
        snprintf(list[h] + len[h], sizeof list[h] - len[h], "%s%s %s", len[h] > 0 ? ", " : "", alt, text);
        len[h] = strlen(list[h]);
    }
    if (len[0] > 0) {
        int64_t m = sbx_wind_time(&b->w, k->s->st.ms) % 86400 / 60;
        snprintf(when, sizeof when, "%02d:%02d", (int)(m / 60), (int)(m % 60));
        tell(k, TL(LANG(k), sweatbox_answer_wind_aloft), icao, when, list[0]);
    }
    if (len[1] > 0)
        tell(k, TL(LANG(k), sweatbox_answer_wind_aloft_by_hand), list[1]);
    if (lack != SBX_WIND_THERE)
        tell(k, "%s", TL(LANG(k), sweatbox_answer_wind_aloft_calm));
}

static int tell_all(call *k)
{
    char icao[8];
    sbx_pt pos;
    if (!airport_at(k->s, k->s->f, icao, &pos))
        return NO(k, sweatbox_refused_no_airport);
    tell_ground(k, icao, pos, sim_field(k->s));
    tell_aloft(k, icao, pos, sim_field(k->s));
    return 0;
}

double sbx_sim_wind_words(const sbx_sim *s, sbx_pt p, double alt, char *out, size_t cap)
{
    sbx_air_now air;
    sbx_blow b;
    memset(&b, 0, sizeof b);
    (void)wind_here(s, p, alt, &air);
    b.w = air.w;
    b.gust = air.gust >= 5.0 ? air.gust : 0.0; /* less is nothing that anybody calls gusts */
    put_wind(out, cap, &b, variation(s, p), 1);
    return hypot(b.w.u, b.w.v);
}

static int tell_aircraft(call *k)
{
    const sbx_ac *a = &k->c->pub;
    sbx_air_now air;
    char alt[16], text[24];
    (void)wind_here(k->s, a->pos, a->alt_ft, &air);
    (void)sbx_sim_wind_words(k->s, a->pos, a->alt_ft, text, sizeof text);
    put_altitude(alt, sizeof alt, a->alt_ft);
    tell(k, TL(LANG(k), sweatbox_answer_wind_aircraft), alt, text, (int)floor(air.temp_c + 0.5));
    return 0;
}

/* The figures at p, at most 5 of them: their number, and how many there are. */
static size_t figures(const char *p, int *v)
{
    size_t n = 0;
    for (*v = 0; p[n] >= '0' && p[n] <= '9' && n < 6u; n++)
        *v = *v * 10 + (p[n] - '0');
    return n;
}

/* A wind at p, as one or several words: "270/15", "270/15g25", "vrb/5", "270 at 15 gusting 25", "27015G25KT", which is true. 1: read, and *rest is
 * behind it; 0: it is none; -1: it is one, with a number that cannot be. */
static int read_wind(const char *p, double var, int most, sbx_blow *out, const char **rest)
{
    sbx_wind_report r;
    char w[24];
    const char *q = next_word(p, w, sizeof w), *z = w;
    int dir = 0, kt, gust = 0, said = 0;
    size_t n;
    memset(&r, 0, sizeof r);
    if (sbx_wind_group(slice_cstr(w), &r) == 0) {
        *rest = q;
        *out = sbx_blow_of(&r);
        return !r.known ? 0 : r.kt <= most && r.gust_kt <= most ? 1 : -1;
    }
    if (sbxt_ieq(slice_cstr(w), "calm") || sbxt_ieq(slice_cstr(w), "none")) {
        memset(out, 0, sizeof *out);
        *rest = q;
        return 1;
    }
    r.known = 1;
    if (strlen(w) > 3u && sbxt_ieq(slice_make(w, 3), "vrb")) {
        r.vrb = 1;
        z = w + 3;
    } else {
        n = figures(w, &dir);
        if (n < 1u || n > 3u)
            return 0;
        z = w + n;
    }
    if (*z == '\0') { /* "270 at 15" */
        const char *b = next_word(q, w, sizeof w);
        if (!sbxt_ieq(slice_cstr(w), "at"))
            return 0;
        q = next_word(b, w, sizeof w);
        z = w;
        said = 1;
    } else if (*z++ != '/')
        return 0;
    n = figures(z, &kt);
    if (n == 0)
        return 0;
    z += n;
    if (said && *z == '\0') {
        const char *b = next_word(q, w, sizeof w);
        if (sbxt_ieq(slice_cstr(w), "gusting") || sbxt_ieq(slice_cstr(w), "gusts") || sbxt_ieq(slice_cstr(w), "gust")) {
            q = next_word(b, w, sizeof w);
            z = w;
            n = figures(z, &gust);
            z += n;
            if (n == 0)
                return 0;
        }
    } else if (upper(*z) == 'G') {
        n = figures(z + 1, &gust);
        z += n + 1u;
        if (n == 0)
            return 0;
    }
    if (*z != '\0' && !sbxt_ieq(slice_cstr(z), "kt"))
        return 0;
    if (dir > 360 || kt > most || gust > most || (gust > 0 && gust <= kt))
        return -1;
    r.dir = sbx_norm360(dir - var);
    r.kt = kt;
    r.gust_kt = gust;
    *out = sbx_blow_of(&r);
    *rest = q;
    return 1;
}

/* "fl300", "fl 300", "3000", "3000ft", and "300", a flight level: 1 and *rest is behind it, or 0. */
static int read_level(const char *p, double *ft, const char **rest)
{
    char w[24];
    const char *q = next_word(p, w, sizeof w), *z = w;
    int v, level = 0;
    size_t n;
    if (sbxt_ieq(slice_make(w, strlen(w) < 2u ? strlen(w) : 2u), "fl")) {
        level = 1;
        z = w + 2;
        if (*z == '\0') {
            q = next_word(q, w, sizeof w);
            z = w;
        }
    }
    n = figures(z, &v);
    if (n < 2u || (z[n] != '\0' && (level || !sbxt_ieq(slice_cstr(z + n), "ft"))))
        return 0;
    *ft = level || (n <= 3u && z[n] == '\0') ? v * 100.0 : v;
    *rest = q;
    return *ft >= 100.0 && *ft <= ALOFT_FT;
}

/* An airport of this session: one that it has, one whose weather it has, or one of its navigation data. */
static int read_airport(const sbx_sim *s, const char *word, char icao[8], sbx_pt *pos, double *ft)
{
    char have[8];
    uint32_t i;
    unsigned j;
    int k = sim_slot(s, word);
    if (strlen(word) >= 8u)
        return 0;
    copy_upper(icao, 8, word);
    if (k >= 0 && airport_at(s, sim_field_of(s, (unsigned)k), have, pos)) {
        *ft = sim_field_of(s, (unsigned)k)->apt.field_ft;
        return 1;
    }
    for (j = 0; s->st.wind != NULL && j < s->st.wind->w.nst; j++)
        if (strcmp(s->st.wind->w.st[j].icao, icao) == 0) {
            *pos = s->st.wind->w.st[j].pos;
            *ft = s->st.wind->w.st[j].ft;
            return 1;
        }
    if (s->nav != NULL && (i = sbx_nav_airport(s->nav, icao)) != SBX_NAV_NONE) {
        const sbx_nav_pt *a = sbx_nav_point(s->nav, i);
        *pos = a->pos;
        *ft = (double)a->elev_ft;
        return 1;
    }
    return 0;
}

static int wrong_number(call *k, int most)
{
    tell(k, TL(LANG(k), sweatbox_refused_wind_numbers), most);
    return -1;
}

/* Of an airport of the session, which s->f is: the runway that is best in this wind, and what it is there. */
static void tell_runway(call *k)
{
    const net *g = &k->s->f->g;
    char here[8], best[16] = "";
    air_rwy a, was;
    double least = 1e9;
    rwview rv;
    sbx_pt pos;
    size_t i;
    int end, head, across;
    memset(&was, 0, sizeof was);
    if (!airport_at(k->s, k->s->f, here, &pos))
        return;
    for (i = 0; i < k->s->f->apt.ns; i++)
        for (end = 0; k->s->f->apt.s[i].kind == SBX_RUNWAY && end < 2; end++) {
            if (rw_view(g, (int)i, end, &rv) != 0)
                continue;
            air_runway(k->s, &rv, &a);
            if (air_costs(&a) - a.head < least - 0.5) {
                least = air_costs(&a) - a.head;
                was = a;
                copy_str(best, sizeof best, rw_name(g, (int)i, end));
            }
        }
    head = (int)(was.head + 0.5);
    across = (int)(fabs(was.across) + 0.5);
    if (best[0] == '\0' || (head < 1 && across < 1))
        return;
    if (across < 1)
        tell(k, TL(LANG(k), sweatbox_answer_wind_runway), best, head);
    else
        tell(k, was.across > 0.0 ? TL(LANG(k), sweatbox_answer_wind_runway_left) : TL(LANG(k), sweatbox_answer_wind_runway_right), best, head, across);
}

/* What gives the real wind back; in a session without any, off gives back the calm. 1; -1: there is no real wind to give back, which it said. */
static int gives_back(call *k, const char *word)
{
    const windbox *b = k->s->st.wind;
    if (sbxt_ieq(slice_cstr(word), "off"))
        return 1;
    if (!sbxt_ieq(slice_cstr(word), "real"))
        return 0;
    return b != NULL && b->w.real ? 1 : NO(k, sweatbox_refused_wind_is_off);
}

/* wind ICAO [WIND|real] */
static int at_airport(call *k, const char *icao, sbx_pt pos, double ft, const char *p)
{
    char w[24];
    sbx_blow b;
    sbx_wind *x;
    sbx_wind_station *t;
    const char *rest = next_word(p, w, sizeof w);
    int rc = 1, back, at = sim_slot(k->s, icao);
    if (w[0] == '\0') {
        tell_ground(k, icao, pos, ft);
        if (at >= 0) {
            unsigned was = k->s->at;
            sim_about_slot(k->s, (unsigned)at);
            tell_runway(k);
            sim_about_slot(k->s, was);
        }
        tell_aloft(k, icao, pos, ft);
        return 0;
    }
    memset(&b, 0, sizeof b);
    if ((back = gives_back(k, w)) < 0)
        return -1;
    if (!back)
        rc = read_wind(p, variation(k->s, pos), SURFACE_KT, &b, &rest);
    if (rc < 0)
        return wrong_number(k, SURFACE_KT);
    if (rc == 0 || *rest != '\0')
        return NO(k, sweatbox_refused_wind);
    x = wind_edit(k->s);
    t = x != NULL ? sbx_wind_station_at(x, icao, pos, ft) : NULL;
    if (t == NULL) {
        tell(k, TL(LANG(k), sweatbox_refused_wind_airports), (int)SBX_WIND_STATIONS);
        return -1;
    }
    t->hand = b;
    t->have = (unsigned char)((t->have & ~(SBX_BLOW_HAND | SBX_BLOW_FREE)) | (!back ? SBX_BLOW_HAND : x->have_all ? SBX_BLOW_FREE : 0));
    wind_edited(k->s);
    tell_ground(k, icao, pos, ft);
    return 0;
}

/* wind LEVEL WIND|real [LEVEL WIND ...]: all of it, or nothing. */
static int at_levels(call *k, const char *p, double var)
{
    sbx_wind try;
    sbx_wind *w;
    const char *rest;
    char word[24];
    double ft;
    sbx_blow b;
    int rc;
    memset(&try, 0, sizeof try);
    if (k->s->st.wind != NULL)
        try = k->s->st.wind->w;
    while (*p != '\0') {
        if (!read_level(p, &ft, &p))
            return NO(k, sweatbox_refused_wind);
        rest = next_word(p, word, sizeof word);
        if ((rc = gives_back(k, word)) < 0)
            return -1;
        if (rc) {
            p = rest;
            if (sbx_wind_level_off(&try, ft) == 0)
                continue;
            put_altitude(word, sizeof word, ft);
            tell(k, TL(LANG(k), sweatbox_refused_wind_no_level), word);
            return -1;
        }
        rc = read_wind(p, var, ALOFT_KT, &b, &p);
        if (rc < 0)
            return wrong_number(k, ALOFT_KT);
        if (rc == 0 || b.gust > 0.0) /* no gusts up there, and it blows from somewhere */
            return NO(k, sweatbox_refused_wind);
        if (sbx_wind_level_set(&try, ft, b.w) != 0) {
            tell(k, TL(LANG(k), sweatbox_refused_wind_levels), (int)SBX_WIND_BY_HAND);
            return -1;
        }
    }
    w = wind_edit(k->s);
    if (w == NULL)
        return NO(k, sweatbox_refused_wind);
    memcpy(w->level, try.level, sizeof w->level);
    w->nlevel = try.nlevel;
    w->all_ft = sim_field(k->s);
    wind_edited(k->s);
    return tell_all(k);
}

int wind_obey(call *k)
{
    char word[24], icao[8], have[8];
    const char *p = k->args, *rest = next_word(p, word, sizeof word);
    slice z = slice_cstr(word);
    sbx_wind *w;
    sbx_blow b;
    sbx_pt pos;
    double ft, var;
    unsigned i;
    int rc;
    if (k->c != NULL)
        return word[0] == '\0' ? tell_aircraft(k) : NO(k, sweatbox_refused_wind_callsign);
    if (word[0] == '\0')
        return tell_all(k);
    if (sbxt_ieq(z, "real") && *rest == '\0') {
        sbx_sim_wind_real(k->s);
        tell(k, "%s", k->s->has_weather ? TL(LANG(k), sweatbox_answer_wind_real) : TL(LANG(k), sweatbox_answer_wind_no_source));
        return 0;
    }
    if ((sbxt_ieq(z, "none") || sbxt_ieq(z, "calm") || sbxt_ieq(z, "off")) && *rest == '\0') {
        w = wind_edit(k->s);
        if (w != NULL) {
            by_itself(w);
            w->real = 0;
            wind_edited(k->s);
        }
        tell(k, "%s", TL(LANG(k), sweatbox_answer_wind_none));
        return 0;
    }
    if (!airport_at(k->s, k->s->f, have, &pos)) /* whose north would it be? */
        return NO(k, sweatbox_refused_no_airport);
    var = variation(k->s, pos);
    if ((rc = read_wind(p, var, SURFACE_KT, &b, &rest)) < 0)
        return wrong_number(k, SURFACE_KT);
    if (rc > 0) {
        w = *rest == '\0' ? wind_edit(k->s) : NULL;
        if (w == NULL)
            return NO(k, sweatbox_refused_wind);
        w->have_all = 1;
        w->all = b;
        w->all_ft = sim_field(k->s);
        for (i = 0; i < w->nst; i++) /* everywhere: also where it was set before */
            w->st[i].have &= (unsigned char)~(SBX_BLOW_HAND | SBX_BLOW_FREE);
        (void)sbx_wind_station_at(w, have, pos, w->all_ft); /* it is an airport's wind: around this one in any case */
        wind_edited(k->s);
        return tell_all(k);
    }
    if (read_level(p, &ft, &rest))
        return at_levels(k, p, var);
    rest = next_word(p, word, sizeof word);
    if (read_airport(k->s, word, icao, &pos, &ft))
        return at_airport(k, icao, pos, ft, rest);
    if (is_station(word) && word[0] > '9') {
        copy_upper(icao, sizeof icao, word);
        tell(k, TL(LANG(k), sweatbox_refused_wind_airport), icao);
        return -1;
    }
    return NO(k, sweatbox_refused_wind);
}
