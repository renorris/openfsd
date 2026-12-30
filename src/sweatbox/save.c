/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A session as text, and back.
 *
 *   openfsd sweatbox session 1
 *   airport bytes=N      N bytes in openfsd's airport format, then a line end
 *   state ...
 *   wait ...             a scenario's aircraft still to come
 *   wait.fix ...         the same, at a fix: servers from before there were flight plans go without it
 *   wait.route ...       the same, somewhere else on its route: and so do those that know only fixes
 *   place ...            a point of flight plans; they are counted from 1
 *   leg ...              a leg of flight plans, with the numbers of its points; they are counted from 1 too
 *   plan ...             a flight plan: which legs, "1-14,30"; and so are they
 *   aircraft ...         in order of their ids
 *   later ...            a command that waits for its time
 *   end
 *
 * A record is one line: its name, then key=value. Numbers that have to come
 * back exactly are the 16 hexadecimal digits of the double; texts have blanks,
 * control characters and '%' as %XX. What is 0 or empty is not written, and
 * what is not there is read as that. Keys this version does not know are passed
 * over, so that a later one may add some.
 *
 * One function per struct names its fields for both directions, so that what
 * is written is what is read. The way of a taxiing aircraft is saved as what it
 * was made from (wayreq) and made again. A flight plan is saved in full, and so
 * is the path of the leg that is flown: no navigation data is needed to go on.
 * What several of them have in common, as aircraft for one airport do, is there once.
 * A version that does not know flight plans reads such an aircraft as one that
 * keeps its heading.
 *
 * What is read comes from a file: every value has its limits, every index is
 * checked, and nothing of the session there changes before all of it is good. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/fms.h"
#include "text/sweatbox.h"

#define SAVE_HEAD "openfsd sweatbox session "
#define SAVE_VERSION 2 /* 1 was never in a release */
#define FAR_OUT 1e9 /* ft: more than all the way round. An airport's file can have a point anywhere */
#define FELT_MOST 600.0 /* knots: more wind than there is */
#define ID_MAX 1000000000u /* a session that is loaded goes on from half of it at most */

typedef struct {
    buf *out;             /* writing; NULL: reading */
    slice rec;            /* the fields of the record */
    size_t at;            /* where the last one was found */
    const char *bad;      /* the first key that is not good */
    int why;              /* what is wrong when it is no key: "" is in bad then */
} io;
enum { WHY_TOO_MANY = 1, WHY_MEMORY };

/* ---- one field ------------------------------------------------------------------ */

static void wrong(io *f, const char *key)
{
    if (f->bad == NULL)
        f->bad = key;
}

static void wrong_record(io *f, int why)
{
    if (f->bad == NULL) {
        f->bad = "";
        f->why = why;
    }
}

/* The value of a key, or nothing. They are in order as a rule: the search goes on
 * from the one before. */
static slice field(io *f, const char *key)
{
    size_t from = f->at, i = f->at, k = strlen(key);
    int round = 0;
    for (;;) {
        size_t e;
        if (i >= f->rec.n) {
            if (round++ > 0)
                break;
            i = 0;
            continue;
        }
        for (e = i; e < f->rec.n && f->rec.p[e] != ' '; e++)
            ;
        if (e - i > k && memcmp(f->rec.p + i, key, k) == 0 && f->rec.p[i + k] == '=') {
            f->at = e + 1u;
            return slice_make(f->rec.p + i + k + 1u, e - i - k - 1u);
        }
        i = e + 1u;
        if (round > 0 && i > from)
            break;
    }
    return slice_make("", 0);
}

static void put_key(io *f, const char *key)
{
    buf_putc(f->out, ' ');
    buf_puts(f->out, key);
    buf_putc(f->out, '=');
}

static void put_hex(buf *out, uint64_t v, int digits)
{
    while (digits-- > 0)
        buf_putc(out, "0123456789abcdef"[(v >> (4 * digits)) & 15u]);
}

static void f_u64(io *f, const char *key, uint64_t *v)
{
    if (f->out != NULL) {
        if (*v != 0) {
            put_key(f, key);
            put_hex(f->out, *v, 16);
        }
    } else {
        slice s = field(f, key);
        *v = 0;
        if (s.n > 0 && slice_to_u64(s, 16, v) != 0)
            wrong(f, key);
    }
}

static void f_dbl(io *f, const char *key, double *v, double min, double max)
{
    uint64_t bits = 0;
    if (f->out != NULL)
        memcpy(&bits, v, sizeof bits);
    f_u64(f, key, &bits);
    if (f->out == NULL) {
        memcpy(v, &bits, sizeof bits);
        if (!(*v >= min && *v <= max)) { /* also what is not a number */
            wrong(f, key);
            *v = min;
        }
    }
}

/* A float; `none` is the value that is not written. */
static void f_flt(io *f, const char *key, float *v, double min, double max, float none)
{
    uint32_t bits;
    if (f->out != NULL) {
        memcpy(&bits, v, sizeof bits);
        if (*v < none || *v > none) {
            put_key(f, key);
            put_hex(f->out, bits, 8);
        }
    } else {
        slice s = field(f, key);
        uint64_t u = 0;
        *v = none;
        if (s.n == 0)
            return;
        if (slice_to_u64(s, 16, &u) != 0 || u > UINT32_MAX) {
            wrong(f, key);
            return;
        }
        bits = (uint32_t)u;
        memcpy(v, &bits, sizeof bits);
        if (!((double)*v >= min && (double)*v <= max)) {
            wrong(f, key);
            *v = none;
        }
    }
}

static void f_i64(io *f, const char *key, int64_t *v, int64_t min, int64_t max)
{
    if (f->out != NULL) {
        if (*v != 0) {
            put_key(f, key);
            buf_put_i64(f->out, *v);
        }
    } else {
        slice s = field(f, key);
        *v = 0;
        if ((s.n > 0 && slice_to_i64(s, v) != 0) || *v < min || *v > max) {
            wrong(f, key);
            *v = min;
        }
    }
}

static void f_int(io *f, const char *key, int *v, int min, int max)
{
    int64_t w = *v;
    f_i64(f, key, &w, min, max);
    *v = (int)w;
}

static void f_u32(io *f, const char *key, uint32_t *v, uint32_t max)
{
    int64_t w = *v;
    f_i64(f, key, &w, 0, max);
    *v = (uint32_t)w;
}

static void f_uns(io *f, const char *key, unsigned *v, unsigned max)
{
    int64_t w = *v;
    f_i64(f, key, &w, 0, max);
    *v = (unsigned)w;
}

static void f_u8(io *f, const char *key, unsigned char *v, int max)
{
    int w = *v;
    f_int(f, key, &w, 0, max);
    *v = (unsigned char)w;
}

static void f_chr(io *f, const char *key, char *v, const char *allowed)
{
    int w = (unsigned char)*v;
    f_int(f, key, &w, 0, 126);
    if (f->out == NULL && w != 0 && strchr(allowed, w) == NULL) {
        wrong(f, key);
        w = 0;
    }
    *v = (char)w;
}

static void put_text(io *f, const char *key, const char *v)
{
    if (*v == '\0')
        return;
    put_key(f, key);
    for (; *v != '\0'; v++) {
        unsigned char b = (unsigned char)*v;
        if (b <= 0x20 || b == '%' || b == 0x7f) {
            buf_putc(f->out, '%');
            put_hex(f->out, b, 2);
        } else
            buf_putc(f->out, *v);
    }
}

/* Into cap bytes with the final 0. lines: line ends and tabs are allowed. */
static void take_text(io *f, const char *key, slice s, char *v, size_t cap, int lines)
{
    size_t i, n = 0;
    for (i = 0; i < s.n; i++) {
        uint64_t b = (unsigned char)s.p[i];
        if (b == '%') {
            if (s.n - i < 3u || slice_to_u64(slice_make(s.p + i + 1u, 2), 16, &b) != 0) {
                wrong(f, key);
                break;
            }
            i += 2u;
        }
        if (n + 1u >= cap || b == 0x7f || (b < 0x20 && !(lines && (b == '\n' || b == '\r' || b == '\t')))) {
            wrong(f, key);
            break;
        }
        v[n++] = (char)(unsigned char)b;
    }
    v[n] = '\0';
    if (!sbxt_is_text(slice_make(v, n))) /* what was written as %E9 */
        wrong(f, key);
}

static void f_str(io *f, const char *key, char *v, size_t cap)
{
    if (f->out != NULL)
        put_text(f, key, v);
    else {
        memset(v, 0, cap);
        take_text(f, key, field(f, key), v, cap, 0);
    }
}

/* A text of any length, or NULL. */
static void f_dyn(io *f, const char *key, char **v, int lines)
{
    if (f->out != NULL) {
        if (*v != NULL)
            put_text(f, key, *v);
    } else {
        slice s = field(f, key);
        *v = NULL;
        if (s.n == 0)
            return;
        *v = malloc(s.n + 1u);
        if (*v == NULL)
            wrong(f, key);
        else
            take_text(f, key, s, *v, s.n + 1u, lines);
    }
}

/* ---- the records ------------------------------------------------------------------- */

static void f_pose(io *f, const char *x, const char *y, const char *h, pose *p)
{
    f_dbl(f, x, &p->p.x, -FAR_OUT, FAR_OUT);
    f_dbl(f, y, &p->p.y, -FAR_OUT, FAR_OUT);
    f_dbl(f, h, &p->h, -720.0, 720.0);
}

static void f_pt(io *f, const char *lat, const char *lon, sbx_pt *p)
{
    f_dbl(f, lat, &p->lat, -90.0, 90.0);
    f_dbl(f, lon, &p->lon, -360.0, 360.0);
}

static void rec_state(io *f, state *st, uint32_t *next_id, char *nav, size_t nav_cap)
{
    f_u32(f, "ms", &st->ms, MS_MAX);
    f_int(f, "open", &st->open, 0, 1);
    f_u64(f, "rng", &st->rng);
    f_u32(f, "next", next_id, ID_MAX);
    f_int(f, "autodel", &st->delete_parked, 0, 1);
    f_int(f, "spacing", &st->spacing, 0, 1);
    f_int(f, "reports", &st->reports, 0, 1);
    f_int(f, "taxi.kt", &st->taxi_kt, 0, SBX_TAXI_KT_MAX);
    f_str(f, "airline", st->airline, sizeof st->airline);
    f_uns(f, "arrivals", &st->arrivals, UINT32_MAX);
    f_uns(f, "departures", &st->departures, UINT32_MAX);
    f_str(f, "nav", nav, nav_cap);
}

static void rec_top(io *f, sidtop *t)
{
    f_str(f, "apt", t->apt, sizeof t->apt);
    f_str(f, "sid", t->sid, sizeof t->sid);
    f_int(f, "ft", &t->ft, SBX_TOP_MIN, SBX_TOP_MAX);
}

/* The wind: a record for itself, and one for each altitude, airport and piece of a forecast. Older versions pass them over. */

static void f_blow(io *f, const char *u, const char *v, const char *gust, const char *vrb, sbx_blow *b)
{
    f_dbl(f, u, &b->w.u, -500.0, 500.0);
    f_dbl(f, v, &b->w.v, -500.0, 500.0);
    f_dbl(f, gust, &b->gust, 0.0, 500.0);
    f_int(f, vrb, &b->vrb, 0, 1);
}

static void rec_wind(io *f, sbx_wind *w)
{
    f_int(f, "real", &w->real, 0, 1);
    f_i64(f, "t0", &w->t0, 0, INT64_C(1) << 40);
    f_int(f, "all", &w->have_all, 0, 1);
    f_blow(f, "u", "v", "gust", "vrb", &w->all);
    f_dbl(f, "ft", &w->all_ft, -2000.0, 30000.0);
}

static void rec_wind_level(io *f, sbx_wind_level *l)
{
    f_dbl(f, "ft", &l->ft, 0.0, 100000.0);
    f_dbl(f, "u", &l->w.u, -500.0, 500.0);
    f_dbl(f, "v", &l->w.v, -500.0, 500.0);
}

static void rec_wind_at(io *f, sbx_wind_station *t)
{
    f_str(f, "icao", t->icao, sizeof t->icao);
    f_pt(f, "lat", "lon", &t->pos);
    f_dbl(f, "ft", &t->ft, -2000.0, 30000.0);
    f_u8(f, "have", &t->have, SBX_BLOW_HAND | SBX_BLOW_REPORT | SBX_BLOW_FREE | SBX_BLOW_WAS);
    f_blow(f, "u", "v", "gust", "vrb", &t->hand);
    f_blow(f, "r.u", "r.v", "r.gust", "r.vrb", &t->report);
    f_i64(f, "at", &t->at, 0, INT64_C(1) << 40);
    if (t->have & SBX_BLOW_WAS) {
        f_blow(f, "w.u", "w.v", "w.gust", "w.vrb", &t->was);
        f_uns(f, "w.ms", &t->was_ms, UINT32_MAX);
    }
}

static void write_wind(buf *out, const sbx_sim *s)
{
    io f;
    sbx_wind w;
    unsigned i, k, n, tile[WIND_TILES_MAX];
    char text[SBX_WG_TILE_TEXT + 1u];
    if (s->st.wind == NULL)
        return;
    w = s->st.wind->w;
    memset(&f, 0, sizeof f);
    f.out = out;
    buf_puts(out, "\nwind");
    rec_wind(&f, &w);
    for (i = 0; i < w.nlevel; i++) {
        buf_puts(out, "\nwind.level");
        rec_wind_level(&f, &w.level[i]);
    }
    for (i = 0; i < w.nst; i++) {
        buf_puts(out, "\nwind.at");
        rec_wind_at(&f, &w.st[i]);
    }
    n = w.real ? wind_tiles(s, tile) : 0;
    for (k = 0; k < 2u; k++)
        for (i = 0; i < n && w.g[k] != NULL; i++) {
            int64_t valid = sbx_windgrid_valid(w.g[k]), made = sbx_windgrid_made(w.g[k]);
            buf_puts(out, "\nwind.map");
            f_i64(&f, "for", &valid, 0, INT64_C(1) << 40);
            f_i64(&f, "made", &made, 0, INT64_C(1) << 40);
            f_uns(&f, "tile", &tile[i], SBX_WG_TILES - 1u);
            sbx_windgrid_tile_write(w.g[k], tile[i], text);
            put_text(&f, "is", text);
        }
}

typedef struct {           /* the forecasts of a file, while it is read */
    sbx_windgrid *g[2];
    unsigned char have[2][SBX_WG_TILES];
} forecasts;

static void read_wind_level(sbx_sim *s, io *f)
{
    sbx_wind_level l;
    sbx_wind *w = wind_edit(s);
    memset(&l, 0, sizeof l);
    rec_wind_level(f, &l);
    if (w == NULL)
        wrong_record(f, WHY_MEMORY);
    else if (f->bad == NULL && sbx_wind_level_set(w, l.ft, l.w) != 0)
        wrong_record(f, WHY_TOO_MANY);
}

static void read_wind_at(sbx_sim *s, io *f)
{
    sbx_wind_station t, *to;
    sbx_wind *w = wind_edit(s);
    memset(&t, 0, sizeof t);
    rec_wind_at(f, &t);
    if (f->bad == NULL && t.icao[0] == '\0')
        wrong(f, "icao");
    if (w == NULL)
        wrong_record(f, WHY_MEMORY);
    else if (f->bad == NULL && w->nst == SBX_WIND_STATIONS)
        wrong_record(f, WHY_TOO_MANY);
    else if (f->bad == NULL && (to = sbx_wind_station_at(w, t.icao, t.pos, t.ft)) != NULL)
        *to = t;
}

static void read_wind_map(io *f, forecasts *g)
{
    int64_t valid = 0, made = 0;
    unsigned tile = 0;
    int k;
    f_i64(f, "for", &valid, 1, INT64_C(1) << 40);
    f_i64(f, "made", &made, 0, INT64_C(1) << 40);
    f_uns(f, "tile", &tile, SBX_WG_TILES - 1u);
    if (f->bad != NULL)
        return;
    for (k = 0; k < 2 && g->g[k] != NULL && sbx_windgrid_valid(g->g[k]) != valid; k++) {
    }
    if (k == 2) {
        wrong_record(f, WHY_TOO_MANY);
        return;
    }
    if (g->g[k] == NULL && (g->g[k] = sbx_windgrid_new(valid)) == NULL) {
        wrong_record(f, WHY_MEMORY);
        return;
    }
    sbx_windgrid_set_made(g->g[k], made);
    if (sbx_windgrid_tile_read(g->g[k], tile, field(f, "is")) != 0)
        wrong(f, "is");
    g->have[k][tile] = 1;
}

/* All is read: the simulation has them. */
static void use_forecasts(sbx_sim *s, forecasts *g)
{
    int k;
    for (k = 0; k < 2 && g->g[k] != NULL; k++) {
        sbx_windgrid_tiles_finish(g->g[k], g->have[k]);
        sbx_sim_wind_grid(s, g->g[k]);
    }
    wind_edited(s);
}

static void forecasts_free(forecasts *g)
{
    sbx_windgrid_drop(g->g[0]);
    sbx_windgrid_drop(g->g[1]);
}

static void rec_wait(io *f, waiting *w, sbx_acdef *d)
{
    static const char *const cmd[SBX_AIR_MAX_DO] = {"do0", "do1", "do2",  "do3",  "do4",  "do5",  "do6",  "do7",
                                                    "do8", "do9", "do10", "do11", "do12", "do13", "do14", "do15"};
    size_t i;
    int n = (int)d->ncmd, unsaid = sbx_acdef_unsaid(d, SBX_AC_UNSAID);
    f_u32(f, "at", &w->at_ms, UINT32_MAX);
    f_int(f, "told", &w->told, 0, 1);
    f_str(f, "callsign", d->callsign, sizeof d->callsign);
    f_str(f, "type", d->type, sizeof d->type);
    f_chr(f, "engine", &d->engine, "PTJH");
    f_chr(f, "rules", &d->rules, "VIDS");
    f_str(f, "dep", d->dep, sizeof d->dep);
    f_str(f, "arr", d->arr, sizeof d->arr);
    f_int(f, "cruise", &d->cruise_ft, -10000, 1000000);
    f_str(f, "route", d->route, sizeof d->route);
    f_str(f, "remarks", d->remarks, sizeof d->remarks);
    f_int(f, "squawk", &d->squawk, 0, 7777);
    f_chr(f, "mode", &d->mode, "NS");
    f_pt(f, "lat", "lon", &d->pos);
    f_int(f, "resolved", &d->resolved, 0, 1);
    f_dbl(f, "alt", &d->alt_ft, -5000.0, 100000.0);
    f_dbl(f, "speed", &d->speed_kt, 0.0, 2000.0);
    f_dbl(f, "heading", &d->heading, -360.0, 720.0);
    f_int(f, "delay", &d->delay_s, 0, INT32_MAX);
    f_int(f, "place", &d->at, SBX_AT_POSITION, SBX_AT_ROUTE);
    f_str(f, "name", d->at_name, sizeof d->at_name);
    f_dbl(f, "nm", &d->at_nm, -10000.0, 10000.0);
    f_dbl(f, "bearing", &d->at_bearing, -360.0, 720.0);
    f_int(f, "have.alt", &d->have_alt, 0, 1);
    f_int(f, "have.speed", &d->have_speed, 0, 1);
    f_int(f, "have.heading", &d->have_heading, 0, 1);
    f_str(f, "note", d->note, sizeof d->note);
    f_int(f, "unsaid", &unsaid, 0, SBX_AC_UNSAID);
    f_dyn(f, "extra", &d->extra, 1);
    f_int(f, "do", &n, 0, (int)SBX_AIR_MAX_DO);
    for (i = 0; i < (size_t)n; i++) {
        f_dyn(f, cmd[i], &d->cmd[i], 0);
        if (f->out == NULL) {
            if (d->cmd[i] == NULL || strlen(d->cmd[i]) > SBX_LINE_MAX) {
                wrong(f, cmd[i]);
                free(d->cmd[i]);
                d->cmd[i] = NULL;
                break;
            }
            d->ncmd = i + 1u;
        }
    }
    if (f->out == NULL) {
        d->unsaid = unsaid | (d->resolved ? SBX_AC_WORKED_OUT : 0);
        sbx_acdef_leave_open(d, unsaid);
    }
}

static void rec_way(io *f, wayreq *r, const net *g)
{
    int ns = (int)g->apt->ns;
    int kind = r->kind == W_PUSH ? 0 : r->kind, push = r->kind == W_PUSH;
    f_int(f, "way", &kind, 0, W_EXIT);
    f_int(f, "push", &push, 0, 1); /* a server that does not know it leaves the aircraft where it is */
    r->kind = push ? W_PUSH : kind;
    if (r->kind == 0)
        return;
    f_pose(f, "way.x", "way.y", "way.h", &r->from);
    f_dbl(f, "way.v", &r->v, 0.0, 2000.0);
    f_int(f, "way.surf", &r->surf, -1, ns - 1);
    f_int(f, "way.parked", &r->parked, 0, 1);
    f_int(f, "way.rw", &r->rw_surf, -1, ns - 1);
    f_int(f, "way.end", &r->rw_end, -1, 1);
    f_u32(f, "way.point", &r->point, g->np > 0 ? (uint32_t)g->np - 1u : 0);
    f_int(f, "way.step", &r->step, -1, 1);
    f_str(f, "way.type", r->type, sizeof r->type);
    f_str(f, "way.path", r->path, sizeof r->path);
}

static void rec_dubins(io *f, dubins *d)
{
    f_pose(f, "path.x", "path.y", "path.h", &d->from);
    f_dbl(f, "path.r", &d->r, 1.0, 1e6);
    f_int(f, "path.d1", &d->d1, -1, 1);
    f_int(f, "path.d2", &d->d2, -1, 1);
    f_dbl(f, "path.a1", &d->a1, 0.0, 720.0);
    f_dbl(f, "path.len", &d->len, 0.0, 4.0 * FAR_OUT);
    f_dbl(f, "path.a2", &d->a2, 0.0, 720.0);
    f_dbl(f, "path.total", &d->total, 0.0, 4.0 * FAR_OUT);
}

/* What the aircraft is, was told, and does. What others read is worked out from it. */
static void rec_ac(io *f, ac *c, const net *g, char flies[8], double way_len[1], unsigned way_holds[1])
{
    int ns = (int)g->apt->ns, st = (int)c->pub.st;
    sbx_ac *p = &c->pub;
    f_u32(f, "id", &p->id, ID_MAX);
    f_str(f, "callsign", p->callsign, sizeof p->callsign);
    f_str(f, "type", p->type, sizeof p->type);
    f_str(f, "flies", flies, 8);
    f_chr(f, "engine", &p->engine, "PTJH");
    f_chr(f, "weight", &p->weight, "SMLH");
    f_chr(f, "rules", &p->rules, "VIDS");
    f_str(f, "dep", p->dep, sizeof p->dep);
    f_str(f, "arr", p->arr, sizeof p->arr);
    f_int(f, "cruise", &p->cruise_ft, -10000, 1000000);
    f_str(f, "route", p->route, sizeof p->route);
    f_str(f, "remarks", p->remarks, sizeof p->remarks);
    f_u32(f, "rev", &p->plan_rev, UINT32_MAX);
    f_int(f, "squawk", &p->squawk, 0, 7777);
    f_int(f, "xpdr", &p->xpdr, SBX_XPDR_STANDBY, SBX_XPDR_IDENT);
    f_dbl(f, "ident", &c->ident_s, -1.0, 3600.0);
    f_u32(f, "jumps", &p->jumps, UINT32_MAX);

    f_pt(f, "lat", "lon", &p->pos);
    f_dbl(f, "x", &c->p.x, -FAR_OUT, FAR_OUT);
    f_dbl(f, "y", &c->p.y, -FAR_OUT, FAR_OUT);
    f_dbl(f, "alt", &p->alt_ft, -5000.0, 100000.0);
    f_dbl(f, "hdg", &p->hdg, 0.0, 360.0);
    f_dbl(f, "track", &p->track, 0.0, 360.0);
    f_dbl(f, "pitch", &p->pitch, -45.0, 45.0);
    f_dbl(f, "bank", &p->bank, -75.0, 75.0);
    f_dbl(f, "gs", &p->gs_kt, 0.0, 1000.0);
    f_dbl(f, "vs", &p->vs_fpm, -20000.0, 20000.0);
    f_dbl(f, "turn", &p->turn_dps, -180.0, 180.0);
    f_int(f, "ground", &p->on_ground, 0, 1);
    f_dbl(f, "felt.u", &c->felt.u, -FELT_MOST, FELT_MOST);
    f_dbl(f, "felt.v", &c->felt.v, -FELT_MOST, FELT_MOST);
    f_dbl(f, "tas", &c->tas_kt, 0.0, 1000.0);
    f_dbl(f, "slip", &c->slip, -180.0, 180.0);
    f_dbl(f, "warm", &c->warm_c, -100.0, 100.0);
    f_int(f, "winds", &c->winds, 0, 1);

    f_int(f, "st", &st, SBX_ST_PARKED, SBX_ST_COUNT - 1);
    p->st = (sbx_status)st;
    f_int(f, "landing", &p->landing, SBX_LAND_FULL_STOP, SBX_LAND_LOW_APP);
    f_int(f, "cleared", &p->cleared_takeoff, 0, 1);
    f_int(f, "traffic", &p->traffic, -1, 1);

    f_dbl(f, "s", &c->s, 0.0, FAR_OUT);
    f_dbl(f, "off.x", &c->off.x, -2000.0, 2000.0);
    f_dbl(f, "off.y", &c->off.y, -2000.0, 2000.0);
    f_uns(f, "held", &c->held, (1u << (SBX_MAX_HOLDS + 1u)) - 1u);
    f_int(f, "stop", &c->stop, 0, 1);
    f_int(f, "surf", &c->surf, -1, ns - 1);
    f_int(f, "stand", &c->at_park, -1, ns - 1);
    f_int(f, "lineup", &c->line_up, 0, 1);
    f_int(f, "nostop", &c->no_stop, 0, 1);
    f_int(f, "taxi.kt", &c->taxi_kt, 0, SBX_TAXI_KT_MAX);
    f_u32(f, "pilot", &c->pilot, UINT32_MAX);
    f_dbl(f, "off.kt", &c->off_kt, -10.0, 10.0);
    f_u32(f, "pass", &c->pass[0], ID_MAX);
    f_u32(f, "pass2", &c->pass[1], ID_MAX);
    f_u32(f, "pass3", &c->pass[2], ID_MAX);
    f_u32(f, "pass4", &c->pass[3], ID_MAX);
    f_u32(f, "behind", &c->behind, ID_MAX);
    f_u32(f, "gives.to", &c->gives_to, ID_MAX);
    f_int(f, "follows", &c->follows, 0, 1);
    f_int(f, "giving", &c->giving, 0, 1);
    f_dbl(f, "gives.still", &c->gives_still, 0.0, 1e9);
    f_dbl(f, "gives.s", &c->gives_s, -1.0, FAR_OUT);
    f_dbl(f, "gives.end", &c->gives_end, -1.0, FAR_OUT);
    f_dbl(f, "gives.from", &c->gives_from, 0.0, FAR_OUT);
    f_dbl(f, "gives.upto", &c->gives_upto, 0.0, FAR_OUT);
    f_int(f, "gives.same", &c->gives_same, 0, 1);
    f_int(f, "gives.later", &c->gives_later, 0, 1);
    f_dbl(f, "gap", &c->gap_s, -1.0, FAR_OUT);
    f_dbl(f, "wait", &c->wait_s, 0.0, 1e9);
    f_dbl(f, "pause", &c->pause_s, -1e6, 1e6);
    f_int(f, "pushed", &c->pushed, 0, 1);
    f_int(f, "stuck", &c->told_stuck, 0, 1);

    f_int(f, "rw", &c->rw_surf, -1, ns - 1);
    f_int(f, "end", &c->rw_end, -1, 1);
    f_int(f, "from.rw", &c->from_rw, 0, 2 * ns);
    f_dbl(f, "acc", &c->roll_acc, 0.0, 100.0);
    f_dbl(f, "dep.hdg", &c->dep_hdg, -1.0, 720.0);
    f_int(f, "dep.turn", &c->dep_turn, -1, 1);
    f_int(f, "land.rw", &c->land_rw, 0, 2 * ns);
    f_str(f, "expects", c->expects, sizeof c->expects);
    f_str(f, "contact", c->pub.contact, sizeof c->pub.contact);
    f_u32(f, "contact.khz", &c->pub.contact_khz, 200000u);
    f_str(f, "clr", c->pub.clr, sizeof c->pub.clr);
    if (f->out == NULL)
        clr_loaded(c);
    f_dbl(f, "dep.alt", &c->dep_alt, -5000.0, 100000.0);
    f_int(f, "exit", &c->exit_side, SBX_TURNOFF_NONE, SBX_TURNOFF_RIGHT);
    c->exit_to++; /* 0, or not there: none */
    f_int(f, "exit.at", &c->exit_to, 0, ns);
    c->exit_to--;
    f_int(f, "lahso", &c->lahso, -1, ns - 1);
    f_int(f, "waits", &c->waiting_go, 0, 1);
    f_dbl(f, "stopgo", &c->sg_s, -1.0, 1e6);
    f_int(f, "abort", &c->abort, 0, 1);
    f_str(f, "then", c->pend, sizeof c->pend);
    f_int(f, "idle", &p->waits, SBX_WAITS_NO, SBX_WAITS_HELD); /* a file without them: from when it is loaded */
    f_u32(f, "idle.since", &p->waits_s, MS_MAX / 1000u);

    {
        int plan = c->nav == NAV_FMS, nav = plan ? NAV_HEADING : c->nav;
        double to = plan ? p->hdg : c->want;
        f_int(f, "nav", &nav, NAV_HEADING, NAV_LIFT);
        f_dbl(f, "want", &to, -720.0, 720.0);
        f_int(f, "fms", &plan, 0, 1);
        if (plan)
            f_dbl(f, "fms.want", &c->want, -720.0, 720.0);
        else
            c->want = to;
        c->nav = plan ? NAV_FMS : nav;
    }
    f_int(f, "want.dir", &c->want_dir, -1, 1);
    f_int(f, "want.told", &c->told_hdg, 0, 1);
    f_int(f, "want.route", &c->pub.rerouted, 0, 1);
    f_dbl(f, "want.alt", &c->hold_alt, -5000.0, 100000.0);
    f_dbl(f, "want.kt", &c->hold_kt, 0.0, 1000.0);
    f_dbl(f, "aim.x", &c->aim.x, -FAR_OUT, FAR_OUT);
    f_dbl(f, "aim.y", &c->aim.y, -FAR_OUT, FAR_OUT);
    f_int(f, "spot", &c->spot, -1, ns - 1);
    if (c->nav == NAV_PATH)
        rec_dubins(f, &c->path);
    f_dbl(f, "path.s", &c->path_s, 0.0, 4.0 * FAR_OUT);
    f_int(f, "man", &c->man, MAN_NONE, MAN_S);
    f_int(f, "man.dir", &c->man_dir, -1, 1);
    f_dbl(f, "man.left", &c->man_left, -360.0, 1e6);
    f_dbl(f, "man.hdg", &c->man_hdg, -720.0, 720.0);
    f_dbl(f, "man.alt", &c->man_alt, -5000.0, 100000.0);
    f_int(f, "man.n", &c->man_n, 0, 10000);
    f_dbl(f, "man.x", &c->man_x, -FAR_OUT, FAR_OUT);
    f_dbl(f, "man.len", &c->man_len, 0.0, FAR_OUT);

    f_int(f, "leg", &c->leg, 0, SBX_ST_COUNT - 1);
    f_int(f, "turning", &c->turning, 0, 1);
    f_int(f, "270", &c->turn_270, 0, 1);
    f_dbl(f, "270.left", &c->turn_left, -720.0, 720.0);
    f_dbl(f, "ps", &c->ps_nm, 0.0, 100.0);
    f_dbl(f, "u.cross", &c->u_cross, -FAR_OUT, FAR_OUT);
    f_dbl(f, "w.down", &c->w_down, -FAR_OUT, FAR_OUT);
    f_dbl(f, "u.base", &c->u_base, -FAR_OUT, FAR_OUT);
    f_int(f, "extend", &c->extend, 0, 1);
    f_int(f, "turnnow", &c->turn_now, 0, 1);
    f_int(f, "want270", &c->want_270, 0, 1);
    f_int(f, "short", &c->short_app, 0, 1);
    f_int(f, "midfield", &c->midfield, 0, 1);
    f_int(f, "around", &c->going_around, 0, 1);
    f_dbl(f, "enter", &c->enter_s, 0.0, 1e9);
    f_u32(f, "after", &c->after, ID_MAX);
    f_int(f, "after.far", &c->after_far, 0, 1);
    f_dbl(f, "after.ft", &c->after_ft, -FAR_OUT, FAR_OUT);
    f_int(f, "counted", &c->counted, 0, 3);
    f_dbl(f, "way.len", way_len, 0.0, FAR_OUT);
    f_uns(f, "way.holds", way_holds, SBX_MAX_HOLDS + 1u);
}

/* ---- flight plans ---------------------------------------------------------------------- */

#define PLACES_MAX 100000u
#define LEGS_MAX 60000u

/* A leg as it is saved: with the numbers of its points, 0 none. */
typedef struct {
    sbx_nav_leg d;
    uint32_t fix, rec, center;
    float crs_true;
    unsigned char sec, gap, put, told_alt, told_spd;
    char via[8];
} legrec;

/* Records that are written once and then named by their number, from 1. */
typedef struct {
    buf text;              /* all of them, as they are saved */
    size_t *from;          /* where each begins, and the end of the last one */
    size_t n, cap;
    uint32_t *slot;        /* where a text would be by its hash, and behind that: its number, 0 free */
    size_t slots;          /* a power of 2, at least twice n */
    int bad;               /* there was no memory */
} numbers;

typedef struct {
    fplan **v;             /* borrowed */
    size_t n, cap;
} plans;

/* Room for n things of that size: 0 or -1. */
static int room(void **v, size_t *cap, size_t n, size_t size)
{
    size_t more = *cap == 0 ? 64u : *cap;
    void *w;
    while (more < n)
        more *= 2u;
    if (more == *cap)
        return 0;
    w = realloc(*v, more * size);
    if (w == NULL)
        return -1;
    *v = w;
    *cap = more;
    return 0;
}

static void numbers_init(numbers *q)
{
    memset(q, 0, sizeof *q);
    buf_init(&q->text, 64u * SBX_FILE_MAX);
}

static void numbers_free(numbers *q)
{
    buf_free(&q->text);
    free(q->from);
    free(q->slot);
}

/* The slot of that text, or the free one it would have. */
static size_t slot_of(const numbers *q, const char *p, size_t len)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < len; i++)
        h = (h ^ (unsigned char)p[i]) * 16777619u;
    for (i = (h ^ h >> 15) & (q->slots - 1u);; i = (i + 1u) & (q->slots - 1u)) {
        uint32_t k = q->slot[i];
        if (k == 0 || (q->from[k] - q->from[k - 1u] == len && memcmp(q->text.p + q->from[k - 1u], p, len) == 0))
            return i;
    }
}

/* What was put behind the others is one more, unless there is the same already: its number. */
static uint32_t number(numbers *q)
{
    size_t begin = q->n > 0 ? q->from[q->n] : 0, i;
    if (q->bad || q->text.err || room((void **)&q->from, &q->cap, q->n + 2u, sizeof *q->from) != 0) {
        q->bad = 1;
        return 0;
    }
    q->from[q->n] = begin;
    if (q->slots < 2u * (q->n + 1u)) {
        size_t slots = q->slots == 0 ? 256u : 2u * q->slots;
        uint32_t *v = calloc(slots, sizeof *v);
        if (v == NULL) {
            q->bad = 1;
            return 0;
        }
        free(q->slot);
        q->slot = v;
        q->slots = slots;
        for (i = 0; i < q->n; i++)
            v[slot_of(q, q->text.p + q->from[i], q->from[i + 1u] - q->from[i])] = (uint32_t)i + 1u;
    }
    i = slot_of(q, q->text.p + begin, q->text.len - begin);
    if (q->slot[i] != 0) {
        q->text.len = begin;
        return q->slot[i];
    }
    q->from[++q->n] = q->text.len;
    q->slot[i] = (uint32_t)q->n;
    return (uint32_t)q->n;
}

static void rec_place(io *f, sbx_nav_pt *p)
{
    f_u8(f, "kind", &p->kind, SBX_NV_KINDS - 1);
    f_str(f, "id", p->id, sizeof p->id);
    f_str(f, "region", p->region, sizeof p->region);
    f_str(f, "apt", p->apt, sizeof p->apt);
    f_str(f, "name", p->name, sizeof p->name);
    f_pt(f, "lat", "lon", &p->pos);
    f_u8(f, "dme", &p->has_dme, 1);
    f_u8(f, "gs", &p->has_gs, 1);
    f_u32(f, "khz", &p->khz, 10000000u);
    f_flt(f, "var", &p->var, -360.0, 360.0, 0.0f);
    f_flt(f, "course", &p->course, -1.0, 360.0, 0.0f);
    f_flt(f, "slope", &p->gs, 0.0, 30.0, 0.0f);
    f_flt(f, "elev", &p->elev_ft, -5000.0, 100000.0, 0.0f);
    f_flt(f, "length", &p->length_ft, 0.0, 100000.0, 0.0f);
    f_flt(f, "tch", &p->tch_ft, 0.0, 1000.0, 0.0f);
    f_int(f, "ta", &p->trans_alt, 0, 100000);
    f_int(f, "tl", &p->trans_level, 0, 100000);
    if (f->out == NULL && p->kind == 0)
        wrong(f, "kind");
}

/* The numbers of a plan's legs, as "1-14,30": n of them, at most FMS_LEGS_MAX, none above most. */
static void f_legs(io *f, uint32_t *v, size_t *n, size_t most)
{
    size_t i, k;
    slice s;
    int more;
    if (f->out != NULL) {
        put_key(f, "legs");
        for (i = 0; i < *n; i = k) {
            for (k = i + 1u; k < *n && v[k] == v[k - 1u] + 1u; k++)
                ;
            if (i > 0)
                buf_putc(f->out, ',');
            buf_put_u64(f->out, v[i]);
            if (k > i + 1u) {
                buf_putc(f->out, '-');
                buf_put_u64(f->out, v[k - 1u]);
            }
        }
        return;
    }
    s = field(f, "legs");
    *n = 0;
    do {
        uint64_t a = 0, b = 0;
        slice one;
        for (i = 0; i < s.n && s.p[i] != ','; i++)
            ;
        one = slice_make(s.p, i);
        more = i < s.n;
        s = slice_drop(s, i + 1u);
        for (k = 0; k < one.n && one.p[k] != '-'; k++)
            ;
        if (slice_to_u64(slice_make(one.p, k), 10, &a) != 0 || slice_to_u64(k < one.n ? slice_drop(one, k + 1u) : one, 10, &b) != 0 || a == 0 ||
            b < a || b > most || b - a >= FMS_LEGS_MAX - *n)
            wrong(f, "legs");
        for (; f->bad == NULL && a <= b; a++)
            v[(*n)++] = (uint32_t)a;
    } while (f->bad == NULL && more);
}

static void rec_plan(io *f, fplan *p, uint32_t *rwy, uint32_t *there, size_t places)
{
    f_str(f, "dep", p->dep, sizeof p->dep);
    f_str(f, "arr", p->arr, sizeof p->arr);
    f_str(f, "sid", p->sid, sizeof p->sid);
    f_str(f, "sid.trans", p->sid_trans, sizeof p->sid_trans);
    f_str(f, "star", p->star, sizeof p->star);
    f_str(f, "star.trans", p->star_trans, sizeof p->star_trans);
    f_str(f, "app", p->app, sizeof p->app);
    f_str(f, "app.trans", p->app_trans, sizeof p->app_trans);
    f_chr(f, "app.type", &p->app_type, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789");
    f_str(f, "from", p->rwy_dep, sizeof p->rwy_dep);
    f_str(f, "to", p->rwy_arr, sizeof p->rwy_arr);
    f_flt(f, "var", &p->var, -360.0, 360.0, 0.0f);
    f_u32(f, "rwy", rwy, (uint32_t)places);
    f_u32(f, "there", there, (uint32_t)places);
}

/* What is worked out from the legs (fplan_finish) is not in it. */
static void rec_leg(io *f, legrec *l, size_t places)
{
    sbx_nav_leg *d = &l->d;
    uint32_t flags = d->flags;
    char turn = (char)d->turn;
    f_u8(f, "term", &d->term, SBX_PT_COUNT - 1);
    f_u8(f, "sec", &l->sec, FSEC_COUNT - 1);
    f_str(f, "via", l->via, sizeof l->via);
    f_u32(f, "fix", &l->fix, (uint32_t)places);
    f_u32(f, "rec", &l->rec, (uint32_t)places);
    f_u32(f, "center", &l->center, (uint32_t)places);
    f_chr(f, "turn", &turn, "LR");
    f_u32(f, "flags", &flags, 2u * SBX_NL_STEP - 1u);
    f_flt(f, "theta", &d->theta, -1.0, 360.0, -1.0f);
    f_flt(f, "rho", &d->rho, -1.0, 10000.0, -1.0f);
    f_flt(f, "course", &d->course, -1.0, 360.0, -1.0f);
    f_flt(f, "true", &l->crs_true, -1.0, 360.0, -1.0f);
    f_flt(f, "dist", &d->dist, -1.0, 10000.0, -1.0f);
    f_flt(f, "radius", &d->radius, 0.0, 10000.0, 0.0f);
    f_flt(f, "slope", &d->vangle, -30.0, 30.0, 0.0f);
    f_flt(f, "rnp", &d->rnp, 0.0, 100.0, 0.0f);
    f_u8(f, "alt", &d->alt, SBX_ALT_GLIDE);
    f_int(f, "alt1", &d->alt1, -5000, 100000);
    f_int(f, "alt2", &d->alt2, -5000, 100000);
    f_u8(f, "put", &l->put, FPUT_ALL);
    f_u8(f, "alt.told", &l->told_alt, 1);
    f_u8(f, "spd", &d->spd, SBX_SPD_LEAST);
    f_int(f, "kt", &d->kt, 0, 2000);
    f_u8(f, "spd.told", &l->told_spd, 1);
    f_u8(f, "gap", &l->gap, FGAP_TOLD);
    if (f->out != NULL)
        return;
    if (d->term == 0)
        wrong(f, "term");
    d->turn = (unsigned char)turn;
    d->flags = (uint16_t)flags;
}

/* A piece of the path: "lat,lon,course,length,radius,direction". */
static void f_seg(io *f, const char *key, fseg *g)
{
    double *v[5];
    size_t i;
    v[0] = &g->p.lat, v[1] = &g->p.lon, v[2] = &g->h, v[3] = &g->len, v[4] = &g->r;
    if (f->out != NULL) {
        put_key(f, key);
        for (i = 0; i < 5; i++) {
            uint64_t bits;
            memcpy(&bits, v[i], sizeof bits);
            put_hex(f->out, bits, 16);
            buf_putc(f->out, ',');
        }
        buf_putc(f->out, g->dir > 0 ? 'R' : g->dir < 0 ? 'L' : '0');
    } else {
        static const double most[5] = {90.0, 360.0, 720.0, 4.0 * FAR_OUT, 4.0 * FAR_OUT};
        slice s = field(f, key);
        if (s.n != 5u * 17u + 1u) {
            wrong(f, key);
            return;
        }
        for (i = 0; i < 5; i++) {
            uint64_t bits = 0;
            if (slice_to_u64(slice_make(s.p + 17u * i, 16), 16, &bits) != 0 || s.p[17u * i + 16u] != ',')
                wrong(f, key);
            memcpy(v[i], &bits, sizeof bits);
            if (!(*v[i] >= (i < 3 ? -most[i] : 0.0) && *v[i] <= most[i])) {
                wrong(f, key);
                *v[i] = 0.0;
            }
        }
        g->dir = s.p[85] == 'R' ? 1 : s.p[85] == 'L' ? -1 : 0;
        if ((g->dir != 0) != (g->r > 0.0))
            wrong(f, key);
    }
}

/* What it keeps while it flies one, or of what it was told without one. */
static void rec_fms(io *f, ac *c, const net *g, fplan *const *q, size_t nq)
{
    static const char *const seg[FSEG_MAX] = {"fms.p0", "fms.p1", "fms.p2", "fms.p3", "fms.p4", "fms.p5", "fms.p6", "fms.p7", "fms.p8", "fms.p9"};
    fmsstate *m = &c->fms;
    uint32_t plan = 0;
    int i, n;
    for (i = 0; f->out != NULL && c->plan != NULL && (size_t)i < nq; i++)
        if (q[i] == c->plan)
            plan = (uint32_t)i + 1u;
    f_u32(f, "fms.plan", &plan, (uint32_t)nq);
    if (f->out == NULL && plan > 0)
        c->plan = fplan_keep(q[plan - 1u]);
    n = c->plan != NULL ? (int)c->plan->n : 0;
    f_int(f, "fms.leg", &m->leg, 0, n);
    f_int(f, "fms.how", &m->how, 0, FHOW_COUNT - 1);
    f_dbl(f, "fms.crs", &m->crs, -360.0, 720.0);
    f_int(f, "fms.pieces", &m->way.n, 0, FSEG_MAX);
    for (i = 0; i < m->way.n; i++)
        f_seg(f, seg[i], &m->way.v[i]);
    f_int(f, "fms.ends", &m->way.end, 0, FEND_NEVER);
    f_int(f, "fms.skip", &m->way.skip, 0, 1);
    f_int(f, "fms.before", &m->way.before, 0, 1);
    f_dbl(f, "fms.to.alt", &m->way.alt, -5000.0, 100000.0);
    f_int(f, "fms.piece", &m->seg, 0, m->way.n > 0 ? m->way.n - 1 : 0);
    f_dbl(f, "fms.s", &m->s, -FAR_OUT, 4.0 * FAR_OUT);
    f_dbl(f, "fms.off.s", &m->off_s, 0.0, 1e9);
    f_int(f, "fms.put", &m->put, 0, n);
    f_int(f, "fms.put.n", &m->put_n, 0, m->put);
    f_int(f, "fms.chosen", &m->chosen, 0, n);
    f_int(f, "fms.join", &m->join, 0, 1);
    f_dbl(f, "fms.waited", &m->wait_s, 0.0, 1e9);
    f_int(f, "fms.loose", &m->loose, 0, 1);
    f_int(f, "fms.hold", &m->hold_n, 0, 1000000);
    f_int(f, "fms.hold.out", &m->hold_out, 0, 2);
    f_u32(f, "fms.efc", &m->efc_ms, UINT32_MAX);
    f_dbl(f, "fms.over", &m->over_ft, 0.0, 1e6);
    f_dbl(f, "fms.offset", &m->offset_ft, -1e6, 1e6);
    f_dbl(f, "fms.off.now", &m->off_now, -1e6, 1e6);
    f_int(f, "fms.vnav", &m->vnav, 0, VNAV_GLIDE);
    f_dbl(f, "fms.level", &m->level, -5000.0, 100000.0);
    f_dbl(f, "fms.goal", &m->goal, -5000.0, 100000.0);
    f_dbl(f, "fms.top", &m->top, 0.0, 100000.0);
    f_int(f, "fms.filed", &m->filed, 0, FFILED_DOWN);
    f_int(f, "fms.alt.how", &m->alt_how, 0, FALT_SLOW);
    f_dbl(f, "fms.rate", &m->rate, 0.0, 10000.0);
    f_int(f, "fms.unable", &m->unable, 0, n);
    f_int(f, "fms.spd", &m->spd_kind, 0, FSPD_COUNT - 1);
    f_int(f, "fms.spd.leg", &m->spd_leg, 0, n);
    f_dbl(f, "fms.spd.nm", &m->spd_nm, 0.0, 10000.0);
    f_dbl(f, "fms.mach", &m->mach, 0.0, 5.0);
    f_dbl(f, "fms.limit", &m->limit, 0.0, 2000.0);
    f_int(f, "fms.no.limits", &m->no_limits, 0, 1);
    f_int(f, "fms.cleared", &m->cleared, 0, 2);
    f_int(f, "fms.told", &m->told, 0, FTOLD_ALL);
    f_dbl(f, "fms.slope", &m->tan_gp, 0.0, 0.6);
    f_int(f, "fms.circle", &m->circle, 0, (int)g->apt->ns);
    f_int(f, "fms.circle.end", &m->circle_end, 0, 1);
    f_int(f, "fms.around", &m->around, 0, 1);
    if (f->out == NULL && ((c->nav == NAV_FMS && (c->plan == NULL || c->pub.on_ground)) || (m->join && c->plan == NULL)))
        wrong(f, "fms");
    if (f->out == NULL && m->circle > 0 && net_runway(g, m->circle - 1) == NULL)
        wrong(f, "fms.circle");
}

/* What it saw of the law at the last look, so that it goes on in the same way. */
static void rec_law(io *f, lawful *w)
{
    f_u32(f, "law.next", &w->next_ms, UINT32_MAX);
    f_int(f, "law.lifted", &w->lifted, 0, 1);
    f_dbl(f, "law.kt", &w->kt, 0.0, 1000.0);
    f_dbl(f, "law.then", &w->then, 0.0, 1000.0);
    f_dbl(f, "law.then.ft", &w->then_ft, 0.0, 1e6);
    f_dbl(f, "law.stay", &w->stay, -5000.0, 100000.0);
}

static void rec_later(io *f, later *l)
{
    f_u32(f, "at", &l->at_ms, UINT32_MAX);
    f_u32(f, "id", &l->id, ID_MAX);
    f_int(f, "first", &l->first, 0, 1);
    f_int(f, "wait", &l->on.kind, WAIT_TIME, WAIT_COUNT - 1); /* what `at` waits for */
    f_int(f, "report", &l->on.report, 0, 1);
    f_dbl(f, "value", &l->on.value, 0.0, 100000.0);
    f_str(f, "name", l->on.name, sizeof l->on.name);
    f_pt(f, "lat", "lon", &l->on.pos);
    f_int(f, "side", &l->on.side, -1, 1);
    f_dbl(f, "near", &l->on.near_nm, 0.0, 100000.0);
}

/* ---- writing ------------------------------------------------------------------------- */

/* An airport without its file is written anew, and what is read from that has
 * its surfaces in another order and no points that say nothing. Aircraft are
 * saved with the numbers that surfaces and points have there. */
typedef struct {
    sbx_apt a;
    net g;
    int have;
} rewritten;

static int new_surf(const net *g, const rewritten *r, int surf)
{
    const sbx_surface *o;
    double best = 1e18;
    size_t i;
    int at = -1;
    if (!r->have || surf < 0)
        return surf;
    o = &g->apt->s[surf];
    for (i = 0; i < r->a.ns; i++) {
        const sbx_surface *q = &r->a.s[i];
        double d;
        if (q->kind != o->kind || strcmp(q->name, o->name) != 0 || q->npt == 0 || o->npt == 0)
            continue;
        d = sbx_dist_ft(q->pt[0], o->pt[0]) + sbx_dist_ft(q->pt[q->npt - 1u], o->pt[o->npt - 1u]);
        if (d < best) { /* parts of a taxiway have one name */
            best = d;
            at = (int)i;
        }
    }
    return at;
}

/* The same for one end of a runway: 1 + 2 * surface + end, or 0. */
static int new_rw(const net *g, const rewritten *r, int rw)
{
    int surf = rw > 0 ? new_surf(g, r, (rw - 1) / 2) : -1;
    return surf >= 0 ? 1 + 2 * surf + (rw - 1) % 2 : 0;
}

static uint32_t new_point(const net *g, const rewritten *r, uint32_t point)
{
    int surf;
    size_t i, at = 0;
    double best = 1e18;
    if (!r->have || point >= g->np)
        return point;
    surf = new_surf(g, r, g->surf[point]);
    if (surf < 0)
        return 0;
    for (i = r->g.first[surf]; i < r->g.first[surf + 1]; i++) {
        double d = sbx_dist_ft(r->a.s[surf].pt[i - r->g.first[surf]], g->apt->s[g->surf[point]].pt[point - g->first[g->surf[point]]]);
        if (d < best) {
            best = d;
            at = i;
        }
    }
    return (uint32_t)at;
}

static int write_airport(const sbx_sim *s, buf *out, rewritten *r)
{
    buf text;
    int rc = -1;
    memset(r, 0, sizeof *r);
    if (s->apt_text.len > 0) {
        buf_puts(out, "\nairport bytes=");
        buf_put_u64(out, s->apt_text.len);
        buf_putc(out, '\n');
        buf_put_slice(out, buf_slice(&s->apt_text));
        return 0;
    }
    buf_init(&text, SBX_FILE_MAX);
    if (sbx_airport_write(&s->apt, &text) == 0 && sbx_airport_read(buf_slice(&text), &r->a, NULL, NULL) == 0) {
        if (net_make(&r->g, &r->a) == 0) {
            r->have = 1;
            buf_puts(out, "\nairport bytes=");
            buf_put_u64(out, text.len);
            buf_putc(out, '\n');
            buf_put_slice(out, buf_slice(&text));
            rc = 0;
        } else
            sbx_apt_free(&r->a);
    }
    buf_free(&text);
    return rc;
}

/* The number of that point, which is written if it was not before. 0: none. */
static uint32_t write_place(numbers *q, const sbx_nav_pt *p)
{
    io f;
    sbx_nav_pt t;
    if (p->kind == 0)
        return 0;
    memset(&f, 0, sizeof f);
    f.out = &q->text;
    t = *p;
    buf_puts(&q->text, "\nplace");
    rec_place(&f, &t);
    return number(q);
}

static uint32_t write_leg(numbers *q, numbers *at, const fleg *l)
{
    io f;
    legrec r;
    memset(&f, 0, sizeof f);
    memset(&r, 0, sizeof r);
    f.out = &q->text;
    r.d = l->d;
    r.fix = write_place(at, &l->fix);
    r.rec = write_place(at, &l->rec);
    r.center = write_place(at, &l->center);
    r.crs_true = l->crs_true;
    r.sec = l->sec;
    r.gap = l->gap;
    r.put = l->put;
    r.told_alt = l->told_alt;
    r.told_spd = l->told_spd;
    memcpy(r.via, l->via, sizeof r.via);
    buf_puts(&q->text, "\nleg");
    rec_leg(&f, &r, UINT32_MAX);
    return number(q);
}

/* The flight plans of all aircraft, before those, and which is which. 0 or -1. */
static int write_plans(buf *out, const sbx_sim *s, plans *q)
{
    numbers at, legs;
    buf text;
    io f;
    size_t i, k;
    int rc = 0;
    memset(q, 0, sizeof *q);
    memset(&f, 0, sizeof f);
    numbers_init(&at);
    numbers_init(&legs);
    buf_init(&text, 64u * SBX_FILE_MAX);
    f.out = &text;
    for (i = 0; rc == 0 && i < s->st.n; i++) {
        fplan *p = s->st.a[i].plan;
        fplan h;
        uint32_t v[FMS_LEGS_MAX], rwy, there;
        if (p == NULL || s->st.a[i].dead)
            continue;
        for (k = 0; k < q->n && q->v[k] != p; k++)
            ;
        if (k < q->n)
            continue;
        rc = room((void **)&q->v, &q->cap, q->n + 1u, sizeof *q->v);
        if (rc != 0)
            break;
        q->v[q->n++] = p;
        for (k = 0; k < p->n; k++)
            v[k] = write_leg(&legs, &at, &p->v[k]);
        k = p->n;
        h = *p;
        rwy = write_place(&at, &p->rwy);
        there = write_place(&at, &p->there);
        buf_puts(&text, "\nplan");
        f_legs(&f, v, &k, UINT32_MAX);
        rec_plan(&f, &h, &rwy, &there, UINT32_MAX);
    }
    if (at.bad || legs.bad || text.err || at.n > PLACES_MAX || legs.n > LEGS_MAX)
        rc = -1;
    if (rc == 0) {
        buf_put_slice(out, buf_slice(&at.text));
        buf_put_slice(out, buf_slice(&legs.text));
        buf_put_slice(out, buf_slice(&text));
    }
    numbers_free(&at);
    numbers_free(&legs);
    buf_free(&text);
    return rc;
}

int sbx_sim_save(const sbx_sim *s, buf *out)
{
    io f;
    size_t i;
    rewritten n;
    plans q;
    int rc;
    if (!s->have_apt)
        return -1;
    memset(&f, 0, sizeof f);
    f.out = out;
    buf_puts(out, SAVE_HEAD);
    buf_put_i64(out, SAVE_VERSION);
    if (write_airport(s, out, &n) != 0)
        return -1;
    buf_puts(out, "\nstate");
    {
        state st = s->st;
        uint32_t next = s->next_id;
        char nav[sizeof s->nav_name];
        copy_str(nav, sizeof nav, s->nav_name);
        rec_state(&f, &st, &next, nav, sizeof nav);
    }
    for (i = 0; i < s->st.ntop; i++) {
        sidtop t = s->st.top[i];
        buf_puts(out, "\ntop");
        rec_top(&f, &t);
    }
    write_wind(out, s);
    for (i = 0; i < s->st.nw; i++) {
        waiting w = s->st.w[i];
        buf_puts(out, w.def->d.at == SBX_AT_ROUTE || (w.def->d.at == SBX_AT_FIX && w.def->d.at_nm < 0.0) ? "\nwait.route"
                      : w.def->d.at == SBX_AT_FIX                                                     ? "\nwait.fix"
                                                                                                      : "\nwait");
        rec_wait(&f, &w, &w.def->d);
    }
    rc = write_plans(out, s, &q);
    for (i = 0; i < s->st.n; i++) {
        ac c = s->st.a[i];
        char flies[8];
        wayreq r;
        double len = c.way != NULL ? c.way->len : 0.0;
        unsigned holds = c.way != NULL ? c.way->nhold : 0;
        if (c.dead)
            continue;
        memset(&r, 0, sizeof r);
        if (c.way != NULL)
            r = c.way->req;
        c.surf = new_surf(&s->g, &n, c.surf);
        c.at_park = new_surf(&s->g, &n, c.at_park);
        c.rw_surf = new_surf(&s->g, &n, c.rw_surf);
        c.from_rw = new_rw(&s->g, &n, c.from_rw);
        c.land_rw = new_rw(&s->g, &n, c.land_rw);
        c.lahso = new_surf(&s->g, &n, c.lahso);
        c.exit_to = new_surf(&s->g, &n, c.exit_to);
        c.spot = new_surf(&s->g, &n, c.spot);
        c.fms.circle = c.fms.circle > 0 ? new_surf(&s->g, &n, c.fms.circle - 1) + 1 : 0;
        r.surf = new_surf(&s->g, &n, r.surf);
        r.rw_surf = new_surf(&s->g, &n, r.rw_surf);
        if (r.kind == W_EXIT)
            r.point = new_point(&s->g, &n, r.point);
        copy_str(flies, sizeof flies, c.t->icao);
        buf_puts(out, "\naircraft");
        rec_ac(&f, &c, &s->g, flies, &len, &holds);
        rec_way(&f, &r, &s->g);
        rec_fms(&f, &c, &s->g, q.v, q.n);
        rec_law(&f, &c.law);
    }
    free(q.v);
    for (i = 0; i < s->st.nl; i++) {
        later l = s->st.l[i];
        buf_puts(out, "\nlater");
        rec_later(&f, &l);
        put_text(&f, "line", l.line->text);
    }
    buf_puts(out, "\nend\n");
    if (n.have) {
        net_free(&n.g);
        sbx_apt_free(&n.a);
    }
    return out->err || rc != 0 ? -1 : 0;
}

/* ---- reading ------------------------------------------------------------------------- */

static int is_kind(const net *g, int surf, sbx_kind kind)
{
    return surf < 0 || g->apt->s[surf].kind == kind;
}

static int rolling(sbx_status st)
{
    return st == SBX_ST_TAKEOFF || st == SBX_ST_LANDING || st == SBX_ST_STOPPED;
}

/* Do the parts fit together? NULL, or what does not. */
static const char *check_ac(const sbx_sim *s, const ac *c)
{
    const net *g = &s->g;
    const sbx_ac *p = &c->pub;
    size_t i;
    sbx_pt at = sbx_from_xy(&g->pl, c->p);
    int air = p->st == SBX_ST_DEPARTING || p->st == SBX_ST_FLYING || (p->st >= SBX_ST_UPWIND && p->st <= SBX_ST_FINAL);
    if (p->id == 0 || (s->st.n > 1u && p->id <= s->st.a[s->st.n - 2u].pub.id))
        return "id";
    if (fabs(at.lat) > 90.0 || fabs(at.lon) > 360.0)
        return "x";
    if (!callsign_form(p->callsign))
        return "callsign";
    for (i = 0; i + 1u < s->st.n; i++)
        if (strcmp(s->st.a[i].pub.callsign, p->callsign) == 0)
            return "callsign";
    if (p->on_ground == air)
        return "st";
    if (!is_kind(g, c->at_park, SBX_PARKING) || !is_kind(g, c->spot, SBX_PARKING))
        return "stand";
    if ((c->rw_surf >= 0) != (c->rw_end >= 0) || (c->rw_surf >= 0 && net_runway(g, c->rw_surf) == NULL))
        return "rw";
    if (c->lahso >= 0 && net_runway(g, c->lahso) == NULL)
        return "lahso";
    if (!is_kind(g, c->exit_to, SBX_TAXIWAY))
        return "exit.at";
    if (rolling(p->st) && c->rw_surf < 0)
        return "rw";
    if (!p->on_ground) {
        if (p->alt_ft < fmin(sim_field(s), fms_ground(s, c))) /* it may be landing at another airport */
            return "alt";
        if (c->nav == NAV_LEG || c->nav == NAV_PATH) {
            if (c->rw_surf < 0)
                return "rw";
            if (c->leg < SBX_ST_UPWIND || c->leg > SBX_ST_FINAL)
                return "leg";
        }
        if (c->man == MAN_S && (c->nav != NAV_LEG || c->man_len < 100.0))
            return "man";
    }
    return NULL;
}

/* The line it was driving along. One that cannot be made, or is another now
 * (made by another version), is not used: it takes the same instruction from
 * where it is, or stops there. */
static void way_again(sbx_sim *s, ac *c, const wayreq *r, double len, unsigned holds)
{
    char err[400];
    way *w = NULL;
    waypt q;
    long work = WAY_WORK_MAX;
    int ok = 0;
    if (r->kind != 0) {
        w = way_plan(&s->g, r, &work, s->cfg.lang, err, sizeof err);
        if (w != NULL && c->pub.on_ground && fabs(w->len - len) < 1.0 && w->nhold == holds && c->s <= w->len + 1.0) {
            way_at(w, c->s, &c->wi, &q);
            ok = sbx_xy_dist(q.p, c->p) < 1500.0 && (r->rw_surf < 0 || c->rw_surf >= 0 || c->s > w->s_off) &&
                 stop_ft(ac_fps(c), 8.0) < w->len - c->s + 20.0;
        }
        if (ok) {
            c->way = w;
            w->no = ++s->ways;
            if (fabs(q.p.x + c->off.x - c->p.x) + fabs(q.p.y + c->off.y - c->p.y) > 1e-6) { /* made anew from a rounded airport: not a jump */
                c->off.x = c->p.x - q.p.x;
                c->off.y = c->p.y - q.p.y;
            }
            c->held &= (1u << holds) - 1u;
            return;
        }
        way_drop(w);
    }
    c->way = NULL;
    c->held = 0;
    c->s = 0.0;
    c->off.x = c->off.y = 0.0;
    c->gap_s = -1.0;
    if ((r->kind == W_TAXI || r->kind == W_PUSH) && r->rw_surf < 0 && c->pub.on_ground &&
        (c->pub.st == SBX_ST_TAXI || c->pub.st == SBX_ST_HOLD_SHORT || c->pub.st == SBX_ST_FOLLOW || (c->pub.st == SBX_ST_HOLD && c->stop))) {
        wayreq now;
        int stop = c->stop;
        ground_make_req(s, c, &now);
        now.kind = r->kind; /* a server that plans pushbacks in another way: from where it is now */
        now.v = now.kind == W_PUSH ? 0.0 : now.v;
        copy_str(now.path, sizeof now.path, r->path);
        work = WAY_WORK_MAX;
        w = way_plan(&s->g, &now, &work, s->cfg.lang, err, sizeof err);
        if (w != NULL) {
            c->pub.gs_kt = fmin(c->pub.gs_kt, sqrt(2.0 * 8.0 * (w->len + 19.0)) / KT); /* a file can say any speed: it has to stop there, as above */
            ground_drive(s, c, w);
            c->stop = stop;
            c->pub.st = stop ? SBX_ST_HOLD : SBX_ST_TAXI;
            return;
        }
    }
    if (c->pub.on_ground && !rolling(c->pub.st) && !(c->pub.st == SBX_ST_PARKED && r->kind == 0) &&
        !(r->kind == 0 && (c->pub.st == SBX_ST_POSITION || c->pub.st == SBX_ST_CLEAR || c->pub.st == SBX_ST_HOLD))) {
        c->pub.st = SBX_ST_HOLD;
        c->pub.cleared_takeoff = c->line_up = 0;
        c->pub.gs_kt = 0.0;
        c->pub.turn_dps = 0.0;
    }
}

/* The flight plans of a file. */
typedef struct {
    sbx_nav_pt *at;
    legrec *leg;
    fplan **v;             /* with a reference each */
    size_t nat, nleg, n, cap_at, cap_leg, cap;
} planning;

static void planning_free(planning *g)
{
    size_t i;
    for (i = 0; i < g->n; i++)
        fplan_drop(g->v[i]);
    free(g->v);
    free(g->at);
    free(g->leg);
}

static void read_place(io *f, planning *g)
{
    sbx_nav_pt p;
    memset(&p, 0, sizeof p);
    rec_place(f, &p);
    if (f->bad != NULL)
        return;
    if (g->nat >= PLACES_MAX)
        wrong_record(f, WHY_TOO_MANY);
    else if (room((void **)&g->at, &g->cap_at, g->nat + 1u, sizeof *g->at) != 0)
        wrong_record(f, WHY_MEMORY);
    else
        g->at[g->nat++] = p;
}

static void read_leg(io *f, planning *g)
{
    legrec l;
    memset(&l, 0, sizeof l);
    rec_leg(f, &l, g->nat);
    if (f->bad != NULL)
        return;
    if (g->nleg >= LEGS_MAX)
        wrong_record(f, WHY_TOO_MANY);
    else if (room((void **)&g->leg, &g->cap_leg, g->nleg + 1u, sizeof *g->leg) != 0)
        wrong_record(f, WHY_MEMORY);
    else
        g->leg[g->nleg++] = l;
}

static void use_place(const planning *g, uint32_t i, sbx_nav_pt *to)
{
    if (i > 0)
        *to = g->at[i - 1u];
}

static void read_plan(sbx_sim *s, io *f, planning *g)
{
    fdraft d;
    fplan *p = NULL;
    uint32_t v[FMS_LEGS_MAX], rwy = 0, there = 0;
    size_t i, n = 0;
    fdraft_init(&d, NULL);
    f_legs(f, v, &n, g->nleg);
    rec_plan(f, &d.h, &rwy, &there, g->nat);
    if (f->bad != NULL)
        return;
    if (g->n >= s->cfg.max_aircraft) { /* a few bytes make a long one */
        wrong_record(f, WHY_TOO_MANY);
        return;
    }
    use_place(g, rwy, &d.h.rwy);
    use_place(g, there, &d.h.there);
    for (i = 0; i < n; i++) {
        const legrec *r = &g->leg[v[i] - 1u];
        fleg *l = fdraft_add(&d, d.n);
        if (l == NULL)
            break;
        l->d = r->d;
        use_place(g, r->fix, &l->fix);
        use_place(g, r->rec, &l->rec);
        use_place(g, r->center, &l->center);
        l->crs_true = r->crs_true;
        l->sec = r->sec;
        l->gap = r->gap;
        l->put = r->put;
        l->told_alt = r->told_alt;
        l->told_spd = r->told_spd;
        memcpy(l->via, r->via, sizeof l->via);
    }
    s->looks = NAV_WORK_MAX;
    if (i == n)
        p = fdraft_plan(s, &d);
    fdraft_free(&d);
    if (p == NULL || room((void **)&g->v, &g->cap, g->n + 1u, sizeof *g->v) != 0) {
        fplan_drop(p);
        wrong_record(f, WHY_MEMORY);
        return;
    }
    g->v[g->n++] = p;
}

static int read_ac(sbx_sim *s, io *f, const planning *g)
{
    ac *c = sim_new_ac(s);
    char flies[8] = "";
    wayreq r;
    const char *why;
    double len = 0.0;
    unsigned holds = 0;
    if (c == NULL) {
        wrong_record(f, WHY_TOO_MANY);
        return -1;
    }
    memset(&r, 0, sizeof r);
    rec_ac(f, c, &s->g, flies, &len, &holds);
    rec_way(f, &r, &s->g);
    rec_fms(f, c, &s->g, g->v, g->n);
    rec_law(f, &c->law);
    if (f->bad != NULL)
        return -1;
    c->t = sbx_type_like(flies, c->pub.engine, c->pub.weight);
    why = check_ac(s, c);
    if (why == NULL && r.kind == W_EXIT && (r.step == 0 || net_runway(&s->g, r.rw_surf) == NULL || r.rw_end < 0))
        why = "way.rw";
    if (why == NULL && r.kind == W_TAXI && r.rw_surf >= 0 && (net_runway(&s->g, r.rw_surf) == NULL || r.rw_end < 0))
        why = "way.rw";
    if (why != NULL) {
        wrong(f, why);
        return -1;
    }
    if (c->pub.on_ground)
        air_land(c);
    if (air_blows(c))
        air_set(c, clampd(c->tas_kt, c->t->engine != 'H' ? 0.6 * c->t->min_kt : 0.0, 1.5 * c->t->cruise_kt + 100.0), -1.0);
    else {
        if (!c->pub.on_ground && c->t->engine != 'H')
            c->pub.gs_kt = fmax(c->pub.gs_kt, 0.6 * c->t->min_kt);
        c->pub.gs_kt = fmin(c->pub.gs_kt, 1.5 * c->t->cruise_kt + 100.0);
    }
    way_again(s, c, &r, len, holds);
    s->ahead = WAY_WORK_MAX;
    ac_refresh(s, c);
    return 0;
}

static int read_wait(sbx_sim *s, io *f)
{
    waiting w;
    waitdef *q = calloc(1, sizeof *q);
    memset(&w, 0, sizeof w);
    if (q == NULL) {
        wrong_record(f, WHY_MEMORY);
        return -1;
    }
    q->by.refs = 1;
    rec_wait(f, &w, &q->d);
    if (f->bad != NULL) {
        waitdef_drop(q);
        return -1;
    }
    if (sim_wait_for(s, q, w.at_ms) != 0) {
        wrong_record(f, WHY_TOO_MANY);
        return -1;
    }
    s->st.w[s->st.nw - 1u].told = w.told;
    return 0;
}

static int read_later(sbx_sim *s, io *f)
{
    later l;
    char line[SBX_LINE_MAX + 1];
    memset(&l, 0, sizeof l);
    rec_later(f, &l);
    f_str(f, "line", line, sizeof line);
    if (f->bad == NULL && l.id != 0 && sim_get(s, l.id) == NULL)
        wrong(f, "id");
    if (f->bad == NULL && sim_later(s, l.id, l.at_ms, line, l.first) != 0)
        wrong_record(f, WHY_TOO_MANY);
    if (f->bad == NULL)
        s->st.l[s->st.nl - 1u].on = l.on;
    return f->bad == NULL ? 0 : -1;
}

/* The next line, with its record's name taken off. 0 at the end. */
static int next_record(slice *text, char name[16], slice *rec)
{
    size_t n = 0, k = 0;
    while (n < text->n && text->p[n] != '\n')
        n++;
    if (n == text->n)
        return 0; /* every line ends */
    *rec = slice_make(text->p, n);
    *text = slice_drop(*text, n + 1u);
    if (rec->n > 0 && rec->p[rec->n - 1u] == '\r')
        rec->n--;
    while (k < rec->n && rec->p[k] != ' ')
        k++;
    copy_str(name, 16, "?");
    if (k < 15u) {
        memcpy(name, rec->p, k);
        name[k] = '\0';
    }
    *rec = slice_drop(*rec, k + 1u);
    return 1;
}

/* What is wrong with a record, and which one it is. */
static void say_damaged(const io *f, const char *name, int number, text_lang l, char *err, size_t cap)
{
    char key[40];
    if (f->why == WHY_TOO_MANY)
        text_snprintf(err, cap, TL(l, sweatbox_load_damaged_too_many), name, number);
    else if (f->why == WHY_MEMORY)
        text_snprintf(err, cap, TL(l, sweatbox_load_damaged_no_memory), name, number);
    else {
        snprintf(key, sizeof key, "%.*s", (int)strcspn(f->bad, "\n"), f->bad);
        text_snprintf(err, cap, TL(l, sweatbox_load_damaged), name, key, number);
    }
    sbxt_mend(err, cap);
}

static void read_top(sbx_sim *t, io *f)
{
    sidtop q;
    char stem[SBX_SID_STEM + 1];
    memset(&q, 0, sizeof q);
    rec_top(f, &q);
    sbx_sid_stem(q.sid, stem);
    if (q.apt[0] == '\0')
        wrong(f, "apt");
    else if (stem[0] == '\0' || strcmp(stem, q.sid) != 0)
        wrong(f, "sid");
    if (f->bad == NULL && fms_set_top(t, q.apt, q.sid, q.ft) != 0)
        wrong_record(f, WHY_TOO_MANY);
}

static int read_all(sbx_sim *t, slice text, uint32_t *next, planning *g, forecasts *w, char *err, size_t cap)
{
    text_lang l = t->cfg.lang;
    slice line = {"", 0}, rest;
    char name[16];
    int version = 0, seen_state = 0, records = 1, rc;
    sbx_apt a;
    buf own;
    uint64_t bytes = 0;
    io f;
    if (!slice_has_prefix(text, SAVE_HEAD) || !next_record(&text, name, &line)) {
        copy_str(err, cap, TL(l, sweatbox_load_not_session));
        return -1;
    }
    if (!sbxt_is_text(text)) {
        copy_str(err, cap, TL(l, sweatbox_load_not_text));
        return -1;
    }
    rest = slice_drop(line, strlen(SAVE_HEAD) - strlen("openfsd "));
    if (slice_to_int(rest, 1, 1000000, &version) != 0 || version != SAVE_VERSION) {
        copy_str(err, cap, version > 0 && version < SAVE_VERSION ? TL(l, sweatbox_load_too_old) : TL(l, sweatbox_load_too_new));
        return -1;
    }
    if (!next_record(&text, name, &line) || strcmp(name, "airport") != 0 || !slice_has_prefix(line, "bytes=") ||
        slice_to_u64(slice_drop(line, 6), 10, &bytes) != 0 || bytes >= text.n) {
        copy_str(err, cap, TL(l, sweatbox_load_no_airport));
        return -1;
    }
    if (sbx_airport_read(slice_make(text.p, (size_t)bytes), &a, NULL, NULL) != 0) {
        copy_str(err, cap, TL(l, sweatbox_load_bad_airport));
        return -1;
    }
    buf_init(&own, SBX_FILE_MAX);
    buf_put(&own, text.p, (size_t)bytes);
    rc = sim_use_airport(t, &a, &own);
    if (rc != 0 || t->apt_text.err) {
        copy_str(err, cap, net_error(rc, l));
        return -1;
    }
    text = slice_drop(text, (size_t)bytes + 1u);
    while (next_record(&text, name, &line)) {
        records++;
        if (strcmp(name, "end") == 0) {
            if (!seen_state)
                break;
            use_forecasts(t, w);
            return 0;
        }
        memset(&f, 0, sizeof f);
        f.rec = line;
        if (strcmp(name, "state") == 0) {
            rec_state(&f, &t->st, next, t->nav_name, sizeof t->nav_name);
            if (t->st.ms % SBX_STEP_MS != 0)
                wrong(&f, "ms");
            seen_state = 1;
        } else if (strcmp(name, "top") == 0) {
            read_top(t, &f);
        } else if (strcmp(name, "wind") == 0) {
            sbx_wind *x = wind_edit(t);
            if (x != NULL)
                rec_wind(&f, x);
        } else if (strcmp(name, "wind.level") == 0)
            read_wind_level(t, &f);
        else if (strcmp(name, "wind.at") == 0)
            read_wind_at(t, &f);
        else if (strcmp(name, "wind.map") == 0)
            read_wind_map(&f, w);
        else if (strcmp(name, "wait") == 0 || strcmp(name, "wait.fix") == 0 || strcmp(name, "wait.route") == 0)
            read_wait(t, &f);
        else if (strcmp(name, "aircraft") == 0)
            read_ac(t, &f, g);
        else if (strcmp(name, "place") == 0)
            read_place(&f, g);
        else if (strcmp(name, "plan") == 0)
            read_plan(t, &f, g);
        else if (strcmp(name, "leg") == 0)
            read_leg(&f, g);
        else if (strcmp(name, "later") == 0)
            read_later(t, &f);
        if (f.bad != NULL) {
            say_damaged(&f, name, records, l, err, cap);
            return -1;
        }
    }
    copy_str(err, cap, TL(l, sweatbox_load_not_complete));
    return -1;
}

/* The place of the aircraft with that id, from 1; 0: none has it. */
static uint32_t small_id(const state *st, uint32_t id)
{
    size_t i;
    for (i = 0; i < st->n; i++)
        if (st->a[i].pub.id == id)
            return (uint32_t)i + 1u;
    return 0;
}

/* Ids from 1 on, in the same order: an aircraft to come has to get a higher
 * one, and that one has to fit a saved session too. */
static void small_ids(state *st)
{
    size_t i, k, n = 0;
    for (i = 0; i < st->n; i++) {
        st->a[i].behind = small_id(st, st->a[i].behind);
        st->a[i].gives_to = small_id(st, st->a[i].gives_to);
        st->a[i].after = small_id(st, st->a[i].after);
        for (k = 0; k < PASS_MAX; k++)
            st->a[i].pass[k] = small_id(st, st->a[i].pass[k]);
    }
    for (i = 0; i < st->nl; i++)
        st->l[i].id = small_id(st, st->l[i].id);
    for (i = 0; i < st->n; i++)
        st->a[i].pub.id = (uint32_t)++n;
}

/* A copy with '?' for every byte that belongs to no character: a text that was cut in the middle of one is no reason to lose a whole
 * session. NULL: no memory. */
static char *mended(slice text)
{
    slice s = text;
    char *made = text.n > 0 ? malloc(text.n) : NULL;
    if (made == NULL)
        return NULL;
    memcpy(made, text.p, text.n);
    while (s.n > 0) {
        size_t k = sbxt_char(s);
        if (k == 0)
            made[text.n - s.n] = '?';
        s = slice_drop(s, k > 0 ? k : 1u);
    }
    return made;
}

int sbx_sim_load(sbx_sim *s, slice text, char *err, size_t cap)
{
    sbx_sim_config cfg = s->cfg;
    sbx_sim *t;
    uint32_t next = 1, shift, last = 0;
    size_t i, k;
    state st;
    planning g;
    forecasts w;
    char *whole = sbxt_is_text(text) ? NULL : mended(text);
    int rc;
    if (cap > 0)
        err[0] = '\0';
    cfg.say = NULL;
    t = sbx_sim_new(&cfg);
    if (t == NULL) {
        copy_str(err, cap, TL(s->cfg.lang, sweatbox_load_no_memory));
        free(whole);
        return -1;
    }
    memset(&g, 0, sizeof g);
    memset(&w, 0, sizeof w);
    t->plans = s->plans; /* a number is not given again either */
    rc = read_all(t, whole != NULL ? slice_make(whole, text.n) : text, &next, &g, &w, err, cap);
    free(whole);
    planning_free(&g);
    forecasts_free(&w);
    if (rc != 0) {
        sbx_sim_free(t);
        return -1;
    }
    /* An id is never given again: with aircraft before these, these get new ones. */
    shift = s->next_id - 1u;
    if (t->st.n > 0)
        last = t->st.a[t->st.n - 1u].pub.id;
    if (next <= last)
        next = last + 1u;
    if (shift > ID_MAX / 2u) {
        copy_str(err, cap, TL(s->cfg.lang, sweatbox_load_too_many_before));
        sbx_sim_free(t);
        return -1;
    }
    if (next + shift > ID_MAX / 2u) { /* no session gets there by itself */
        small_ids(&t->st);
        next = (uint32_t)t->st.n + 1u;
    }
    for (i = 0; i < t->st.n; i++) {
        ac *c = &t->st.a[i];
        c->pub.id += shift;
        c->behind += c->behind != 0 ? shift : 0;
        c->gives_to += c->gives_to != 0 ? shift : 0;
        c->after += c->after != 0 ? shift : 0;
        for (k = 0; k < PASS_MAX; k++)
            c->pass[k] += c->pass[k] != 0 ? shift : 0;
        if (s->cfg.callsign_free != NULL && !s->cfg.callsign_free(s->cfg.ud, c->pub.callsign)) {
            for (k = 0; k < s->st.n && strcmp(s->st.a[k].pub.callsign, c->pub.callsign) != 0; k++)
                ;
            c->dead = k == s->st.n;
        }
    }
    for (i = 0; i < t->st.nl; i++)
        t->st.l[i].id += t->st.l[i].id != 0 ? shift : 0;
    /* From here on nothing fails. */
    state_clear(&s->st);
    s->plans = t->plans;
    st = t->st;
    memset(&t->st, 0, sizeof t->st);
    sbx_sim_take_airport(s, t, err, cap);
    s->st = st;
    if (t->nav_name[0] != '\0' && strcmp(t->nav_name, s->nav_name) != 0)
        sbx_sim_set_nav(s, NULL, t->nav_name); /* it was flown with other data: whoever has that gives it */
    sbx_sim_free(t);
    s->next_id = next + shift;
    s->st.paused = 1;
    for (i = 0; i < s->st.n; i++)
        if (s->st.a[i].dead)
            sim_say(s, SBX_SAY_NOTICE, &s->st.a[i], TL(s->cfg.lang, sweatbox_notice_left_out), s->st.a[i].pub.callsign);
    sim_remove_dead(s);
    for (i = 0; i < s->st.n; i++)
        ac_refresh(s, &s->st.a[i]); /* with the navigation data that this one has */
    give_way_loaded(s);
    sim_waits(s);
    return 0;
}
