/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* An airport, made ready for simulations: what is in its file, that file, and its taxi graph. The airports that a simulation has at the
 * same time, which of them an aircraft belongs to, and which ones it should have or can do without. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/fms.h"
#include "text/sweatbox.h"

const sbx_field sim_no_field = {.apt = {.icao = "DFLT"}}; /* as sbx_apt_init calls it */

sbx_field *field_take(sbx_apt *a, buf *text, int *rc)
{
    sbx_field *f = calloc(1, sizeof *f);
    *rc = NET_NO_MEMORY;
    if (f == NULL) {
        sbx_apt_free(a);
        buf_free(text);
        return NULL;
    }
    f->refs = 1;
    f->apt = *a;
    f->text = *text;
    *rc = net_make(&f->g, &f->apt);
    if (*rc == 0)
        return f;
    sbx_apt_free(&f->apt);
    buf_free(&f->text);
    free(f);
    return NULL;
}

sbx_field *sbx_field_make(slice file, text_lang lang, char *err, size_t cap)
{
    sbx_field *f;
    sbx_apt a;
    sbx_issues is;
    buf text;
    int rc;
    sbx_issues_init(&is);
    is.lang = text_lang_ok(lang);
    rc = sbx_airport_read(file, &a, &is, NULL);
    if (rc != 0)
        copy_str(err, cap, is.n > 0 ? is.v[is.n - 1u].text : TL(is.lang, sweatbox_load_not_airport));
    sbx_issues_free(&is);
    if (rc != 0)
        return NULL;
    buf_init(&text, SBX_FILE_MAX);
    if (sbxt_is_text(file)) /* what is saved is text; else it is written anew */
        buf_put_slice(&text, file);
    if (text.err) {
        sbx_apt_free(&a);
        buf_free(&text);
        copy_str(err, cap, TL(text_lang_ok(lang), sweatbox_load_no_memory));
        return NULL;
    }
    f = field_take(&a, &text, &rc);
    if (f == NULL)
        copy_str(err, cap, net_error(rc, text_lang_ok(lang)));
    return f;
}

sbx_field *sbx_field_keep(sbx_field *f)
{
    if (f != NULL)
        f->refs++;
    return f;
}

void sbx_field_drop(sbx_field *f)
{
    if (f == NULL || --f->refs > 0)
        return;
    net_free(&f->g);
    sbx_apt_free(&f->apt);
    buf_free(&f->text);
    free(f);
}

const sbx_apt *sbx_field_apt(const sbx_field *f) { return &f->apt; }

slice sbx_field_file(const sbx_field *f) { return buf_slice(&f->text); }

size_t sbx_field_bytes(const sbx_field *f)
{
    const sbx_apt *a = &f->apt;
    const net *g = &f->g;
    size_t i, n = sizeof *f + f->text.cap + a->ns * sizeof *a->s;
    for (i = 0; i < a->ns; i++)
        n += a->s[i].cappt * sizeof *a->s[i].pt;
    for (i = 0; i < a->nring; i++)
        n += sizeof *a->ring + a->ring[i].npt * sizeof *a->ring[i].pt;
    n += g->np * (sizeof *g->p + sizeof *g->surf + sizeof *g->dir + sizeof *g->hpos + sizeof *g->lat);
    n += a->ns * (sizeof *g->first + sizeof *g->head + sizeof *g->hcount + sizeof *g->hold_rw + sizeof *g->hbox);
    n += (g->np > 0 ? g->lat[g->np] : 0) * sizeof *g->link + g->npiece * (sizeof *g->piece + 3u * sizeof *g->pbox);
    for (i = 0; i < g->nrw; i++)
        n += sizeof *g->rw + (g->rw[i].nexit[0] + g->rw[i].nexit[1]) * sizeof *g->rw[i].exit[0];
    return n;
}

/* ---- those of a simulation ----------------------------------------------------------- */

int sim_have(const sbx_sim *s) { return s->nfield > 0; }

const sbx_field *sim_field_of(const sbx_sim *s, unsigned slot)
{
    return slot < SBX_SIM_FIELDS && s->slot[slot].f != NULL ? s->slot[slot].f : &sim_no_field;
}

int sim_slot(const sbx_sim *s, const char *icao)
{
    unsigned i, n = 0;
    if (icao[0] == '\0')
        return -1;
    for (i = s->primary; n < s->nfield; i = (i + 1u) % SBX_SIM_FIELDS) /* the primary one is the first that is asked */
        if (s->slot[i].f != NULL) {
            if (sbxt_ieq(slice_cstr(icao), s->slot[i].f->apt.icao))
                return (int)i;
            n++;
        }
    return -1;
}

void sim_about_slot(sbx_sim *s, unsigned slot)
{
    s->at = slot;
    s->f = sim_field_of(s, slot);
}

void sim_about(sbx_sim *s, const ac *c) { sim_about_slot(s, c != NULL ? c->slot : s->here); }

void sim_rest(sbx_sim *s) { sim_about_slot(s, s->primary); }

double sim_miles_to_any(const sbx_sim *s, sbx_pt p)
{
    double nm = sbx_dist_nm(p, s->f->g.pl.o);
    unsigned i;
    for (i = 0; i < SBX_SIM_FIELDS && s->nfield > 1u; i++)
        if (s->slot[i].f != NULL)
            nm = fmin(nm, sbx_dist_nm(p, s->slot[i].f->g.pl.o));
    return nm;
}

int sim_same_field(const ac *a, const ac *b) { return a->slot == b->slot; }

void sim_use_field(sbx_sim *s, sbx_field *f)
{
    unsigned i;
    snaps_clear(s);
    while (s->st.nl > 0)
        sim_forget_later(s, s->st.nl - 1u);
    s->st.open = 0;
    for (i = 0; i < SBX_SIM_FIELDS; i++)
        sbx_field_drop(s->slot[i].f);
    memset(s->slot, 0, sizeof s->slot);
    memset(s->st.ops, 0, sizeof s->st.ops);
    memset(s->st.use, 0, sizeof s->st.use);
    s->primary = s->here = 0;
    s->nfield = f != NULL;
    s->slot[0].f = f;
    s->slot[0].worked = f != NULL;
    use_now(s, 0);
    sim_rest(s);
}

void sim_take_fields(sbx_sim *s, sbx_sim *from)
{
    sim_use_field(s, NULL);
    memcpy(s->slot, from->slot, sizeof s->slot);
    s->nfield = from->nfield;
    s->primary = s->here = from->primary;
    memset(from->slot, 0, sizeof from->slot);
    from->nfield = 0;
    sim_rest(from);
    sim_rest(s);
}

const sbx_apt *sbx_sim_airport(const sbx_sim *s) { return sim_have(s) ? &s->slot[s->primary].f->apt : NULL; }

/* ---- who works where -------------------------------------------------------------------- */

int sim_worked(const sbx_sim *s, const ac *c, const char *icao)
{
    int k = sim_slot(s, icao);
    return k >= 0 && (s->slot[k].worked || (c != NULL && sbxt_ieq(slice_cstr(c->yours), icao)));
}

void sim_yours(sbx_sim *s, ac *c, const char *icao)
{
    int k = sim_slot(s, icao);
    if (k >= 0 && !s->slot[k].worked)
        copy_upper(c->yours, sizeof c->yours, icao);
}

void sim_took_off(const sbx_sim *s, ac *c)
{
    c->from_rw = sim_from_rw(s, c);
    copy_str(c->from, sizeof c->from, s->f->apt.icao);
}

int field_from_rw(const sbx_field *f, const ac *c)
{
    char here[sizeof c->from]; /* a file can say more */
    copy_str(here, sizeof here, f->apt.icao);
    return sbxt_ieq(slice_cstr(c->from), here) ? c->from_rw : 0;
}

int sim_from_rw(const sbx_sim *s, const ac *c) { return field_from_rw(s->f, c); }

void sim_counts(sbx_sim *s, int departure)
{
    *(departure ? &s->st.departures : &s->st.arrivals) += 1u;
    s->st.ops[s->at][departure != 0] += 1u;
}

void sim_find_airports(sbx_sim *s)
{
    size_t i;
    for (i = 0; i < s->st.nw; i++) {
        waiting *w = &s->st.w[i];
        int k = w->slot == SLOT_NONE ? sim_slot(s, w->def->d.at_airport) : -1;
        if (k < 0)
            continue;
        w->slot = (uint8_t)k;
        w->told = 0;
        w->def->stand = w->def->d.at == SBX_AT_PARKING ? sbx_apt_find(&s->slot[k].f->apt, SBX_PARKING, w->def->d.at_name, NULL) : -1;
    }
}

/* ---- which one an aircraft belongs to ------------------------------------------------------ */

#define LOOK_STEPS 25u        /* it is looked at every 5 s: not all of them in the same step */
#define COMES_NM 40.0         /* so near to where it goes it belongs there, or that airport is wanted */
#define NEAR_NM 30.0          /* so near to any other one it may belong to it, */
#define NEARER_NM 5.0         /* when that is nearer by so much, */
#define LEFT_NM 10.0          /* and its own so far away */

/* Where it goes: "" is not known. */
static const char *bound_for(const ac *c)
{
    return c->plan != NULL && c->plan->arr[0] != '\0' ? c->plan->arr : c->pub.arr;
}

static double miles_to(const sbx_sim *s, const ac *c, unsigned slot) { return sbx_dist_nm(c->pub.pos, s->slot[slot].f->g.pl.o); }

int sim_can_rebind(const sbx_sim *s, const ac *c, unsigned slot)
{
    const fplan *p = c->plan;
    if (c->slot == slot)
        return 1;
    if (slot >= SBX_SIM_FIELDS || s->slot[slot].f == NULL || c->pub.on_ground || c->dead || c->man != MAN_NONE)
        return 0;
    if (c->pub.alt_ft < s->slot[slot].f->apt.field_ft) /* it would have to jump up */
        return 0;
    if (c->nav == NAV_FMS) /* on the last part of an approach only to where that leads: its airport came late */
        return p == NULL || p->faf >= p->n || (size_t)c->fms.leg <= p->faf || c->fms.around || sim_slot(s, p->arr) == (int)slot;
    return c->nav == NAV_HEADING || c->nav == NAV_DIRECT;
}

int sim_rebind(sbx_sim *s, ac *c, unsigned slot)
{
    const sbx_field *was = sim_field_of(s, c->slot), *now = sim_field_of(s, slot);
    double more = was->apt.magvar - now->apt.magvar;
    if (!sim_can_rebind(s, c, slot))
        return -1;
    if (c->slot == slot)
        return 0;
    c->p = sbx_to_xy(&now->g.pl, c->pub.pos);
    if (c->nav == NAV_DIRECT)
        c->aim = sbx_to_xy(&now->g.pl, sbx_from_xy(&was->g.pl, c->aim));
    if (c->nav == NAV_HEADING) /* what was said to it was a number, and that stays */
        c->want = sbx_norm360(c->want + more);
    if (c->dep_hdg >= 0.0)
        c->dep_hdg = sbx_norm360(c->dep_hdg + more);
    /* what has the number of a surface there */
    c->surf = c->at_park = c->rw_surf = c->rw_end = c->spot = c->lahso = c->exit_to = -1;
    c->land_rw = c->fms.circle = 0;
    follow_no_more(c);
    if (s->at == c->slot)
        sim_about_slot(s, slot);
    c->slot = (uint8_t)slot;
    return 0;
}

/* Nobody has told it anything about its airport that a change would take from it, and it does not fly there. */
static int free_to_go(const sbx_sim *s, const ac *c)
{
    if (c->nav == NAV_DIRECT && hypot(c->aim.x, c->aim.y) < LEFT_NM * NM_FT)
        return 0;
    if (c->plan != NULL && (c->nav == NAV_FMS || c->fms.join || c->fms.cleared != 0) && sbxt_ieq(slice_cstr(c->plan->arr), sim_field_of(s, c->slot)->apt.icao))
        return 0;
    return c->land_rw == 0 && c->exit_to < 0 && c->lahso < 0 && c->after == 0 && c->fms.circle == 0 && c->expects[0] == '\0';
}

/* Where it should belong to now. */
static unsigned nearest(const sbx_sim *s, const ac *c)
{
    double own = miles_to(s, c, c->slot), best = fmin(own - NEARER_NM, NEAR_NM);
    int to = sim_slot(s, bound_for(c));
    unsigned i, k = c->slot;
    if (to >= 0) {
        double nm = miles_to(s, c, (unsigned)to);
        if (nm < COMES_NM && (nm <= own || own > LEFT_NM))
            return (unsigned)to;
    }
    if (own <= LEFT_NM)
        return c->slot;
    for (i = 0; i < SBX_SIM_FIELDS; i++)
        if (s->slot[i].f != NULL && i != c->slot && miles_to(s, c, i) < best) {
            best = miles_to(s, c, i);
            k = i;
        }
    return k;
}

void sim_belongs(sbx_sim *s, ac *c)
{
    unsigned to;
    if (s->nfield < 2u || c->pub.on_ground || c->dead || (s->st.ms / SBX_STEP_MS + c->pub.id) % LOOK_STEPS != 0 || !free_to_go(s, c))
        return;
    to = nearest(s, c);
    if (to != c->slot)
        (void)sim_rebind(s, c, to);
}

/* ---- which ones are in use --------------------------------------------------------------------- */

#define GOES_NM 60.0          /* an airport stays while somebody comes to it from nearer than that */

static int comes_to(const ac *c, const sbx_field *f)
{
    return !c->dead && !c->pub.on_ground && sbxt_ieq(slice_cstr(bound_for(c)), f->apt.icao) && sbx_dist_nm(c->pub.pos, f->g.pl.o) < GOES_NM;
}

unsigned sim_fields_of(const state *st)
{
    unsigned v = 0;
    size_t i;
    for (i = 0; i < st->n; i++)
        v |= 1u << st->a[i].slot;
    for (i = 0; i < st->nw; i++)
        v |= 1u << st->w[i].slot;
    for (i = 0; i < st->nl; i++)
        v |= 1u << st->l[i].slot;
    return v;
}

/* Those that are needed now, whatever the past has. */
unsigned sim_fields_used(const sbx_sim *s)
{
    unsigned v = sim_fields_of(&s->st) | 1u << s->primary, k;
    size_t i;
    for (k = 0; k < SBX_SIM_FIELDS; k++) {
        if (s->slot[k].f == NULL)
            continue;
        if (s->slot[k].worked)
            v |= 1u << k;
        for (i = 0; i < s->st.n && !(v & 1u << k); i++)
            if (comes_to(&s->st.a[i], s->slot[k].f))
                v |= 1u << k;
    }
    return v;
}

void sim_look(sbx_sim *s)
{
    unsigned v, k;
    if (s->nfield < 2u || s->st.ms / SBX_STEP_MS % LOOK_STEPS != 0)
        return;
    v = sim_fields_used(s);
    s->looked++;
    for (k = 0; k < SBX_SIM_FIELDS; k++)
        if (v & 1u << k)
            s->slot[k].used = s->looked;
}

static void take_out(sbx_sim *s, unsigned k)
{
    sbx_field_drop(s->slot[k].f);
    memset(&s->slot[k], 0, sizeof s->slot[k]);
    s->nfield--;
    if (s->here == k)
        s->here = s->primary;
}

/* The one that nothing has needed for the longest time makes room, and the past in which something did. Its number, or -1. */
static int make_room(sbx_sim *s)
{
    unsigned v = sim_fields_used(s), k;
    int best = -1;
    for (k = 0; k < SBX_SIM_FIELDS; k++)
        if (s->slot[k].f != NULL && !(v & 1u << k) && (best < 0 || s->slot[k].used < s->slot[best].used))
            best = (int)k;
    if (best < 0)
        return -1;
    snaps_without(s, (unsigned)best);
    take_out(s, (unsigned)best);
    return best;
}

int sbx_sim_add_field(sbx_sim *s, sbx_field *f, char *err, size_t cap)
{
    text_lang l = s->cfg.lang;
    const char *icao = f->apt.icao;
    int k = sim_slot(s, icao);
    unsigned i;
    size_t j;
    if (!sim_have(s)) {
        sim_use_field(s, sbx_field_keep(f));
        return 0;
    }
    if (!sbx_icao_ok(icao) || strcmp(icao, sim_no_field.apt.icao) == 0) {
        copy_str(err, cap, TL(l, sweatbox_load_no_code));
        return -1;
    }
    if (k >= 0) { /* another layout of it */
        if (sim_fields_of(&s->st) & 1u << k) {
            text_snprintf(err, cap, TL(l, sweatbox_load_layout_in_use), icao);
            return -1;
        }
        for (j = 0; j < s->st.n; j++) /* its runways have other numbers now */
            if (sbxt_ieq(slice_cstr(s->st.a[j].from), icao))
                s->st.a[j].from_rw = 0;
        snaps_clear(s);
        sbx_field_drop(s->slot[k].f);
        s->slot[k].f = sbx_field_keep(f);
        memset(&s->st.use[k], 0, sizeof s->st.use[k]);
        use_now(s, (unsigned)k);
        sim_rest(s);
        return 0;
    }
    for (i = 0; i < SBX_SIM_FIELDS && s->slot[i].f != NULL; i++) {
    }
    k = i < SBX_SIM_FIELDS ? (int)i : make_room(s);
    if (k < 0) {
        text_snprintf(err, cap, TL(l, sweatbox_load_many_airports), SBX_SIM_FIELDS);
        return -1;
    }
    s->slot[k].f = sbx_field_keep(f);
    s->slot[k].used = s->looked;
    s->nfield++;
    snaps_new(s, (unsigned)k);
    use_now(s, (unsigned)k);
    sim_find_airports(s);
    return 0;
}

sbx_field *sbx_sim_field(const sbx_sim *s, const char *icao)
{
    int k = icao[0] == '\0' ? (int)s->primary : sim_slot(s, icao);
    return k >= 0 ? s->slot[k].f : NULL;
}

int sbx_sim_share_field(sbx_sim *s, const char *icao, sbx_field *f)
{
    int k = icao[0] == '\0' ? (int)s->primary : sim_slot(s, icao);
    sbx_field *was = k >= 0 ? s->slot[k].f : NULL;
    if (was == NULL || was->text.len == 0 || was->text.len != f->text.len || memcmp(was->text.p, f->text.p, f->text.len) != 0)
        return 0;
    s->slot[k].f = sbx_field_keep(f); /* everything that is about an airport has its numbers, never its memory */
    sbx_field_drop(was);
    sim_rest(s);
    return 1;
}

int sbx_sim_drop_field(sbx_sim *s, const char *icao)
{
    int k = sim_slot(s, icao);
    if (k < 0)
        return 0;
    if ((sim_fields_used(s) | snaps_fields(s)) & 1u << k)
        return -1;
    take_out(s, (unsigned)k);
    return 0;
}

unsigned sim_worked_fields(const sbx_sim *s)
{
    unsigned v = 0, k;
    for (k = 0; k < SBX_SIM_FIELDS; k++)
        v |= s->slot[k].f != NULL && s->slot[k].worked ? 1u << k : 0u;
    return v;
}

/* What that means for those that fly to it, or will. */
static void now_worked(sbx_sim *s, unsigned k)
{
    const char *icao = s->slot[k].f->apt.icao;
    int on = s->slot[k].worked;
    long looks = s->looks, left = 4 * NAV_WORK_MAX;
    unsigned at = s->at;
    size_t i;
    for (i = 0; i < s->st.n; i++) {
        ac *c = &s->st.a[i];
        int its = sbxt_ieq(slice_cstr(c->yours), icao);
        if (its)
            c->yours[0] = '\0';
        if (c->dead || c->plan == NULL || !sbxt_ieq(slice_cstr(c->plan->arr), icao) || (c->pub.on_ground && c->slot == k) || (on && its))
            continue;
        sim_about(s, c);
        s->looks = left > NAV_WORK_MAX ? NAV_WORK_MAX : left;
        left -= s->looks;
        if (on)
            fms_waits_there(s, c);
        else
            fms_by_itself(s, c);
        left += s->looks > 0 ? s->looks : 0;
        s->ahead = WAY_WORK_MAX;
        ac_refresh(s, c);
    }
    s->looks = looks;
    sim_about_slot(s, at);
}

void sim_work_here(sbx_sim *s)
{
    if (s->slot[s->at].f == NULL || s->slot[s->at].worked)
        return;
    s->slot[s->at].worked = 1;
    now_worked(s, s->at);
}

void sim_work_since(sbx_sim *s, unsigned then)
{
    unsigned now = sim_worked_fields(s), k;
    for (k = 0; k < SBX_SIM_FIELDS; k++)
        if ((now ^ then) & 1u << k && s->slot[k].f != NULL)
            now_worked(s, k);
}

int sbx_sim_work(sbx_sim *s, const char *icao, int on)
{
    int k = sim_slot(s, icao);
    unsigned i, n = 0;
    for (i = 0; i < SBX_SIM_FIELDS; i++)
        n += s->slot[i].f != NULL && s->slot[i].worked;
    if (k < 0 || (!on && s->slot[k].worked && n == 1u))
        return -1;
    if ((on != 0) == s->slot[k].worked)
        return 0;
    s->slot[k].worked = on != 0;
    now_worked(s, (unsigned)k);
    sim_waits(s);
    return 0;
}

void sbx_sim_here(sbx_sim *s, const char *icao)
{
    int k = sim_slot(s, icao);
    s->here = k >= 0 ? (unsigned)k : s->primary;
}

size_t sbx_sim_places(const sbx_sim *s, sbx_sim_place out[SBX_SIM_FIELDS])
{
    unsigned k;
    size_t i, n = 0;
    for (k = 0; k < SBX_SIM_FIELDS; k++) {
        sbx_sim_place *o = &out[n];
        if (s->slot[k].f == NULL)
            continue;
        memset(o, 0, sizeof *o);
        o->f = s->slot[k].f;
        copy_str(o->icao, sizeof o->icao, o->f->apt.icao);
        o->primary = k == s->primary;
        o->worked = s->slot[k].worked != 0;
        for (i = 0; i < s->st.n; i++) {
            o->aircraft += !s->st.a[i].dead && s->st.a[i].slot == k;
            o->inbound += comes_to(&s->st.a[i], o->f) != 0;
        }
        for (i = 0; i < s->st.nw; i++)
            o->waiting += s->st.w[i].slot == k;
        n++;
    }
    return n;
}

/* ---- which ones it should have --------------------------------------------------------------------- */

#define LOW_FT 4000.0         /* so low above an airport, */
#define LOW_NM 10.0           /* and so near, one without a flight plan is there */

typedef struct {
    const sbx_sim *s;
    const ac *c;
    double nm;
    uint32_t at;
} lowest;

static int is_low(void *ud, uint32_t i)
{
    lowest *w = ud;
    const sbx_nav_pt *q = sbx_nav_point(w->s->nav, i);
    double nm = sbx_dist_nm(w->c->pub.pos, q->pos);
    if (nm < w->nm && w->c->pub.alt_ft < (double)q->elev_ft + LOW_FT && sim_slot(w->s, q->id) < 0) {
        w->nm = nm;
        w->at = i;
    }
    return 0;
}

typedef struct {
    sbx_need *v;
    double *nm;
    size_t n, cap;
} wanted;

static void want_it(wanted *w, const char *icao, sbx_pt pos, int why, double nm)
{
    size_t i;
    for (i = 0; i < w->n && !sbxt_ieq(slice_cstr(icao), w->v[i].icao); i++) {
    }
    if (i == w->n && w->n < w->cap)
        w->nm[w->n++] = 1e9;
    if (i == w->cap && i > 0 && nm < w->nm[i - 1u]) /* the least urgent one makes room */
        w->nm[--i] = 1e9;
    if (i >= w->n || nm >= w->nm[i])
        return;
    for (; i > 0 && w->nm[i - 1u] > nm; i--) {
        w->v[i] = w->v[i - 1u];
        w->nm[i] = w->nm[i - 1u];
    }
    memset(&w->v[i], 0, sizeof w->v[i]);
    copy_upper(w->v[i].icao, sizeof w->v[i].icao, icao);
    w->v[i].pos = pos;
    w->v[i].why = (uint8_t)why;
    w->nm[i] = nm;
}

/* Where an airport is that is not loaded: the navigation data says so, or whoever has the simulation. */
static int where_is(const sbx_sim *s, const char *icao, sbx_pt *pos)
{
    uint32_t i = s->nav != NULL ? sbx_nav_airport(s->nav, icao) : SBX_NAV_NONE;
    if (i != SBX_NAV_NONE)
        *pos = sbx_nav_point(s->nav, i)->pos;
    else if (s->cfg.where == NULL || !s->cfg.where(s->cfg.ud, icao, pos))
        return 0;
    return 1;
}

/* One that it flies to or comes from. */
static void want_near(const sbx_sim *s, wanted *w, const ac *c, const char *icao, const sbx_nav_pt *there)
{
    sbx_pt at;
    double nm;
    if (icao[0] == '\0' || strlen(icao) >= sizeof w->v->icao || sim_slot(s, icao) >= 0)
        return;
    if (there != NULL && there->kind != 0)
        at = there->pos;
    else if (!where_is(s, icao, &at))
        return;
    nm = sbx_dist_nm(c->pub.pos, at);
    if (nm < COMES_NM)
        want_it(w, icao, at, SBX_NEED_INBOUND, nm);
}

#define WAIT_KT 250.0         /* one still to come is as urgent as one that has so far to fly */

size_t sbx_sim_needs(const sbx_sim *s, sbx_need *out, size_t cap)
{
    static const sbx_pt nowhere = {0.0, 0.0};
    double nm[SBX_SIM_FIELDS];
    wanted w;
    size_t i;
    w.v = out;
    w.nm = nm;
    w.n = 0;
    w.cap = cap < SBX_SIM_FIELDS ? cap : SBX_SIM_FIELDS;
    for (i = 0; w.cap > 0 && i < s->st.n; i++) {
        const ac *c = &s->st.a[i];
        lowest q;
        if (c->dead || c->pub.on_ground)
            continue;
        want_near(s, &w, c, bound_for(c), c->plan != NULL && c->plan->arr[0] != '\0' ? &c->plan->there : NULL);
        want_near(s, &w, c, c->plan != NULL && c->plan->dep[0] != '\0' ? c->plan->dep : c->pub.dep, NULL);
        if (c->plan != NULL || s->nav == NULL || (c->pub.rules == 'I' && bound_for(c)[0] != '\0')) /* that one only passes there */
            continue;
        q.s = s;
        q.c = c;
        q.nm = LOW_NM;
        q.at = SBX_NAV_NONE;
        sbx_nav_around(s->nav, c->pub.pos, LOW_NM, 1u << SBX_NV_AIRPORT, is_low, &q);
        if (q.at != SBX_NAV_NONE)
            want_it(&w, sbx_nav_point(s->nav, q.at)->id, sbx_nav_point(s->nav, q.at)->pos, SBX_NEED_LOW, q.nm);
    }
    for (i = 0; w.cap > 0 && i < s->st.nw; i++) {
        const waiting *q = &s->st.w[i];
        const char *icao = q->def->d.at_airport;
        sbx_pt at;
        if (q->slot != SLOT_NONE)
            continue;
        want_it(&w, icao, where_is(s, icao, &at) ? at : nowhere, SBX_NEED_WAITING,
                q->at_ms > s->st.ms ? (q->at_ms - s->st.ms) / 3600000.0 * WAIT_KT : 0.0);
    }
    return w.n;
}
