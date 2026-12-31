/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The simulation as a whole: who is there, the step, going back in time, and
 * what others read. */
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/obey.h"
#include "text/sweatbox.h"

/* ---- small things ------------------------------------------------------------- */

char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (cap == 0)
        return;
    if (n >= cap) {
        n = cap - 1u;
        while (n > 0 && ((unsigned char)src[n] & 0xc0u) == 0x80u)
            n--;
    }
    memmove(dst, src, n);
    dst[n] = '\0';
}

void copy_text(char *dst, size_t cap, const char *src)
{
    slice s = slice_cstr(src);
    size_t n = 0;
    while (s.n > 0 && cap > 0) {
        unsigned char c = (unsigned char)s.p[0];
        size_t k = c < 0x80u ? 1u : sbxt_char(s), take = k > 0 ? k : 1u;
        if (n + take >= cap)
            break;
        if (take > 1u)
            memmove(dst + n, s.p, take);
        else
            dst[n] = k == 0 ? '?' : c < 0x20u || c == 0x7fu ? ' ' : (char)c;
        n += take;
        s = slice_drop(s, take);
    }
    if (cap > 0)
        dst[n] = '\0';
}

void copy_upper(char *dst, size_t cap, const char *src)
{
    copy_str(dst, cap, src);
    for (; cap > 0 && *dst != '\0'; dst++)
        *dst = upper(*dst);
}

double sim_field(const sbx_sim *s)
{
    return s->f->apt.field_ft;
}

double field_mag(const sbx_field *f, double true_deg)
{
    double m = sbx_norm360(true_deg + f->apt.magvar);
    return m < 0.5 ? 360.0 : m;
}

double to_mag(const sbx_sim *s, double true_deg) { return field_mag(s->f, true_deg); }

double to_true(const sbx_sim *s, double mag_deg)
{
    return sbx_norm360(mag_deg - s->f->apt.magvar);
}

uint32_t sim_random(sbx_sim *s, uint32_t n)
{
    uint64_t z = (s->st.rng += UINT64_C(0x9e3779b97f4a7c15));
    z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
    z ^= z >> 31;
    return n == 0 ? 0 : (uint32_t)((z >> 32) % n);
}

/* ---- talking -------------------------------------------------------------------- */

int sim_emit(sbx_sim *s, int kind, uint32_t id, uint32_t khz, const char *text)
{
    if (s->cfg.say == NULL)
        return 0;
    s->cfg.say(s->cfg.ud, kind, id, khz, text);
    return 1;
}

void sim_say(sbx_sim *s, int kind, const ac *c, const char *fmt, ...)
{
    char text[SAY_MAX];
    va_list ap;
    va_start(ap, fmt);
    text_vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    sbxt_mend(text, sizeof text);
    sim_emit(s, kind, c != NULL ? c->pub.id : 0, 0, text);
}

void sim_report(sbx_sim *s, const ac *c, const char *fmt, ...)
{
    char text[SAY_MAX];
    va_list ap;
    if (!s->st.reports)
        return;
    va_start(ap, fmt);
    text_vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    sbxt_mend(text, sizeof text);
    sim_emit(s, SBX_SAY_REPORT, c->pub.id, 0, text);
}

/* ---- states ------------------------------------------------------------------------ */

void waitdef_drop(waitdef *d)
{
    if (d == NULL || --d->by.refs > 0)
        return;
    sbx_acdef_free(&d->d);
    free(d);
}

static oneline *line_new(const char *text)
{
    size_t n = strlen(text) + 1u;
    oneline *l = malloc(sizeof *l + n);
    if (l == NULL)
        return NULL;
    l->by.refs = 1;
    l->by.past = 0;
    memcpy(l->text, text, n);
    return l;
}

static void line_drop(oneline *l)
{
    if (--l->by.refs == 0)
        free(l);
}

static void later_remove(state *st, size_t i)
{
    line_drop(st->l[i].line);
    memmove(&st->l[i], &st->l[i + 1u], (st->nl - i - 1u) * sizeof *st->l);
    st->nl--;
}

void state_clear(state *st)
{
    size_t i;
    for (i = 0; i < st->nl; i++)
        line_drop(st->l[i].line);
    for (i = 0; i < st->n; i++) {
        way_drop(st->a[i].way);
        way_drop(st->a[i].then);
        fplan_drop(st->a[i].plan);
    }
    for (i = 0; i < st->nw; i++)
        waitdef_drop(st->w[i].def);
    wind_drop(st->wind);
    free(st->a);
    free(st->w);
    free(st->l);
    st->a = NULL;
    st->w = NULL;
    st->l = NULL;
    st->wind = NULL;
    st->n = st->cap = st->nw = st->capw = st->nl = st->capl = 0;
}

/* The long texts of an aircraft, in the order they have in the struct, and what it keeps of a flight plan: few have one. */
typedef struct {
    size_t at, cap;
    int whole;            /* no text: all of it or, when it is all zero, nothing */
} hole;
static const hole AC_TEXT[] = {
    {offsetof(ac, pub) + offsetof(sbx_ac, route), SBX_ROUTE_MAX + 1u, 0},
    {offsetof(ac, pub) + offsetof(sbx_ac, remarks), SBX_REMARKS_MAX + 1u, 0},
    {offsetof(ac, pub) + offsetof(sbx_ac, clr), SBX_CLR_MAX + 1u, 0},
    {offsetof(ac, pend), SBX_LINE_MAX + 1u, 0},
    {offsetof(ac, fms), sizeof(fmsstate), 1},
};
#define AC_HOLES (sizeof AC_TEXT / sizeof *AC_TEXT)

static int all_zero(const unsigned char *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (b[i] != 0)
            return 0;
    return 1;
}

/* Struct to packed bytes (out may be NULL: only the length) or back. */
static size_t pack(unsigned char *out, const void *src, size_t size, const hole *h, size_t nh)
{
    const unsigned char *b = src;
    size_t at = 0, n = 0, i, k;
    for (i = 0; i <= nh; i++) {
        k = (i < nh ? h[i].at : size) - at;
        if (out != NULL)
            memcpy(out + n, b + at, k);
        n += k;
        at += k;
        if (i == nh)
            break;
        if (h[i].whole) {
            k = all_zero(b + at, h[i].cap) ? 0 : h[i].cap;
            if (out != NULL)
                out[n] = k != 0;
            n++;
        } else
            k = strlen((const char *)b + at) + 1u;
        if (out != NULL)
            memcpy(out + n, b + at, k);
        n += k;
        at += h[i].cap;
    }
    return n;
}

static size_t unpack(void *dst, const unsigned char *in, size_t size, const hole *h, size_t nh)
{
    unsigned char *b = dst;
    size_t at = 0, n = 0, i, k;
    for (i = 0; i <= nh; i++) {
        k = (i < nh ? h[i].at : size) - at;
        memcpy(b + at, in + n, k);
        n += k;
        at += k;
        if (i == nh)
            break;
        if (h[i].whole)
            k = in[n++] ? h[i].cap : 0;
        else
            k = strlen((const char *)in + n) + 1u;
        memcpy(b + at, in + n, k);
        memset(b + at + k, 0, h[i].cap - k);
        n += k;
        at += h[i].cap;
    }
    return n;
}

/* Bytes of things that states of the past share are counted once. */
static size_t past_more(shared *x, size_t bytes)
{
    x->refs++;
    return x->past++ == 0 ? bytes : 0;
}

static size_t past_less(shared *x, size_t bytes)
{
    return --x->past == 0 ? bytes : 0;
}

size_t waitdef_text(const waitdef *d)
{
    size_t i, n = d->d.extra != NULL ? strlen(d->d.extra) : 0;
    for (i = 0; i < d->d.ncmd; i++)
        n += strlen(d->d.cmd[i]);
    return n;
}

static size_t def_bytes(const waitdef *d)
{
    return sizeof *d + waitdef_text(d);
}

static size_t line_bytes(const oneline *l)
{
    return sizeof *l + strlen(l->text) + 1u;
}

static void snap_free(sbx_sim *s, snap *p)
{
    const unsigned char *m = p->mem;
    size_t i;
    for (i = 0; i < 2u * p->st.n; i++, m += sizeof(way *)) {
        way *w;
        memcpy(&w, m, sizeof w);
        if (w != NULL)
            s->past -= past_less(&w->by, way_bytes(w));
        way_drop(w);
    }
    for (i = 0; i < p->st.n; i++, m += sizeof(fplan *)) {
        fplan *w;
        memcpy(&w, m, sizeof w);
        if (w != NULL)
            s->past -= past_less(&w->by, fplan_bytes(w));
        fplan_drop(w);
    }
    for (i = 0; i < p->st.nw; i++, m += sizeof(waiting)) {
        waiting w;
        memcpy(&w, m, sizeof w);
        s->past -= past_less(&w.def->by, def_bytes(w.def));
        waitdef_drop(w.def);
    }
    for (i = 0; i < p->st.nl; i++, m += sizeof(later)) {
        later l;
        memcpy(&l, m, sizeof l);
        s->past -= past_less(&l.line->by, line_bytes(l.line));
        line_drop(l.line);
    }
    if (p->st.wind != NULL)
        s->past -= past_less(&p->st.wind->by, sizeof(windbox));
    wind_drop(p->st.wind);
    s->past -= p->bytes;
    free(p->mem);
    memset(p, 0, sizeof *p);
}

static int snap_make(sbx_sim *s, snap *p)
{
    const state *st = &s->st;
    size_t i, n = st->n * (2u * sizeof(way *) + sizeof(fplan *)) + st->nw * sizeof(waiting) + st->nl * sizeof(later);
    unsigned char *m;
    for (i = 0; i < st->n; i++)
        n += pack(NULL, &st->a[i], sizeof(ac), AC_TEXT, AC_HOLES);
    m = malloc(n + 1u);
    if (m == NULL)
        return -1;
    p->st = *st;
    p->st.a = NULL;
    p->st.w = NULL;
    p->st.l = NULL;
    p->mem = m;
    p->bytes = n;
    p->fields = sim_fields_of(st);
    p->worked = sim_worked_fields(s);
    s->past += n;
    if (st->wind != NULL)
        s->past += past_more(&st->wind->by, sizeof(windbox));
    for (i = 0; i < 2u * st->n; i++) {
        way *w = i < st->n ? st->a[i].way : st->a[i - st->n].then;
        if (w != NULL)
            s->past += past_more(&w->by, way_bytes(w));
        memcpy(m, &w, sizeof w);
        m += sizeof w;
    }
    for (i = 0; i < st->n; i++) {
        fplan *w = st->a[i].plan;
        if (w != NULL)
            s->past += past_more(&w->by, fplan_bytes(w));
        memcpy(m, &w, sizeof w);
        m += sizeof w;
    }
    for (i = 0; i < st->nw; i++) {
        s->past += past_more(&st->w[i].def->by, def_bytes(st->w[i].def));
        memcpy(m, &st->w[i], sizeof(waiting));
        m += sizeof(waiting);
    }
    for (i = 0; i < st->nl; i++) {
        s->past += past_more(&st->l[i].line->by, line_bytes(st->l[i].line));
        memcpy(m, &st->l[i], sizeof(later));
        m += sizeof(later);
    }
    for (i = 0; i < st->n; i++)
        m += pack(m, &st->a[i], sizeof(ac), AC_TEXT, AC_HOLES);
    return 0;
}

static int snap_open(const snap *p, state *st)
{
    const unsigned char *m = p->mem;
    size_t i;
    state o = p->st;
    o.a = calloc(o.n + 1u, sizeof *o.a);
    o.w = calloc(o.nw + 1u, sizeof *o.w);
    o.l = calloc(o.nl + 1u, sizeof *o.l);
    if (o.a == NULL || o.w == NULL || o.l == NULL) {
        free(o.a);
        free(o.w);
        free(o.l);
        return -1;
    }
    o.cap = o.n + 1u;
    o.capw = o.nw + 1u;
    o.capl = o.nl + 1u;
    m += o.n * (2u * sizeof(way *) + sizeof(fplan *));
    for (i = 0; i < o.nw; i++) {
        memcpy(&o.w[i], m, sizeof(waiting));
        o.w[i].def->by.refs++;
        m += sizeof(waiting);
    }
    for (i = 0; i < o.nl; i++) {
        memcpy(&o.l[i], m, sizeof(later));
        o.l[i].line->by.refs++;
        m += sizeof(later);
    }
    for (i = 0; i < o.n; i++) {
        m += unpack(&o.a[i], m, sizeof(ac), AC_TEXT, AC_HOLES);
        way_keep(o.a[i].way);
        way_keep(o.a[i].then);
        fplan_keep(o.a[i].plan);
    }
    if (o.wind != NULL)
        o.wind->by.refs++;
    *st = o;
    return 0;
}

static snap *snap_at(sbx_sim *s, size_t i)
{
    return &s->ring[(s->snap0 + i) % SNAPS];
}

void snaps_clear(sbx_sim *s)
{
    size_t i;
    for (i = 0; i < s->nsnap; i++)
        snap_free(s, snap_at(s, i));
    s->nsnap = s->snap0 = 0;
}

static void snap_oldest(sbx_sim *s)
{
    snap_free(s, snap_at(s, 0));
    s->snap0 = (s->snap0 + 1u) % SNAPS;
    s->nsnap--;
}

unsigned snaps_fields(sbx_sim *s)
{
    unsigned v = 0;
    size_t i;
    for (i = 0; i < s->nsnap; i++)
        v |= snap_at(s, i)->fields | snap_at(s, i)->worked;
    return v;
}

void snaps_without(sbx_sim *s, unsigned slot)
{
    while (snaps_fields(s) & 1u << slot)
        snap_oldest(s);
}

void snaps_new(sbx_sim *s, unsigned slot)
{
    size_t i;
    memset(s->st.ops[slot], 0, sizeof s->st.ops[slot]);
    memset(&s->st.use[slot], 0, sizeof s->st.use[slot]);
    for (i = 0; i < s->nsnap; i++) {
        memset(snap_at(s, i)->st.ops[slot], 0, sizeof s->st.ops[slot]);
        memset(&snap_at(s, i)->st.use[slot], 0, sizeof s->st.use[slot]);
    }
}

static void snap_push(sbx_sim *s)
{
    if (s->nsnap > 0 && snap_at(s, s->nsnap - 1u)->st.ms == s->st.ms) {
        s->nsnap--; /* back again, or commands since */
        s->told |= snap_at(s, s->nsnap)->told;
        snap_free(s, snap_at(s, s->nsnap));
    }
    while (s->nsnap == SNAPS || (s->nsnap > 1u && s->st.ms - snap_at(s, 0)->st.ms > SBX_REWIND_S * 1000u))
        snap_oldest(s);
    if (snap_make(s, snap_at(s, s->nsnap)) == 0) {
        snap_at(s, s->nsnap)->told = s->told;
        s->nsnap++;
        s->told = 0;
    }
    while (s->past > s->cfg.history_bytes && s->nsnap > 1u)
        snap_oldest(s);
}

/* ---- a simulation -------------------------------------------------------------------- */

sbx_sim *sbx_sim_new(const sbx_sim_config *cfg)
{
    sbx_sim *s = calloc(1, sizeof *s);
    if (s == NULL)
        return NULL;
    s->cfg = *cfg;
    s->cfg.lang = text_lang_ok(cfg->lang);
    if (s->cfg.max_aircraft == 0 || s->cfg.max_aircraft > SBX_SIM_MAX_AIRCRAFT)
        s->cfg.max_aircraft = SBX_SIM_MAX_AIRCRAFT;
    if (s->cfg.history_bytes == 0)
        s->cfg.history_bytes = SBX_HISTORY_BYTES;
    s->st.rng = cfg->seed;
    s->st.spacing = s->st.reports = 1;
    s->next_id = 1;
    s->looks = NAV_WORK_MAX;
    s->utc_s = -1;
    sim_rest(s);
    if (cfg->real_wind)
        sbx_sim_wind_real(s);
    return s;
}

void sbx_sim_free(sbx_sim *s)
{
    unsigned i;
    if (s == NULL)
        return;
    snaps_clear(s);
    state_clear(&s->st);
    for (i = 0; i < SBX_SIM_FIELDS; i++)
        sbx_field_drop(s->slot[i].f);
    law_forget(s);
    sbx_nav_drop(s->nav);
    sbx_windgrid_drop(s->next[0]);
    sbx_windgrid_drop(s->next[1]);
    free(s);
}

/* ---- navigation data ------------------------------------------------------------------- */

void sbx_sim_set_nav(sbx_sim *s, const sbx_nav *n, const char *name)
{
    size_t i;
    if (n != NULL)
        sbx_nav_keep(n);
    sbx_nav_drop(s->nav);
    law_forget(s);
    s->nav = n;
    copy_text(s->nav_name, sizeof s->nav_name, name != NULL ? name : "");
    for (i = 0; i < s->st.n && sim_have(s); i++) { /* it knows more now of what they do, or less: "ILS 28L" for I28L */
        sim_about(s, &s->st.a[i]);
        ac_refresh(s, &s->st.a[i]);
    }
    sim_rest(s);
}

const sbx_nav *sbx_sim_nav(const sbx_sim *s) { return s->nav; }

const char *sbx_sim_nav_name(const sbx_sim *s) { return s->nav_name; }

static int no_aircraft(const sbx_sim *s, char *err, size_t cap)
{
    if (s->st.n == 0 && s->st.nw == 0)
        return 0;
    copy_str(err, cap, TL(s->cfg.lang, sweatbox_load_aircraft_there));
    return -1;
}

int sbx_sim_set_airport(sbx_sim *s, const sbx_apt *a, char *err, size_t cap)
{
    sbx_field *f = NULL;
    sbx_apt copy;
    buf none;
    int rc = NET_NO_MEMORY;
    if (no_aircraft(s, err, cap) != 0)
        return -1;
    buf_init(&none, SBX_FILE_MAX);
    if (sbx_apt_copy(&copy, a) == 0)
        f = field_take(&copy, &none, &rc);
    if (f == NULL) {
        copy_str(err, cap, net_error(rc, s->cfg.lang));
        return -1;
    }
    sim_use_field(s, f);
    return 0;
}

int sbx_sim_set_airport_file(sbx_sim *s, slice file, char *err, size_t cap)
{
    sbx_field *f;
    if (no_aircraft(s, err, cap) != 0)
        return -1;
    f = sbx_field_make(file, s->cfg.lang, err, cap);
    if (f == NULL)
        return -1;
    sim_use_field(s, f);
    return 0;
}

int sbx_sim_only_field(sbx_sim *s, sbx_field *f, char *err, size_t cap)
{
    if (no_aircraft(s, err, cap) != 0)
        return -1;
    sim_use_field(s, sbx_field_keep(f));
    return 0;
}

int sbx_sim_take_airport(sbx_sim *s, sbx_sim *from, char *err, size_t cap)
{
    if (no_aircraft(s, err, cap) != 0)
        return -1;
    if (!sim_have(from) || from == s) {
        copy_str(err, cap, TL(s->cfg.lang, sweatbox_refused_no_airport));
        return -1;
    }
    sbx_sim_delete_all(from);
    sim_use_field(s, sbx_field_keep(from->slot[from->primary].f));
    sim_use_field(from, NULL);
    return 0;
}

ac *sim_get(sbx_sim *s, uint32_t id)
{
    size_t lo = 0, hi = s->st.n; /* they are in the order of their ids */
    while (lo < hi) {
        size_t m = (lo + hi) / 2u;
        if (s->st.a[m].pub.id < id)
            lo = m + 1u;
        else
            hi = m;
    }
    return lo < s->st.n && s->st.a[lo].pub.id == id && id != 0 && !s->st.a[lo].dead ? &s->st.a[lo] : NULL;
}

static int same_name(const char *a, const char *b)
{
    while (*a != '\0' && upper(*a) == upper(*b)) {
        a++;
        b++;
    }
    return *a == *b;
}

ac *sim_find(sbx_sim *s, const char *callsign)
{
    size_t i;
    for (i = 0; i < s->st.n; i++)
        if (!s->st.a[i].dead && same_name(s->st.a[i].pub.callsign, callsign))
            return &s->st.a[i];
    return NULL;
}

size_t sbx_sim_count(const sbx_sim *s)
{
    return s->st.n;
}

const sbx_ac *sbx_sim_at(const sbx_sim *s, size_t i)
{
    return i < s->st.n ? &s->st.a[i].pub : NULL;
}

const sbx_ac *sbx_sim_get(const sbx_sim *s, uint32_t id)
{
    size_t lo = 0, hi = s->st.n;
    while (lo < hi) {
        size_t m = (lo + hi) / 2u;
        if (s->st.a[m].pub.id < id)
            lo = m + 1u;
        else
            hi = m;
    }
    return lo < s->st.n && s->st.a[lo].pub.id == id ? &s->st.a[lo].pub : NULL;
}

const sbx_ac *sbx_sim_find(const sbx_sim *s, const char *callsign)
{
    size_t i;
    for (i = 0; i < s->st.n; i++)
        if (same_name(s->st.a[i].pub.callsign, callsign))
            return &s->st.a[i].pub;
    return NULL;
}

void ac_init(sbx_sim *s, ac *c)
{
    (void)s;
    c->t = sbx_type_like("C172", 'P', 'S');
    c->surf = c->at_park = c->rw_surf = c->rw_end = c->spot = c->lahso = c->exit_to = -1;
    c->gap_s = c->gives_s = c->gives_end = -1.0;
    c->dep_hdg = c->dep_alt = -1.0;
    c->sg_s = -1.0;
    c->nav = NAV_HEADING;
    c->pub.fms_leg = -1;
    c->pub.next_nm = c->pub.next_s = -1.0;
    c->pub.squawk = 1200;
    c->pub.xpdr = SBX_XPDR_NORMAL;
    c->pub.rules = 'V';
    c->pub.plan_rev = 1;
    c->pub.st = SBX_ST_HOLD;
}

ac *sim_new_ac(sbx_sim *s)
{
    state *st = &s->st;
    ac *c;
    if (st->n >= s->cfg.max_aircraft)
        return NULL;
    if (st->n == st->cap) {
        size_t cap = st->cap < 8u ? 16u : st->cap * 2u;
        ac *a = realloc(st->a, cap * sizeof *a);
        if (a == NULL)
            return NULL;
        st->a = a;
        st->cap = cap;
    }
    c = &st->a[st->n++];
    memset(c, 0, sizeof *c);
    c->pub.id = s->next_id++;
    c->slot = (uint8_t)s->at;
    ac_init(s, c);
    return c;
}

int sim_later(sbx_sim *s, uint32_t id, uint32_t at_ms, const char *line, int first)
{
    state *st = &s->st;
    oneline *text;
    size_t i, n = 0;
    for (i = 0; i < st->nl; i++)
        n += first ? st->l[i].first && st->l[i].id == id : !st->l[i].first;
    if (n >= (first ? SBX_AIR_MAX_DO : SIM_MAX_LATER) || strlen(line) > SBX_LINE_MAX)
        return -1;
    if (st->nl == st->capl) {
        size_t cap = st->capl < 8u ? 16u : st->capl * 2u;
        later *l = realloc(st->l, cap * sizeof *l);
        if (l == NULL)
            return -1;
        st->l = l;
        st->capl = cap;
    }
    text = line_new(line);
    if (text == NULL)
        return -1;
    memset(&st->l[st->nl], 0, sizeof *st->l);
    st->l[st->nl].at_ms = at_ms;
    st->l[st->nl].id = id;
    st->l[st->nl].first = first;
    st->l[st->nl].slot = (uint8_t)s->at;
    st->l[st->nl++].line = text;
    return 0;
}

void sim_forget_later(sbx_sim *s, size_t i) { later_remove(&s->st, i); }

int sim_wait_for(sbx_sim *s, waitdef *d, uint32_t at_ms)
{
    state *st = &s->st;
    if (st->nw >= SBX_AIR_MAX_ENTRIES) {
        waitdef_drop(d);
        return -1;
    }
    if (st->nw == st->capw) {
        size_t cap = st->capw < 8u ? 16u : st->capw * 2u;
        waiting *w = realloc(st->w, cap * sizeof *w);
        if (w == NULL) {
            waitdef_drop(d);
            return -1;
        }
        st->w = w;
        st->capw = cap;
    }
    d->stand = d->d.at == SBX_AT_PARKING ? sbx_apt_find(&s->f->apt, SBX_PARKING, d->d.at_name, NULL) : -1;
    st->w[st->nw].at_ms = at_ms;
    st->w[st->nw].def = d;
    st->w[st->nw].told = 0;
    st->w[st->nw].slot = (uint8_t)s->at;
    st->nw++;
    return 0;
}

void sim_remove_dead(sbx_sim *s)
{
    state *st = &s->st;
    size_t i, k = 0, j;
    for (i = 0; i < st->n && !st->a[i].dead; i++)
        k++;
    if (i == st->n)
        return;
    for (; i < st->n; i++) {
        if (st->a[i].dead) {
            for (j = 0; j < st->nl;)
                if (st->l[j].id == st->a[i].pub.id)
                    later_remove(st, j);
                else
                    j++;
            way_drop(st->a[i].way);
            way_drop(st->a[i].then);
            fplan_drop(st->a[i].plan);
        } else {
            if (k != i)
                st->a[k] = st->a[i];
            k++;
        }
    }
    st->n = k;
}

int sbx_sim_delete(sbx_sim *s, uint32_t id)
{
    ac *c = sim_get(s, id);
    if (c == NULL)
        return -1;
    c->dead = 1;
    if (s->depth == 0) {
        s->told = 1;
        sim_remove_dead(s);
    }
    return 0;
}

void sbx_sim_delete_all(sbx_sim *s)
{
    size_t i;
    for (i = 0; i < s->st.n; i++)
        s->st.a[i].dead = 1;
    for (i = 0; i < s->st.nw; i++)
        waitdef_drop(s->st.w[i].def);
    s->st.nw = 0;
    if (s->depth == 0) {
        s->told = 1;
        sim_remove_dead(s);
    }
}

size_t sbx_sim_waiting(const sbx_sim *s, int *next_s)
{
    size_t i;
    uint32_t next = 0;
    for (i = 0; i < s->st.nw; i++)
        if (i == 0 || s->st.w[i].at_ms < next)
            next = s->st.w[i].at_ms;
    if (next_s != NULL)
        *next_s = s->st.nw == 0 ? 0 : next <= s->st.ms ? 0 : (int)((next - s->st.ms + 999u) / 1000u);
    return s->st.nw;
}

void sbx_sim_get_state(const sbx_sim *s, sbx_sim_state *out)
{
    out->paused = s->st.paused;
    out->elapsed_ms = s->st.ms;
    out->arrivals = s->st.arrivals;
    out->departures = s->st.departures;
    out->delete_parked = s->st.delete_parked;
    out->spacing = s->st.spacing;
    out->reports = s->st.reports;
    out->taxi_kt = s->st.taxi_kt;
}

void sbx_sim_set_paused(sbx_sim *s, int paused)
{
    s->st.paused = paused != 0;
}

/* ---- an aircraft ------------------------------------------------------------------------ */

void ac_set_type(ac *c, const char *type, char engine, char weight)
{
    copy_upper(c->pub.type, sizeof c->pub.type, type);
    c->t = sbx_type_like(type, engine, weight);
    c->pub.engine = c->t->engine;
    c->pub.weight = c->t->weight;
}

int sim_surface_at(const sbx_sim *s, xy p, double within, int kind)
{
    double best = within;
    net_iter it;
    uint32_t k;
    int at = -1;
    if (!sim_have(s))
        return -1;
    net_look(&it, p, p, within, kind == 0 ? NET_WAYS | (1u << SBX_PARKING) : 1u << kind, NULL);
    while (net_next(&s->f->g, &it, &k)) {
        int i = s->f->g.surf[k];
        double d = k + 1u < s->f->g.first[i + 1] ? seg_dist(p, s->f->g.p[k], s->f->g.p[k + 1u], NULL) : sbx_xy_dist(p, s->f->g.p[k]);
        if (d < best || (d == best && at >= 0 && i < at)) { /* the first of those as near */
            best = d;
            at = i;
            net_closer(&it, p, d);
        }
    }
    return at;
}

void ac_place(sbx_sim *s, ac *c, sbx_pt pos, double alt_ft, double course, double ias)
{
    c->pub.pos = pos;
    c->p = sbx_to_xy(&s->f->g.pl, pos);
    c->pub.alt_ft = alt_ft;
    air_begin(s, c, course, ias);
    c->pub.vs_fpm = 0.0;
    c->pub.bank = c->pub.pitch = c->pub.turn_dps = 0.0;
}

static int change(char *dst, size_t cap, const char *src, int up)
{
    char before[SBX_ROUTE_MAX + 1];
    if (src == NULL)
        return 0;
    copy_str(before, sizeof before, dst);
    copy_text(dst, cap, src);
    if (up)
        copy_upper(dst, cap, dst);
    return strcmp(before, dst) != 0;
}

int sbx_sim_amend(sbx_sim *s, uint32_t id, const char *type, const char *dep, const char *arr, int cruise_ft, char rules,
                  const char *route, const char *remarks)
{
    ac *c = sim_get(s, id);
    char clean[SBX_TYPE_MAX + 1];
    int n = 0, filed;
    if (c == NULL)
        return -1;
    if (s->depth == 0) {
        s->told = 1;
        s->looks = NAV_WORK_MAX;
    }
    sim_about(s, c);
    if (type != NULL) {
        copy_text(clean, sizeof clean, type);
        type = clean;
    }
    if (type != NULL && type[0] != '\0' && !same_name(type, c->pub.type)) {
        /* It flies like the new one from the next time it stands somewhere. */
        const sbx_type *t = sbx_type_find(type);
        if (t != NULL && c->pub.on_ground && c->way == NULL && c->pub.gs_kt < 0.1)
            ac_set_type(c, type, 0, 0);
        else
            copy_upper(c->pub.type, sizeof c->pub.type, type);
        n++;
    }
    filed = change(c->pub.dep, sizeof c->pub.dep, dep, 1);
    filed += change(c->pub.arr, sizeof c->pub.arr, arr, 1);
    filed += change(c->pub.route, sizeof c->pub.route, route, 0);
    n += filed;
    n += change(c->pub.remarks, sizeof c->pub.remarks, remarks, 0);
    if (cruise_ft > SBX_CRUISE_MAX)
        cruise_ft = SBX_CRUISE_MAX;
    if (cruise_ft >= 0 && cruise_ft != c->pub.cruise_ft) {
        c->pub.cruise_ft = cruise_ft;
        n++;
    }
    if (rules != 0 && strchr("VIDS", upper(rules)) != NULL && upper(rules) != c->pub.rules) {
        c->pub.rules = upper(rules);
        n++;
        filed++;
    }
    if (filed > 0)
        c->pub.rerouted = 0;
    if (filed > 0 && c->pub.on_ground) { /* in the air it flies on as it was told */
        fms_forget(s, c);
        plan_on_ground(s, c);
        if (s->depth == 0 && s->looks < 0)
            sim_say(s, SBX_SAY_NOTICE, c, TL(s->cfg.lang, sweatbox_notice_route_too_much), c->pub.callsign);
    }
    if (n > 0)
        c->pub.plan_rev++;
    if (filed > 0 && s->depth == 0) {
        clr_filed_again(s, c);
        ac_refresh(s, c);
    }
    if (s->depth == 0)
        sim_rest(s);
    return 0;
}

/* ---- what others read ---------------------------------------------------------------------- */

static int degrees(const sbx_sim *s, double true_deg)
{
    int d = (int)floor(to_mag(s, true_deg) + 0.5);
    return d <= 0 ? 360 : d > 360 ? d - 360 : d;
}

/* A status or an instruction, and what is put behind it. It is written with room to
 * spare, and cut where the network's records end when it is done. */
typedef struct {
    text_lang lang;
    char s[400];
} wording;

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
static void put(wording *l, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    text_vsnprintf(l->s, sizeof l->s, fmt, ap);
    va_end(ap);
}

static void put_text(wording *l, const char *text) { copy_str(l->s, sizeof l->s, text); }

/* What there is, a comma, and something more: one of [sweatbox.remark]. */
static void add_text(wording *l, const char *text)
{
    char before[sizeof l->s];
    copy_str(before, sizeof before, l->s);
    text_snprintf(l->s, sizeof l->s, TL(l->lang, sweatbox_status_with), before, text);
}

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
static void add(wording *l, const char *fmt, ...)
{
    char text[200];
    va_list ap;
    va_start(ap, fmt);
    text_vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    add_text(l, text);
}

static void maneuver(wording *t, const ac *c)
{
    text_lang l = t->lang;
    if (c->man == MAN_360)
        add_text(t, c->man_dir < 0 ? TL(l, sweatbox_remark_left_360) : TL(l, sweatbox_remark_right_360));
    else if (c->man == MAN_ORBIT)
        add_text(t, c->man_dir < 0 ? TL(l, sweatbox_remark_circling_left) : TL(l, sweatbox_remark_circling_right));
    else if (c->man == MAN_S)
        add_text(t, TL(l, sweatbox_remark_s_turns));
    else if (c->turn_270)
        add_text(t, TL(l, sweatbox_remark_turn_270));
    else if (c->want_270)
        add_text(t, TL(l, sweatbox_remark_then_270));
    if (c->turn_now && c->leg != SBX_ST_FINAL)
        add_text(t, c->leg == SBX_ST_UPWIND      ? TL(l, sweatbox_remark_turning_crosswind)
                    : c->leg == SBX_ST_CROSSWIND ? TL(l, sweatbox_remark_turning_downwind)
                    : c->leg == SBX_ST_DOWNWIND  ? TL(l, sweatbox_remark_turning_base)
                                                 : TL(l, sweatbox_remark_turning_final));
    if (c->extend)
        add_text(t, TL(l, sweatbox_remark_extending));
    if (c->short_app)
        add_text(t, TL(l, sweatbox_remark_short_approach));
}

static void landing_word(wording *t, const ac *c)
{
    text_lang l = t->lang;
    switch (c->pub.landing) {
    case SBX_LAND_TOUCH_GO: put_text(t, TL(l, sweatbox_todo_touch_and_go)); break;
    case SBX_LAND_STOP_GO:
        if (c->sg_s >= 0.0)
            put(t, TL(l, sweatbox_todo_stop_and_go_for), (int)c->sg_s);
        else
            put_text(t, TL(l, sweatbox_todo_stop_and_go));
        break;
    case SBX_LAND_LOW_APP: put_text(t, TL(l, sweatbox_todo_low_approach)); break;
    default: put_text(t, TL(l, sweatbox_todo_full_stop)); break;
    }
}

/* It stands, but knows already what to do at its runway. */
static void for_later(wording *t, const ac *c)
{
    if (c->rw_surf < 0 || !(c->pub.cleared_takeoff || c->line_up))
        return;
    if (c->pub.cleared_takeoff)
        add(t, TL(t->lang, sweatbox_remark_cleared_on), c->pub.runway);
    else
        add(t, TL(t->lang, sweatbox_remark_line_up_on), c->pub.runway);
}

/* On its way into a leg of the pattern. */
static void entering(wording *t, const ac *c)
{
    text_lang l = t->lang;
    const char *rw = c->pub.runway;
    int left = c->pub.traffic < 0;
    switch (c->leg) {
    case SBX_ST_UPWIND:
        put(t, left ? TL(l, sweatbox_status_entering_left_upwind) : TL(l, sweatbox_status_entering_right_upwind), rw);
        break;
    case SBX_ST_CROSSWIND:
        put(t, left ? TL(l, sweatbox_status_entering_left_crosswind) : TL(l, sweatbox_status_entering_right_crosswind), rw);
        break;
    case SBX_ST_DOWNWIND:
        put(t, left ? TL(l, sweatbox_status_entering_left_downwind) : TL(l, sweatbox_status_entering_right_downwind), rw);
        break;
    case SBX_ST_BASE:
        put(t, left ? TL(l, sweatbox_status_entering_left_base) : TL(l, sweatbox_status_entering_right_base), rw);
        break;
    default: put(t, TL(l, sweatbox_status_entering_final), rw); break;
    }
}

static void on_leg(wording *t, const ac *c)
{
    text_lang l = t->lang;
    const char *rw = c->pub.runway;
    int side = c->pub.traffic;
    switch (c->pub.st) {
    case SBX_ST_UPWIND:
        put(t, side < 0   ? TL(l, sweatbox_status_left_upwind)
               : side > 0 ? TL(l, sweatbox_status_right_upwind)
                          : TL(l, sweatbox_status_upwind), rw);
        break;
    case SBX_ST_CROSSWIND:
        put(t, side < 0   ? TL(l, sweatbox_status_left_crosswind)
               : side > 0 ? TL(l, sweatbox_status_right_crosswind)
                          : TL(l, sweatbox_status_crosswind), rw);
        break;
    case SBX_ST_DOWNWIND:
        put(t, side < 0   ? TL(l, sweatbox_status_left_downwind)
               : side > 0 ? TL(l, sweatbox_status_right_downwind)
                          : TL(l, sweatbox_status_downwind), rw);
        break;
    default:
        put(t, side < 0   ? TL(l, sweatbox_status_left_base)
               : side > 0 ? TL(l, sweatbox_status_right_base)
                          : TL(l, sweatbox_status_base), rw);
        break;
    }
}

/* A true course at a place, as people there say it: 001 to 360. */
static int magnetic(const sbx_sim *s, const sbx_nav_pt *at, double crs)
{
    int h = (int)floor(sbx_norm360(crs - (at->kind == SBX_NV_VOR ? (double)at->var : fms_var(s))) + 0.5);
    return h <= 0 ? 360 : h > 360 ? h - 360 : h;
}

static void approach_name(const fplan *p, char out[24]) { sbx_app_words(out, 24, p->app_type, p->app, p->rwy_arr); }

/* Along its flight plan: to where, and as a part of what. */
static void along_plan(const sbx_sim *s, wording *t, const ac *c)
{
    text_lang l = t->lang;
    const fplan *p = c->plan;
    const fleg *g;
    char z[16], app[24], away[16];
    int via = c->fms.vnav == VNAV_VIA, cleared = c->fms.cleared == 1 && p->app[0] != '\0';
    double run;
    if ((size_t)c->fms.leg >= p->n) {
        put(t, TL(l, sweatbox_status_heading), degrees(s, c->pub.hdg));
        return;
    }
    g = &p->v[c->fms.leg];
    fleg_name(g, z, sizeof z);
    approach_name(p, app);
    if (fms_at_hold(c)) {
        int in = g->crs_true >= 0.0f ? magnetic(s, &g->fix, (double)g->crs_true) : (int)(g->d.course + 0.5f);
        if (g->fix.id[0] == '\0' && strcmp(z, "PPOS") == 0) /* where it was, not at a fix */
            put(t, g->d.turn == 'L' ? TL(l, sweatbox_status_holding_here_left) : TL(l, sweatbox_status_holding_here_right), in);
        else
            put(t, g->d.turn == 'L' ? TL(l, sweatbox_status_holding_left) : TL(l, sweatbox_status_holding_right), z, in);
        if (c->fms.hold_out)
            add_text(t, TL(l, sweatbox_remark_leaving_hold));
        return;
    }
    if (c->fms.around)
        put(t, TL(l, sweatbox_status_missed_to), z);
    else if (g->sec == FSEC_APPROACH && cleared) {
        run = fms_to_runway(c) / NM_FT;
        if (run >= 0.0)
            put(t, TL(l, sweatbox_status_approach_miles), app, (int)floor(run + 0.5));
        else
            put(t, TL(l, sweatbox_status_approach), app, z);
        cleared = 0;
    } else if (g->d.term == SBX_PT_AF && g->rec.kind != 0) {
        copy_str(away, sizeof away, g->rec.id[0] != '\0' ? g->rec.id : g->rec.name);
        put(t, TL(l, sweatbox_status_arc), (double)g->d.rho, away);
    } else if (g->d.term == SBX_PT_FM && g->sec == FSEC_ENROUTE)
        put(t, TL(l, sweatbox_status_outbound), g->fix.id[0] != '\0' ? g->fix.id : z, magnetic(s, &g->fix, (double)g->crs_true));
    else if (fleg_open(g))
        put(t, TL(l, sweatbox_status_vectors), degrees(s, c->pub.hdg));
    else if (c->fms.how == FHOW_COURSE)
        put(t, TL(l, sweatbox_status_course), magnetic(s, &g->fix, c->fms.crs), z);
    else if (g->sec == FSEC_SID) {
        put(t, via ? TL(l, sweatbox_status_climb_via) : TL(l, sweatbox_status_on_departure), p->sid, z);
        if (via && c->fms.top > 0.0 && fabs(c->hold_alt - c->fms.top) < 0.5 && c->pub.alt_ft < c->hold_alt - 100.0)
            add(t, TL(l, sweatbox_remark_top), (int)floor(c->hold_alt + 0.5));
    } else if (g->sec == FSEC_STAR)
        put(t, via ? TL(l, sweatbox_status_descend_via) : TL(l, sweatbox_status_on_arrival), p->star, z);
    else if (c->fms.how != FHOW_PLAN)
        put(t, TL(l, sweatbox_status_direct_to), z);
    else
        put(t, TL(l, sweatbox_status_to_fix), z);
    if (cleared)
        add(t, TL(l, sweatbox_remark_cleared_approach), app);
    else if (c->fms.cleared == 0 && g->sec == FSEC_APPROACH && !c->fms.around)
        add(t, TL(l, sweatbox_remark_expects), app);
}

/* On a heading, until it meets the line it was told to join. */
static void joining(const sbx_sim *s, wording *t, const ac *c)
{
    text_lang l = t->lang;
    const fplan *p = c->plan;
    const fleg *g;
    char z[24];
    if (!c->fms.join || p == NULL || (size_t)c->fms.leg >= p->n)
        return;
    g = &p->v[c->fms.leg];
    if (g->sec == FSEC_APPROACH) {
        approach_name(p, z);
        add(t, c->fms.cleared == 1 ? TL(l, sweatbox_remark_cleared_approach) : TL(l, sweatbox_remark_to_localizer), z);
        return;
    }
    fleg_name(g, z, 16);
    if (g->d.term == SBX_PT_FM)
        add(t, TL(l, sweatbox_remark_to_outbound), z, magnetic(s, &g->fix, (double)g->crs_true));
    else
        add(t, TL(l, sweatbox_remark_to_course), magnetic(s, &g->fix, c->fms.crs), z);
}

static void off_plan(const sbx_sim *s, wording *t, const ac *c, size_t cap);

static void status_line(sbx_sim *s, const ac *c, wording *t)
{
    text_lang l = t->lang;
    const char *rw = c->pub.runway;
    sbx_status st = c->pub.st;
    if (c->pub.tod_due) { /* why it waits */
        if (c->pub.tod_nm >= 0.5)
            put(t, TL(l, sweatbox_status_top_of_descent), (int)floor(c->pub.tod_nm + 0.5));
        else
            put_text(t, TL(l, sweatbox_status_past_top_of_descent));
        return;
    }
    if (c->nav == NAV_FMS && c->plan != NULL && !c->pub.on_ground) {
        along_plan(s, t, c);
        maneuver(t, c);
        return;
    }
    switch (st) {
    case SBX_ST_HOLD_SHORT:
        put(t, TL(l, sweatbox_status_holding_short), c->pub.hold_short);
        for_later(t, c);
        return;
    case SBX_ST_FOLLOW: {
        const ac *o = sim_get(s, c->behind);
        if (o != NULL && c->giving)
            put(t, TL(l, sweatbox_status_waiting_for), o->pub.callsign);
        else if (o != NULL)
            put(t, TL(l, sweatbox_status_waiting_behind), o->pub.callsign);
        else
            put_text(t, TL(l, sweatbox_status_waiting_behind_traffic));
        for_later(t, c);
        return;
    }
    case SBX_ST_PARKED:
        if (c->pub.on[0] != '\0')
            put(t, TL(l, sweatbox_status_parked_at), c->pub.on);
        else
            put_text(t, TL(l, sweatbox_status_parked));
        return;
    case SBX_ST_TAXI:
        put_text(t, ground_pushing(c) ? TL(l, sweatbox_status_pushing_back)
                    : c->way != NULL && c->way->req.kind == W_PUSH ? TL(l, sweatbox_status_pulling) : TL(l, sweatbox_status_taxiing));
        break;
    case SBX_ST_POSITION:
        put(t, c->way != NULL || c->pub.gs_kt > 0.1 ? TL(l, sweatbox_status_lining_up) : TL(l, sweatbox_status_in_position), rw);
        break;
    case SBX_ST_TAKEOFF:
        put(t, c->abort ? TL(l, sweatbox_status_takeoff_rejected) : TL(l, sweatbox_status_takeoff), rw);
        return;
    case SBX_ST_DEPARTING:
        put(t, TL(l, sweatbox_status_departing), degrees(s, c->dep_hdg >= 0.0 ? c->dep_hdg : c->want));
        return;
    case SBX_ST_FLYING:
        if (c->nav == NAV_PATH)
            entering(t, c);
        else if (c->nav == NAV_DIRECT)
            put_text(t, TL(l, sweatbox_status_direct));
        else
            put(t, TL(l, sweatbox_status_heading), degrees(s, c->want));
        joining(s, t, c);
        maneuver(t, c);
        off_plan(s, t, c, sizeof c->pub.status);
        return;
    case SBX_ST_UPWIND:
    case SBX_ST_CROSSWIND:
    case SBX_ST_DOWNWIND:
    case SBX_ST_BASE:
        on_leg(t, c);
        if (c->going_around)
            add_text(t, TL(l, sweatbox_remark_going_around));
        maneuver(t, c);
        return;
    case SBX_ST_FINAL:
        if (c->nav == NAV_SPOT) {
            if (c->spot >= 0)
                put(t, TL(l, sweatbox_status_landing_at), s->f->apt.s[c->spot].name);
            else
                put_text(t, TL(l, sweatbox_status_landing));
            return;
        }
        put(t, TL(l, sweatbox_status_final), rw);
        maneuver(t, c);
        return;
    case SBX_ST_LANDING: put(t, TL(l, sweatbox_status_landing_on), rw); return;
    case SBX_ST_STOPPED:
        put(t, TL(l, sweatbox_status_stopped), rw);
        if (c->waiting_go && c->lahso < 0)
            add_text(t, TL(l, sweatbox_remark_waiting_for_go));
        return;
    case SBX_ST_CLEARING: put(t, TL(l, sweatbox_status_leaving), rw); break;
    case SBX_ST_HOLD:
    case SBX_ST_CLEAR:
        put_text(t, st == SBX_ST_CLEAR                 ? TL(l, sweatbox_status_clear)
                    : c->way == NULL && !c->stop ? TL(l, sweatbox_status_ready_to_taxi) /* its way is over */
                                                  : TL(l, sweatbox_status_holding));
        for_later(t, c);
        return;
    default: return;
    }
    if (c->stop && c->way != NULL)
        add_text(t, TL(l, sweatbox_remark_stopping));
    if (c->pub.cleared_takeoff)
        add_text(t, c->pub.traffic < 0   ? TL(l, sweatbox_remark_cleared_left)
                    : c->pub.traffic > 0 ? TL(l, sweatbox_remark_cleared_right)
                                         : TL(l, sweatbox_remark_cleared));
    else if (c->line_up && st != SBX_ST_POSITION)
        add_text(t, TL(l, sweatbox_remark_line_up));
}

static int off_route(const sbx_sim *s, const ac *c, char fix[12])
{
    fix[0] = '\0';
    return !c->pub.on_ground && c->plan != NULL && c->nav != NAV_FMS && !c->fms.join &&
           /* on its way to land here: that is its plan too */
           (c->nav == NAV_HEADING || c->nav == NAV_DIRECT || !sbxt_ieq(slice_cstr(c->plan->arr), sim_field_of(s, c->slot)->apt.icao)) &&
           fms_would_join(s, c, fix);
}

int sbx_sim_off_route(const sbx_sim *s, uint32_t id, char fix[12])
{
    size_t i;
    for (i = 0; i < s->st.n; i++)
        if (s->st.a[i].pub.id == id)
            return off_route(s, &s->st.a[i], fix);
    fix[0] = '\0';
    return 0;
}

/* It has a flight plan, but flies something else that it was told: where it would go back onto it. Whole, or not at all. */
static void off_plan(const sbx_sim *s, wording *t, const ac *c, size_t cap)
{
    char fix[12];
    wording w;
    if (!off_route(s, c, fix))
        return;
    w = *t;
    add(&w, TL(t->lang, sweatbox_remark_own_navigation), fix);
    if (strlen(w.s) < cap)
        *t = w;
}

/* The next altitude of its plan that it has to keep to. */
static void next_limit(wording *t, const ac *c)
{
    text_lang l = t->lang;
    const fplan *p = c->plan;
    size_t i;
    char z[16];
    if (c->nav != NAV_FMS || p == NULL || c->fms.vnav == VNAV_OFF)
        return;
    for (i = c->fms.leg > 0 ? (size_t)c->fms.leg : 0; i < p->n; i++) {
        const fleg *g = &p->v[i];
        if (g->sec == FSEC_MISSED && !c->fms.around)
            return;
        if (g->d.alt == SBX_ALT_NONE || !fleg_ends_at_fix(g) || (c->fms.vnav == VNAV_CROSS && !g->told_alt))
            continue;
        if (g->fix.kind == SBX_NV_RUNWAY)
            return;
        fleg_name(g, z, sizeof z);
        switch (g->d.alt) {
        case SBX_ALT_ABOVE: add(t, TL(l, sweatbox_remark_limit_above), z, (int)g->d.alt1); break;
        case SBX_ALT_BELOW: add(t, TL(l, sweatbox_remark_limit_below), z, (int)g->d.alt1); break;
        case SBX_ALT_BETWEEN: add(t, TL(l, sweatbox_remark_limit_between), z, (int)g->d.alt2, (int)g->d.alt1); break;
        default: add(t, TL(l, sweatbox_remark_limit_at), z, (int)g->d.alt1); break;
        }
        return;
    }
}

/* A hold that it was told and that is still ahead: nothing else says that it was heard. */
static void coming_hold(wording *t, const ac *c)
{
    const fplan *p = c->plan;
    size_t i;
    char z[16];
    if (c->nav != NAV_FMS || p == NULL)
        return;
    for (i = c->fms.leg >= 0 ? (size_t)c->fms.leg + (fms_at_hold(c) != 0) : 0; i < p->n; i++) {
        const fleg *g = &p->v[i];
        if (g->sec == FSEC_MISSED && !c->fms.around)
            return;
        if (!fleg_is_hold(g) || !(g->put & FPUT_HERE))
            continue;
        fleg_name(g, z, sizeof z);
        add(t, TL(t->lang, sweatbox_remark_then_hold), z);
        return;
    }
}

/* What was said about speed, more than a number of knots. */
static void told_speed(wording *t, const ac *c)
{
    text_lang l = t->lang;
    if (c->law.kt > 0.0 && c->hold_kt > c->law.kt + 1.0 && c->fms.spd_kind != FSPD_MOST)
        add(t, TL(l, sweatbox_remark_law), (int)floor(c->law.kt + 0.5));
    if (c->fms.mach > 0.0)
        add(t, TL(l, sweatbox_remark_mach), c->fms.mach);
    else if (c->fms.spd_kind == FSPD_SLOWEST)
        add_text(t, TL(l, sweatbox_remark_slowest));
    else if (c->fms.spd_kind == FSPD_FASTEST)
        add_text(t, TL(l, sweatbox_remark_fastest));
    else if (c->fms.spd_kind == FSPD_FINAL)
        add_text(t, TL(l, sweatbox_remark_final_speed));
    else if (c->hold_kt > 0.0 && c->fms.spd_kind == FSPD_LEAST)
        add_text(t, TL(l, sweatbox_remark_or_faster));
    else if (c->hold_kt > 0.0 && c->fms.spd_kind == FSPD_MOST)
        add_text(t, TL(l, sweatbox_remark_or_slower));
}

/* The altitude it flies, and the speed when it was given one. */
static void altitude(wording *t, const ac *c)
{
    text_lang l = t->lang;
    double alt = c->nav == NAV_FMS && c->fms.vnav != VNAV_OFF ? c->fms.goal : c->hold_alt;
    int level = fabs(alt - c->pub.alt_ft) < 50.0, up = alt > c->pub.alt_ft;
    int ft = (int)floor(alt + 0.5), kt = (int)floor(c->hold_kt + 0.5);
    if (c->hold_kt > 0.0)
        put(t, level ? TL(l, sweatbox_todo_maintain_at) : up ? TL(l, sweatbox_todo_climb_at) : TL(l, sweatbox_todo_descend_at), ft, kt);
    else
        put(t, level ? TL(l, sweatbox_todo_maintain) : up ? TL(l, sweatbox_todo_climb) : TL(l, sweatbox_todo_descend), ft);
}

/* How it lands, and where it leaves the runway. */
static void after_landing(const sbx_sim *s, wording *t, const ac *c)
{
    text_lang l = t->lang;
    landing_word(t, c);
    if (c->lahso >= 0)
        add(t, TL(l, sweatbox_remark_hold_short), use_name(s, c->slot, c->lahso));
    if (c->exit_to >= 0)
        add(t, TL(l, sweatbox_remark_exit_at), s->f->apt.s[c->exit_to].name);
    else if (c->exit_side != 0)
        add_text(t, c->exit_side == SBX_TURNOFF_LEFT ? TL(l, sweatbox_remark_exit_left) : TL(l, sweatbox_remark_exit_right));
}

static void todo_line(const sbx_sim *s, const ac *c, wording *t)
{
    text_lang l = t->lang;
    if (c->pub.on_ground) {
        if (c->way != NULL && c->way->todo[0] != '\0' && !(c->way->req.kind == W_PUSH && c->pend[0] != '\0'))
            way_todo(&s->f->g, use_ends(s, c->slot), c->way, c->pub.way_held, l, t->s, sizeof c->pub.todo);
        else if (c->pub.st == SBX_ST_LANDING || c->pub.st == SBX_ST_STOPPED)
            after_landing(s, t, c);
        else if (c->pend[0] != '\0')
            put(t, TL(l, sweatbox_todo_then_taxi), c->pend);
        if (c->pend[0] != '\0' && (c->way != NULL ? c->way->req.kind == W_EXIT : c->pub.st == SBX_ST_LANDING || c->pub.st == SBX_ST_STOPPED))
            add(t, TL(l, sweatbox_remark_then_taxi), c->pend);
        if (c->gives_to != 0 && t->s[0] != '\0') {
            const sbx_ac *o = sbx_sim_get(s, c->gives_to);
            if (o != NULL)
                add(t, c->follows ? TL(l, sweatbox_remark_follows) : TL(l, sweatbox_remark_gives_way), o->callsign);
        }
        if ((c->pub.cleared_takeoff || c->pub.st == SBX_ST_TAKEOFF) && c->dep_hdg >= 0.0) {
            if (t->s[0] != '\0')
                add(t, TL(l, sweatbox_remark_then_heading), degrees(s, c->dep_hdg));
            else
                put(t, TL(l, sweatbox_todo_heading), degrees(s, c->dep_hdg));
        } else if ((c->pub.cleared_takeoff || c->pub.st == SBX_ST_TAKEOFF) && c->pub.traffic == 0 && c->plan != NULL && c->plan->sid[0] != '\0') {
            if (t->s[0] != '\0')
                add(t, TL(l, sweatbox_remark_then_departure), c->plan->sid);
            else
                put(t, TL(l, sweatbox_todo_departure), c->plan->sid);
        }
        return;
    }
    if (c->nav == NAV_LEG || c->nav == NAV_PATH) {
        after_landing(s, t, c);
        if (c->ps_nm > 0.0) /* 1.25 is 1.2: cut, not rounded */
            add(t, TL(l, sweatbox_remark_pattern), floor(c->ps_nm) + floor((c->ps_nm - floor(c->ps_nm)) * 10.0 + 0.01) / 10.0);
        if (c->pend[0] != '\0')
            add(t, TL(l, sweatbox_remark_then_taxi), c->pend);
        off_plan(s, t, c, sizeof c->pub.todo);
        return;
    }
    if (c->nav == NAV_SPOT)
        return;
    altitude(t, c);
    told_speed(t, c);
    coming_hold(t, c);
    next_limit(t, c);
    if (c->nav == NAV_FMS && fabs(c->fms.offset_ft) > 100.0)
        add(t, c->fms.offset_ft < 0.0 ? TL(l, sweatbox_remark_offset_left) : TL(l, sweatbox_remark_offset_right), fabs(c->fms.offset_ft) / NM_FT);
}

/* What a controller has said about the landing, behind all that it does: whole, or not at all. */
static void told_landing(sbx_sim *s, const ac *c, wording *t)
{
    text_lang l = t->lang;
    wording w = *t;
    char z[24];
    if (c->pub.on_ground)
        return;
    if (c->fms.circle > 0 && (c->nav == NAV_FMS || c->fms.join) && c->pub.runway[0] != '\0')
        add(&w, TL(l, sweatbox_remark_lands_on), c->pub.runway);
    if (c->pub.cleared_land)
        add_text(&w, TL(l, sweatbox_remark_cleared_land));
    else if (obey_wants_landing(s, c))
        add_text(&w, TL(l, sweatbox_remark_not_cleared_land));
    else if (c->expects[0] == 'V' && c->expects[1] >= '0' && c->expects[1] <= '9')
        add(&w, TL(l, sweatbox_remark_expects_visual), c->expects + 1);
    else if (c->expects[0] != '\0') {
        fapp_words(s, fapp_airport(s, c, c->expects), c->expects, z, sizeof z);
        add(&w, TL(l, sweatbox_remark_expects), z);
    }
    if (strlen(w.s) < sizeof c->pub.status)
        *t = w;
}

/* It lands behind another one: whole, or not at all. */
static void told_behind(sbx_sim *s, const ac *c, wording *t)
{
    wording w = *t;
    const ac *o = follow_whom(s, c);
    if (o == NULL)
        return;
    add(&w, TL(t->lang, sweatbox_remark_lands_behind), o->pub.callsign);
    if (strlen(w.s) < sizeof c->pub.status)
        *t = w;
}

static void write_status(sbx_sim *s, ac *c)
{
    wording t;
    t.lang = s->cfg.lang;
    t.s[0] = '\0';
    status_line(s, c, &t);
    told_behind(s, c, &t);
    told_landing(s, c, &t);
    sbxt_fit(c->pub.status, sizeof c->pub.status, t.s);
}

static void write_todo(sbx_sim *s, ac *c)
{
    wording t;
    t.lang = s->cfg.lang;
    t.s[0] = '\0';
    todo_line(s, c, &t);
    sbxt_fit(c->pub.todo, sizeof c->pub.todo, t.s);
}

/* Gear, flaps, lights: what a pilot would have set by now. */
static void write_config(sbx_sim *s, ac *c)
{
    double agl = c->pub.alt_ft - sim_field(s);
    sbx_status st = c->pub.st;
    int on_rwy = st == SBX_ST_POSITION || st == SBX_ST_TAKEOFF || st == SBX_ST_LANDING || st == SBX_ST_STOPPED;
    int fixed = c->t->engine == 'H' || (c->t->engine == 'P' && c->t->weight == 'S' && c->t->cruise_kt < 135.0);
    int low = st == SBX_ST_FINAL || st == SBX_ST_BASE;
    c->pub.engines_on = !(st == SBX_ST_PARKED);
    c->pub.lights_landing = on_rwy || (!c->pub.on_ground && agl < 10000.0 && (low || st == SBX_ST_DOWNWIND || st == SBX_ST_UPWIND || st == SBX_ST_DEPARTING || agl < 3000.0));
    c->pub.lights_strobe = on_rwy || !c->pub.on_ground;
    c->pub.gear_down = fixed || c->pub.on_ground || agl < 60.0 || (low && agl < 2200.0) ||
                       (st == SBX_ST_DOWNWIND && agl < 2200.0 && c->pub.vs_fpm < -100.0) || c->nav == NAV_SPOT;
    if (c->t->engine == 'H')
        c->pub.flaps = 0;
    else if (st == SBX_ST_FINAL && air_ias(c) < c->t->base_kt + 8.0)
        c->pub.flaps = agl < 1500.0 || c->t->weight == 'S' ? 100 : 60;
    else if (st == SBX_ST_BASE)
        c->pub.flaps = 50;
    else if (st == SBX_ST_DOWNWIND)
        c->pub.flaps = 20;
    else if (st == SBX_ST_LANDING || st == SBX_ST_STOPPED)
        c->pub.flaps = c->pub.landing == SBX_LAND_FULL_STOP ? 100 : 20;
    else if (st == SBX_ST_POSITION || st == SBX_ST_TAKEOFF || st == SBX_ST_HOLD_SHORT || (!c->pub.on_ground && agl < 1000.0))
        c->pub.flaps = 20;
    else if (st == SBX_ST_TAXI && c->way != NULL && c->way->dep_surf >= 0)
        c->pub.flaps = 20;
    else
        c->pub.flaps = 0;
}

void ac_refresh(sbx_sim *s, ac *c)
{
    int h = at_hold(c);
    if (c->pub.on_ground) {
        c->pub.pos = sbx_from_xy(&s->f->g.pl, c->p);
        c->pub.alt_ft = sim_field(s);
        c->pub.vs_fpm = 0.0;
    }
    air_know_ias(c);
    c->pub.ias_kt = c->pub.on_ground ? c->pub.gs_kt : air_ias(c);
    c->pub.track_dps = !c->pub.on_ground && air_blows(c) ? 2.0 * sbx_angle(c->pub.track, air_way(c)) / DT : c->pub.turn_dps;
    copy_str(c->pub.at, sizeof c->pub.at, sim_have(s) ? s->f->apt.icao : "");
    copy_str(c->pub.runway, sizeof c->pub.runway, c->rw_surf >= 0 ? rw_name(&s->f->g, c->rw_surf, c->rw_end) : "");
    if (!c->pub.on_ground && obey_lands_at(s, c)[0] != '\0') /* the one that it took off from is behind it */
        copy_str(c->pub.runway, sizeof c->pub.runway, obey_lands_at(s, c));
    pattern_said(s, c);
    c->pub.hold_short[0] = '\0';
    if (c->pub.st == SBX_ST_HOLD_SHORT && h >= 0 && !(c->way->hold[h].flags & H_CLEAR))
        copy_str(c->pub.hold_short, sizeof c->pub.hold_short, use_hold_of(s, c, &c->way->hold[h]));
    else if (c->pub.st == SBX_ST_STOPPED && c->lahso >= 0)
        copy_str(c->pub.hold_short, sizeof c->pub.hold_short, use_name(s, c->slot, c->lahso));
    if (c->pub.on_ground && c->at_park >= 0)
        copy_str(c->pub.on, sizeof c->pub.on, s->f->apt.s[c->at_park].name);
    else if (c->pub.on_ground && c->surf >= 0) {
        const sbx_surface *q = &s->f->apt.s[c->surf];
        copy_str(c->pub.on, sizeof c->pub.on, q->name);
        if (q->kind == SBX_RUNWAY && c->rw_surf == c->surf) /* in the direction it uses it */
            copy_str(c->pub.on, sizeof c->pub.on, c->pub.runway);
        else if (q->kind == SBX_RUNWAY && q->name2[0] != '\0') {
            char one[8], other[8];
            copy_str(one, sizeof one, q->name);
            copy_str(other, sizeof other, q->name2);
            snprintf(c->pub.on, sizeof c->pub.on, "%s/%s", one, other);
        }
    } else
        c->pub.on[0] = '\0';
    h = !c->pub.on_ground || c->pub.st == SBX_ST_LANDING || c->pub.st == SBX_ST_STOPPED || c->pub.st == SBX_ST_CLEARING;
    copy_str(c->pub.exit, sizeof c->pub.exit, h && c->exit_to >= 0 ? s->f->apt.s[c->exit_to].name : "");
    c->pub.exit_side = !h || c->exit_side == 0 ? 0 : c->exit_side == SBX_TURNOFF_LEFT ? -1 : 1;
    ground_ahead(s, c);
    c->pub.way = c->way != NULL ? c->way->no : 0;
    c->pub.then = c->then != NULL ? c->then->no : 0;
    c->pub.way_ft = c->way != NULL ? c->s : 0.0;
    c->pub.way_held = 0;
    for (h = 0; c->way != NULL && h < (int)c->way->nhold; h++) {
        unsigned fl = c->way->hold[h].flags;
        if ((c->held & (1u << h)) && !((fl & H_DEPARTURE) && (c->line_up || c->pub.cleared_takeoff)) && !((fl & H_CLEAR) && c->no_stop))
            c->pub.way_held |= 1u << h;
    }
    c->pub.want_hdg = !c->pub.on_ground && c->nav == NAV_HEADING ? to_mag(s, c->want) : c->dep_hdg >= 0.0 ? to_mag(s, c->dep_hdg) : -1.0;
    c->pub.want_alt = c->pub.on_ground ? -1.0 : c->hold_alt;
    c->pub.want_kt = c->pub.on_ground && c->taxi_kt > 0 ? c->taxi_kt : c->hold_kt > 0.0 ? c->hold_kt : -1.0;
    fms_publish(c);
    c->pub.sid_top = fmax(fms_climbs_to(s, c, &c->pub.sid_top_by), 0.0);
    fms_top_of_descent(s, c);
    c->pub.todo_told = !c->pub.on_ground && c->nav != NAV_LEG && c->nav != NAV_PATH && c->nav != NAV_SPOT;
    c->pub.cleared_land = obey_cleared_to_land(s, c);
    if (!c->pub.cleared_land)
        c->land_rw = 0; /* it has gone around, or was told something else */
    clr_refresh(s, c);
    write_config(s, c);
    write_status(s, c);
    write_todo(s, c);
}

/* ---- the step ---------------------------------------------------------------------------------- */

static void later_out(void *ctx, const char *line)
{
    copy_str(ctx, SAY_MAX, line);
}

/* Carries out the command that waits at i. */
static void run_line(sbx_sim *s, size_t i)
{
    later l = s->st.l[i];
    char text[SAY_MAX] = "";
    unsigned here = s->here;
    int paused = s->st.paused, rc;
    l.line->by.refs++;
    later_remove(&s->st, i);
    if (l.on.report) {
        const ac *c = sim_get(s, l.id);
        if (c != NULL) {
            sim_about(s, c);
            nav_says(s, c, &l.on);
            sim_rest(s);
        }
        line_drop(l.line);
        return;
    }
    s->queued = 1;
    s->about = l.line->text;
    if (l.id == 0)
        s->here = l.slot;
    rc = sbx_sim_command(s, l.id, l.line->text, later_out, text);
    s->here = here;
    s->queued = 0;
    if (l.first)
        s->st.paused = paused; /* a scenario begins when the operator says so */
    if (text[0] != '\0' && (rc != 0 || !l.first))
        sim_say(s, SBX_SAY_NOTICE, sim_get(s, l.id), TL(s->cfg.lang, sweatbox_notice_later), l.line->text, text);
    line_drop(l.line);
    s->about = NULL;
}

int sim_first_lines(sbx_sim *s, uint32_t id)
{
    long sum = 0;
    size_t i = 0;
    while (i < s->st.nl) {
        if (!s->st.l[i].first || s->st.l[i].id != id || s->st.l[i].at_ms > s->st.ms) {
            i++;
            continue;
        }
        if (sum > FIRST_WORK)
            return -1;
        run_line(s, i);
        sum += WAY_WORK_MAX - s->work + WAY_WORK_MAX - s->ahead + (NAV_WORK_MAX - s->looks) / 3;
        i = 0;
    }
    return sum > FIRST_WORK ? -1 : 0; /* the command itself takes time too */
}

/* The next thing that is due: aircraft whose time has come, then commands, in
 * the order they were given. 0 if there is none. */
static int do_next(sbx_sim *s)
{
    size_t i;
    int came = gen_next(s);
    s->about = NULL;
    if (came) {
        sim_waits(s);
        return 1;
    }
    for (i = 0; i < s->st.nl; i++)
        if (s->st.l[i].at_ms <= s->st.ms) {
            run_line(s, i);
            return 1;
        }
    return 0;
}

void sbx_sim_set_lang(sbx_sim *s, text_lang lang) { s->cfg.lang = lang; }

void sbx_sim_set_utc(sbx_sim *s, int seconds) { s->utc_s = seconds >= 0 && seconds < 86400 ? seconds : -1; }

const char *sbx_sim_alike(const sbx_sim *s, const char *text)
{
    size_t n = s->about != NULL ? strlen(s->about) : 0;
    const char *rest = text + n;
    if (n == 0 || strncmp(text, s->about, n) != 0)
        return text;
    rest += strspn(rest, " ");
    if (*rest != ':')
        return text;
    rest += 1u + strspn(rest + 1, " ");
    return *rest != '\0' ? rest : text;
}

size_t sbx_sim_due(const sbx_sim *s)
{
    size_t i, n = 0;
    for (i = 0; i < s->st.nw; i++)
        n += s->st.w[i].at_ms <= s->st.ms;
    for (i = 0; i < s->st.nl; i++)
        n += s->st.l[i].at_ms <= s->st.ms;
    return n;
}

/* From its own airport it is that already. */
static int far_from_all(const sbx_sim *s, const ac *c)
{
    unsigned i;
    for (i = 0; i < SBX_SIM_FIELDS; i++)
        if (s->slot[i].f != NULL && i != c->slot) {
            xy p = sbx_to_xy(&s->slot[i].f->g.pl, c->pub.pos);
            if (fabs(p.x) <= FAR_FT && fabs(p.y) <= FAR_FT)
                return 0;
        }
    return 1;
}

static void move(sbx_sim *s)
{
    state *st = &s->st;
    size_t i;
    s->work = STEP_WORK;
    s->ahead = WAY_WORK_MAX;
    s->looks = NAV_WORK_MAX;
    sim_look(s);
    use_look(s);
    for (i = 0; i < st->n; i++)
        sim_belongs(s, &st->a[i]);
    if (sim_have(s))
        ground_spacing(s);
    for (i = 0; i < st->n; i++)
        if (st->a[i].after != 0 && !st->a[i].dead) {
            sim_about(s, &st->a[i]);
            follow_step(s, &st->a[i]);
        }
    for (i = 0; i < st->n; i++) {
        ac *c = &st->a[i];
        int ground = c->pub.on_ground, surf = c->rw_surf, end = c->rw_end;
        if (c->dead)
            continue;
        sim_about(s, c);
        if (ground)
            ground_step(s, c);
        else
            fly_step(s, c);
        if (ground)
            c->pub.pos = sbx_from_xy(&s->f->g.pl, c->p);
        if (c->ident_s > 0.0) {
            c->ident_s -= DT;
            if (c->ident_s <= 0.0 && c->pub.xpdr == SBX_XPDR_IDENT)
                c->pub.xpdr = SBX_XPDR_NORMAL;
        }
        if (!c->dead && !c->pub.on_ground && (fabs(c->p.x) > FAR_FT || fabs(c->p.y) > FAR_FT) && far_from_all(s, c)) {
            c->dead = 1;
            sim_say(s, SBX_SAY_NOTICE, c, "%s", TL(s->cfg.lang, sweatbox_notice_deleted_far));
        }
        if (!c->dead && ground_forgets_taxi(c, surf, end))
            sim_say(s, SBX_SAY_NOTICE, c, "%s", TL(s->cfg.lang, sweatbox_answer_taxi_forgotten));
        if (!c->dead)
            ac_refresh(s, c);
    }
    sim_remove_dead(s);
    sim_waits(s);
    nav_watch(s);
    sim_rest(s);
}

int sim_advance(sbx_sim *s, sbx_more_fn more, void *ctx, int paused_too)
{
    state *st = &s->st;
    for (;;) {
        while (do_next(s)) {
            sim_rest(s);
            if (more != NULL && !more(ctx))
                return 0;
        }
        if (st->open)
            break;
        if (st->paused && !paused_too)
            return 1;
        if (st->ms >= MS_MAX) {
            st->paused = 1;
            sim_say(s, SBX_SAY_NOTICE, NULL, "%s", TL(s->cfg.lang, sweatbox_refused_too_old));
            return 1;
        }
        if (st->ms % SNAP_MS == 0 || s->nsnap == 0 || s->told) /* the beginning too, whenever that was */
            snap_push(s);
        st->ms += SBX_STEP_MS;
        st->open = 1; /* it will end, whatever `p` says in between */
    }
    st->open = 0;
    move(s);
    return 1;
}

int sbx_sim_step_some(sbx_sim *s, sbx_more_fn more, void *ctx)
{
    return sim_advance(s, more, ctx, 0);
}

void sbx_sim_step(sbx_sim *s)
{
    sim_advance(s, NULL, NULL, 0);
}

/* ---- back in time -------------------------------------------------------------------------------- */

static int plan_same(const sbx_ac *a, const sbx_ac *b)
{
    return strcmp(a->type, b->type) == 0 && a->rules == b->rules && strcmp(a->dep, b->dep) == 0 && strcmp(a->arr, b->arr) == 0 &&
           a->cruise_ft == b->cruise_ft && strcmp(a->route, b->route) == 0 && strcmp(a->remarks, b->remarks) == 0;
}

/* The state to go back to for that time: the nearest one that has all that was told until then, and nothing that was told later. -1: there
 * is none before now. */
static int snap_for(sbx_sim *s, uint32_t to)
{
    size_t i;
    int best = -1;
    for (i = 0; i < s->nsnap; i++) {
        const snap *p = snap_at(s, i);
        if (p->st.ms >= s->st.ms)
            break;
        if (p->st.ms > to) {
            if (best < 0 || (!p->told && p->st.ms - to < to - snap_at(s, (size_t)best)->st.ms))
                best = (int)i;
            break;
        }
        best = (int)i;
    }
    return best;
}

int sbx_sim_rewind(sbx_sim *s, int seconds)
{
    size_t i, best;
    int at;
    uint32_t to, now = s->st.ms;
    state old, st;
    unsigned worked;
    if (seconds < 0)
        seconds = 0;
    to = (uint32_t)seconds < now / 1000u ? now - (uint32_t)seconds * 1000u : 0;
    at = snap_for(s, to);
    if (at < 0 || snap_open(snap_at(s, (size_t)at), &st) != 0)
        return -1;
    best = (size_t)at;
    s->told = 0;
    worked = snap_at(s, best)->worked;
    while (s->nsnap > best + 1u) {
        s->nsnap--;
        snap_free(s, snap_at(s, s->nsnap));
    }
    old = s->st;
    s->st = st;
    s->st.paused = 1;
    s->names++;
    sim_find_airports(s);
    for (i = 0; i < s->st.n; i++) {
        ac *c = &s->st.a[i];
        const ac *was = NULL, *holder = NULL;
        size_t k;
        for (k = 0; k < old.n; k++) {
            if (old.a[k].pub.id == c->pub.id)
                was = &old.a[k];
            if (same_name(old.a[k].pub.callsign, c->pub.callsign))
                holder = &old.a[k];
        }
        if (was != NULL) {
            c->pub.jumps = was->pub.jumps + 1u;
            c->pub.plan_rev = was->pub.plan_rev + (plan_same(&c->pub, &was->pub) ? 0u : 1u);
        } else
            c->pub.jumps++;
        if (holder == NULL && s->cfg.callsign_free != NULL && !s->cfg.callsign_free(s->cfg.ud, c->pub.callsign)) {
            c->dead = 1;
            sim_say(s, SBX_SAY_NOTICE, c, TL(s->cfg.lang, sweatbox_notice_not_back), c->pub.callsign);
        }
    }
    sim_remove_dead(s);
    sim_work_since(s, worked);
    sim_waits(s);
    sim_rest(s);
    state_clear(&old);
    return (int)((now - s->st.ms + 500u) / 1000u);
}
