/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* "Give way to EIN123", "follow EIN123": where the ways of two aircraft meet, who has to go first, and until when the
 * other one waits. It is worked out from the two ways, and again when one of them has another way.
 *
 * It waits at one place, short of where the other one will come. When that one is in front of it on the same way, or
 * has crossed, spacing does the rest as for everybody. Nobody waits for ever: when the other one does not come there any
 * more, or waits for this one itself, it goes on and says so. */
#include <math.h>
#include <string.h>

#include "sweatbox/internal.h"
#include "text/sweatbox.h"

#define STEP_FT 15.0
#define LATE_RATE 5.0      /* ft/s2: so hard it brakes at the most for this */
#define EACH_S 4.0         /* so long two stand and wait for each other */
#define SAME_WAY 60.0      /* degrees */
#define SHORT_FT 20.0      /* it stops that much before it has to */

/* Where one way comes to another one. */
typedef struct {
    double from, to;       /* on mine: there it is within reach of the other's */
    double first, last;    /* on the other's: that part of it */
    int same;              /* they go on in the same direction */
} meeting;

/* The next place from b on of that way which is within `wide` feet of p, or -1. */
static double near_way(const way *w, double b, xy p, double wide)
{
    size_t i = 0;
    while (b <= w->len) {
        double d = sbx_xy_dist(p, way_xy(w, b, &i));
        if (d < wide)
            return b;
        b += fmax(d - wide, STEP_FT); /* it cannot be nearer before that */
    }
    return -1.0;
}

static double moving(const way *w, double s)
{
    waypt q;
    size_t i = 0;
    way_at(w, s, &i, &q);
    return w->back > s ? sbx_norm360(q.h + 180.0) : q.h;
}

/* From a on along mine, and from b on along the other's. */
static int meet(const way *mine, double a, const way *other, double b, double wide, meeting *m)
{
    size_t i = 0;
    double hit = -1.0, s;
    for (; a <= mine->len && (hit = near_way(other, b, way_xy(mine, a, &i), wide)) < 0.0; a += STEP_FT) {
    }
    if (hit < 0.0)
        return 0;
    m->from = m->to = a;
    m->first = m->last = hit;
    for (s = a; s <= mine->len; s += STEP_FT) {
        xy p = way_xy(mine, s, &i);
        double at = near_way(other, fmax(b, m->first - wide), p, wide), k;
        size_t j = 0;
        if (at < 0.0 || at > m->last + 2.0 * wide)
            break;
        m->to = s;
        m->first = fmin(m->first, at);
        for (k = at; k <= other->len && sbx_xy_dist(p, way_xy(other, k, &j)) < wide; k += STEP_FT)
            m->last = fmax(m->last, k);
    }
    s = fmin(m->to, m->from + 3.0 * wide);
    hit = near_way(other, m->first, way_xy(mine, s, &i), wide);
    m->same = fabs(sbx_angle(moving(mine, s), moving(other, hit < 0.0 ? m->first : fmin(hit + wide, m->last)))) < SAME_WAY;
    return 1;
}

static double half(const ac *c) { return c->t->length_ft / 2.0; }

/* Is it in front already, or through? */
static int has_passed(const ac *o, const meeting *m)
{
    return m->same ? o->s >= m->first + half(o) + STEP_FT : o->s - half(o) >= m->last;
}

enum { M_WAITS = 0, M_AHEAD, M_APART, M_LATE, M_NO_WAY };

/* Works out where it waits. from, theirs: from there on along the two ways. */
static int look(ac *c, const ac *o, double from, double theirs)
{
    double wide = fmax(ground_wide(c, o), ground_wide(o, c)), need = stop_ft(ac_fps(c), LATE_RATE);
    meeting m;
    int ahead = 0, next;
    c->gives_s = c->gives_end = -1.0;
    if (o->way == NULL && o->then == NULL)
        return M_NO_WAY;
    if (c->way == NULL)
        return M_APART;
    for (;;) {
        next = !(o->way != NULL && meet(c->way, from, o->way, theirs, wide, &m));
        if (next && !(o->then != NULL && meet(c->way, from, o->then, 0.0, wide, &m)))
            break;
        if (!next && (has_passed(o, &m) || (m.same && m.first <= o->s + STEP_FT && m.from > c->s + half(c)))) {
            c->gives_end = m.same ? m.to : c->gives_end;
            ahead = 1;
            if (!c->follows || m.to + STEP_FT > c->way->len || m.last + STEP_FT > o->way->len)
                break;
            from = m.to + STEP_FT; /* further on they may part, and meet again */
            theirs = m.last + STEP_FT;
            continue;
        }
        if (c->s + need > m.from - half(c) + 0.3 * c->t->span_ft)
            return ahead ? M_AHEAD : M_LATE;
        c->gives_s = fmax(m.from - half(c) - SHORT_FT, c->s + need);
        c->gives_from = m.first;
        c->gives_upto = m.last;
        c->gives_same = m.same;
        c->gives_later = next; /* on the way that it has after this one */
        return M_WAITS;
    }
    if (ahead && (c->gives_end >= 0.0 || !c->follows))
        return M_AHEAD;
    if (c->then != NULL && ((o->way != NULL && meet(c->then, 0.0, o->way, theirs, wide, &m)) ||
                            (o->then != NULL && meet(c->then, 0.0, o->then, 0.0, wide, &m))))
        return M_WAITS; /* on the way that comes after this one */
    return M_APART;
}

static uint32_t number(const way *w) { return w != NULL ? w->no : 0; }

/* Have the ways changed since it was worked out? Then these are the ones from now on. */
static int other_ways(ac *c, const ac *o)
{
    uint32_t of[4];
    of[0] = number(c->way);
    of[1] = number(c->then);
    of[2] = number(o->way);
    of[3] = number(o->then);
    if (memcmp(of, c->gives_of, sizeof of) == 0)
        return 0;
    memcpy(c->gives_of, of, sizeof of);
    return 1;
}

void give_way_no_more(ac *c)
{
    c->gives_to = 0;
    c->follows = c->giving = 0;
    c->gives_s = c->gives_end = -1.0;
    memset(c->gives_of, 0, sizeof c->gives_of);
}

void give_way_loaded(sbx_sim *s)
{
    size_t i;
    for (i = 0; i < s->st.n; i++) {
        ac *c = &s->st.a[i], *o = c->gives_to != 0 ? sim_get(s, c->gives_to) : NULL;
        if (o == NULL)
            continue; /* reported with the first step */
        sim_about(s, c);
        ground_ahead(s, c);
        ground_ahead(s, o);
        (void)other_ways(c, o);
    }
    sim_rest(s);
}

/* Does o wait for c, or for one that does? */
static int waits_for(sbx_sim *s, const ac *o, const ac *c, int now)
{
    int n;
    for (n = 0; o != NULL && n < 100; n++) {
        uint32_t id = now ? (o->pub.st == SBX_ST_FOLLOW ? o->behind : 0) : o->gives_to;
        if (id == c->pub.id)
            return 1;
        o = id != 0 ? sim_get(s, id) : NULL;
    }
    return 0;
}

int give_way(sbx_sim *s, ac *c, ac *o, int follow, char *err, size_t cap)
{
    text_lang l = s->cfg.lang;
    ac was = *c;
    int rc;
    if (!sim_same_field(c, o)) {
        text_snprintf(err, cap, TL(l, sweatbox_refused_first_apart), o->pub.callsign);
        return GIVES_WAY_APART;
    }
    ground_ahead(s, c);
    ground_ahead(s, o);
    if (c == o)
        copy_str(err, cap, TL(l, sweatbox_refused_first_itself));
    else if (c->way == NULL && c->then == NULL)
        text_snprintf(err, cap, TL(l, sweatbox_refused_first_no_way), o->pub.callsign);
    else if (waits_for(s, o, c, 0))
        text_snprintf(err, cap, TL(l, sweatbox_refused_first_each_other), o->pub.callsign);
    else {
        c->gives_to = o->pub.id;
        c->follows = follow;
        (void)other_ways(c, o);
        rc = look(c, o, c->s, o->s);
        if (rc == M_WAITS || (rc == M_AHEAD && follow))
            return GIVES_WAY;
        c->gives_to = was.gives_to; /* as it was */
        c->follows = was.follows;
        c->gives_s = was.gives_s;
        c->gives_end = was.gives_end;
        c->gives_from = was.gives_from;
        c->gives_upto = was.gives_upto;
        c->gives_same = was.gives_same;
        c->gives_later = was.gives_later;
        memcpy(c->gives_of, was.gives_of, sizeof c->gives_of);
        if (rc == M_AHEAD) {
            text_snprintf(err, cap, TL(l, sweatbox_answer_first_ahead), o->pub.callsign);
            return GIVES_WAY_AHEAD;
        }
        if (rc == M_NO_WAY)
            text_snprintf(err, cap, TL(l, sweatbox_refused_first_stays), o->pub.callsign);
        else if (rc == M_APART)
            text_snprintf(err, cap, TL(l, sweatbox_refused_first_apart), o->pub.callsign);
        else
            text_snprintf(err, cap, TL(l, sweatbox_refused_first_late), o->pub.callsign);
        return rc == M_LATE ? GIVES_WAY_NOT : GIVES_WAY_APART;
    }
    return GIVES_WAY_NOT;
}

double give_way_at(sbx_sim *s, ac *c)
{
    ac *o = c->gives_to != 0 ? sim_get(s, c->gives_to) : NULL;
    text_lang l = s->cfg.lang;
    if (c->gives_to == 0)
        return -1.0;
    if (c->way == NULL && c->pend[0] == '\0') { /* it is where it was to go */
        give_way_no_more(c);
        return -1.0;
    }
    if (o == NULL || o->dead) {
        give_way_no_more(c);
        sim_report(s, c, "%s", TL(l, sweatbox_report_first_gone));
        return -1.0;
    }
    if (!o->pub.on_ground || o->pub.st == SBX_ST_TAKEOFF || !sim_same_field(c, o)) { /* on its way, or not here yet: neither is on a taxiway */
        give_way_no_more(c);
        return -1.0;
    }
    if (other_ways(c, o)) {
        int over = c->gives_end >= 0.0, rc = look(c, o, c->s, o->s); /* over: it did follow it */
        if (rc == M_AHEAD && !c->follows)
            give_way_no_more(c);
        else if (rc == M_LATE) {
            give_way_no_more(c);
            sim_report(s, c, TL(l, sweatbox_report_first_late), o->pub.callsign);
        } else if (rc == M_APART || rc == M_NO_WAY) {
            give_way_no_more(c);
            if (!over && rc == M_APART) /* M_NO_WAY: it has come to the end of its way */
                sim_report(s, c, TL(l, sweatbox_report_first_apart), o->pub.callsign);
        }
        if (c->gives_to == 0)
            return -1.0;
    }
    if (c->gives_s < 0.0) { /* it is behind it, or the place comes only later */
        if (c->gives_end >= 0.0 && c->s > c->gives_end)
            give_way_no_more(c);
        return -1.0;
    }
    if (!c->gives_later) {
        meeting m;
        memset(&m, 0, sizeof m);
        m.first = c->gives_from;
        m.last = c->gives_upto;
        m.same = c->gives_same;
        if (has_passed(o, &m)) {
            int rc = c->follows ? look(c, o, c->s, o->s) : M_APART;
            if (rc != M_WAITS && rc != M_AHEAD)
                give_way_no_more(c);
            return c->gives_s;
        }
    }
    if (c->giving && c->pub.st == SBX_ST_FOLLOW && c->wait_s > EACH_S && waits_for(s, o, c, 1)) {
        give_way_no_more(c);
        sim_report(s, c, TL(l, sweatbox_report_first_each_other), o->pub.callsign);
        return -1.0;
    }
    return c->gives_s;
}
