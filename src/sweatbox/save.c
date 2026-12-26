/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A session as text, and back.
 *
 *   openfsd sweatbox session 1
 *   airport bytes=N      N bytes in openfsd's airport format, then a line end
 *   state ...
 *   wait ...             a scenario's aircraft still to come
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
 * was made from (wayreq) and made again.
 *
 * What is read comes from a file: every value has its limits, every index is
 * checked, and nothing of the session there changes before all of it is good. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/internal.h"
#include "text/sweatbox.h"

#define SAVE_HEAD "openfsd sweatbox session "
#define SAVE_VERSION 2 /* 1 was never in a release */
#define FAR_OUT 1e9 /* ft: more than all the way round. An airport's file can have a point anywhere */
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

static void rec_state(io *f, state *st, uint32_t *next_id)
{
    f_u32(f, "ms", &st->ms, MS_MAX);
    f_int(f, "open", &st->open, 0, 1);
    f_u64(f, "rng", &st->rng);
    f_u32(f, "next", next_id, ID_MAX);
    f_int(f, "autodel", &st->delete_parked, 0, 1);
    f_int(f, "spacing", &st->spacing, 0, 1);
    f_int(f, "reports", &st->reports, 0, 1);
    f_str(f, "airline", st->airline, sizeof st->airline);
    f_uns(f, "arrivals", &st->arrivals, UINT32_MAX);
    f_uns(f, "departures", &st->departures, UINT32_MAX);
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
    f_int(f, "place", &d->at, SBX_AT_POSITION, SBX_AT_RADIAL);
    f_str(f, "name", d->at_name, sizeof d->at_name);
    f_dbl(f, "nm", &d->at_nm, 0.0, 10000.0);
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
    f_u32(f, "pass", &c->pass[0], ID_MAX);
    f_u32(f, "pass2", &c->pass[1], ID_MAX);
    f_u32(f, "pass3", &c->pass[2], ID_MAX);
    f_u32(f, "pass4", &c->pass[3], ID_MAX);
    f_u32(f, "behind", &c->behind, ID_MAX);
    f_dbl(f, "gap", &c->gap_s, -1.0, FAR_OUT);
    f_dbl(f, "wait", &c->wait_s, 0.0, 1e9);
    f_dbl(f, "pause", &c->pause_s, -1e6, 1e6);
    f_int(f, "pushed", &c->pushed, 0, 1);
    f_int(f, "stuck", &c->told_stuck, 0, 1);

    f_int(f, "rw", &c->rw_surf, -1, ns - 1);
    f_int(f, "end", &c->rw_end, -1, 1);
    f_dbl(f, "acc", &c->roll_acc, 0.0, 100.0);
    f_dbl(f, "dep.hdg", &c->dep_hdg, -1.0, 720.0);
    f_dbl(f, "dep.alt", &c->dep_alt, -5000.0, 100000.0);
    f_int(f, "exit", &c->exit_side, SBX_TURNOFF_NONE, SBX_TURNOFF_RIGHT);
    f_int(f, "lahso", &c->lahso, -1, ns - 1);
    f_int(f, "waits", &c->waiting_go, 0, 1);
    f_dbl(f, "stopgo", &c->sg_s, -1.0, 1e6);
    f_int(f, "abort", &c->abort, 0, 1);
    f_str(f, "then", c->pend, sizeof c->pend);

    f_int(f, "nav", &c->nav, NAV_HEADING, NAV_LIFT);
    f_dbl(f, "want", &c->want, -720.0, 720.0);
    f_int(f, "want.dir", &c->want_dir, -1, 1);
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
    f_int(f, "counted", &c->counted, 0, 3);
    f_dbl(f, "way.len", way_len, 0.0, FAR_OUT);
    f_uns(f, "way.holds", way_holds, SBX_MAX_HOLDS + 1u);
}

static void rec_later(io *f, later *l)
{
    f_u32(f, "at", &l->at_ms, UINT32_MAX);
    f_u32(f, "id", &l->id, ID_MAX);
    f_int(f, "first", &l->first, 0, 1);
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

int sbx_sim_save(const sbx_sim *s, buf *out)
{
    io f;
    size_t i;
    rewritten n;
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
        rec_state(&f, &st, &next);
    }
    for (i = 0; i < s->st.nw; i++) {
        waiting w = s->st.w[i];
        buf_puts(out, "\nwait");
        rec_wait(&f, &w, &w.def->d);
    }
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
        c.lahso = new_surf(&s->g, &n, c.lahso);
        c.spot = new_surf(&s->g, &n, c.spot);
        r.surf = new_surf(&s->g, &n, r.surf);
        r.rw_surf = new_surf(&s->g, &n, r.rw_surf);
        if (r.kind == W_EXIT)
            r.point = new_point(&s->g, &n, r.point);
        copy_str(flies, sizeof flies, c.t->icao);
        buf_puts(out, "\naircraft");
        rec_ac(&f, &c, &s->g, flies, &len, &holds);
        rec_way(&f, &r, &s->g);
    }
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
    return out->err ? -1 : 0;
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
    if (rolling(p->st) && c->rw_surf < 0)
        return "rw";
    if (!p->on_ground) {
        if (p->alt_ft < sim_field(s))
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
 * (made by another version), is not used: it stops where it is. */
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
    if (c->pub.on_ground && !rolling(c->pub.st) && !(c->pub.st == SBX_ST_PARKED && r->kind == 0) &&
        !(r->kind == 0 && (c->pub.st == SBX_ST_POSITION || c->pub.st == SBX_ST_CLEAR || c->pub.st == SBX_ST_HOLD))) {
        c->pub.st = SBX_ST_HOLD;
        c->pub.cleared_takeoff = c->line_up = 0;
        c->pub.gs_kt = 0.0;
        c->pub.turn_dps = 0.0;
    }
}

static int read_ac(sbx_sim *s, io *f)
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
    if (!c->pub.on_ground && c->t->engine != 'H')
        c->pub.gs_kt = fmax(c->pub.gs_kt, 0.6 * c->t->min_kt);
    c->pub.gs_kt = fmin(c->pub.gs_kt, 1.5 * c->t->cruise_kt + 100.0);
    way_again(s, c, &r, len, holds);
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

static int read_all(sbx_sim *t, slice text, uint32_t *next, char *err, size_t cap)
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
            return 0;
        }
        memset(&f, 0, sizeof f);
        f.rec = line;
        if (strcmp(name, "state") == 0) {
            rec_state(&f, &t->st, next);
            if (t->st.ms % SBX_STEP_MS != 0)
                wrong(&f, "ms");
            seen_state = 1;
        } else if (strcmp(name, "wait") == 0)
            read_wait(t, &f);
        else if (strcmp(name, "aircraft") == 0)
            read_ac(t, &f);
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
        for (k = 0; k < PASS_MAX; k++)
            st->a[i].pass[k] = small_id(st, st->a[i].pass[k]);
    }
    for (i = 0; i < st->nl; i++)
        st->l[i].id = small_id(st, st->l[i].id);
    for (i = 0; i < st->n; i++)
        st->a[i].pub.id = (uint32_t)++n;
}

int sbx_sim_load(sbx_sim *s, slice text, char *err, size_t cap)
{
    sbx_sim_config cfg = s->cfg;
    sbx_sim *t;
    uint32_t next = 1, shift, last = 0;
    size_t i, k;
    state st;
    if (cap > 0)
        err[0] = '\0';
    cfg.say = NULL;
    t = sbx_sim_new(&cfg);
    if (t == NULL) {
        copy_str(err, cap, TL(s->cfg.lang, sweatbox_load_no_memory));
        return -1;
    }
    if (read_all(t, text, &next, err, cap) != 0) {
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
    st = t->st;
    memset(&t->st, 0, sizeof t->st);
    sbx_sim_take_airport(s, t, err, cap);
    s->st = st;
    sbx_sim_free(t);
    s->next_id = next + shift;
    s->st.paused = 1;
    for (i = 0; i < s->st.n; i++)
        if (s->st.a[i].dead)
            sim_say(s, SBX_SAY_NOTICE, &s->st.a[i], TL(s->cfg.lang, sweatbox_notice_left_out), s->st.a[i].pub.callsign);
    sim_remove_dead(s);
    return 0;
}
