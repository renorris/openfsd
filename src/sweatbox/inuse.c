/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The active runway of each airport, and the command `active`. The instructor sets it, or it follows the wind; in a light wind the
 * traffic, and without any it stays as it was. Every other runway is used in the direction that goes with it: "cross 17", not 35, says
 * who holds short there. */
#include <math.h>
#include <string.h>

#include "sweatbox/obey.h"
#include "text/sweatbox.h"

#define LIGHT_KT 5.0          /* less than that decides nothing (FAA order JO 7110.65, 3-5-1) */
#define STAYS_KT 3.0          /* another runway has to be better by so much */
#define FT_PER_KT 1000.0      /* a runway so much shorter than the longest is like a knot less of headwind, */
#define SHORT_KT 10.0         /* up to so many; */
#define SHORT_PART 0.4        /* shorter than that part of it, it is never the active one by itself */
#define ALONG 0.5             /* the cosine of 60 degrees: a runway within that is used in the same direction */
#define ACROSS_KT 2.0         /* one that is not: so much headwind decides */
#define LOOK_STEPS 25u        /* it is looked at every 5 s */

static double along(double a, double b) { return cos(sbx_angle(a, b) * RAD); }

static void blows_on(const sbx_sim *s, const sbx_field *f, const rwview *v, air_rwy *out)
{
    air_runway_at(s, sbx_from_xy(&f->g.pl, rw_at(v, 0.5 * v->len, 0.0)), f->apt.field_ft, v->course, out);
}

/* How much of the traffic says that one takes off and lands in that direction. */
static double traffic(const sbx_sim *s, unsigned slot, double course)
{
    const net *g = &s->slot[slot].f->g;
    double sum = 0.0;
    size_t i;
    for (i = 0; i < s->st.n; i++) {
        const ac *c = &s->st.a[i];
        const fplan *p = c->plan;
        rwview v;
        double w = 0.0;
        if (c->dead || c->slot != slot)
            continue;
        if (!c->pub.on_ground) {
            if ((c->nav == NAV_LEG || c->nav == NAV_PATH) && rw_view(g, c->rw_surf, c->rw_end, &v) == 0)
                w = 3.0;
            else if (p != NULL && sbxt_ieq(slice_cstr(p->arr), g->apt->icao) && p->rwy_arr[0] != '\0' && rw_find(g, p->rwy_arr, &v) == 0)
                w = 2.0;
        } else if (c->way != NULL && c->way->dep_surf >= 0 && rw_view(g, c->way->dep_surf, c->way->dep_end, &v) == 0)
            w = 2.0;
        else if ((c->pub.st == SBX_ST_POSITION || c->pub.st == SBX_ST_TAKEOFF || c->pub.st == SBX_ST_LANDING) && rw_view(g, c->rw_surf, c->rw_end, &v) == 0)
            w = 2.0;
        if (w > 0.0 && along(v.course, course) > ALONG)
            sum += w;
    }
    return sum;
}

/* The one that fits best now, and why; 0: the airport has none. */
static int choose(const sbx_sim *s, unsigned slot, inuse *u)
{
    const sbx_field *f = s->slot[slot].f;
    double longest = 0.0, best = -1e18, most = 0.0, wind = 0.0;
    rwview old;
    int was = u->from != 0 && rw_view(&f->g, u->surf, u->end, &old) == 0, surf = -1, end = 0, from = SBX_ACTIVE_CALM;
    size_t i;
    int k;
    for (i = 0; i < 2u * f->g.nrw; i++) {
        rwview v;
        air_rwy a;
        if (rw_view(&f->g, f->g.rw[i / 2u].surf, (int)(i % 2u), &v) != 0)
            continue;
        blows_on(s, f, &v, &a);
        wind = fmax(wind, hypot(a.head, a.across));
        longest = fmax(longest, v.len); /* the whole pavement: a displaced threshold does not turn an airport round */
        most = fmax(most, traffic(s, slot, v.course));
    }
    if (wind >= LIGHT_KT)
        from = SBX_ACTIVE_WIND;
    else if (most > 0.0)
        from = SBX_ACTIVE_TRAFFIC;
    for (i = 0; i < f->g.nrw; i++)
        for (k = 0; k < 2; k++) {
            int now = was && u->surf == f->g.rw[i].surf && u->end == k;
            double score, west;
            rwview v;
            air_rwy a;
            if (rw_view(&f->g, f->g.rw[i].surf, k, &v) != 0 || (v.len < SHORT_PART * longest && !now))
                continue;
            blows_on(s, f, &v, &a);
            west = sbx_norm360(v.course) >= 180.0 ? 0.01 : 0.0; /* of two that are the same: most winds are from there */
            score = west + (now ? STAYS_KT : 0.0) - fmin((longest - v.len) / FT_PER_KT, SHORT_KT);
            if (from == SBX_ACTIVE_WIND)
                score += a.head - air_costs(&a);
            else if (from == SBX_ACTIVE_TRAFFIC)
                score += 100.0 * traffic(s, slot, v.course) + (now ? 50.0 : 0.0); /* as many the other way do not turn it round */
            else
                score += now ? 100.0 : 0.0;
            if (score > best) {
                best = score;
                surf = f->g.rw[i].surf;
                end = k;
            }
        }
    if (surf < 0)
        return 0;
    u->surf = surf;
    u->end = end;
    u->from = (uint8_t)from;
    return 1;
}

/* Which end of each runway goes with the active one. */
static uint64_t ends_with(const sbx_sim *s, unsigned slot, const inuse *u)
{
    const sbx_field *f = s->slot[slot].f;
    uint64_t ends = 0;
    size_t i;
    rwview on, v;
    if (rw_view(&f->g, u->surf, u->end, &on) != 0)
        return 0;
    for (i = 0; i < f->g.nrw && i < 64u; i++) {
        double same;
        air_rwy a;
        if (rw_view(&f->g, f->g.rw[i].surf, 0, &v) != 0)
            continue;
        same = v.surf == on.surf ? (on.end ? -1.0 : 1.0) : along(v.course, on.course);
        blows_on(s, f, &v, &a);
        if (fabs(same) <= ALONG && hypot(a.head, a.across) >= LIGHT_KT && fabs(a.head) > ACROSS_KT)
            same = a.head;
        ends |= (uint64_t)(same < 0.0) << i;
    }
    return ends;
}

/* What pilots and the window call things follows, also while time stands still. */
static void names_change(sbx_sim *s, unsigned slot)
{
    const unsigned at = s->at;
    size_t i;
    s->names++;
    for (i = 0; i < s->st.n; i++)
        if (s->st.a[i].slot == slot && !s->st.a[i].dead) {
            sim_about(s, &s->st.a[i]);
            ac_refresh(s, &s->st.a[i]);
        }
    sim_about_slot(s, at);
}

/* The ends that go with the active runway, once that is known. was: how it was before. */
static void ends_change(sbx_sim *s, unsigned slot, const inuse *was)
{
    inuse *u = &s->st.use[slot];
    u->ends = u->from != 0 ? ends_with(s, slot, u) : 0;
    if (was->ends != u->ends || (was->from == 0) != (u->from == 0))
        names_change(s, slot);
}

void use_now(sbx_sim *s, unsigned slot)
{
    inuse *u = &s->st.use[slot], was = *u;
    const sbx_field *f = s->slot[slot].f;
    rwview v;
    if (f == NULL) {
        memset(u, 0, sizeof *u);
        return;
    }
    if (u->hand[0] != '\0' && rw_find(&f->g, u->hand, &v) == 0) {
        u->surf = v.surf;
        u->end = v.end;
        u->from = SBX_ACTIVE_HAND;
    } else {
        u->hand[0] = '\0';
        if (u->from == SBX_ACTIVE_HAND || !choose(s, slot, u)) {
            memset(u, 0, sizeof *u); /* what somebody had set is no reason to stay with it */
            (void)choose(s, slot, u);
        }
    }
    if (was.from == SBX_ACTIVE_WIND && u->from == SBX_ACTIVE_WIND && s->slot[slot].worked && s->st.ms > 0 &&
        (was.surf != u->surf || was.end != u->end))
        sim_say(s, SBX_SAY_NOTICE, NULL, TL(s->cfg.lang, sweatbox_notice_active_turns), f->apt.icao, rw_name(&f->g, u->surf, u->end));
    ends_change(s, slot, &was);
}

/* A session that was saved goes on with the runways it had: the next look decides, as if it had not been away. */
void use_loaded(sbx_sim *s, unsigned read)
{
    unsigned k;
    for (k = 0; k < SBX_SIM_FIELDS; k++) {
        const inuse was = s->st.use[k];
        if ((read >> k & 1u) && s->slot[k].f != NULL && was.from != 0)
            ends_change(s, k, &was);
        else
            use_now(s, k);
    }
}

void use_all(sbx_sim *s)
{
    unsigned k;
    for (k = 0; k < SBX_SIM_FIELDS; k++)
        use_now(s, k);
}

void use_look(sbx_sim *s)
{
    if (s->st.ms / SBX_STEP_MS % LOOK_STEPS == 0)
        use_all(s);
}

uint64_t use_ends(const sbx_sim *s, unsigned slot) { return slot < SBX_SIM_FIELDS ? s->st.use[slot].ends : 0; }

uint64_t rw_ends(const net *g, const char *active)
{
    uint64_t ends = 0;
    char w[SBX_NAME_MAX + 1];
    size_t i;
    while (active != NULL && *active != '\0') {
        active = next_word(active, w, sizeof w);
        for (i = 0; i < g->nrw && i < 64u && w[0] != '\0'; i++)
            if (sbxt_icmp(g->apt->s[g->rw[i].surf].name2, w) == 0)
                ends |= (uint64_t)1 << i;
    }
    return ends;
}

int rw_used(const net *g, uint64_t ends, int surf)
{
    size_t i;
    for (i = 0; i < g->nrw && i < 64u; i++)
        if (g->rw[i].surf == surf)
            return (int)(ends >> i & 1u);
    return 0;
}

const char *use_name(const sbx_sim *s, unsigned slot, int surf)
{
    const net *g = &sim_field_of(s, slot)->g;
    return rw_name(g, surf, rw_used(g, use_ends(s, slot), surf));
}

const char *use_hold(const net *g, uint64_t ends, const wayhold *h)
{
    if ((h->flags & (H_CLEAR | H_DEPARTURE | H_NAMED)) || h->surf < 0 || g->apt->s[h->surf].kind != SBX_RUNWAY)
        return h->name;
    return rw_name(g, h->surf, rw_used(g, ends, h->surf));
}

const char *use_hold_of(const sbx_sim *s, const ac *c, const wayhold *h) { return use_hold(&sim_field_of(s, c->slot)->g, use_ends(s, c->slot), h); }

int use_view(const sbx_sim *s, unsigned slot, rwview *out)
{
    const inuse *u = slot < SBX_SIM_FIELDS ? &s->st.use[slot] : NULL;
    return u == NULL || u->from == 0 ? -1 : rw_view(&sim_field_of(s, slot)->g, u->surf, u->end, out);
}

uint32_t sbx_sim_names(const sbx_sim *s) { return s->names; }

int sbx_sim_active(const sbx_sim *s, const char *icao, char *ends, size_t cap)
{
    const int slot = icao[0] == '\0' ? (int)s->primary : sim_slot(s, icao);
    const sbx_field *f = slot >= 0 ? s->slot[slot].f : NULL;
    const inuse *u = slot >= 0 ? &s->st.use[slot] : NULL;
    size_t i, n;
    ends[0] = '\0';
    if (f == NULL || u->from == 0)
        return 0;
    copy_str(ends, cap, rw_name(&f->g, u->surf, u->end));
    for (i = 0; i < f->g.nrw && i < 64u; i++) {
        const char *z = rw_name(&f->g, f->g.rw[i].surf, (int)(u->ends >> i & 1u));
        n = strlen(ends);
        if (f->g.rw[i].surf == u->surf || z[0] == '\0' || n + 1u + strlen(z) >= cap)
            continue;
        ends[n] = ' ';
        copy_str(ends + n + 1u, cap - n - 1u, z);
    }
    return u->from;
}

/* ---- the command ------------------------------------------------------------------------- */

#define LANG(k) ((k)->s->cfg.lang)

static void tell_active(call *k)
{
    const text_lang l = LANG(k);
    const inuse *u = &k->s->st.use[k->s->at];
    const char *at = k->s->f->apt.icao, *rw = rw_name(&k->s->f->g, u->surf, u->end);
    char text[SAY_MAX];
    if (u->from == 0)
        text_snprintf(text, sizeof text, TL(l, sweatbox_answer_active_none), at);
    else
        text_snprintf(text, sizeof text, u->from == SBX_ACTIVE_HAND ? TL(l, sweatbox_answer_active_hand) :
                      u->from == SBX_ACTIVE_WIND ? TL(l, sweatbox_answer_active_wind) :
                      u->from == SBX_ACTIVE_TRAFFIC ? TL(l, sweatbox_answer_active_traffic) : TL(l, sweatbox_answer_active_calm), at, rw);
    obey_say(k, text);
}

int use_word(const call *k, char rw[SBX_NAME_MAX + 1])
{
    const inuse *u = &k->s->st.use[k->s->at];
    if (!sim_have(k->s) || u->from == 0 || (k->c != NULL && k->c->plan != NULL && k->c->plan->arr[0] != '\0' && fms_not_here(k->s, k->c->plan)))
        return -1;
    copy_str(rw, SBX_NAME_MAX + 1u, rw_name(&k->s->f->g, u->surf, u->end));
    return 0;
}

int use_obey(call *k)
{
    sbx_sim *s = k->s;
    inuse *u = &s->st.use[s->at];
    char w[24];
    const char *rest = next_word(k->args, w, sizeof w);
    rwview v;
    if (!sim_have(s))
        return obey_no(k, TR(sweatbox_refused_no_airport));
    if (sbxt_ieq(slice_cstr(w), "runway"))
        rest = next_word(rest, w, sizeof w);
    if (*rest != '\0')
        return obey_no(k, TR(sweatbox_refused_active));
    if (sbxt_ieq(slice_cstr(w), "auto"))
        u->hand[0] = '\0';
    else if (w[0] != '\0') {
        if (rw_find(&s->f->g, w, &v) != 0)
            return obey_refuse(k, TL(LANG(k), sweatbox_refused_no_runway), w);
        copy_str(u->hand, sizeof u->hand, rw_name(&s->f->g, v.surf, v.end));
    }
    use_now(s, s->at);
    tell_active(k);
    return 0;
}
