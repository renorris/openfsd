/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Who waits for the instructor. Nobody else can say it as well: a window sees "Taxiing" and "Holding position", but
 * not that nothing will happen any more until somebody gives an instruction. */
#include "fms.h"
#include "internal.h"
#include "text/sweatbox.h"

#define PATIENCE_S 20.0 /* so long it stands behind one that will not go on, before that is said (as in ground.c) */

/* Behind another one: will that go on without a word from the instructor to this one? */
static int behind_another(sbx_sim *s, const ac *c)
{
    const ac *o = sim_get(s, c->behind), *p;
    int n = 0;
    if (c->giving) /* told_stuck: that one does not move, and it was said (ground.c) */
        return c->told_stuck ? SBX_WAITS_YOU : SBX_WAITS_BEHIND;
    if (o == NULL || c->wait_s < PATIENCE_S)
        return SBX_WAITS_BEHIND;
    if (o->pub.st == SBX_ST_PARKED)
        return SBX_WAITS_YOU;
    for (p = o; p != NULL && p->pub.st == SBX_ST_FOLLOW && p->behind != 0 && n < 100; n++) {
        if (p->behind == c->pub.id) /* each of them stands behind the next one */
            return SBX_WAITS_YOU;
        p = sim_get(s, p->behind);
    }
    return SBX_WAITS_BEHIND;
}

/* In the air: its flight plan is over, and it was not told what comes then. */
static int plan_over(const ac *c)
{
    const fmsstate *f = &c->fms;
    const fleg *l;
    if (c->plan == NULL)
        return 0;
    if (c->nav == NAV_HEADING)
        return f->loose && !c->told_hdg && c->man == MAN_NONE;
    if (c->nav != NAV_FMS || (size_t)f->leg >= c->plan->n)
        return 0;
    l = &c->plan->v[f->leg];
    if (fleg_open(l) && l->via[0] != '\0') /* a departure goes on along its route by itself, if it can */
        return (f->told & FTOLD_WAITS) != 0 && (l->sec != FSEC_SID || f->wait_s > FMS_VECTORS_S);
    /* it circles at the last fix, or where the missed approach ends; a hold that it was told is not that */
    return l->d.term == SBX_PT_HM && (f->loose || (l->put & FPUT_HERE) == 0) && f->hold_n > 0 && f->hold_out == 0 && f->efc_ms == 0;
}

/* At an airport that nobody works, and it was not told anything there. */
static int by_itself(const sbx_sim *s, const ac *c)
{
    const fieldslot *k = &s->slot[c->slot];
    return k->f != NULL && !k->worked && !sim_worked(s, c, k->f->apt.icao) && c->pub.st != SBX_ST_DEPARTING && c->pub.st != SBX_ST_FLYING;
}

static int waits(sbx_sim *s, const ac *c)
{
    if (by_itself(s, c))
        return SBX_WAITS_NO;
    if (c->after_far && c->pub.st == SBX_ST_DOWNWIND && follow_whom(s, c) != NULL)
        return SBX_WAITS_YOU; /* the one that it lands behind takes long: it flies on, and has said so */
    switch (c->pub.st) {
    case SBX_ST_HOLD:
        return c->stop ? SBX_WAITS_HELD : c->way == NULL ? SBX_WAITS_YOU : SBX_WAITS_NO;
    case SBX_ST_HOLD_SHORT: return SBX_WAITS_YOU; /* also one that is cleared for take-off, but stands at another runway */
    case SBX_ST_FOLLOW: return behind_another(s, c);
    case SBX_ST_POSITION: return c->way == NULL && !c->pub.cleared_takeoff ? SBX_WAITS_YOU : SBX_WAITS_NO;
    case SBX_ST_STOPPED: return c->waiting_go ? SBX_WAITS_YOU : SBX_WAITS_NO;
    case SBX_ST_CLEAR: return c->stop ? SBX_WAITS_HELD : SBX_WAITS_YOU;
    case SBX_ST_FINAL: return obey_wants_landing(s, c) ? SBX_WAITS_YOU : SBX_WAITS_NO; /* it lands without, too */
    case SBX_ST_DEPARTING:
    case SBX_ST_FLYING: return c->pub.tod_due || plan_over(c) ? SBX_WAITS_YOU : SBX_WAITS_NO;
    default: return SBX_WAITS_NO;
    }
}

void sim_waits(sbx_sim *s)
{
    unsigned at = s->at;
    size_t i;
    for (i = 0; i < s->st.n; i++) {
        ac *c = &s->st.a[i];
        const ac *o;
        int w;
        sim_about(s, c);
        o = c->pub.st == SBX_ST_FOLLOW ? sim_get(s, c->behind) : follow_whom(s, c);
        w = waits(s, c);
        copy_str(c->pub.behind, sizeof c->pub.behind, o != NULL ? o->pub.callsign : "");
        if (w == c->pub.waits)
            continue;
        /* that nobody can move is found out late: it has stood since it stopped */
        if (w == SBX_WAITS_NO || c->pub.waits == SBX_WAITS_NO || c->pub.st != SBX_ST_FOLLOW)
            c->pub.waits_s = w == SBX_WAITS_NO ? 0 : s->st.ms / 1000u;
        if (w == SBX_WAITS_YOU && c->pub.tod_due)
            sim_report(s, c, "%s", TL(s->cfg.lang, sweatbox_fmsreport_top_of_descent));
        c->pub.waits = w;
    }
    sim_about_slot(s, at);
}
