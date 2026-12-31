/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The commands (cmd.h has the table): what each one asks of the aircraft, and
 * when it cannot be done. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "sweatbox/obey.h"
#include "text/sweatbox.h"

#define IDENT_S 20.0
#define SKIP_MAX_S 1800
#define IN_MAX_S 86400

static text_lang lang(const call *k) { return k->s->cfg.lang; }

/* ---- words ----------------------------------------------------------------------- */

static int blank(char c)
{
    return c == ' ' || c == '\t';
}

const char *next_word(const char *p, char *out, size_t cap)
{
    size_t n = 0, k = 0;
    while (blank(*p))
        p++;
    for (; p[n] != '\0' && !blank(p[n]); n++)
        if (k + 1u < cap)
            out[k++] = p[n];
    if (cap > 0) {
        out[k] = '\0';
        if (k < n)
            sbxt_mend(out, cap);
    }
    p += n;
    while (blank(*p))
        p++;
    return p;
}

int word_num(const char *w, double min, double max, double *out)
{
    double v;
    char lead[40];
    if (w[0] == '.' && strlen(w) < sizeof lead - 1u) { /* ".5" */
        lead[0] = '0';
        copy_str(lead + 1, sizeof lead - 1u, w);
        w = lead;
    }
    if (slice_to_double(slice_cstr(w), &v) != 0 || !(v >= min && v <= max))
        return -1;
    *out = v;
    return 0;
}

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
    if (k->out != NULL && k->s->looks >= 0) /* else what it did not find is not worth telling: too_much */
        k->out(k->ctx, text);
}

static int no_because(call *k, const char *why)
{
    tell(k, "%s", why);
    return -1;
}

static int no(call *k, text_ref why) { return no_because(k, text_get(lang(k), why)); }

/* The same, with what the aircraft is doing now in front. Not for a command that has waited: what several
 * aircraft answer to it is told once, and has to be the same for that. */
static int no_now(call *k, text_ref why)
{
    if (k->s->queued)
        return no(k, why);
    tell(k, TL(lang(k), sweatbox_refused_now), k->c->pub.status, text_get(lang(k), why));
    return -1;
}

static int too_long(call *k)
{
    tell(k, TL(lang(k), sweatbox_refused_too_long), SBX_LINE_MAX);
    return -1;
}

/* The same, with the command itself in the example: "A heading is 0 to 360, for example: fh 120". */
#define NO_EXAMPLE(k, why) (tell((k), TL(lang(k), why), (k)->cmd->name), -1)

/* A heading as the operator says it, magnetic: 0..360. */
static int heading(const call *k, const char *w, double *true_deg)
{
    int v;
    if (slice_to_int(slice_cstr(w), 0, 360, &v) != 0)
        return -1;
    *true_deg = to_true(k->s, v);
    return 0;
}

static double agl(const call *k)
{
    return k->c->pub.alt_ft - sim_field(k->s);
}

static int airborne(const ac *c)
{
    return !c->pub.on_ground;
}

/* Landing or about to: on final or on the way there. */
static int arriving(const ac *c)
{
    return airborne(c) && (c->nav == NAV_LEG || c->nav == NAV_PATH);
}

/* On the ground, with a landing or takeoff in progress. */
static int rolling(const ac *c)
{
    return c->pub.on_ground && c->way == NULL && (c->pub.st == SBX_ST_LANDING || c->pub.st == SBX_ST_TAKEOFF);
}

static const char *runway_of(const call *k)
{
    return k->c->rw_surf >= 0 ? rw_name(&k->s->f->g, k->c->rw_surf, k->c->rw_end) : "";
}

int sim_same_line(const sbx_sim *s, const said_at *w) { return w->line == s->lines + 1u && w->ms == s->st.ms; }

void obey_said(const call *k, said_at *w)
{
    w->line = k->s->lines + 1u;
    w->ms = k->s->st.ms;
}

/* Leaves whatever it flew, and does not sink any further, unless it was given an altitude just now. */
static void break_off(call *k)
{
    ac *c = k->c;
    double low = sim_field(k->s) + 500.0;
    if (c->nav == NAV_LEG || c->nav == NAV_PATH || c->nav == NAV_SPOT) {
        int down = c->leg == SBX_ST_FINAL || c->leg == SBX_ST_BASE || c->nav == NAV_SPOT || c->pub.vs_fpm < -200.0;
        if (down && !c->fms.given)
            c->hold_alt = fmax(floor(c->pub.alt_ft / 100.0 + 0.5) * 100.0, low);
        pattern_leave(c);
        c->pub.st = SBX_ST_FLYING;
    }
    c->man = MAN_NONE;
}

void obey_say(call *k, const char *text) { tell(k, "%s", text); }
int obey_no(call *k, text_ref why) { return no(k, why); }
int obey_no_now(call *k, text_ref why) { return no_now(k, why); }
void obey_break_off(call *k) { break_off(k); }

int obey_refuse(call *k, const char *fmt, ...)
{
    char text[SAY_MAX];
    va_list ap;
    va_start(ap, fmt);
    text_vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    return no_because(k, text);
}

/* ---- on the ground ------------------------------------------------------------------ */

/* On final, or on its way there. */
static int to_land(const ac *c)
{
    return on_final(c) || (c->nav == NAV_PATH && c->leg == SBX_ST_FINAL && airborne(c));
}

static int do_taxi(call *k)
{
    ac *c = k->c;
    char note[sizeof c->way->note] = "", path[SBX_LINE_MAX + 1];
    unsigned i;
    if (airborne(c) && !to_land(c))
        return no_now(k, TR(sweatbox_refused_taxi_when));
    if (c->pub.st == SBX_ST_TAKEOFF)
        return no_now(k, TR(sweatbox_refused_taxi_takeoff));
    if ((airborne(c) || rolling(c)) && c->pub.landing != SBX_LAND_FULL_STOP)
        return no(k, TR(sweatbox_refused_taxi_full_stop));
    if (strlen(k->args) > SBX_LINE_MAX)
        return too_long(k);
    if (ground_read(k->s, c, k->args, path, k->err, sizeof k->err) != 0)
        return no_because(k, k->err);
    if (!airborne(c) && c->way != NULL && sim_same_line(k->s, &c->let_said)) /* "cross runway 16, taxi via b" */
        for (i = 0; i < c->way->nhold; i++) {
            const wayhold *h = &c->way->hold[i];
            size_t n = strlen(path);
            if (h->surf >= 0 && !(h->flags & H_DEPARTURE) && !(c->held & (1u << i)) && h->s >= c->s - 1.0 && n + strlen(h->name) + 8u < sizeof path &&
                k->s->f->apt.s[h->surf].kind == SBX_RUNWAY)
                snprintf(path + n, sizeof path - n, " CROSS %s", h->name);
        }
    if (airborne(c)) {
        if (ground_taxi_then(k->s, c, path, k->err, sizeof k->err, note, sizeof note) != 0)
            return no_because(k, k->err);
        give_way_no_more(c);
        if (note[0] != '\0')
            tell(k, "%s", note);
        return 0;
    }
    if (ground_taxi(k->s, c, path, k->err, sizeof k->err, note, sizeof note) != 0)
        return no_because(k, k->err);
    if (c->pub.st == SBX_ST_STOPPED || c->pub.st == SBX_ST_CLEAR)
        c->pub.st = SBX_ST_TAXI;
    give_way_no_more(c);
    c->waiting_go = 0;
    c->lahso = c->pub.st == SBX_ST_LANDING ? c->lahso : -1;
    if (note[0] != '\0')
        tell(k, "%s", note);
    return 0;
}

static int do_push(call *k)
{
    ac *c = k->c;
    if (airborne(c) || c->pub.st == SBX_ST_LANDING || c->pub.st == SBX_ST_TAKEOFF || c->pub.st == SBX_ST_STOPPED)
        return no_now(k, TR(sweatbox_refused_push_when));
    if (ac_fps(c) > 0.5)
        return no_now(k, TR(sweatbox_refused_push_moving));
    if (strlen(k->args) > SBX_LINE_MAX)
        return too_long(k);
    if (ground_push(k->s, c, k->args, k->err, sizeof k->err) != 0)
        return no_because(k, k->err);
    give_way_no_more(c);
    c->waiting_go = 0;
    return 0;
}

static int do_lahso(call *k);
static int can_lahso(call *k);
static int do_hs(call *k);

/* The words that mean nothing in front of the name of a runway or taxiway. */
static const char *behind_words(const call *k, const char *p)
{
    char w[16];
    for (;;) {
        const char *next = next_word(p, w, sizeof w);
        copy_upper(w, sizeof w, w);
        if ((strcmp(w, "OF") != 0 && strcmp(w, "THE") != 0 && strcmp(w, "RUNWAY") != 0 && strcmp(w, "TAXIWAY") != 0) || *next == '\0' ||
            sbx_apt_find(&k->s->f->apt, SBX_TAXIWAY, w, NULL) >= 0)
            return p;
        p = next;
    }
}

/* "hold short of 16", "hs b": it goes on along its way, up to there. */
static int hold_short(call *k, const char *names);

/* "hold short" and nothing else: of the next runway on its way. Without one it stops where it is. */
static int hold_short_next(call *k)
{
    ac *c = k->c;
    const way *w = c->way != NULL && c->way->req.kind == W_TAXI ? c->way : NULL;
    const char *next;
    double from = c->s;
    char name[SBX_NAME_MAX + 2];
    if (airborne(c) || c->line_up || c->pub.cleared_takeoff || c->pub.st == SBX_ST_TAKEOFF || c->pub.st == SBX_ST_POSITION)
        return do_hs(k);
    if (c->stop)
        return no(k, TR(sweatbox_refused_holding_already));
    if (at_hold(c) >= 0)
        return no_now(k, TR(sweatbox_refused_standing_already));
    if (c->pend[0] != '\0') {
        ground_ahead(k->s, c);
        w = c->then;
        from = 0.0;
    }
    next = w != NULL ? ground_next_runway(&k->s->f->g, use_ends(k->s, k->s->at), w, from) : NULL;
    if (next != NULL) {
        copy_str(name, sizeof name, next);
        if (hold_short(k, name) != 0)
            return -1;
        tell(k, TL(lang(k), sweatbox_answer_short_of), name);
        return 0;
    }
    if (c->way == NULL || c->pub.st == SBX_ST_LANDING)
        return no_now(k, TR(sweatbox_refused_not_taxiing));
    c->stop = 1;
    tell(k, "%s", TL(lang(k), sweatbox_answer_short_here));
    return 0;
}

static int hold_short(call *k, const char *names)
{
    ac *c = k->c;
    int lands = airborne(c) || c->pub.st == SBX_ST_LANDING;
    char w[SBX_NAME_MAX + 2];
    int route = c->pend[0] != '\0' || c->exit_to >= 0 || (c->way != NULL && c->way->req.kind == W_TAXI); /* it knows where it goes then */
    k->args = behind_words(k, names);
    if (k->args[0] == '\0')
        return do_hs(k);
    if (strlen(k->args) > SBX_LINE_MAX)
        return too_long(k);
    (void)next_word(k->args, w, sizeof w);
    if (lands && ((!route && sbx_apt_find(&k->s->f->apt, SBX_TAXIWAY, w, NULL) < 0) || can_lahso(k))) /* "cleared to land, hold short of 34" */
        return do_lahso(k);
    if (!lands && c->way == NULL)
        return no_now(k, TR(sweatbox_refused_not_taxiing));
    if (ground_hold_short(k->s, c, k->args, k->err, sizeof k->err) != 0)
        return no_because(k, k->err);
    return 0;
}

static int do_hold(call *k)
{
    ac *c = k->c;
    char w[16];
    const char *rest = next_word(k->args, w, sizeof w);
    copy_upper(w, sizeof w, w);
    if (strcmp(w, "SHORT") == 0 && *rest == '\0' && !airborne(c))
        return hold_short_next(k);
    if ((strcmp(w, "SHORT") == 0 || (!airborne(c) && strcmp(w, "AT") == 0)) && (*rest != '\0' || !airborne(c)))
        return hold_short(k, rest);
    if (airborne(c))
        return nav_hold(k);
    if (w[0] != '\0' && strcmp(w, "POSITION") != 0 && strcmp(w, "HERE") != 0 && strcmp(w, "THERE") != 0)
        return hold_short(k, k->args);
    if (c->way == NULL || c->pub.st == SBX_ST_LANDING)
        return no_now(k, TR(sweatbox_refused_not_taxiing));
    if (c->stop)
        return no(k, TR(sweatbox_refused_holding_already));
    if (at_hold(c) >= 0)
        return no_now(k, TR(sweatbox_refused_standing_already));
    c->stop = 1;
    return 0;
}

/* It holds short of a runway, and its way off the one it landed on goes no further than onto that. */
static int no_way_over(call *k, const wayhold *h)
{
    if (!(h->flags & H_ENDS) || k->c->way->req.kind != W_EXIT || k->c->pend[0] != '\0')
        return 0;
    tell(k, TL(lang(k), sweatbox_refused_cross_no_way), h->name, h->name);
    return 1;
}

static int do_res(call *k)
{
    ac *c = k->c;
    int h = airborne(c) ? -1 : at_hold(c);
    if (airborne(c))
        return no_now(k, TR(sweatbox_refused_not_on_ground));
    if (c->pub.st == SBX_ST_STOPPED && c->lahso >= 0) {
        c->lahso = -1;
        c->waiting_go = 0;
        c->pub.st = SBX_ST_LANDING;
        c->pause_s = 5.0;
        return 0;
    }
    if (c->stop) {
        c->stop = 0;
        return 0;
    }
    if (h >= 0) {
        if (c->way->hold[h].flags & H_DEPARTURE)
            return no(k, TR(sweatbox_refused_at_departure_runway));
        if (no_way_over(k, &c->way->hold[h]))
            return -1;
        c->held &= ~(1u << h);
        return 0;
    }
    if (c->gives_to != 0) {
        give_way_no_more(c);
        return 0;
    }
    if (c->pub.st == SBX_ST_FOLLOW) {
        const ac *o = sim_get(k->s, c->behind);
        if (o == NULL)
            return no(k, TR(sweatbox_refused_waiting_behind_traffic));
        tell(k, TL(lang(k), sweatbox_refused_waiting_behind), o->pub.callsign);
        return -1;
    }
    return no_now(k, TR(sweatbox_refused_not_holding));
}

static int do_cross(call *k)
{
    ac *c = k->c;
    char w[SBX_NAME_MAX + 2];
    int surf, i, dep = 0;
    next_word(k->args, w, sizeof w);
    if (w[0] == '\0')
        return no(k, TR(sweatbox_refused_cross_what));
    if (airborne(c) && (i = nav_cross(k)) != NAV_NOT)
        return i;
    surf = sbx_apt_find(&k->s->f->apt, SBX_RUNWAY, w, NULL);
    if (surf < 0)
        surf = sbx_apt_find(&k->s->f->apt, SBX_TAXIWAY, w, NULL);
    if (surf < 0)
        surf = sbx_apt_find(&k->s->f->apt, SBX_HOLD, w, NULL);
    if (surf < 0) {
        tell(k, TL(lang(k), sweatbox_refused_cross_unknown), w);
        return -1;
    }
    surf = k->s->f->g.head[surf];
    if (c->pub.on_ground && c->pub.st == SBX_ST_STOPPED && c->lahso >= 0 && k->s->f->g.head[c->lahso] == surf)
        return do_res(k);
    if (c->pub.on_ground && c->way != NULL)
        for (i = 0; i < (int)c->way->nhold; i++) {
            const wayhold *h = &c->way->hold[i];
            if (!(c->held & (1u << i)) || h->surf < 0 || k->s->f->g.head[h->surf] != surf || h->s < c->s - 1.0)
                continue;
            if (h->flags & H_DEPARTURE) {
                dep = 1;
                continue;
            }
            if (no_way_over(k, h))
                return -1;
            c->held &= ~(1u << i);
            obey_said(k, &c->let_said);
            return 0;
        }
    if (ground_cross_later(k->s, c, surf, &dep) == 0)
        return 0;
    if (dep)
        return no(k, TR(sweatbox_refused_at_departure_runway));
    tell(k, TL(lang(k), sweatbox_refused_cross_not_there), w);
    return -1;
}

static int do_nostop(call *k)
{
    ac *c = k->c;
    if (!(on_final(c) || (c->pub.on_ground && (c->pub.st == SBX_ST_LANDING || c->pub.st == SBX_ST_CLEARING))))
        return no_now(k, TR(sweatbox_refused_not_landing));
    c->no_stop = 1;
    return 0;
}

static int do_pass(call *k)
{
    ac *c = k->c;
    if (airborne(c) || c->way == NULL)
        return no_now(k, TR(sweatbox_refused_not_taxiing));
    if (c->behind == 0)
        return no(k, TR(sweatbox_refused_nobody_in_front));
    memmove(c->pass + 1, c->pass, sizeof c->pass - sizeof c->pass[0]);
    c->pass[0] = c->behind;
    if (c->behind == c->gives_to)
        give_way_no_more(c);
    c->behind = 0;
    c->gap_s = -1.0;
    return 0;
}

/* The aircraft that is meant by that much of its callsign: all of it, or what only one of them has: its end, or anything.
 * *second: another one that has it too, or NULL. */
static ac *has_name(sbx_sim *s, const char *w, ac **second)
{
    ac *o = sim_find(s, w), *other = NULL;
    size_t i, n = strlen(w);
    int round;
    for (round = 0; o == NULL && n >= 2u && round < 2; round++)
        for (i = 0; i < s->st.n; i++) {
            ac *a = &s->st.a[i];
            const char *cs = a->pub.callsign;
            size_t l = strlen(cs), at;
            if (a->dead || l < n || a->slot != s->at) /* at another airport it has to be the whole callsign */
                continue;
            for (at = round == 0 ? l - n : 0; at + n <= l && !sbxt_ieq(slice_make(cs + at, n), w); at++)
                ;
            if (at + n > l)
                continue;
            if (o != NULL && other == NULL)
                other = a;
            o = o != NULL ? o : a;
        }
    *second = other;
    return o;
}

static ac *called(call *k, const char *w)
{
    ac *other, *o = has_name(k->s, w, &other);
    if (other != NULL)
        tell(k, TL(lang(k), sweatbox_refused_first_several), w, o->pub.callsign, other->pub.callsign);
    else if (o == NULL)
        tell(k, TL(lang(k), sweatbox_refused_first_unknown), w);
    return other != NULL ? NULL : o;
}

/* The airliners as people call them, which is not their designator: "737" is B738 or B38M, "320" A320 or A20N, "a330" A333. */
static int is_family(const char *t, const char *w)
{
    const char *d = w[0] == 'a' || w[0] == 'A' || w[0] == 'b' || w[0] == 'B' ? w + 1 : w;
    if (strlen(d) != 3u || strlen(t) != 4u || strspn(d, "0123456789") != 3u)
        return 0;
    if (d[0] == '7' && d[2] == '7')
        return t[0] == 'B' && ((t[1] == '7' && t[2] == d[1]) || (d[1] == '3' && t[1] == '3' && t[3] == 'M'));
    return d[0] == '3' && t[0] == 'A' && ((t[1] == '3' && t[2] == d[1] && d[1] >= '3' && d[2] == '0') || (t[1] == d[1] && t[2] == d[2] && t[3] == 'N'));
}

/* Is it of that type, "A320", "737", or of that maker? */
static int is_type(const ac *o, const char *w)
{
    static const struct {
        const char *maker, *begins; /* '0': any figure */
    } M[] = {{"airbus", "A0"}, {"beechcraft", "BE"}, {"boeing", "B0"}, {"cessna", "C0"}, {"cirrus", "SR"}, {"diamond", "DA"}, {"embraer", "E0"}, {"piper", "P0"}, {"piper", "PA"}};
    const char *t = o->pub.type;
    size_t i, n = strlen(w), l = strlen(t);
    for (i = 0; i < sizeof M / sizeof M[0]; i++)
        if (sbxt_ieq(slice_cstr(w), M[i].maker) && upper(t[0]) == M[i].begins[0] &&
            (M[i].begins[1] == '0' ? t[1] >= '0' && t[1] <= '9' : upper(t[1]) == M[i].begins[1]))
            return 1;
    if (is_family(t, w))
        return 1;
    for (i = 0; n >= 3u && i + n <= l; i++)
        if (sbxt_ieq(slice_make(t + i, n), w))
            return 1;
    return 0;
}

static int circuit_leg(const char *w)
{
    static const char *const L[] = {"upwind", "crosswind", "downwind", "base", "final"};
    int i;
    for (i = 0; i < 5; i++)
        if (sbxt_ieq(slice_cstr(w), L[i]))
            return SBX_ST_UPWIND + i;
    return 0;
}

/* "follow EIN123" in the circuit: it lands behind that one. Also "follow 737", "follow cessna final", "follow final" and
 * "follow", when that can be only one of those that it could follow now. */
static int land_behind(call *k)
{
    sbx_sim *s = k->s;
    char w[24], who[24] = "", why[sizeof k->err] = "";
    const char *p = k->args;
    ac *o = NULL, *second = NULL, *one = NULL;
    int leg = 0, l, sure = 1, n = 0;
    size_t i;
    if (k->c->nav != NAV_LEG && k->c->nav != NAV_PATH)
        return no_now(k, TR(sweatbox_refused_not_in_pattern));
    for (p = next_word(p, w, sizeof w); w[0] != '\0'; p = next_word(p, w, sizeof w)) {
        w[strcspn(w, ",")] = '\0';
        if ((l = circuit_leg(w)) != 0)
            leg = l;
        else if (who[0] == '\0')
            copy_str(who, sizeof who, w);
        else
            return sbx_cmd_read(w, 1, &p) != NULL ? no_now(k, TR(sweatbox_refused_not_on_ground)) : NO_EXAMPLE(k, sweatbox_refused_first_who);
    }
    if (who[0] != '\0' && (o = has_name(s, who, &second)) != NULL && second != NULL)
        return called(k, who) != NULL ? 0 : -1; /* says so */
    if (o == NULL) {
        sure = 0;
        for (i = 0; i < s->st.n; i++) {
            ac *a = &s->st.a[i];
            if (a->dead || a == k->c || a->slot != s->at || (who[0] != '\0' && !is_type(a, who)))
                continue;
            one = one == NULL ? a : one; /* of that kind, whatever it does */
            n++;
            if ((leg != 0 && follow_leg(a) != leg) || follow_can(s, k->c, a, why, sizeof why) != 0)
                continue;
            second = o;
            o = a;
            if (second != NULL)
                break;
        }
        if (o == NULL && who[0] != '\0' && n == 0)
            return called(k, who) != NULL ? 0 : -1;
        if (second != NULL && who[0] != '\0') {
            tell(k, TL(lang(k), sweatbox_refused_first_several), who, second->pub.callsign, o->pub.callsign);
            return -1;
        }
        if (o == NULL && n == 1 && who[0] != '\0' && leg == 0)
            o = one;
        if (o == NULL || second != NULL)
            return NO_EXAMPLE(k, sweatbox_refused_first_who);
    }
    if (follow_can(s, k->c, o, why, sizeof why) != 0)
        return no_because(k, why);
    follow_begin(s, k->c, o);
    if (!sure)
        tell(k, TL(lang(k), sweatbox_answer_after), o->pub.callsign);
    return 0;
}

/* "giveway EIN123", "follow EIN123", "behind EIN123 taxi b 28l": it goes there, and lets that one go first. */
static int let_first(call *k, int follow)
{
    char w[24], plain[SBX_PLAIN_MAX];
    const char *rest = next_word(k->args, w, sizeof w);
    ac *o;
    uint32_t id;
    int rc;
    if (follow && airborne(k->c))
        return land_behind(k);
    w[strcspn(w, ",")] = '\0';
    if (w[0] == '\0')
        return NO_EXAMPLE(k, sweatbox_refused_first_who);
    if (airborne(k->c))
        return no_now(k, TR(sweatbox_refused_not_on_ground));
    if ((o = called(k, w)) == NULL)
        return -1;
    id = o->pub.id;
    if (*rest != '\0') {
        const char *p;
        const sbx_cmd *cmd = sbx_cmd_plain(rest, plain, sizeof plain) >= 0 ? sbx_cmd_read(plain, 1, &p) : NULL;
        if (cmd == NULL || (strcmp(cmd->name, "taxi") != 0 && strcmp(cmd->name, "push") != 0)) {
            tell(k, TL(lang(k), sweatbox_refused_first_command), o->pub.callsign);
            return -1;
        }
        if (id == k->id)
            return no(k, TR(sweatbox_refused_first_itself));
        if (sbx_sim_command(k->s, k->id, rest, k->out, k->ctx) != 0)
            return -1;
        k->c = sim_get(k->s, k->id);
        o = sim_get(k->s, id);
        if (k->c == NULL || o == NULL)
            return 0;
        k->undo = 1;
    }
    rc = give_way(k->s, k->c, o, follow, k->err, sizeof k->err);
    if (rc == GIVES_WAY)
        return 0;
    if (rc == GIVES_WAY_APART && *rest != '\0') { /* it taxies, and there is nobody to wait for */
        tell(k, TL(lang(k), sweatbox_answer_first_apart), o->pub.callsign);
        return 0;
    }
    if (rc == GIVES_WAY_AHEAD) {
        tell(k, "%s", k->err);
        return 0;
    }
    return no_because(k, k->err);
}

static int do_giveway(call *k) { return let_first(k, 0); }
static int do_follow(call *k) { return let_first(k, 1); }

/* "15" or "normal" (0) behind the command. 1: nothing there. -1: neither. */
static int taxi_speed(call *k, int *kt)
{
    char w[10];
    next_word(k->args, w, sizeof w);
    if (w[0] == '\0')
        return 1;
    copy_upper(w, sizeof w, w);
    if (strcmp(w, "NORMAL") == 0) {
        *kt = 0;
        return 0;
    }
    if (slice_to_int(slice_cstr(w), SBX_TAXI_KT_MIN, SBX_TAXI_KT_MAX, kt) == 0)
        return 0;
    tell(k, TL(lang(k), sweatbox_refused_taxi_speed), SBX_TAXI_KT_MIN, SBX_TAXI_KT_MAX, k->cmd->name);
    return -1;
}

static int do_tspd(call *k)
{
    ac *c = k->c;
    int kt = 0, rc = taxi_speed(k, &kt), all = k->s->st.taxi_kt;
    if (rc < 0)
        return -1;
    if (rc == 0)
        c->taxi_kt = kt;
    else if (c->taxi_kt > 0 || all > 0)
        tell(k, TL(lang(k), sweatbox_answer_own_taxi_speed), c->taxi_kt > 0 ? c->taxi_kt : all);
    else
        tell(k, TL(lang(k), sweatbox_answer_own_taxi_speed_normal), (int)c->t->taxi_kt);
    return 0;
}

static int do_taxispeed(call *k)
{
    int kt = 0, rc = taxi_speed(k, &kt);
    if (rc < 0)
        return -1;
    if (rc == 0)
        k->s->st.taxi_kt = kt;
    if (k->s->st.taxi_kt > 0)
        tell(k, TL(lang(k), sweatbox_answer_taxi_speed), k->s->st.taxi_kt);
    else
        tell(k, "%s", TL(lang(k), sweatbox_answer_taxi_speed_normal));
    return 0;
}

/* ---- taking off ------------------------------------------------------------------------ */

static int past_line(const ac *c)
{
    unsigned i;
    if (c->way == NULL)
        return c->pub.st == SBX_ST_POSITION;
    for (i = 0; i < c->way->nhold; i++)
        if (c->way->hold[i].flags & H_DEPARTURE)
            return c->s > c->way->hold[i].s + 1.0;
    return 1; /* it began on the runway */
}

/* It is not on its way to a runway, nor on it: why neither pos nor cto can be. */
static int not_departing(call *k, text_ref taxi_first)
{
    const ac *c = k->c;
    if (airborne(c))
        return no_now(k, TR(sweatbox_refused_not_on_ground));
    if (c->pub.st == SBX_ST_TAKEOFF && !c->abort)
        return no(k, TR(sweatbox_refused_taking_off));
    if (c->pub.st == SBX_ST_STOPPED && c->pub.landing == SBX_LAND_STOP_GO)
        return no_now(k, TR(sweatbox_refused_go_again));
    return no_now(k, taxi_first);
}

const char *lands_at(const sbx_sim *s, const ac *c)
{
    const fplan *p = c->plan;
    rwview rv;
    if (c->pub.on_ground) {
        const way *w = c->way;
        return c->rw_surf >= 0 ? rw_name(&s->f->g, c->rw_surf, c->rw_end) : w != NULL && w->dep_surf >= 0 ? rw_name(&s->f->g, w->dep_surf, w->dep_end) : "";
    }
    if (c->nav == NAV_LEG || c->nav == NAV_PATH)
        return c->rw_surf >= 0 ? rw_name(&s->f->g, c->rw_surf, c->rw_end) : "";
    if ((c->nav != NAV_FMS && !c->fms.join) || p == NULL || c->fms.cleared != 1 || c->fms.around || fms_not_here(s, p))
        return "";
    if (c->fms.circle > 0)
        return rw_name(&s->f->g, c->fms.circle - 1, c->fms.circle_end);
    return rw_find(&s->f->g, p->rwy_arr, &rv) == 0 ? rw_name(&s->f->g, rv.surf, rv.end) : "";
}

const char *obey_lands_at(const sbx_sim *s, const ac *c) { return lands_at(s, c); }

int obey_cleared_to_land(const sbx_sim *s, const ac *c)
{
    return c->land_rw > 0 && !c->pub.on_ground && !c->going_around &&
           strcmp(lands_at(s, c), rw_name(&s->f->g, (c->land_rw - 1) / 2, (c->land_rw - 1) % 2)) == 0;
}

int obey_wants_landing(const sbx_sim *s, const ac *c)
{
    return on_final(c) && c->pub.st == SBX_ST_FINAL && !c->going_around && lands_at(s, c)[0] != '\0' && !obey_cleared_to_land(s, c);
}

/* The runway that a clearance names ("cto 140 runway 28l") has to be the one it uses: the words are cut off the parameters. */
static int this_runway(call *k)
{
    static const char word[] = "runway";
    char rw[16];
    const char *p = k->args, *mine;
    rwview rv;
    size_t n = strlen(word);
    for (; *p != '\0'; p++)
        if ((p == k->args || blank(p[-1])) && strlen(p) >= n && sbxt_ieq(slice_make(p, n), word) && (p[n] == '\0' || blank(p[n])))
            break;
    if (*p == '\0')
        return 0;
    (void)next_word(p + n, rw, sizeof rw);
    if (rw_find(&k->s->f->g, rw, &rv) != 0) {
        tell(k, TL(lang(k), sweatbox_refused_runway), rw);
        return -1;
    }
    mine = lands_at(k->s, k->c);
    if (strcmp(mine, rw_name(&k->s->f->g, rv.surf, rv.end)) != 0) {
        if (mine[0] != '\0')
            tell(k, TL(lang(k), sweatbox_refused_other_runway), mine, rw_name(&k->s->f->g, rv.surf, rv.end));
        else
            tell(k, TL(lang(k), sweatbox_refused_no_runway_yet), rw_name(&k->s->f->g, rv.surf, rv.end));
        return -1;
    }
    n = (size_t)(p - k->args);
    while (n > 0 && blank(k->args[n - 1u]))
        n--;
    memcpy(k->short_args, k->args, n);
    k->short_args[n] = '\0';
    k->args = k->short_args;
    return 0;
}

static int do_pos(call *k)
{
    ac *c = k->c;
    int h;
    if (airborne(c) || !(c->pub.st == SBX_ST_TAXI || c->pub.st == SBX_ST_HOLD_SHORT || c->pub.st == SBX_ST_FOLLOW ||
                         c->pub.st == SBX_ST_POSITION))
        return not_departing(k, TR(sweatbox_refused_pos_when));
    if (this_runway(k) != 0)
        return -1;
    if (c->pub.st == SBX_ST_POSITION) {
        if (!c->pub.cleared_takeoff)
            return no(k, TR(sweatbox_refused_pos_already));
        c->pub.cleared_takeoff = 0;
        c->line_up = 1;
        return 0;
    }
    if (c->way == NULL || c->way->dep_surf < 0)
        return no(k, TR(sweatbox_refused_pos_no_runway));
    h = next_hold(c);
    if (h >= 0 && !(c->way->hold[h].flags & H_DEPARTURE)) {
        if (c->way->hold[h].flags & H_CLEAR)
            return no(k, TR(sweatbox_refused_pos_clear_first));
        tell(k, TL(lang(k), sweatbox_refused_pos_not_there), use_hold_of(k->s, c, &c->way->hold[h]), use_hold_of(k->s, c, &c->way->hold[h]));
        return -1;
    }
    c->line_up = 1;
    c->pub.cleared_takeoff = 0;
    return 0;
}

static int do_hs(call *k)
{
    ac *c = k->c;
    unsigned i;
    if (k->args[0] != '\0')
        return hold_short(k, k->args);
    if (!airborne(c) && (c->pub.st == SBX_ST_TAKEOFF || (c->pub.st == SBX_ST_POSITION && past_line(c))))
        return no(k, TR(sweatbox_refused_hs_past));
    if (airborne(c) || !(c->line_up || c->pub.cleared_takeoff))
        return no_now(k, TR(sweatbox_refused_hs_when));
    if (past_line(c))
        return no(k, TR(sweatbox_refused_hs_past));
    for (i = 0; i < c->way->nhold; i++)
        if ((c->way->hold[i].flags & H_DEPARTURE) && c->way->hold[i].s - c->s < stop_ft(ac_fps(c), 5.0))
            return no(k, TR(sweatbox_refused_hs_late));
    c->line_up = 0;
    c->pub.cleared_takeoff = 0;
    return 0;
}

static int side_of(const char *w)
{
    slice z = slice_cstr(w);
    return sbxt_ieq(z, "l") || sbxt_ieq(z, "left") ? -1 : sbxt_ieq(z, "r") || sbxt_ieq(z, "right") ? 1 : 0;
}

static int clear_takeoff(call *k, int side)
{
    ac *c = k->c;
    char w[16];
    double hdg = -1.0;
    int runway_heading = 0, dir = 0;
    if (airborne(c) || !(c->pub.st == SBX_ST_TAXI || c->pub.st == SBX_ST_HOLD_SHORT || c->pub.st == SBX_ST_FOLLOW ||
                         c->pub.st == SBX_ST_POSITION))
        return not_departing(k, TR(sweatbox_refused_cto_when));
    if (c->rw_surf < 0 || (c->way != NULL && c->way->dep_surf < 0) || (c->way == NULL && c->pub.st != SBX_ST_POSITION))
        return no(k, TR(sweatbox_refused_cto_no_runway));
    if (this_runway(k) != 0)
        return -1;
    if (side == 0) {
        const char *rest = next_word(k->args, w, sizeof w);
        if (*rest != '\0' && (dir = side_of(w)) != 0) /* "left 250" */
            next_word(rest, w, sizeof w);
        runway_heading = w[0] != '\0' && heading(k, w, &hdg) != 0;
        if (runway_heading && !sbxt_ieq(slice_cstr(w), "rh")) /* this one says so itself */
            tell(k, "%s", TL(lang(k), sweatbox_answer_cto_runway_heading));
    }
    c->pub.cleared_takeoff = 1;
    c->pub.traffic = side;
    c->dep_hdg = hdg;
    c->dep_turn = dir;
    nav_departs(k, runway_heading);
    return 0;
}

static int do_cto(call *k) { return clear_takeoff(k, 0); }
static int do_ctomlt(call *k) { return clear_takeoff(k, -1); }
static int do_ctomrt(call *k) { return clear_takeoff(k, 1); }

static int do_ctopp(call *k)
{
    ac *c = k->c;
    char w[16];
    double hdg = c->pub.hdg;
    if (c->t->engine != 'H')
        return no(k, TR(sweatbox_refused_not_helicopter));
    if (airborne(c) || c->pub.st == SBX_ST_TAKEOFF || c->pub.st == SBX_ST_LANDING || ac_fps(c) > 40.0)
        return no_now(k, TR(sweatbox_refused_ctopp_when));
    next_word(k->args, w, sizeof w);
    if (w[0] != '\0' && heading(k, w, &hdg) != 0) {
        tell(k, "%s", TL(lang(k), sweatbox_answer_ctopp_north));
        hdg = to_true(k->s, 360.0);
    }
    fly_lift(k->s, c, hdg);
    return 0;
}

static int do_ctoc(call *k)
{
    ac *c = k->c;
    if (airborne(c) || !(c->pub.cleared_takeoff || c->pub.st == SBX_ST_TAKEOFF))
        return no(k, TR(sweatbox_refused_not_cleared));
    if (c->pub.st == SBX_ST_TAKEOFF) {
        if (c->abort)
            return no(k, TR(sweatbox_refused_not_cleared));
        if (c->pub.gs_kt > 0.85 * c->t->rotate_kt)
            return no(k, TR(sweatbox_refused_ctoc_too_fast));
        c->abort = 1;
    }
    c->pub.cleared_takeoff = 0;
    if (!past_line(c))
        c->line_up = 0;
    return 0;
}

/* ---- in the air --------------------------------------------------------------------------- */

int obey_turn(call *k, double hdg, int dir)
{
    ac *c = k->c;
    if (c->pub.on_ground) {
        c->dep_hdg = hdg;
        c->dep_turn = dir;
        c->pub.traffic = 0;
        return 0;
    }
    if (c->nav == NAV_LIFT) {
        c->want = hdg;
        return 0;
    }
    if (c->pub.st == SBX_ST_DEPARTING && (agl(k) < 400.0 || fly_runway_ahead(k->s, c) > 0.0)) {
        if (c->nav == NAV_FMS)
            fly_heading(c, air_way(c), 0);
        c->dep_hdg = hdg; /* turns once it is high enough, and past the runway */
        c->dep_turn = dir;
        return 0;
    }
    break_off(k);
    c->dep_hdg = -1.0;
    fly_heading(c, hdg, dir);
    c->told_hdg = 1;
    return 0;
}

static int turn(call *k, int dir)
{
    ac *c = k->c;
    char w[16];
    double hdg;
    int before = c->pub.on_ground && (c->pub.st == SBX_ST_TAKEOFF), rc;
    if (c->pub.on_ground && !before)
        return no_now(k, TR(sweatbox_refused_not_flying));
    next_word(k->args, w, sizeof w);
    if (dir == 0 && sbxt_ieq(slice_cstr(w), "rh")) {
        rwview rv;
        int rw = before ? 1 + 2 * c->rw_surf + c->rw_end : sim_from_rw(k->s, c);
        if (rw <= 0 || rw_view(&k->s->f->g, (rw - 1) / 2, (rw - 1) % 2, &rv) != 0)
            return no(k, TR(sweatbox_refused_no_runway_heading));
        return obey_turn(k, rv.course, 0);
    }
    if (heading(k, w, &hdg) != 0)
        return dir != 0 && !before && (rc = nav_turn(k, dir)) != NAV_NOT ? rc : NO_EXAMPLE(k, sweatbox_refused_heading);
    return obey_turn(k, hdg, dir);
}

static int do_fh(call *k) { return turn(k, 0); }
static int do_tl(call *k) { return turn(k, -1); }
static int do_tr(call *k) { return turn(k, 1); }

static int do_fph(call *k)
{
    ac *c = k->c;
    if (!airborne(c))
        return no_now(k, TR(sweatbox_refused_not_airborne));
    break_off(k);
    c->dep_hdg = -1.0;
    if (c->nav != NAV_LIFT)
        /* where the nose is once the wings are level */
        fly_heading(c, sbx_norm360(c->pub.hdg + c->pub.turn_dps * fabs(c->pub.bank) / roll_rate(c) * 0.5), 0);
    c->told_hdg = 1;
    return 0;
}

int obey_altitude(call *k, double alt)
{
    ac *c = k->c;
    int up;
    if (alt < sim_field(k->s)) {
        tell(k, TL(lang(k), sweatbox_refused_below_field), alt, sim_field(k->s));
        return -1;
    }
    if (c->pub.on_ground) {
        c->dep_alt = alt;
        return 0;
    }
    up = alt > c->pub.alt_ft + 50.0;
    if (up && (on_final(c) || fms_on_glide(k->s, c))) {
        double hdg = air_dir(c);
        rwview rv;
        if (ground_rolling_view(k->s, c, &rv) == 0)
            hdg = rv.course;
        break_off(k);
        fly_heading(c, hdg, 0);
        c->told_hdg = 1;
        tell(k, TL(lang(k), sweatbox_answer_leaves_final), to_mag(k->s, hdg));
    }
    if (c->nav == NAV_SPOT)
        return no(k, TR(sweatbox_refused_landing));
    if (c->fms.vnav != VNAV_OFF && c->fms.vnav != VNAV_GLIDE && sim_same_line(k->s, &c->cross_said))
        fms_told_and_cross(k->s, c, alt);
    else
        fms_told_altitude(c, alt);
    return 0;
}

static int do_cm(call *k)
{
    ac *c = k->c;
    char w[16];
    double alt;
    sbx_clr_alt other;
    int rc;
    if (c->pub.on_ground && c->pub.st != SBX_ST_TAKEOFF)
        return no_now(k, TR(sweatbox_refused_not_flying));
    if ((rc = nav_cm(k)) != NAV_NOT)
        return rc;
    next_word(k->args, w, sizeof w);
    if (word_num(w, -2000.0, 60000.0, &alt) != 0) {
        if (sbx_clr_altitude(w, 0, &other) != SBX_CLR_OK) /* "fl80", "900m" */
            return no(k, TR(sweatbox_refused_altitude));
        alt = other.ft;
    }
    return obey_altitude(k, alt);
}

static int do_spd(call *k)
{
    ac *c = k->c;
    char w[16];
    double kt, can;
    int rc;
    if (c->pub.on_ground && c->pub.st != SBX_ST_TAKEOFF)
        return no_now(k, TR(sweatbox_refused_not_flying));
    if ((rc = nav_spd(k)) != NAV_NOT)
        return rc;
    next_word(k->args, w, sizeof w);
    if (word_num(w, 0.0, 2000.0, &kt) != 0)
        return NO_EXAMPLE(k, sweatbox_refused_speed);
    can = clampd(kt, fmax(c->t->min_kt, 1.0), air_shown(c, sbx_type_max_kt(c->t, c->pub.alt_ft)));
    if (fabs(can - kt) > 1.0)
        tell(k, TL(lang(k), sweatbox_answer_speed), kt, can);
    c->hold_kt = can;
    fms_told_speed(c);
    obey_speed_law(k);
    obey_speed_now(k);
    return 0;
}

/* "28R", "@GA1" or "53.4 -6.2" as a place on the map. */
static int place(call *k, xy *out)
{
    char a[32], b[32];
    rwview rv;
    double lat, lon;
    const char *p = next_word(k->args, a, sizeof a);
    next_word(p, b, sizeof b);
    if (a[0] == '@') {
        int i = sbx_apt_find(&k->s->f->apt, SBX_PARKING, a + 1, NULL);
        if (i < 0) {
            tell(k, TL(lang(k), sweatbox_refused_stand), a + 1);
            return -1;
        }
        *out = k->s->f->g.p[k->s->f->g.first[i]];
        return 0;
    }
    if (b[0] != '\0') {
        sbx_pt q;
        size_t n = strlen(a);
        if (n > 0 && a[n - 1u] == ',')
            a[n - 1u] = '\0';
        if (word_num(a, -89.0, 89.0, &lat) != 0 || word_num(b, -180.0, 180.0, &lon) != 0)
            return no(k, TR(sweatbox_refused_coordinates));
        q.lat = lat;
        q.lon = lon;
        *out = sbx_to_xy(&k->s->f->g.pl, q);
        if (fabs(out->x) > FAR_FT || fabs(out->y) > FAR_FT)
            return no(k, TR(sweatbox_refused_too_far));
        return 0;
    }
    if (a[0] == '\0')
        return no(k, TR(sweatbox_refused_place_which));
    if (rw_find(&k->s->f->g, a, &rv) != 0) {
        tell(k, TL(lang(k), sweatbox_refused_runway), a);
        return -1;
    }
    *out = rw_at(&rv, rv.thr, 0.0);
    return 0;
}

static int do_dct(call *k)
{
    xy to;
    int rc;
    if (!airborne(k->c))
        return no_now(k, TR(sweatbox_refused_not_airborne));
    if ((rc = nav_dct(k)) != NAV_NOT)
        return rc;
    if (place(k, &to) != 0)
        return -1;
    break_off(k);
    k->c->dep_hdg = -1.0;
    k->c->pub.st = SBX_ST_FLYING;
    fly_direct(k->c, to);
    return 0;
}

static int find_runway(call *k, rwview *rv)
{
    char w[SBX_NAME_MAX + 1];
    next_word(k->args, w, sizeof w);
    if (w[0] == '\0' && use_word(k, w) != 0) /* nobody said which one: the active runway */
        return NO_EXAMPLE(k, sweatbox_refused_runway_which);
    if (rw_find(&k->s->f->g, w, rv) != 0) {
        tell(k, TL(lang(k), sweatbox_refused_runway), w);
        return -1;
    }
    return 0;
}

static int enter_for(call *k, const rwview *rv, int side, int leg);
static int enter(call *k, int side, int leg)
{
    rwview rv;
    if (!airborne(k->c))
        return no_now(k, TR(sweatbox_refused_not_airborne));
    return find_runway(k, &rv) != 0 ? -1 : enter_for(k, &rv, side, leg);
}
int obey_downwind(call *k, const rwview *rv, int side) { return enter_for(k, rv, side, SBX_ST_DOWNWIND); }

static int enter_for(call *k, const rwview *rv, int side, int leg)
{
    ac *c = k->c;
    c->dep_hdg = -1.0;
    c->lahso = -1;
    follow_no_more(c);
    if (c->exit_to >= 0 && (rv->surf != c->rw_surf || rv->end != c->rw_end)) /* that was for the other runway */
        ground_any_exit(c);
    if (pattern_enter(k->s, c, rv, side != 0 ? side : c->pub.traffic, leg) != 0)
        return no(k, TR(sweatbox_refused_unable));
    return 0;
}

/* The way there, tried on a copy: how much it turns, and how long it is. */
static double enters_ft(const call *k, const rwview *rv, int side, int leg, double *turns)
{
    ac c = *k->c;
    if (pattern_enter(k->s, &c, rv, side, leg) != 0)
        return 1e18;
    *turns = c.path.a1 + c.path.a2;
    return c.path.total;
}

int obey_in_circuit(const ac *c)
{
    return !c->pub.on_ground && c->pub.traffic != 0 && c->rw_surf >= 0 &&
           (c->nav == NAV_LEG || (c->nav == NAV_PATH && c->leg >= SBX_ST_UPWIND && c->leg <= SBX_ST_FINAL));
}

/* From the circuit of its runway into that of another one, or to the other side of its own. side 0: nobody said which. Beside the runway
 * it had, that is the side away from it, so that the two circuits have nothing to do with each other; else the shorter way. */
int obey_circuit(call *k, const rwview *rv, int side)
{
    ac *c = k->c;
    rwview its;
    double turns = 0.0, dummy, beside, most;
    int same_way, same, leg, was = c->pub.traffic, late;
    const int now = c->nav == NAV_PATH && c->pub.st == SBX_ST_BASE ? SBX_ST_BASE : c->leg; /* a short approach is on its base */
    if (ground_rolling_view(k->s, c, &its) != 0)
        return no(k, TR(sweatbox_refused_unable));
    same = its.surf == rv->surf && its.end == rv->end;
    same_way = fabs(sbx_angle(its.course, rv->course)) < 15.0;
    beside = rw_w(&its, rw_at(rv, rv->thr, 0.0));
    if (same && (side == 0 || side == was)) {
        tell(k, TL(lang(k), sweatbox_refused_rwy_circuit), rw_name(&k->s->f->g, rv->surf, rv->end));
        return -1;
    }
    if (side == 0 && same_way)
        side = beside >= 0.0 ? 1 : -1;
    else if (side == 0)
        side = enters_ft(k, rv, -1, SBX_ST_DOWNWIND, &dummy) <= enters_ft(k, rv, 1, SBX_ST_DOWNWIND, &dummy) ? -1 : 1;
    late = c->nav == NAV_LEG && now == SBX_ST_DOWNWIND && rw_u(&its, c->p) < its.thr; /* past the threshold it goes on to land */
    if (same && (now == SBX_ST_FINAL || now == SBX_ST_UPWIND)) { /* that is for the round after this one */
        c->pub.traffic = side;
        return 0;
    }
    if (same_way && (now == SBX_ST_BASE || now == SBX_ST_FINAL || late)) {
        most = now == SBX_ST_FINAL ? 75.0 : now == SBX_ST_BASE ? 170.0 : 230.0;
        leg = !same && enters_ft(k, rv, was, SBX_ST_FINAL, &turns) < 1e17 && turns < most ? SBX_ST_FINAL : SBX_ST_DOWNWIND;
    } else
        leg = same_way && now == SBX_ST_UPWIND ? SBX_ST_CROSSWIND : SBX_ST_DOWNWIND;
    if (leg != SBX_ST_FINAL && now == SBX_ST_FINAL && agl(k) < 400.0) {
        if (!same_way)
            return no(k, TR(sweatbox_refused_rwy_low));
        leg = SBX_ST_CROSSWIND;
    }
    if (enter_for(k, rv, side, leg) != 0)
        return -1;
    c->pub.traffic = side;
    c->land_rw = 0;
    return 0;
}

static int do_elc(call *k) { return enter(k, -1, SBX_ST_CROSSWIND); }
static int do_eld(call *k) { return enter(k, -1, SBX_ST_DOWNWIND); }
static int do_elb(call *k) { return enter(k, -1, SBX_ST_BASE); }
static int do_erc(call *k) { return enter(k, 1, SBX_ST_CROSSWIND); }
static int do_erd(call *k) { return enter(k, 1, SBX_ST_DOWNWIND); }
static int do_erb(call *k) { return enter(k, 1, SBX_ST_BASE); }
static int do_ef(call *k) { return enter(k, 0, SBX_ST_FINAL); }

int obey_final(call *k, const rwview *rv)
{
    ac *c = k->c;
    int rc;
    c->dep_hdg = -1.0;
    c->lahso = -1;
    c->land_rw = 0;
    follow_no_more(c);
    c->expects[0] = '\0';
    if (c->exit_to >= 0 && (rv->surf != c->rw_surf || rv->end != c->rw_end)) /* that was for the other runway */
        ground_any_exit(c);
    rc = pattern_app(k->s, c, rv);
    if (rc < 0)
        return no(k, TR(sweatbox_refused_unable));
    if (rc > 0)
        tell(k, "%s", TL(lang(k), sweatbox_answer_app_turns));
    return 0;
}

static int do_app(call *k)
{
    rwview rv;
    int rc;
    if (!airborne(k->c))
        return no_now(k, TR(sweatbox_refused_not_airborne));
    if ((rc = nav_app(k)) != NAV_NOT)
        return rc;
    if (find_runway(k, &rv) != 0 || obey_final(k, &rv) != 0)
        return -1;
    obey_speed_over(k);
    return 0;
}

static int do_orbit(call *k)
{
    ac *c = k->c;
    char w[16];
    int dir;
    next_word(k->args, w, sizeof w);
    dir = upper(w[0]) == 'L' ? -1 : upper(w[0]) == 'R' ? 1 : 0;
    if (!airborne(c))
        return no_now(k, TR(sweatbox_refused_not_airborne));
    if (dir == 0)
        return no(k, TR(sweatbox_refused_orbit_which));
    if (c->nav == NAV_SPOT)
        return no(k, TR(sweatbox_refused_landing));
    if (agl(k) < 300.0 || c->nav == NAV_LIFT)
        return no(k, TR(sweatbox_refused_orbit_low));
    if (c->nav == NAV_PATH) {
        break_off(k);
        fly_free(c);
    }
    c->dep_hdg = -1.0;
    c->man = MAN_ORBIT;
    c->man_dir = dir;
    c->man_n = 0;
    c->man_alt = c->leg == SBX_ST_FINAL || c->leg == SBX_ST_BASE ? c->pub.alt_ft : c->hold_alt;
    return 0;
}

static int do_land(call *k)
{
    ac *c = k->c;
    char w[SBX_NAME_MAX + 3];
    int park = -1;
    xy to;
    if (c->t->engine != 'H')
        return no(k, TR(sweatbox_refused_not_helicopter));
    if (!airborne(c))
        return no_now(k, TR(sweatbox_refused_not_airborne));
    next_word(k->args, w, sizeof w);
    if (w[0] != '\0') {
        park = sbx_apt_find(&k->s->f->apt, SBX_PARKING, w[0] == '@' ? w + 1 : w, NULL);
        if (park < 0) {
            tell(k, TL(lang(k), sweatbox_refused_stand), w[0] == '@' ? w + 1 : w);
            return -1;
        }
        to = k->s->f->g.p[k->s->f->g.first[park]];
    } else {
        double v = ac_fps(c);
        to = xy_go(c->p, c->pub.hdg, v * v / 4.0 + v * 2.0);
    }
    c->dep_hdg = -1.0;
    fly_spot(k->s, c, park, to);
    return 0;
}

/* ---- the pattern, landing --------------------------------------------------------------------- */

static int make_traffic(call *k, int side)
{
    ac *c = k->c;
    rwview rv;
    int ok = 0;
    if (!airborne(c))
        ok = c->pub.st == SBX_ST_TAXI || c->pub.st == SBX_ST_HOLD_SHORT || c->pub.st == SBX_ST_FOLLOW ||
             c->pub.st == SBX_ST_POSITION || c->pub.st == SBX_ST_TAKEOFF || c->pub.st == SBX_ST_LANDING || c->pub.st == SBX_ST_STOPPED;
    else if (on_final(c) || (c->nav == NAV_LEG && c->leg == SBX_ST_UPWIND))
        ok = 1;
    else if (c->pub.st == SBX_ST_DEPARTING && c->nav == NAV_HEADING && ground_rolling_view(k->s, c, &rv) == 0 &&
             fabs(sbx_angle(air_way(c), rv.course)) < 10.0 && fabs(rw_w(&rv, c->p)) < 1500.0) {
        /* just taken off */
        c->pub.traffic = side;
        c->dep_hdg = -1.0;
        pattern_climb_out(k->s, c);
        return 0;
    }
    if (!ok)
        return no_now(k, TR(sweatbox_refused_traffic_when));
    c->pub.traffic = side;
    c->dep_hdg = -1.0;
    return 0;
}

static int do_mlt(call *k) { return make_traffic(k, -1); }
static int do_mrt(call *k) { return make_traffic(k, 1); }

static int landing_type(call *k, int type)
{
    ac *c = k->c;
    int ok = arriving(c) || (c->pub.on_ground && c->pub.traffic != 0 && c->pub.st != SBX_ST_LANDING);
    if (c->pub.on_ground && c->pub.st == SBX_ST_LANDING && c->way == NULL) {
        rwview rv;
        ok = type == SBX_LAND_FULL_STOP || type == c->pub.landing ||
             (type != SBX_LAND_LOW_APP && ground_rolling_view(k->s, c, &rv) == 0 && rw_u(&rv, c->p) < 0.4 * rv.len);
    }
    if (!ok && c->pub.on_ground && c->pub.st == SBX_ST_LANDING)
        return no(k, TR(sweatbox_refused_landing_late));
    if (!ok)
        return no_now(k, TR(sweatbox_refused_not_arriving));
    if (this_runway(k) != 0)
        return -1;
    if (c->lahso >= 0 && type != SBX_LAND_FULL_STOP)
        c->lahso = -1;
    if (c->exit_to >= 0 && type != SBX_LAND_FULL_STOP)
        ground_any_exit(c);
    if (c->pub.st == SBX_ST_STOPPED && type == SBX_LAND_FULL_STOP) { /* leaves the runway after all */
        c->pub.st = SBX_ST_LANDING;
        c->waiting_go = 0;
        c->pause_s = 5.0;
    }
    c->pub.landing = type;
    if (type != SBX_LAND_FULL_STOP && on_final(c) && c->rw_surf >= 0) /* "cleared touch and go" */
        c->land_rw = 1 + 2 * c->rw_surf + c->rw_end;
    return 0;
}

/* `cl [RUNWAY]`: that a controller has said it. It would land without. */
static int do_cl(call *k)
{
    ac *c = k->c;
    char w[16];
    const char *mine = lands_at(k->s, c);
    rwview rv;
    (void)next_word(k->args, w, sizeof w);
    if (sbxt_ieq(slice_cstr(w), "runway"))
        (void)next_word(next_word(k->args, w, sizeof w), w, sizeof w);
    if (sbxt_ieq(slice_cstr(w), "off")) {
        if (!obey_cleared_to_land(k->s, c))
            return no_now(k, TR(sweatbox_refused_not_cleared_land));
        c->land_rw = 0;
        return 0;
    }
    if (!airborne(c) || mine[0] == '\0')
        return no_now(k, TR(sweatbox_refused_not_arriving));
    if (w[0] != '\0') {
        if (rw_find(&k->s->f->g, w, &rv) != 0) {
            tell(k, TL(lang(k), sweatbox_refused_runway), w);
            return -1;
        }
        if (strcmp(mine, rw_name(&k->s->f->g, rv.surf, rv.end)) != 0) {
            tell(k, TL(lang(k), sweatbox_refused_other_runway), mine, rw_name(&k->s->f->g, rv.surf, rv.end));
            return -1;
        }
    }
    if (rw_find(&k->s->f->g, mine, &rv) != 0)
        return no(k, TR(sweatbox_refused_unable));
    c->land_rw = 1 + 2 * rv.surf + rv.end;
    return 0;
}

/* `contact WHO|FREQUENCY`: who the pilot listens to from now on. */
static int do_contact(call *k)
{
    ac *c = k->c;
    const char *p = k->args;
    char w[SBX_LINE_MAX + 1];
    double mhz;
    uint32_t khz = 0;
    if (*p == '\0' && clr_frequency(c) > 0) { /* "contact departure": it was cleared with the frequency */
        khz = (uint32_t)clr_frequency(c);
        text_snprintf(c->pub.contact, sizeof c->pub.contact, "%u.%03u", khz / 1000u, khz % 1000u);
        c->pub.contact_khz = khz;
        return 0;
    }
    if (*p == '\0')
        return NO_EXAMPLE(k, sweatbox_refused_contact);
    while (*p != '\0') {
        p = next_word(p, w, sizeof w);
        if (word_num(w, 100.0, 200.0, &mhz) == 0)
            khz = (uint32_t)floor(mhz * 1000.0 + 0.5);
    }
    copy_upper(c->pub.contact, sizeof c->pub.contact, k->args);
    c->pub.contact_khz = khz;
    return 0;
}

static int do_fs(call *k) { return landing_type(k, SBX_LAND_FULL_STOP); }
static int do_tg(call *k) { return landing_type(k, SBX_LAND_TOUCH_GO); }
static int do_la(call *k) { return landing_type(k, SBX_LAND_LOW_APP); }

static int do_sg(call *k)
{
    char w[16];
    int secs = -1;
    next_word(k->args, w, sizeof w);
    if (w[0] != '\0' && !sbxt_ieq(slice_cstr(w), "runway") && slice_to_int(slice_cstr(w), 0, 3600, &secs) != 0)
        return no(k, TR(sweatbox_refused_sg_seconds));
    if (landing_type(k, SBX_LAND_STOP_GO) != 0)
        return -1;
    k->c->sg_s = secs;
    if (k->c->pub.st == SBX_ST_STOPPED && k->c->waiting_go && secs >= 0) {
        k->c->waiting_go = 0;
        k->c->pause_s = secs;
    }
    return 0;
}

static int do_go(call *k)
{
    ac *c = k->c;
    if (airborne(c) || c->pub.st != SBX_ST_STOPPED || c->pub.landing != SBX_LAND_STOP_GO)
        return no_now(k, TR(sweatbox_refused_not_stopped));
    c->pause_s = 0.0;
    ground_begin_roll(k->s, c);
    return 0;
}

static int do_ga(call *k)
{
    ac *c = k->c;
    int rc;
    if (!c->pub.on_ground && (rc = nav_ga(k)) != NAV_NOT)
        return rc;
    if (c->pub.on_ground)
        return c->pub.st == SBX_ST_LANDING || c->pub.st == SBX_ST_STOPPED || c->pub.st == SBX_ST_CLEARING
                   ? no(k, TR(sweatbox_refused_already_landed))
                   : no_now(k, TR(sweatbox_refused_not_on_final));
    if (!on_final(c) && !(c->nav == NAV_PATH && c->leg == SBX_ST_FINAL && c->pub.st == SBX_ST_BASE))
        return no_now(k, TR(sweatbox_refused_not_on_final));
    pattern_go_around(k->s, c, AROUND_TOLD);
    return 0;
}

static int do_ext(call *k)
{
    static const char *const leg[] = {"upwind", "crosswind", "downwind"};
    static const int st[] = {SBX_ST_UPWIND, SBX_ST_CROSSWIND, SBX_ST_DOWNWIND};
    ac *c = k->c;
    char w[16];
    size_t i;
    if (!in_pattern(c))
        return no_now(k, TR(sweatbox_refused_not_in_pattern));
    (void)next_word(k->args, w, sizeof w);
    for (i = 0; i < sizeof leg / sizeof leg[0]; i++)
        if (sbxt_ieq(slice_cstr(w), leg[i]) && c->leg != st[i])
            return no_now(k, TR(sweatbox_refused_ext_other)); /* that one, and not the one it is on */
    if (c->leg != SBX_ST_UPWIND && c->leg != SBX_ST_CROSSWIND && c->leg != SBX_ST_DOWNWIND)
        return no_now(k, TR(sweatbox_refused_ext_leg));
    c->extend = 1;
    c->turn_now = 0;
    follow_no_more(c); /* whoever says so says when it turns, too */
    return 0;
}

static int turn_leg(call *k, int leg, text_ref not_there)
{
    ac *c = k->c;
    if (!in_pattern(c))
        return no_now(k, TR(sweatbox_refused_not_in_pattern));
    if (c->leg != leg)
        return no_now(k, not_there);
    if (leg == SBX_ST_DOWNWIND) {
        rwview rv;
        if (ground_rolling_view(k->s, c, &rv) == 0 && rw_u(&rv, c->p) > rv.thr)
            return no(k, TR(sweatbox_refused_threshold));
    }
    c->turn_now = 1;
    c->extend = 0;
    if (leg == SBX_ST_DOWNWIND)
        follow_no_more(c);
    c->want_270 = 0;
    c->short_app = 0;
    c->man = MAN_NONE;
    return 0;
}

static int do_tc(call *k) { return turn_leg(k, SBX_ST_UPWIND, TR(sweatbox_refused_not_on_upwind)); }
static int do_td(call *k) { return turn_leg(k, SBX_ST_CROSSWIND, TR(sweatbox_refused_not_on_crosswind)); }
static int do_tb(call *k) { return turn_leg(k, SBX_ST_DOWNWIND, TR(sweatbox_refused_not_on_downwind)); }

static int do_msa(call *k)
{
    ac *c = k->c;
    if (!obey_in_circuit(c) && !in_pattern(c))
        return no_now(k, TR(sweatbox_refused_not_in_pattern));
    if (c->leg == SBX_ST_FINAL)
        return no(k, c->nav == NAV_PATH && c->pub.st == SBX_ST_BASE ? TR(sweatbox_refused_turning_in) : TR(sweatbox_refused_already_on_final));
    c->short_app = 1;
    c->extend = 0;
    follow_no_more(c);
    c->want_270 = 0;
    return 0;
}

static int do_mna(call *k)
{
    ac *c = k->c;
    if (c->nav == NAV_PATH && c->leg == SBX_ST_FINAL && c->pub.st == SBX_ST_BASE)
        return no(k, TR(sweatbox_refused_turning_in));
    if (!obey_in_circuit(c) && !in_pattern(c))
        return no_now(k, TR(sweatbox_refused_not_in_pattern));
    c->short_app = 0;
    return 0;
}

static int do_ps(call *k)
{
    char w[16];
    double nm;
    next_word(k->args, w, sizeof w);
    if (word_num(w, -1e6, 1e6, &nm) != 0)
        return no(k, TR(sweatbox_refused_pattern_size));
    if (nm < 0.5)
        return no(k, TR(sweatbox_refused_pattern_small));
    if (nm > 20.0)
        return no(k, TR(sweatbox_refused_pattern_large));
    k->c->ps_nm = nm;
    if (in_pattern(k->c))
        pattern_resize(k->s, k->c);
    return 0;
}

static int full_circle(call *k, int dir)
{
    ac *c = k->c;
    if (!airborne(c))
        return no_now(k, TR(sweatbox_refused_not_airborne));
    if (c->nav == NAV_SPOT)
        return no(k, TR(sweatbox_refused_landing));
    if (c->man == MAN_360)
        return no(k, TR(sweatbox_refused_making_360));
    if (c->turn_270)
        return no(k, TR(sweatbox_refused_making_270));
    if (agl(k) < 300.0 || c->nav == NAV_LIFT)
        return no(k, TR(sweatbox_refused_low_360));
    fly_360(k->s, c, dir, 1);
    return 0;
}

static int do_ml3(call *k) { return full_circle(k, -1); }
static int do_mr3(call *k) { return full_circle(k, 1); }

static int do_m2(call *k)
{
    ac *c = k->c;
    char w[8];
    int side;
    (void)next_word(k->args, w, sizeof w);
    side = side_of(w);
    if (!in_pattern(c) && side != 0) /* "make left 270": there it is a heading, or most of a circle */
        return no(k, TR(sweatbox_phrase_ask_270));
    if (!in_pattern(c))
        return no_now(k, TR(sweatbox_refused_m2_when));
    if (side != 0 && side == c->pub.traffic) {
        return no(k, side < 0 ? TR(sweatbox_refused_m2_left) : TR(sweatbox_refused_m2_right));
    }
    if (c->turn_270 || c->want_270)
        return no(k, TR(sweatbox_refused_m2_already));
    if (c->leg == SBX_ST_FINAL)
        return no(k, TR(sweatbox_refused_m2_final));
    c->want_270 = 1;
    c->short_app = 0;
    return 0;
}

static int do_no270(call *k)
{
    ac *c = k->c;
    if (!in_pattern(c))
        return no_now(k, TR(sweatbox_refused_m2_when));
    if (!c->want_270)
        return no(k, TR(sweatbox_refused_m2_none));
    c->want_270 = 0;
    return 0;
}

static int s_turns(call *k, int dir)
{
    ac *c = k->c;
    char w[16];
    int n = 1;
    next_word(k->args, w, sizeof w);
    if (w[0] != '\0' && slice_to_int(slice_cstr(w), 1, 20, &n) != 0)
        return NO_EXAMPLE(k, sweatbox_refused_s_turns_count);
    if (!on_final(c))
        return no_now(k, TR(sweatbox_refused_not_on_final));
    if (c->man == MAN_S)
        return no(k, TR(sweatbox_refused_s_turns_already));
    if (c->man == MAN_360)
        return no(k, TR(sweatbox_refused_making_360));
    if (c->turn_270)
        return no(k, TR(sweatbox_refused_making_270));
    if (c->turning || c->man != MAN_NONE)
        return no_now(k, TR(sweatbox_refused_not_established));
    if (pattern_s_turns(k->s, c, dir, n) != 0) {
        tell(k, TNL(lang(k), sweatbox_refused_s_turns_room, n), n);
        return -1;
    }
    return 0;
}

static int do_mls(call *k) { return s_turns(k, -1); }
static int do_mrs(call *k) { return s_turns(k, 1); }

/* Can it stop on its landing runway before that one? The runway, or -1. */
static int lahso_at(call *k)
{
    const ac *c = k->c;
    char w[16];
    int surf, end;
    const net_rwy *x;
    rwview rv;
    double t, room, need, v;
    next_word(k->args, w, sizeof w);
    if (w[0] == '\0')
        return no(k, TR(sweatbox_refused_lahso_what));
    surf = sbx_apt_find(&k->s->f->apt, SBX_RUNWAY, w, &end);
    if (surf < 0 || (x = net_runway(&k->s->f->g, surf)) == NULL) {
        tell(k, TL(lang(k), sweatbox_refused_no_runway), w);
        return -1;
    }
    if (!(arriving(c) || (c->pub.on_ground && c->pub.st == SBX_ST_LANDING && c->way == NULL)) || ground_rolling_view(k->s, c, &rv) != 0)
        return no_now(k, TR(sweatbox_refused_not_arriving));
    if (surf == c->rw_surf || !seg_cross(rv.o, rw_at(&rv, rv.len, 0.0), x->a, x->b, &t)) {
        tell(k, TL(lang(k), sweatbox_refused_lahso_no_crossing), runway_of(k), rw_name(&k->s->f->g, surf, end));
        return -1;
    }
    /* room to land and stop before it */
    v = c->pub.on_ground ? ac_fps(c) : c->t->final_kt * KT;
    room = t * rv.len - HOLD_RUNWAY_FT - c->t->length_ft / 2.0 - (c->pub.on_ground ? rw_u(&rv, c->p) : rv.thr + aim_ft(&rv, c->t));
    need = v * 1.5 + v * v / (2.0 * 0.85 * c->t->brake * KT);
    if (room < need) {
        tell(k, TL(lang(k), sweatbox_refused_lahso_room), fmax(room, 0.0), rw_name(&k->s->f->g, surf, end));
        return -1;
    }
    return surf;
}

static int can_lahso(call *k)
{
    call quiet = *k;
    quiet.out = NULL;
    return lahso_at(&quiet) >= 0;
}

static int do_lahso(call *k)
{
    int surf = lahso_at(k);
    if (surf < 0)
        return -1;
    k->c->lahso = surf;
    k->c->pub.landing = SBX_LAND_FULL_STOP;
    return 0;
}

/* May it still be told where to leave the runway? */
static int can_leave(call *k)
{
    const ac *c = k->c;
    if (c->pub.on_ground && c->pub.st == SBX_ST_LANDING) {
        if (c->way != NULL && c->s > c->way->s_off - 60.0)
            return no(k, TR(sweatbox_refused_already_leaving));
    } else if (!to_land(c))
        return no_now(k, TR(sweatbox_refused_not_landing));
    return 0;
}

/* It chooses its way off the runway again, and taxies on from there if it was told where to. */
static void choose_again(ac *c)
{
    if (c->pub.st != SBX_ST_LANDING || c->way == NULL)
        return;
    if (c->way->req.kind == W_TAXI) {
        ground_taxi_later(c, c->way->req.path);
    }
    ground_no_way(c);
    c->pause_s = 5.0;
}

static int leave_to(call *k, int side)
{
    ac *c = k->c;
    if (can_leave(k) != 0)
        return -1;
    choose_again(c);
    c->exit_side = side;
    c->exit_to = -1;
    return 0;
}

static int do_el(call *k) { return leave_to(k, SBX_TURNOFF_LEFT); }
static int do_er(call *k) { return leave_to(k, SBX_TURNOFF_RIGHT); }

static int do_exit(call *k)
{
    ac *c = k->c;
    char w[SBX_NAME_MAX + 2], to[8];
    int surf, side = 0, stood = c->pub.st == SBX_ST_STOPPED;
    next_word(next_word(k->args, w, sizeof w), to, sizeof to);
    if (w[0] == '\0')
        return no(k, TR(sweatbox_refused_exit_what));
    if (!stood && can_leave(k) != 0)
        return -1;
    surf = sbx_apt_find(&k->s->f->apt, SBX_TAXIWAY, w, NULL);
    if (surf < 0) {
        tell(k, TL(lang(k), sweatbox_refused_exit_unknown), w);
        return -1;
    }
    copy_upper(to, sizeof to, to);
    if (strcmp(to, "L") == 0 || strcmp(to, "LEFT") == 0)
        side = SBX_TURNOFF_LEFT;
    else if (strcmp(to, "R") == 0 || strcmp(to, "RIGHT") == 0)
        side = SBX_TURNOFF_RIGHT;
    else if (to[0] != '\0') {
        tell(k, TL(lang(k), sweatbox_refused_exit_side), k->s->f->apt.s[surf].name, k->s->f->apt.s[surf].name);
        return -1;
    }
    if (ground_exit(k->s, c, surf, side, k->err, sizeof k->err) != 0)
        return no_because(k, k->err);
    if (!stood)
        choose_again(c);
    return 0;
}

/* ---- transponder, radio --------------------------------------------------------------------------- */

static int squawk(call *k)
{
    char w[16];
    int i, v = 0;
    next_word(k->args, w, sizeof w);
    for (i = 0; i < 4 && w[i] >= '0' && w[i] <= '7'; i++)
        v = v * 10 + (w[i] - '0');
    if (i != 4 || w[4] != '\0')
        return NO_EXAMPLE(k, sweatbox_refused_squawk);
    k->c->pub.squawk = v;
    return 0;
}

static int do_sq(call *k) { return squawk(k); }

static int do_id(call *k)
{
    k->c->pub.xpdr = SBX_XPDR_IDENT;
    k->c->ident_s = IDENT_S;
    return 0;
}

static int do_sqi(call *k) { return squawk(k) != 0 ? -1 : do_id(k); }

static int do_sn(call *k)
{
    k->c->pub.xpdr = SBX_XPDR_NORMAL;
    k->c->ident_s = 0.0;
    return 0;
}

static int do_ss(call *k)
{
    k->c->pub.xpdr = SBX_XPDR_STANDBY;
    k->c->ident_s = 0.0;
    return 0;
}

/* A question of the controller, and what the pilot answers. */
static int pilot_answers(call *k, const char *text, uint32_t khz)
{
    static const char *const ask[] = {"altitude", "heading", "airspeed", "speed", "intentions"};
    const ac *c = k->c;
    text_lang l = k->s->cfg.lang;
    char z[160], w[16];
    size_t i;
    int alt = (int)floor(c->pub.alt_ft / 100.0 + 0.5) * 100, to = (int)floor(c->hold_alt + 0.5);
    int hdg = (int)floor(to_mag(k->s, c->pub.hdg) + 0.5) % 360;
    const char *rest = next_word(text, w, sizeof w);
    if (sbxt_ieq(slice_cstr(w), "your"))
        rest = next_word(rest, w, sizeof w);
    for (i = 0; i < sizeof ask / sizeof ask[0] && !sbxt_ieq(slice_cstr(w), ask[i]); i++) {
    }
    if (*rest != '\0' || i == sizeof ask / sizeof ask[0])
        return 0;
    if (i == 0 && (c->pub.on_ground || (to - alt < 100 && alt - to < 100) || c->nav == NAV_LEG || c->nav == NAV_PATH))
        text_snprintf(z, sizeof z, TL(l, sweatbox_pilot_altitude), alt);
    else if (i == 0)
        text_snprintf(z, sizeof z, TL(l, sweatbox_pilot_altitude_to), alt, to);
    else if (i == 1)
        text_snprintf(z, sizeof z, TL(l, sweatbox_pilot_heading), hdg == 0 ? 360 : hdg);
    else if (i < 4)
        text_snprintf(z, sizeof z, TL(l, sweatbox_pilot_speed), (int)floor(air_ias(c) + 0.5));
    else if (!c->pub.on_ground && lands_at(k->s, c)[0] != '\0')
        text_snprintf(z, sizeof z, TL(l, sweatbox_pilot_to_land), lands_at(k->s, c));
    else if (c->pub.arr[0] != '\0')
        text_snprintf(z, sizeof z, TL(l, sweatbox_pilot_to_airport), c->pub.arr);
    else
        text_snprintf(z, sizeof z, "%s", TL(l, sweatbox_pilot_nothing));
    sim_emit(k->s, SBX_SAY_RADIO, k->id, khz, z);
    return 1;
}

static int do_say(call *k)
{
    char w[16];
    const char *text = k->args, *rest;
    double mhz;
    uint32_t khz = 0;
    rest = next_word(k->args, w, sizeof w);
    if (strchr(w, '.') != NULL && word_num(w, 100.0, 200.0, &mhz) == 0) {
        khz = (uint32_t)floor(mhz * 1000.0 + 0.5);
        text = rest;
    } else
        khz = k->c->pub.contact_khz; /* there it is now */
    if (text[0] == '\0')
        return no(k, TR(sweatbox_refused_say_what));
    if (pilot_answers(k, text, khz))
        return 0;
    sim_emit(k->s, SBX_SAY_RADIO, k->id, khz, text);
    return 0;
}

/* ---- flight plan ------------------------------------------------------------------------------------- */

static int file_plan(call *k, char rules)
{
    char type[SBX_TYPE_MAX + 2], alt[16], dep[16], word[64], last[64] = "", route[SBX_ROUTE_MAX + 1];
    const char *p = next_word(k->args, type, sizeof type);
    size_t n = 0, words = 0, i;
    double ft;
    p = next_word(p, alt, sizeof alt);
    p = next_word(p, dep, sizeof dep);
    if (p[0] == '\0') {
        tell(k, TL(lang(k), sweatbox_refused_plan_parameters), k->cmd->example);
        return -1;
    }
    if (word_num(alt, 1.0, 60000.0, &ft) != 0)
        return no(k, TR(sweatbox_refused_plan_altitude));
    if (ft < 1000.0)
        ft *= 100.0; /* 220: a flight level */
    if (ft > 60000.0)
        return no(k, TR(sweatbox_refused_plan_altitude));
    route[0] = '\0';
    while (p[0] != '\0') { /* all but the last word are the route */
        p = next_word(p, word, sizeof word);
        if (last[0] != '\0') {
            size_t len = strlen(last);
            if (n + len + 2u > sizeof route)
                return too_long(k);
            if (n > 0)
                route[n++] = ' ';
            memcpy(route + n, last, len + 1u);
            n += len;
            words++;
        }
        copy_str(last, sizeof last, word);
    }
    if (words == 0)
        copy_str(route, sizeof route, "DCT");
    for (i = 0; route[i] != '\0'; i++)
        route[i] = upper(route[i]);
    if (strlen(type) > SBX_TYPE_MAX || strlen(dep) > 7u || strlen(last) > 7u)
        return no(k, TR(sweatbox_refused_plan_airports));
    sbx_sim_amend(k->s, k->id, type, dep, last, (int)ft, rules, route, NULL);
    nav_filed(k);
    return 0;
}

static int do_fp(call *k) { return file_plan(k, 'I'); }
static int do_vp(call *k) { return file_plan(k, 'V'); }

static int do_remarks(call *k)
{
    if (k->args[0] == '\0')
        return no(k, TR(sweatbox_refused_remarks_parameters));
    return sbx_sim_amend(k->s, k->id, NULL, NULL, NULL, -1, 0, NULL, k->args);
}

static int do_rename(call *k)
{
    char cs[SBX_CALLSIGN_MAX + 3];
    ac *other;
    next_word(k->args, cs, sizeof cs);
    copy_upper(cs, sizeof cs, cs);
    other = sim_find(k->s, cs);
    if (other == k->c)
        return 0;
    if (!callsign_ok(k->s, cs)) {
        if (callsign_form(cs))
            tell(k, TL(lang(k), sweatbox_refused_callsign_taken), cs);
        else
            tell(k, TL(lang(k), sweatbox_refused_callsign), cs);
        return -1;
    }
    copy_str(k->c->pub.callsign, sizeof k->c->pub.callsign, cs);
    return 0;
}

/* ---- the simulation ------------------------------------------------------------------------------------- */

static int do_p(call *k)
{
    k->s->st.paused = 1;
    tell(k, "%s", TL(lang(k), sweatbox_answer_paused));
    return 0;
}

static int do_un(call *k)
{
    if (k->s->st.ms >= MS_MAX)
        return no(k, TR(sweatbox_refused_too_old));
    k->s->st.paused = 0;
    tell(k, "%s", TL(lang(k), sweatbox_answer_unpaused));
    return 0;
}

static int do_del(call *k)
{
    k->c->dead = 1;
    return 0;
}

static int do_delall(call *k)
{
    size_t n = k->s->st.n + k->s->st.nw;
    sbx_sim_delete_all(k->s);
    tell(k, TNL(lang(k), sweatbox_answer_deleted, n), (unsigned)n);
    return 0;
}

static int seconds(call *k, int max, int *out, const char **rest)
{
    char w[16];
    *rest = next_word(k->args, w, sizeof w);
    if (slice_to_int(slice_cstr(w), 1, max, out) != 0) {
        tell(k, TL(lang(k), sweatbox_refused_seconds), max);
        return -1;
    }
    return 0;
}

static int cannot_wait(call *k, const sbx_cmd *cmd)
{
    tell(k, TL(lang(k), sweatbox_refused_cannot_wait), cmd->name);
    return -1;
}

static int unclear(call *k, const char *line, const char *first)
{
    char why[sizeof k->err];
    if (sbx_cmd_why(line, lang(k), why, sizeof why))
        obey_say(k, why);
    else
        tell(k, TL(lang(k), sweatbox_refused_command), first);
    return -1;
}

static int is_named(const sbx_cmd *cmd, const char *const *names)
{
    while (*names != NULL && strcmp(*names, cmd->name) != 0)
        names++;
    return *names != NULL;
}

/* "fh 250 cm 4000": these commands read so many words and no more, and what is behind them is another command without a comma between
 * them, or a mistake. Nothing is done then. The commands that are not here look at the end of the line themselves. */
static int too_many_words(call *k, const sbx_cmd *cmd, const char *args)
{
    static const char *const none[] = {
        "asfiled", "ctomlt", "ctomrt", "ctoc", "fph", "rns", "slowest", "fastest", "fas", "fs", "tg", "la", "ext", "msa",
        "mna", "ml3", "mr3", "el", "er", "mlt", "mrt", "id", "sn", "ss", "where", "getcoords", "p", "un", "del", "delall", "ops",
        "missed", "go", "tc", "td", "tb", "no270", "atx",
        NULL};
    static const char *const one[] = {
        "fh", "fhn", "tl", "tr", "tld", "trd", "elc", "eld", "elb", "erc", "erd", "erb", "ef", "sg", "ps", "sq", "sqi", "back", "skip",
        "taxispeed", "tspd", "seed", "rename", "sln", "spacing", "autodel", "reports", "appmode", "setairline", "orbit", "mls", "mrs",
        "xalt", "xspd", "fix", "loc", "circle", "sidestep", "ctopp", "cto", "m2", "cl", "lahso",
        NULL};
    char w[24];
    int n = 0, most = is_named(cmd, none) ? 0 : is_named(cmd, one) ? 1 : -1;
    for (args = next_word(args, w, sizeof w); most >= 0 && w[0] != '\0'; args = next_word(args, w, sizeof w)) {
        slice z = slice_cstr(w);
        if (strncmp(cmd->name, "cto", 3) == 0 && sbxt_ieq(z, "runway")) /* "cto 140 runway 28L": this_runway() looks at that */
            break;
        if ((n == 0 && ((strcmp(cmd->name, "cto") == 0 && side_of(w) != 0) || sbxt_ieq(z, "runway"))) ||
            (n > 0 && (sbxt_ieq(z, "degrees") || sbxt_ieq(z, "seconds") || sbxt_ieq(z, "sec") || sbxt_ieq(z, "s") || sbxt_ieq(z, "miles") ||
                       sbxt_ieq(z, "nm") || sbxt_ieq(z, "kt") || sbxt_ieq(z, "knots"))))
            continue; /* "cto left 250", "cl runway 28L", "in 30 seconds" */
        if (++n > most) {
            tell(k, TL(lang(k), sweatbox_navcmd_too_much), w, cmd->example);
            return -1;
        }
    }
    return 0;
}

/* What will be asked then has to make sense now. */
int obey_for_later(call *k, const char *line, const sbx_cmd **out)
{
    const char *p;
    char w[24], args[SBX_LINE_MAX + 1];
    int secs;
    const sbx_cmd *cmd;
    call inner = *k;
    (void)next_word(line, w, sizeof w);
    cmd = sbx_cmd_read(line, k->c != NULL, &p);
    while (cmd != NULL && (strcmp(cmd->name, "in") == 0 || strcmp(cmd->name, "at") == 0)) {
        if (strcmp(cmd->name, "at") == 0)
            p = sbx_cmd_behind_when(p);
        else {
            p = next_word(p, w, sizeof w);
            if (slice_to_int(slice_cstr(w), 1, IN_MAX_S, &secs) != 0) {
                tell(k, TL(lang(k), sweatbox_refused_seconds), IN_MAX_S);
                return -1;
            }
        }
        (void)next_word(p, w, sizeof w);
        cmd = sbx_cmd_read(p, k->c != NULL, &p);
    }
    if (w[0] == '\0')
        return strcmp(k->cmd->name, "in") == 0 ? no(k, TR(sweatbox_refused_in_which)) : no(k, TR(sweatbox_refused_at_which));
    if (cmd == NULL)
        return unclear(k, line, w);
    if ((cmd->flags & (SBX_C_DESK | SBX_C_LISTS)) || strcmp(cmd->name, "back") == 0 || strcmp(cmd->name, "skip") == 0)
        return cannot_wait(k, cmd);
    if ((cmd->flags & SBX_C_AIRCRAFT) && k->c == NULL) {
        tell(k, TL(lang(k), sweatbox_refused_needs_aircraft), cmd->name);
        return -1;
    }
    if (strlen(p) > SBX_LINE_MAX)
        return too_long(k);
    copy_str(args, sizeof args, p);
    inner.cmd = cmd;
    if (prefix_read(&inner, args) != 0 || too_many_words(k, cmd, args) != 0)
        return -1;
    if (inner.at >= 0) /* that airport is needed until then */
        sim_about_slot(k->s, (unsigned)inner.at);
    *out = cmd;
    return 0;
}

static int do_in(call *k)
{
    const char *rest;
    int secs;
    const sbx_cmd *cmd;
    uint32_t id;
    if (seconds(k, IN_MAX_S, &secs, &rest) != 0 || obey_for_later(k, rest, &cmd) != 0)
        return -1;
    id = (cmd->flags & SBX_C_AIRCRAFT) ? k->id : 0;
    if (sim_later(k->s, id, k->s->st.ms + (uint32_t)secs * 1000u, rest, 0) != 0)
        return no(k, TR(sweatbox_refused_too_many_wait));
    return 0;
}

static int do_back(call *k)
{
    const char *rest;
    int secs, got;
    if (seconds(k, SBX_REWIND_S, &secs, &rest) != 0)
        return -1;
    if (k->s->queued)
        return cannot_wait(k, k->cmd);
    got = sbx_sim_rewind(k->s, secs);
    k->c = NULL;
    if (got < 0)
        return no(k, TR(sweatbox_refused_nothing_before));
    tell(k, TNL(lang(k), sweatbox_answer_went_back, got), got);
    return 0;
}

static int do_skip(call *k)
{
    const char *rest;
    int secs, i;
    size_t j;
    if (seconds(k, SKIP_MAX_S, &secs, &rest) != 0)
        return -1;
    if (k->s->queued)
        return cannot_wait(k, k->cmd);
    if ((uint32_t)secs * 1000u > MS_MAX - k->s->st.ms)
        return no(k, TR(sweatbox_refused_too_old));
    k->s->depth--;
    for (i = 0; i < secs * 1000 / (int)SBX_STEP_MS; i++)
        sim_advance(k->s, NULL, NULL, 1);
    k->s->depth++;
    k->c = NULL;
    for (j = 0; j < k->s->st.n; j++)
        k->s->st.a[j].pub.jumps++;
    tell(k, TNL(lang(k), sweatbox_answer_went_on, secs), secs);
    return 0;
}

static int on_off(call *k, int *v)
{
    char w[8];
    next_word(k->args, w, sizeof w);
    copy_upper(w, sizeof w, w);
    if (strcmp(w, "ON") == 0)
        *v = 1;
    else if (strcmp(w, "OFF") == 0)
        *v = 0;
    else if (w[0] != '\0') {
        tell(k, TL(lang(k), sweatbox_refused_on_or_off), k->cmd->name, k->cmd->name);
        return -1;
    }
    if (*v)
        tell(k, TL(lang(k), sweatbox_answer_is_on), k->cmd->name);
    else
        tell(k, TL(lang(k), sweatbox_answer_is_off), k->cmd->name);
    return 0;
}

static int do_spacing(call *k) { return on_off(k, &k->s->st.spacing); }
static int do_autodel(call *k) { return on_off(k, &k->s->st.delete_parked); }
static int do_reports(call *k) { return on_off(k, &k->s->st.reports); }

static int do_ops(call *k)
{
    const state *st = &k->s->st;
    unsigned a = k->at >= 0 ? st->ops[k->at][0] : st->arrivals, d = k->at >= 0 ? st->ops[k->at][1] : st->departures;
    double min = st->ms / 60000.0;
    if (st->ms < 1000u)
        return no(k, TR(sweatbox_refused_no_time));
    if (a + d == 0)
        return no(k, TR(sweatbox_refused_no_operations));
    tell(k, TL(lang(k), sweatbox_answer_ops),
         min, a, d, a + d, a / min, d / min, (a + d) / min);
    return 0;
}

static int do_seed(call *k)
{
    char w[24];
    uint64_t v;
    next_word(k->args, w, sizeof w);
    if (slice_to_u64(slice_cstr(w), 10, &v) != 0)
        return no(k, TR(sweatbox_refused_seed_which));
    k->s->st.rng = v;
    return 0;
}

/* ---- debugging --------------------------------------------------------------------------------------------- */

static int do_fhn(call *k)
{
    ac *c = k->c;
    double hdg;
    char w[16];
    if (!airborne(c))
        return no_now(k, TR(sweatbox_refused_not_airborne));
    next_word(k->args, w, sizeof w);
    if (heading(k, w, &hdg) != 0)
        return NO_EXAMPLE(k, sweatbox_refused_heading);
    break_off(k);
    c->dep_hdg = -1.0;
    air_faces(c, hdg);
    c->pub.bank = c->pub.turn_dps = 0.0;
    c->pub.jumps++;
    fly_heading(c, hdg, 0);
    c->told_hdg = 1;
    return 0;
}

static int do_sln(call *k)
{
    ac *c = k->c;
    if (!airborne(c))
        return no_now(k, TR(sweatbox_refused_not_airborne));
    if (do_spd(k) != 0)
        return -1;
    air_speed(c, fmin(c->hold_kt, law_most(k->s, c)));
    c->pub.jumps++;
    return 0;
}

static int do_getcoords(call *k)
{
    const sbx_ac *p = &k->c->pub;
    tell(k, TL(lang(k), sweatbox_answer_coordinates), p->pos.lat, p->pos.lon, p->alt_ft, to_mag(k->s, p->hdg), p->gs_kt);
    return 0;
}

static int do_moveto(call *k)
{
    ac *c = k->c;
    char a[32], b[32];
    xy to;
    next_word(next_word(k->args, a, sizeof a), b, sizeof b);
    if (b[0] == '\0')
        return no(k, TR(sweatbox_refused_coordinates));
    if (place(k, &to) != 0)
        return -1;
    c->pub.jumps++;
    c->p = to;
    c->pub.pos = sbx_from_xy(&k->s->f->g.pl, to);
    if (!c->pub.on_ground)
        air_there(k->s, c, air_way(c));
    if (c->pub.on_ground) {
        ground_no_way(c);
        c->pub.gs_kt = 0.0;
        c->pub.cleared_takeoff = 0;
        c->line_up = c->stop = c->no_stop = 0;
        c->pend[0] = '\0';
        c->rw_surf = c->rw_end = c->lahso = -1;
        ground_any_exit(c);
        c->at_park = sim_surface_at(k->s, to, 60.0, SBX_PARKING);
        c->surf = c->at_park >= 0 ? -1 : sim_surface_at(k->s, to, 150.0, 0);
        if (c->surf >= 0 && k->s->f->apt.s[c->surf].kind == SBX_PARKING)
            c->surf = -1;
        c->pub.st = c->at_park >= 0 ? SBX_ST_PARKED : SBX_ST_HOLD;
    } else {
        break_off(k);
        fly_free(c);
        c->pub.st = SBX_ST_FLYING;
    }
    return 0;
}

static int do_appmode(call *k)
{
    tell(k, "%s", TL(lang(k), sweatbox_answer_appmode));
    return 0;
}

static int do_setairline(call *k)
{
    char w[8];
    size_t i;
    next_word(k->args, w, sizeof w);
    copy_upper(w, sizeof w, w);
    for (i = 0; w[i] != '\0'; i++)
        if (!((w[i] >= 'A' && w[i] <= 'Z')) || i >= 3u)
            return no(k, TR(sweatbox_refused_airline));
    if (i != 0 && i != 3u)
        return no(k, TR(sweatbox_refused_airline));
    copy_str(k->s->st.airline, sizeof k->s->st.airline, w);
    if (i == 0)
        tell(k, "%s", TL(lang(k), sweatbox_answer_airlines_again));
    return 0;
}

/* ---- adding ---------------------------------------------------------------------------------------------------- */

static int do_add(call *k)
{
    char text[1000] = "", *p, *end;
    int rc = gen_add(k->s, k->args, text, sizeof text);
    k->c = NULL; /* the others have moved in memory */
    if (rc == 0)
        sim_work_here(k->s);
    for (p = text; *p != '\0'; p = end) { /* a line can have more behind it */
        end = p + strcspn(p, "\n");
        if (*end != '\0')
            *end++ = '\0';
        tell(k, "%s", p);
    }
    return rc;
}

static int do_arrivals(call *k)
{
    int rc = gen_arrivals(k->s, k->args, k->out, k->ctx);
    k->c = NULL;
    if (rc == 0)
        sim_work_here(k->s);
    return rc;
}

static int do_departures(call *k)
{
    int rc = gen_departures(k->s, k->args, k->out, k->ctx);
    k->c = NULL;
    if (rc == 0)
        sim_work_here(k->s);
    return rc;
}

/* ---- all of them ------------------------------------------------------------------------------------------------- */

static const struct {
    const char *name;
    int (*fn)(call *k);
} todo[] = {
    {"add", do_add},         {"arrivals", do_arrivals}, {"departures", do_departures},
    {"push", do_push}, {"taxi", do_taxi},       {"hold", do_hold},         {"res", do_res},
    {"cross", do_cross},     {"nostop", do_nostop},     {"pass", do_pass},
    {"giveway", do_giveway}, {"follow", do_follow},
    {"pos", do_pos},         {"hs", do_hs},             {"cto", do_cto},
    {"ctomlt", do_ctomlt},   {"ctomrt", do_ctomrt},     {"ctopp", do_ctopp},
    {"ctoc", do_ctoc},       {"fh", do_fh},             {"tl", do_tl},
    {"tr", do_tr},           {"fph", do_fph},           {"cm", do_cm},
    {"cl", do_cl},           {"contact", do_contact},
    {"spd", do_spd},         {"dct", do_dct},           {"app", do_app},
    {"orbit", do_orbit},     {"land", do_land},         {"elc", do_elc},
    {"eld", do_eld},         {"elb", do_elb},           {"erc", do_erc},
    {"erd", do_erd},         {"erb", do_erb},           {"ef", do_ef},
    {"mlt", do_mlt},         {"mrt", do_mrt},           {"fs", do_fs},
    {"tg", do_tg},           {"sg", do_sg},             {"la", do_la},
    {"go", do_go},           {"ga", do_ga},             {"ext", do_ext},
    {"tc", do_tc},           {"td", do_td},             {"tb", do_tb},
    {"msa", do_msa},         {"mna", do_mna},           {"ps", do_ps},
    {"ml3", do_ml3},         {"mr3", do_mr3},           {"m2", do_m2},
    {"no270", do_no270},     {"mls", do_mls},           {"mrs", do_mrs},
    {"lahso", do_lahso},     {"el", do_el},             {"er", do_er},
    {"exit", do_exit},       {"tspd", do_tspd},         {"taxispeed", do_taxispeed},
    {"active", use_obey},
    {"sq", do_sq},           {"sqi", do_sqi},           {"id", do_id},
    {"sn", do_sn},           {"ss", do_ss},             {"say", do_say},
    {"fp", do_fp},           {"vp", do_vp},             {"remarks", do_remarks},
    {"rename", do_rename},   {"p", do_p},               {"un", do_un},
    {"del", do_del},         {"delall", do_delall},     {"in", do_in},
    {"back", do_back},       {"skip", do_skip},         {"spacing", do_spacing},
    {"autodel", do_autodel}, {"reports", do_reports},   {"ops", do_ops},
    {"seed", do_seed},       {"fhn", do_fhn},           {"sln", do_sln},
    {"getcoords", do_getcoords}, {"moveto", do_moveto}, {"appmode", do_appmode},
    {"setairline", do_setairline},
};

/* The aircraft is as it was before the command. */
static void as_before(call *k, const ac *was)
{
    ac *c = k->id != 0 ? sim_get(k->s, k->id) : NULL;
    if (c != NULL && was->pub.id != 0) {
        way *w = c->way, *then = c->then;
        fplan *p = c->plan;
        *c = *was;
        way_drop(w);
        way_drop(then);
        fplan_drop(p);
    } else {
        way_drop(was->way);
        way_drop(was->then);
        fplan_drop(was->plan);
    }
}

/* It has looked at more of the navigation data than a command may: that is the answer. */
static int too_much(call *k, const ac *was)
{
    as_before(k, was);
    k->s->looks = 0;
    tell(k, "%s", TL(lang(k), sweatbox_fms_too_much));
    return -1;
}

void sbx_sim_next_line(sbx_sim *s) { s->lines++; }

/* The command is about its aircraft's airport, or the one `here`. */
static void about(call *k)
{
    k->s->named = 0;
    sim_about(k->s, k->c);
}

/* Somebody has cleared it: at that airport it is an instructor's business from now on, also when nobody works there. */
static void now_yours(call *k)
{
    static const char *const approach[] = {"app", "ptac", "loc", "visual", "circle", "sidestep", "return", NULL};
    ac *c = k->c;
    int at_goal = is_named(k->cmd, approach);
    if (c == NULL || k->s->nfield < 2u || !(at_goal || strcmp(k->cmd->name, "land") == 0 || k->cmd->group == SBX_G_GROUND ||
                                            k->cmd->group == SBX_G_TAKEOFF || k->cmd->group == SBX_G_PATTERN)) /* `cl` too */
        return;
    sim_yours(k->s, c, at_goal && c->plan != NULL && c->plan->arr[0] != '\0' && (c->nav == NAV_FMS || c->fms.join) ? c->plan->arr : k->s->f->apt.icao);
}

/* Somebody who goes back in time wants to find it as it was after this command: not of those that only say something, or are about time. */
static int tells(const sbx_cmd *c)
{
    static const char *const NOT[] = {"p", "un", "back", "skip", "ops"};
    size_t i;
    for (i = 0; i < sizeof NOT / sizeof NOT[0]; i++)
        if (strcmp(c->name, NOT[i]) == 0)
            return 0;
    return (c->flags & (SBX_C_LISTS | SBX_C_LOOKS)) == 0;
}

static int obey(sbx_sim *s, uint32_t id, const char *line, sbx_out_fn out, void *ctx)
{
    call k;
    ac was;
    char word[24], args[SBX_LINE_MAX + 1], clean[2u * SBX_LINE_MAX], plain[SBX_PLAIN_MAX];
    const char *p;
    size_t i, n;
    int rc = -1, surf = -1, end = -1;
    memset(&k, 0, sizeof k);
    k.s = s;
    k.id = id;
    k.at = -1;
    k.out = out;
    k.ctx = ctx;
    copy_text(clean, sizeof clean, line);
    (void)next_word(clean, word, sizeof word);
    if (id != 0 && sbx_cmd_plain(clean, plain, sizeof plain) < 0)
        return unclear(&k, clean, word);
    k.cmd = sbx_cmd_read(id != 0 ? plain : clean, id != 0, &p);
    n = strlen(p);
    while (n > 0 && blank(p[n - 1u]))
        n--;
    if (n > SBX_LINE_MAX)
        return too_long(&k);
    memcpy(args, p, n);
    args[n] = '\0';
    k.args = args;
    if (k.cmd == NULL)
        return unclear(&k, clean, word);
    k.c = id != 0 ? sim_get(s, id) : NULL;
    if (k.c != NULL && k.c->pub.on_ground && strcmp(k.cmd->name, "hfix") == 0) /* "hold at E1" */
        k.cmd = sbx_cmd_find("hold", 4);
    if (k.cmd->flags & SBX_C_DESK) {
        tell(&k, TL(lang(&k), sweatbox_refused_not_simulation), k.cmd->name);
        return -1;
    }
    if (s->queued && (k.cmd->flags & SBX_C_LISTS)) /* from a scenario or a saved session */
        return cannot_wait(&k, k.cmd);
    if ((k.cmd->flags & SBX_C_AIRCRAFT) && k.c == NULL) {
        tell(&k, TL(lang(&k), sweatbox_refused_needs_aircraft), k.cmd->name);
        return -1;
    }
    if (prefix_read(&k, args) != 0)
        return -1;
    if (!s->queued && too_many_words(&k, k.cmd, args) != 0) /* what a scenario has was always taken */
        return -1;
    if (!sim_have(s) && (k.cmd->group == SBX_G_ADD || k.c != NULL))
        return no(&k, TR(sweatbox_refused_no_airport));
    if (s->depth == 0 && !s->queued && k.c != NULL) {
        if (sim_first_lines(s, id) != 0)
            return no(&k, TR(sweatbox_refused_first_commands));
        k.c = sim_get(s, id);
        if (k.c == NULL)
            return no(&k, TR(sweatbox_refused_gone));
    }
    memset(&was, 0, sizeof was);
    if (s->depth == 0) {
        s->work = s->ahead = WAY_WORK_MAX;
        s->looks = NAV_WORK_MAX;
        if (k.c != NULL) {
            was = *k.c;
            way_keep(was.way);
            way_keep(was.then);
            fplan_keep(was.plan);
        }
    }
    if (k.c != NULL) {
        surf = k.c->rw_surf;
        end = k.c->rw_end;
    }
    about(&k);
    s->depth++;
    if (prefix_obey(&k) == 0)
        for (i = nav_obey(&k, &rc) ? sizeof todo / sizeof todo[0] : 0; i < sizeof todo / sizeof todo[0]; i++)
            if (strcmp(todo[i].name, k.cmd->name) == 0) {
                rc = todo[i].fn(&k);
                break;
            }
    if (rc == 0) {
        nav_took(&k);
        nav_return_waits(&k);
        now_yours(&k);
    }
    s->depth--;
    if (s->depth == 0) {
        ac *c = id != 0 ? sim_get(s, id) : NULL;
        if (s->looks < 0)
            rc = too_much(&k, &was);
        else if (rc != 0 && (k.undo || (c != NULL && c->slot != was.slot))) /* it does not belong to another airport either */
            as_before(&k, &was);
        else {
            way_drop(was.way);
            way_drop(was.then);
            fplan_drop(was.plan);
        }
        c = id != 0 ? sim_get(s, id) : NULL;
        if (c != NULL) { /* the answer already says what it does now */
            sim_about(s, c);
            if (rc == 0) {
                ground_told(s, c);
                clr_in_step(&k, c);
            }
            if (ground_forgets_taxi(c, surf, end))
                tell(&k, "%s", TL(lang(&k), sweatbox_answer_taxi_forgotten));
            ac_refresh(s, c);
        }
        sim_remove_dead(s);
        sim_waits(s);
        if (rc == 0 && !s->queued && tells(k.cmd)) /* one that waited its time comes again by itself */
            s->told = 1;
    }
    return rc;
}

int sbx_sim_command(sbx_sim *s, uint32_t id, const char *line, sbx_out_fn out, void *ctx)
{
    const ac *c = sim_get(s, id);
    int same = c != NULL && c->slot == s->at, named = s->named, rc;
    unsigned at = s->at;
    rc = obey(s, id, line, out, ctx);
    /* a command inside a command: the other one goes on with the airport that it was about */
    s->named = s->depth > 0 && named;
    c = s->depth > 0 && same ? sim_get(s, id) : NULL;
    sim_about_slot(s, c != NULL ? c->slot : s->depth > 0 ? at : s->primary);
    return rc;
}
