/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Sender filter, demand, tiers, validation and forwarding (see filter.h). */
#include "v2/filter.h"

#include <string.h>

const uint32_t V2_TIER_EDGE_CM[5] = {92600u, 370400u, 926000u, 2778000u, 9260000u};

/* ---- small helpers ------------------------------------------------------------- */

static uint32_t uabs32(int32_t v) { return v < 0 ? (uint32_t)(-(int64_t)v) : (uint32_t)v; }

static uint32_t umin(uint32_t a, uint32_t b) { return a < b ? a : b; }

static uint32_t umax(uint32_t a, uint32_t b) { return a > b ? a : b; }

/* min where 0 means "none" (infinitely loose) */
static uint32_t min_nz(uint32_t a, uint32_t b)
{
    if (a == 0)
        return b;
    if (b == 0)
        return a;
    return umin(a, b);
}

static uint64_t gs2(const v2_motion *m)
{
    return (uint64_t)((int64_t)m->vn * m->vn) + (uint64_t)((int64_t)m->ve * m->ve);
}

/* |a - b| without overflow */
static uint64_t udiff(int32_t a, int32_t b)
{
    int64_t d = (int64_t)a - (int64_t)b;
    return (uint64_t)(d < 0 ? -d : d);
}

/* elapsed ms from a to b, negative clamped to 0 */
static uint32_t since(uint32_t now, uint32_t then)
{
    int32_t d = v2_time_diff(now, then);
    return d < 0 ? 0u : (uint32_t)d;
}

/* ---- demand -------------------------------------------------------------------- */

typedef struct {
    uint32_t ceiling_mhz, pos_cm, att, onset_rate, onset_acc, refresh_ms;
    uint8_t flags;
} tier_row;

/* Defaults of docs/protocol-v2-motion.md, "Tiers". Angles in 16-bit units
 * (10 deg = 1820; A-C attitude budgets are derived from the position budget
 * in v2_demand_default); rates: 1 deg/s = 1456 rate units. */
static const tier_row TIER_ROWS[6] = {
    {30000u, 100u, 0u, 1456u, 30u, 15000u, 0},                        /* A (pos, att: see below) */
    {10000u, 200u, 0u, 2913u, 60u, 15000u, 0},                        /* B */
    {4000u, 800u, 0u, 5825u, 120u, 15000u, 0},                        /* C */
    {1000u, 2500u, 1820u, 11651u, 250u, 30000u, V2_DF_HEADING_ONLY},  /* D */
    {500u, 10000u, 1820u, 23302u, 500u, 60000u, V2_DF_HEADING_ONLY},  /* E */
    {100u, 50000u, 0u, 0u, 0u, 60000u, 0},                            /* nobody */
};

void v2_demand_default(int tier, uint32_t dist_cm, v2_demand *d)
{
    const tier_row *r;
    if (tier < V2_TIER_A || tier > V2_TIER_NOBODY)
        tier = V2_TIER_A;
    r = &TIER_ROWS[tier];
    memset(d, 0, sizeof *d);
    d->tier = (uint8_t)tier;
    d->flags = r->flags;
    d->ceiling_mhz = r->ceiling_mhz;
    d->pos_cm = r->pos_cm;
    d->att = r->att;
    d->onset_rate = r->onset_rate;
    d->onset_acc = r->onset_acc;
    d->refresh_ms = r->refresh_ms;
    if (tier == V2_TIER_A) {
        uint64_t b = ((uint64_t)dist_cm * 2u + 500u) / 1000u; /* 2 mrad */
        d->pos_cm = (uint32_t)(b < 15u ? 15u : b > 100u ? 100u : b);
    }
    if (tier <= V2_TIER_C) /* the angle that moves a wingtip by the position budget */
        d->att = (uint32_t)(((uint64_t)d->pos_cm * V2_RAD_ANG16 + V2_ATT_LEVER_CM / 2u) / V2_ATT_LEVER_CM);
}

void v2_demand_atc(uint32_t ceiling_mhz, uint32_t resolution_cm, uint32_t sweep_ms, v2_demand *d)
{
    memset(d, 0, sizeof *d);
    d->tier = V2_TIER_ATC;
    d->ceiling_mhz = ceiling_mhz < 1u ? 1u : umin(ceiling_mhz, V2_CEILING_MAX_MHZ);
    d->pos_cm = umin(umax(resolution_cm / 2u, 1000u), V2_POS_BUDGET_MAX_CM);
    d->refresh_ms = umin(umax(sweep_ms, V2_REFRESH_MIN_MS), V2_REFRESH_MAX_MS);
}

int v2_demand_valid(const v2_demand *d)
{
    return d->tier < V2_TIER_COUNT && (d->flags & ~V2_DF_ALL) == 0 && d->ceiling_mhz >= 1u &&
           d->ceiling_mhz <= V2_CEILING_MAX_MHZ && d->pos_cm >= 1u && d->pos_cm <= V2_POS_BUDGET_MAX_CM &&
           d->att <= 32768u && d->onset_rate <= (uint32_t)V2_RATE_MAX && d->onset_acc <= (uint32_t)V2_ACC_MAX &&
           d->refresh_ms >= V2_REFRESH_MIN_MS && d->refresh_ms <= V2_REFRESH_MAX_MS;
}

void v2_demand_merge(v2_demand *a, const v2_demand *b)
{
    int a_head = a->att != 0 && (a->flags & V2_DF_HEADING_ONLY);
    int b_head = b->att != 0 && (b->flags & V2_DF_HEADING_ONLY);
    uint8_t flags = 0;
    /* Full attitude wins over heading-only, whose budget is then dropped
     * unless it is the only one. */
    if (a->att != 0 && b->att != 0) {
        if (a_head && b_head)
            flags = V2_DF_HEADING_ONLY;
        else if (a_head)
            a->att = b->att;
        else if (!b_head)
            a->att = umin(a->att, b->att);
    } else if (b->att != 0) {
        a->att = b->att;
        flags = (uint8_t)(b->flags & V2_DF_HEADING_ONLY);
    } else if (a_head) {
        flags = V2_DF_HEADING_ONLY;
    }
    a->flags = flags;
    a->tier = (uint8_t)umin(a->tier, b->tier);
    a->ceiling_mhz = umax(a->ceiling_mhz, b->ceiling_mhz);
    a->pos_cm = umin(a->pos_cm, b->pos_cm);
    a->onset_rate = min_nz(a->onset_rate, b->onset_rate);
    a->onset_acc = min_nz(a->onset_acc, b->onset_acc);
    a->refresh_ms = umin(a->refresh_ms, b->refresh_ms);
}

int v2_demand_changed(const v2_demand *a, const v2_demand *b)
{
    uint64_t lo = (uint64_t)a->pos_cm * 5u, hi = (uint64_t)b->pos_cm * 5u;
    if (a->tier != b->tier || a->flags != b->flags || a->ceiling_mhz != b->ceiling_mhz || a->att != b->att ||
        a->onset_rate != b->onset_rate || a->onset_acc != b->onset_acc || a->refresh_ms != b->refresh_ms)
        return 1;
    /* |b - a| > 20% of a */
    return hi > lo + a->pos_cm || hi + a->pos_cm < lo;
}

static int tier_for(uint64_t dist_cm)
{
    int i;
    for (i = 0; i < 5; i++)
        if (dist_cm < V2_TIER_EDGE_CM[i])
            return i;
    return V2_TIER_NOBODY;
}

int v2_tier_select(uint32_t dist_cm, int32_t closing_cms, int current)
{
    int raw = tier_for(dist_cm), t;
    if (current < V2_TIER_A || current > V2_TIER_NOBODY)
        current = V2_TIER_NOBODY;
    if (raw <= current) {
        t = raw;
    } else {
        t = tier_for((uint64_t)dist_cm * 100u / (100u + V2_TIER_HYST_PCT));
        if (t < current)
            t = current;
    }
    if (closing_cms > 0 && t > V2_TIER_A) {
        uint64_t lead = (uint64_t)closing_cms * V2_TIER_LEAD_MS / 1000u;
        uint64_t eff = lead >= dist_cm ? 0u : dist_cm - lead;
        if (tier_for(eff) < t)
            t--;
    }
    return t;
}

/* ---- filter --------------------------------------------------------------------- */

/* v2_filter.teleport_on: to be sent (again), sent once, sent more often */
enum { TELE_NONE, TELE_OWED, TELE_ONCE, TELE_SENT };

void v2_filter_params_default(v2_filter_params *p)
{
    p->yaw_deadband = 728;     /* 0.5 deg/s */
    p->rate_deadband = 1456;   /* 1 deg/s */
    p->acc_deadband = 20;      /* 0.2 m/s^2 */
    p->still_enter_cms = 15;   /* 0.3 kt */
    p->still_exit_cms = 26;    /* 0.5 kt */
    p->still_ms = 1000;
    p->creep_cm = 20;
    p->static_refresh_ms = 30000;
    p->lookahead_ms = 100;
    p->trigger_pct = 100;
    p->teleport_hold_ms = 2000;
}

void v2_filter_init(v2_filter *f, const v2_filter_params *p)
{
    memset(f, 0, sizeof *f);
    if (p != NULL)
        f->p = *p;
    else
        v2_filter_params_default(&f->p);
    v2_demand_default(V2_TIER_A, 0, &f->d);
}

void v2_filter_set_demand(v2_filter *f, const v2_demand *d) { f->d = *d; }

/* All rates of the truth within the deadbands (vertical ignored on ground). */
static int rates_quiet(const v2_filter_params *p, const v2_motion *t)
{
    return uabs32(t->yaw_rate) < (uint32_t)p->yaw_deadband && uabs32(t->roll_rate) < (uint32_t)p->rate_deadband &&
           uabs32(t->pitch_rate) < (uint32_t)p->rate_deadband && uabs32(t->acc_along) < (uint32_t)p->acc_deadband &&
           ((t->flags & V2_MF_ON_GROUND) || uabs32(t->acc_vert) < (uint32_t)p->acc_deadband);
}

/* The state to send: truth with the simplest model that fits. */
static void build(const v2_filter *f, const v2_motion *t, v2_motion *out)
{
    const v2_filter_params *p = &f->p;
    int ground = (t->flags & V2_MF_ON_GROUND) != 0;
    *out = *t;
    out->seq = 0;
    out->flags = (uint8_t)(t->flags & (V2_MF_ON_GROUND | V2_MF_PAUSED));
    if ((t->flags & V2_MF_TELEPORT) || f->teleport_on)
        out->flags |= V2_MF_TELEPORT;
    if (f->is_static || (t->flags & V2_MF_PAUSED)) {
        out->kind = V2_MODEL_STATIC;
        /* Still frozen: repeat the frozen pose exactly (receivers hold it
         * already, and a delta of it is empty). */
        if (f->have_last && f->last.kind == V2_MODEL_STATIC && !(out->flags & V2_MF_TELEPORT)) {
            out->lat = f->last.lat;
            out->lon = f->last.lon;
            out->alt = f->last.alt;
            out->hdg = f->last.hdg;
            out->pitch = f->last.pitch;
            out->bank = f->last.bank;
        }
    } else {
        int yaw = uabs32(t->yaw_rate) >= (uint32_t)p->yaw_deadband;
        int acc_a = uabs32(t->acc_along) >= (uint32_t)p->acc_deadband;
        int acc_v = !ground && uabs32(t->acc_vert) >= (uint32_t)p->acc_deadband;
        int roll = uabs32(t->roll_rate) >= (uint32_t)p->rate_deadband;
        int pitch = uabs32(t->pitch_rate) >= (uint32_t)p->rate_deadband;
        out->kind = (acc_a || acc_v || roll || pitch) ? V2_MODEL_FULL : yaw ? V2_MODEL_TURN : V2_MODEL_LINEAR;
        if (!yaw)
            out->yaw_rate = 0;
        if (!acc_a)
            out->acc_along = 0;
        if (!acc_v)
            out->acc_vert = 0;
        if (!roll)
            out->roll_rate = 0;
        if (!pitch)
            out->pitch_rate = 0;
    }
    v2_motion_canon(out);
}

static int over(uint32_t err, uint32_t budget, uint32_t pct)
{
    return (uint64_t)err * 100u > (uint64_t)budget * pct;
}

unsigned v2_filter_step(v2_filter *f, const v2_motion *truth, v2_motion *out)
{
    const v2_filter_params *p = &f->p;
    const v2_demand *d = &f->d;
    uint32_t now = truth->t0, refresh;
    unsigned why = 0;
    int ground = (truth->flags & V2_MF_ON_GROUND) != 0, paused = (truth->flags & V2_MF_PAUSED) != 0;
    uint64_t g2 = gs2(truth);

    if (!f->tok_init) {
        f->tok_init = 1;
        f->tokens = V2_TOKEN;
        f->tok_t = now;
    }

    /* Teleport: the flag rides on every update for a while from the first one
     * on, so a lost one cannot leave receivers (or the validator) without it.
     * That first one may have to wait many seconds for its token. */
    if (truth->flags & V2_MF_TELEPORT) {
        f->teleport_on = TELE_OWED;
        why |= V2_TRIG_DISCRETE;
    } else if (f->teleport_on == TELE_SENT && since(now, f->teleport_t) >= p->teleport_hold_ms) {
        f->teleport_on = TELE_NONE;
    }

    /* STATIC entry and exit (stopped on the ground, or paused). */
    if (paused) {
        f->still_run = 0;
        if (!f->is_static) {
            f->is_static = 1;
            why |= V2_TRIG_STATIC;
        }
    } else if (f->is_static) {
        int leave = !ground || (f->have_last && (f->last.flags & V2_MF_PAUSED)) ||
                    g2 > (uint64_t)((int64_t)p->still_exit_cms * p->still_exit_cms) || !rates_quiet(p, truth);
        if (!leave && f->have_last) {
            v2_pose a, b;
            v2_pose_of(&f->last, &a);
            v2_pose_of(truth, &b);
            /* creep: never more than the destination's position budget */
            leave = v2_dist_cm(&a, &b, 1) > umin(p->creep_cm, d->pos_cm);
        }
        if (leave) {
            f->is_static = 0;
            f->still_run = 0;
            why |= V2_TRIG_STATIC;
        }
    } else if (ground && g2 < (uint64_t)((int64_t)p->still_enter_cms * p->still_enter_cms) && rates_quiet(p, truth)) {
        if (!f->still_run) {
            f->still_run = 1;
            f->still_since = now;
        } else if (since(now, f->still_since) >= p->still_ms) {
            f->is_static = 1;
            why |= V2_TRIG_STATIC;
        }
    } else {
        f->still_run = 0;
    }

    if (!f->have_last) {
        why |= V2_TRIG_FIRST;
    } else {
        const v2_motion *m = &f->last;
        if (!v2_discrete_eq(&m->disc, &truth->disc) ||
            ((m->flags ^ truth->flags) & (V2_MF_ON_GROUND | V2_MF_PAUSED)) != 0)
            why |= V2_TRIG_DISCRETE;
        refresh = d->refresh_ms;
        if (f->is_static && m->kind == V2_MODEL_STATIC) {
            refresh = umax(refresh, p->static_refresh_ms);
        } else if (!f->is_static) {
            v2_pose shown, real;
            v2_rates r;
            uint32_t err, att = 0;
            int head = (d->flags & V2_DF_HEADING_ONLY) != 0;

            /* Onset: the true rates differ from the ones the model will be
             * applying a lookahead from now (so terms about to expire are
             * renewed before receivers stop applying them). */
            v2_model_rates(m, now + p->lookahead_ms, &r);
            if (d->onset_rate != 0 &&
                (udiff(truth->yaw_rate, r.yaw) > d->onset_rate || udiff(truth->roll_rate, r.roll) > d->onset_rate ||
                 udiff(truth->pitch_rate, r.pitch) > d->onset_rate))
                why |= V2_TRIG_ONSET;
            if (d->onset_acc != 0 && (udiff(truth->acc_along, r.acc_along) > d->onset_acc ||
                                      (!ground && udiff(truth->acc_vert, r.acc_vert) > d->onset_acc)))
                why |= V2_TRIG_ONSET;

            /* Divergence and lookahead. */
            v2_model(m, now, &shown);
            v2_pose_of(truth, &real);
            err = v2_dist_cm(&shown, &real, ground);
            if (d->att != 0)
                att = v2_att_err(&shown, &real, head);
            if (over(err, d->pos_cm, p->trigger_pct) || (d->att != 0 && over(att, d->att, p->trigger_pct))) {
                why |= V2_TRIG_DIVERGE;
            } else if (f->prev_valid && v2_time_diff(now, f->prev_t) > 0) {
                /* growth over the reference window (at least one lookahead
                 * long, so frame noise is not amplified), extrapolated */
                uint32_t dtf = since(now, f->prev_t);
                uint64_t pe = err, pa = att;
                if (err > f->prev_err)
                    pe += (uint64_t)(err - f->prev_err) * p->lookahead_ms / dtf;
                if (att > f->prev_att)
                    pa += (uint64_t)(att - f->prev_att) * p->lookahead_ms / dtf;
                if (pe * 100u > (uint64_t)d->pos_cm * p->trigger_pct ||
                    (d->att != 0 && pa * 100u > (uint64_t)d->att * p->trigger_pct))
                    why |= V2_TRIG_LOOKAHEAD;
            }
            /* The reference sample moves on once it is a lookahead old. */
            if (!f->prev_valid || since(now, f->prev_t) >= p->lookahead_ms) {
                f->prev_valid = 1;
                f->prev_t = now;
                f->prev_err = err;
                f->prev_att = att;
            }
        }
        if (since(now, f->last_send) >= refresh)
            why |= V2_TRIG_REFRESH;
    }

    why |= f->pending;
    if (why == 0)
        return 0;

    /* Rate ceiling: refill, then send if at least 0.8 token is stored. */
    {
        uint32_t el = since(now, f->tok_t);
        int64_t cap = V2_TOKEN, add = (int64_t)(d->ceiling_mhz ? d->ceiling_mhz : 1u) * el;
        f->tok_t = now;
        f->tokens = f->tokens + add > cap ? cap : f->tokens + add;
    }
    f->pending = why;
    if (f->tokens < V2_SEND_MIN_TOKENS)
        return 0;
    build(f, truth, out);
    if (!(out->flags & V2_MF_TELEPORT) &&
        ((f->have_sent && v2_jumped(&f->last, out)) || (f->have_got && v2_jumped(&f->got, out)))) {
        f->teleport_on = TELE_OWED;
        build(f, truth, out);
    }
    return why;
}

void v2_filter_commit(v2_filter *f, const v2_motion *sent)
{
    if (f->teleport_on == TELE_OWED && (sent->flags & V2_MF_TELEPORT)) {
        f->teleport_on = TELE_ONCE;
        f->teleport_t = sent->t0;
    } else if (f->teleport_on == TELE_ONCE) {
        f->teleport_on = TELE_SENT;
    }
    f->last = *sent;
    f->have_last = f->have_sent = 1;
    f->last_send = sent->t0;
    f->tokens -= V2_TOKEN;
    f->pending = 0;
    f->prev_valid = 0;
}

void v2_filter_lost(v2_filter *f)
{
    if (f->teleport_on != TELE_NONE && f->have_last && (f->last.flags & V2_MF_TELEPORT))
        f->teleport_on = TELE_OWED;
    if (f->have_last) /* the destination's bucket never saw it */
        f->tokens = f->tokens > 0 ? V2_TOKEN : f->tokens + V2_TOKEN;
    f->have_last = f->is_static = f->still_run = f->prev_valid = 0;
    f->pending = 0;
}

void v2_filter_elsewhere(v2_filter *f) { f->teleport_on = TELE_OWED; }

void v2_filter_arrived(v2_filter *f, const v2_motion *got)
{
    if (f->have_got && v2_time_diff(got->t0, f->got.t0) <= 0)
        return;
    f->got = *got;
    f->have_got = 1;
}

/* ---- validator ------------------------------------------------------------------ */

int v2_jumped(const v2_motion *last, const v2_motion *m)
{
    v2_pose pred, got;
    int64_t dt = since(m->t0, last->t0), allowed;
    if (dt > V2_HORIZON_MS)
        dt = V2_HORIZON_MS;
    allowed = V2_JUMP_BASE_CM + v2_rdiv((int64_t)V2_JUMP_ACC_CMS2 * dt * dt, 2000000);
    if (allowed > V2_JUMP_MAX_CM)
        allowed = V2_JUMP_MAX_CM;
    v2_model(last, m->t0, &pred);
    v2_pose_of(m, &got);
    return (int64_t)v2_dist_cm(&pred, &got, (m->flags & V2_MF_ON_GROUND) != 0) > allowed;
}

void v2_validator_init(v2_validator *v, uint32_t ceiling_mhz)
{
    memset(v, 0, sizeof *v);
    v->ceiling_mhz = v->old_ceiling_mhz = ceiling_mhz ? ceiling_mhz : 1u;
}

void v2_validator_set_ceiling(v2_validator *v, uint32_t ceiling_mhz, uint32_t now)
{
    if (ceiling_mhz == 0)
        ceiling_mhz = 1;
    v->old_ceiling_mhz = v->ceiling_mhz;
    v->ceiling_mhz = ceiling_mhz;
    v->ceiling_t = now;
}

v2_val_result v2_validate(v2_validator *v, const v2_motion *m, uint32_t now, int *disconnect)
{
    v2_val_result res = V2_VAL_ACCEPT;
    int32_t ahead = v2_time_diff(m->t0, now);
    uint32_t ceil_now;
    int64_t el;

    /* Strikes decay one (V2_STRIKE) per second. */
    el = since(now, v->strike_t);
    if (v->strikes > 0)
        v->strikes = v->strikes > el ? v->strikes - el : 0;
    v->strike_t = now;

    /* The ceiling in force; a lowered one has a grace period. */
    ceil_now = v->ceiling_mhz;
    if (v->old_ceiling_mhz > ceil_now && since(now, v->ceiling_t) < V2_CEILING_GRACE_MS)
        ceil_now = v->old_ceiling_mhz;

    if (!v2_motion_valid(m)) {
        res = V2_VAL_RANGE;
    } else if (ahead > V2_T0_AHEAD_MS || ahead < -V2_T0_BEHIND_MS) {
        res = V2_VAL_TIME;
    } else if (v->have_last && (v2_seq_diff(m->seq, v->last.seq) <= 0 || v2_time_diff(m->t0, v->last.t0) < 0)) {
        res = V2_VAL_STALE;
    } else {
        /* Token bucket at the ceiling, burst 2, clocked by t0: the clock the
         * sender paces itself by, so network jitter never costs an honest
         * sender an update. t0 never goes back (stale check) and stays
         * within the window around now, so this gains a cheat at most one
         * window's worth of tokens. */
        if (!v->tok_init) {
            v->tok_init = 1;
            v->tokens = 2 * (int64_t)V2_TOKEN;
            v->tok_t = m->t0;
        } else if (v2_time_diff(m->t0, v->tok_t) > 0) {
            int64_t t = v->tokens + (int64_t)ceil_now * since(m->t0, v->tok_t);
            v->tokens = t > 2 * (int64_t)V2_TOKEN ? 2 * (int64_t)V2_TOKEN : t;
            v->tok_t = m->t0;
        }
        if (v->tokens < V2_TOKEN)
            res = V2_VAL_RATE;
    }
    if (res == V2_VAL_ACCEPT && v->have_last && !(m->flags & V2_MF_TELEPORT) && v2_jumped(&v->last, m))
        res = V2_VAL_JUMP;

    if (res == V2_VAL_ACCEPT) {
        v->tokens -= V2_TOKEN;
        v->last = *m;
        v->have_last = 1;
    } else if (res != V2_VAL_STALE) {
        v->strikes += V2_STRIKE;
    }
    if (disconnect != NULL)
        *disconnect = v->strikes > V2_STRIKE_LIMIT;
    return res;
}

/* ---- forwarding ----------------------------------------------------------------- */

unsigned v2_forward_check(const v2_motion *view, uint32_t view_ms, const v2_motion *in, const v2_demand *d,
                          uint32_t now)
{
    unsigned why = 0;
    uint32_t s;
    int head = (d->flags & V2_DF_HEADING_ONLY) != 0, ground = (in->flags & V2_MF_ON_GROUND) != 0;
    if (view == NULL)
        return V2_TRIG_FIRST;
    if (!v2_discrete_eq(&view->disc, &in->disc) || view->flags != in->flags)
        why |= V2_TRIG_DISCRETE;
    if ((view->kind == V2_MODEL_STATIC) != (in->kind == V2_MODEL_STATIC))
        why |= V2_TRIG_STATIC;
    if (since(now, view_ms) >= d->refresh_ms)
        why |= V2_TRIG_REFRESH;
    /* Compare predictions at in->t0 + 0, 1, 2, 4, ... s within the refresh. */
    for (s = 0;; s = s ? s * 2u : 1000u) {
        v2_pose a, b;
        uint32_t t = in->t0 + s;
        v2_model(view, t, &a);
        v2_model(in, t, &b);
        if (v2_dist_cm(&a, &b, ground) > d->pos_cm || (d->att != 0 && v2_att_err(&a, &b, head) > d->att)) {
            why |= V2_TRIG_DIVERGE;
            break;
        }
        if (s >= d->refresh_ms || s >= (uint32_t)V2_HORIZON_MS)
            break;
    }
    return why;
}
