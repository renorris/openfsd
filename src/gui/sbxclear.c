/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* See sbxclear.h. */
#include "gui/sbxclear.h"

#include <stdio.h>
#include <string.h>

#include "gui/model.h"
#include "gui/sbxact.h"
#include "gui/sbxfiled.h"
#include "gui/sbxnav.h"
#include "sweatbox/sim.h"
#include "text/gui.h"
#include "text/sweatbox.h"

static int digit(char c) { return c >= '0' && c <= '9'; }
static char big(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c; }

static void copy(char *out, size_t cap, const char *z)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, z);
}

/* Blanks at both ends do not count. */
static size_t trim(const char **z)
{
    size_t n;
    while (**z == ' ')
        (*z)++;
    n = strlen(*z);
    while (n > 0 && (*z)[n - 1u] == ' ')
        n--;
    return n;
}

static int empty(const char *z) { return trim(&z) == 0; }

char *scl_text(scl_form *f, int field, size_t *cap)
{
#define IS(m) (*cap = sizeof f->m, f->m)
    switch (field) {
    case SCL_TO: return IS(to);
    case SCL_UNTIL: return IS(until);
    case SCL_RUNWAY: return IS(runway);
    case SCL_DEPARTURE: return IS(departure[f->by == SCL_NOT_SAID ? SCL_SID : f->by]);
    case SCL_ROUTE: return IS(route);
    case SCL_ALTITUDE: return IS(altitude);
    case SCL_SQUAWK: return IS(squawk);
    case SCL_EXPECT: return IS(expect);
    case SCL_MINUTES: return IS(minutes);
    case SCL_FREQUENCY: return IS(frequency);
    case SCL_NO_ALTS: return IS(no_alts);
    default: return IS(no_speeds);
    }
#undef IS
}

/* ---- the aircraft ------------------------------------------------------------------------------ */

int scl_may(const v2_sbx_aircraft *a)
{
    if (a->clearance == V2_SBX_CLR_OLD || a->rules == 'V')
        return 0;
    return a->clearance != V2_SBX_CLR_NONE || !a->on_ground;
}

int scl_used(const v2_sbx_aircraft *a, size_t n)
{
    size_t i;
    for (i = 0; i < n && a[i].clearance != V2_SBX_CLR_GIVEN; i++) {}
    return i < n;
}

const char *scl_airport(const scl_seen *s)
{
    return s->f != NULL && s->f->dep[0] != '\0' ? s->f->dep : s->a->dep[0] != '\0' ? s->a->dep : s->here;
}

static void altitude_of(const scl_seen *s, int ft, char out[12])
{
    sbx_clr_alt a;
    memset(&a, 0, sizeof a);
    a.ft = ft;
    a.as = s->trans_ft > 0 && ft > s->trans_ft ? SBX_CLR_LEVEL : SBX_CLR_FEET;
    sbx_clr_alt_word(&a, out);
}

static void names(char fix[SBX_CLR_FIXES][SBX_CLR_NAME], char *out, size_t cap)
{
    gm_str z;
    size_t i;
    gm_str_init(&z, out, cap);
    if (fix[0][0] == '\0')
        gm_str_puts(&z, "ALL");
    for (i = 0; i < SBX_CLR_FIXES && fix[i][0] != '\0'; i++) {
        gm_str_puts(&z, i > 0 ? " " : "");
        gm_str_puts(&z, fix[i]);
    }
}

static void number(char *out, size_t cap, int v, int width)
{
    gm_str z;
    gm_str_init(&z, out, cap);
    gm_str_zpad(&z, (uint64_t)(v > 0 ? v : 0), width);
}

/* Is it cleared already? Then `out` is that, else one without parts. */
static int before(const v2_sbx_aircraft *a, sbx_clearance *out)
{
    if (sbx_clr_read(a->clr, out, NULL) == 0 && out->has != 0)
        return 1;
    (void)sbx_clr_read("", out, NULL);
    return 0;
}

void scl_of(const scl_seen *s, scl_form *o)
{
    const v2_sbx_aircraft *a = s->a;
    sbx_clearance c;
    gm_str z;
    int code = (int)a->atc_squawk, first;
    memset(o, 0, sizeof *o);
    o->by = o->up = SCL_NOT_SAID;
    first = !before(a, &c) && a->on_ground; /* what a controller has entered is no news about a clearance that was given, but see scl_differs */
    copy(o->to, sizeof o->to, c.limit);
    if (c.efc >= 0)
        number(o->until, sizeof o->until, c.efc, 4);
    copy(o->runway, sizeof o->runway, c.runway);
    gm_str_init(&z, o->departure[SCL_SID], sizeof o->departure[SCL_SID]);
    if (c.by == SBX_CLR_BY_SID) {
        o->by = SCL_SID;
        gm_str_puts(&z, c.sid);
    } else if (a->on_ground && s->f != NULL && s->f->sid[0] != '\0') {
        o->by = SCL_SID;
        gm_str_puts(&z, s->f->sid);
        gm_str_puts(&z, s->f->sid_trans[0] != '\0' ? "." : "");
        gm_str_puts(&z, s->f->sid_trans);
    }
    if (c.by == SBX_CLR_BY_VECTORS || c.by == SBX_CLR_BY_RUNWAY_HEADING || c.by == SBX_CLR_BY_HEADING) {
        o->by = SCL_VECTORS;
        gm_str_init(&z, o->departure[SCL_VECTORS], sizeof o->departure[SCL_VECTORS]);
        if (c.by == SBX_CLR_BY_RUNWAY_HEADING)
            gm_str_puts(&z, "RWY");
        else if (c.by == SBX_CLR_BY_HEADING) {
            gm_str_zpad(&z, (uint64_t)c.heading, 3);
            gm_str_puts(&z, c.turn < 0 ? "L" : c.turn > 0 ? "R" : "");
        }
    } else if (c.by == SBX_CLR_BY_DIRECT || c.by == SBX_CLR_BY_ITSELF) {
        o->by = SCL_DIRECT;
        copy(o->departure[SCL_DIRECT], sizeof o->departure[SCL_DIRECT], c.direct);
    }
    copy(o->route, sizeof o->route, c.route);
    if (c.has & SBX_CLR_ALTITUDE) {
        o->up = c.up == SBX_CLR_VIA ? SCL_VIA : c.up == SBX_CLR_MAINTAIN ? SCL_MAINTAIN : SCL_UNRESTRICTED;
        if (c.alt.ft > 0)
            sbx_clr_alt_word(&c.alt, o->altitude);
    } else if (first && a->atc_temp_ft > 0 && !(scl_by(o) == SCL_SID && a->atc_temp_ft == a->sid_top))
        altitude_of(s, (int)a->atc_temp_ft, o->altitude);
    if (c.has & SBX_CLR_NO_ALTS)
        names(c.no_alt, o->no_alts, sizeof o->no_alts);
    if (c.has & SBX_CLR_NO_SPEEDS)
        names(c.no_speed, o->no_speeds, sizeof o->no_speeds);
    if (c.has & SBX_CLR_SQUAWK)
        number(o->squawk, sizeof o->squawk, c.squawk, 4);
    else if (first && code > 0 && sbx_code_kind(code) != SBX_CODE_EMERGENCY)
        number(o->squawk, sizeof o->squawk, code, 4);
    if (c.has & SBX_CLR_EXPECT) {
        sbx_clr_alt_word(&c.expect, o->expect);
        if (c.expect_min > 0)
            number(o->minutes, sizeof o->minutes, c.expect_min, 0);
    }
    if (c.has & SBX_CLR_FREQUENCY) {
        gm_str_init(&z, o->frequency, sizeof o->frequency);
        gm_str_fixed(&z, (double)c.khz / 1000.0, c.khz % 100 == 0 ? 1 : 3);
    }
}

/* ---- the form ------------------------------------------------------------------------------------ */

/* Blanks and small letters do not count. */
static int alike(const char *a, const char *b)
{
    size_t n = trim(&a), i;
    if (trim(&b) != n)
        return 0;
    for (i = 0; i < n && big(a[i]) == big(b[i]); i++) {}
    return i == n;
}

int scl_same(const scl_form *a, const scl_form *b)
{
    scl_form x = *a, y = *b;
    size_t cap;
    int i;
    for (i = 0; i < SCL_FIELDS; i++) {
        const char *is = scl_text(&x, i, &cap), *was = scl_text(&y, i, &cap);
        if (!alike(is, was))
            return 0;
    }
    return a->by == b->by && a->up == b->up;
}

void scl_follow(scl_form *f, const scl_form *was, const scl_form *is)
{
    int i;
#define FOLLOW(m) (alike(f->m, was->m) ? (void)copy(f->m, sizeof f->m, is->m) : (void)0)
    FOLLOW(to);
    FOLLOW(until);
    FOLLOW(runway);
    for (i = 0; i < 3; i++)
        FOLLOW(departure[i]);
    FOLLOW(route);
    FOLLOW(altitude);
    FOLLOW(squawk);
    FOLLOW(expect);
    FOLLOW(minutes);
    FOLLOW(frequency);
    FOLLOW(no_alts);
    FOLLOW(no_speeds);
#undef FOLLOW
    f->by = f->by == was->by ? is->by : f->by;
    f->up = f->up == was->up ? is->up : f->up;
}

int scl_by(const scl_form *f)
{
    const char *z = f->departure[f->by == SCL_NOT_SAID ? SCL_SID : f->by];
    size_t n = trim(&z), i = 0;
    if (f->by == SCL_VECTORS || f->by == SCL_DIRECT)
        return f->by;
    if (n == 0)
        return f->by;
    if (digit(z[0]) || alike(z, "RWY") || (n == 4u && digit(z[1]) && digit(z[2]) && digit(z[3]))) /* "270", "L270" */
        return SCL_VECTORS;
    while (i < n && !digit(z[i]))
        i++;
    return f->by == SCL_SID || i < n ? SCL_SID : SCL_DIRECT; /* "LUMI1A" has a number, "LUMIX" has none */
}

int scl_up(const scl_form *f)
{
    int sid = scl_by(f) == SCL_SID;
    return f->up == SCL_NOT_SAID ? (sid ? SCL_VIA : SCL_MAINTAIN) : f->up == SCL_VIA && !sid ? SCL_MAINTAIN : f->up;
}

/* ---- its command ----------------------------------------------------------------------------------- */

typedef struct {
    char line[400];          /* the parts that are right so far */
    size_t n;
    sbx_clr_bad *bad;
    int *field;
} making;

/* One field as words of a clearance, z: 0, or -1: they are none, or say something else as well. */
#define WORDS (SBX_CLR_ROUTE_MAX + 40u)
static int right(making *m, int field, unsigned allowed, const char *key, const char *value, char z[WORDS])
{
    sbx_clearance c;
    size_t n = trim(&value);
    gm_str s;
    gm_str_init(&s, z, WORDS);
    gm_str_puts(&s, key);
    gm_str_puts(&s, n > 0 ? " " : "");
    gm_str_putn(&s, value, n);
    if (sbx_clr_read(z, &c, m->bad) != 0 || (c.has & ~allowed) != 0) {
        *m->field = field;
        if (m->bad->why == SBX_CLR_OK) {
            m->bad->why = SBX_CLR_WORD;
            copy(m->bad->word, sizeof m->bad->word, value);
        }
        return -1;
    }
    return 0;
}

static int part(making *m, int field, unsigned allowed, const char *key, const char *value)
{
    char z[WORDS];
    size_t n;
    if (right(m, field, allowed, key, value, z) != 0)
        return -1;
    n = strlen(z);
    if (m->n + n + 2u >= sizeof m->line) {
        *m->field = SCL_ROUTE;
        m->bad->why = SBX_CLR_LONG;
        return -1;
    }
    if (m->n > 0)
        m->line[m->n++] = ' ';
    memcpy(m->line + m->n, z, n + 1u);
    m->n += n;
    return 0;
}

static int departure(making *m, const scl_form *f)
{
    const char *z = f->departure[f->by == SCL_NOT_SAID ? SCL_SID : f->by];
    char turned[24];
    size_t n = trim(&z);
    int by = scl_by(f);
    gm_str s;
    if (by == SCL_NOT_SAID || (by == SCL_SID && n == 0))
        return 0;
    if (by == SCL_SID)
        return part(m, SCL_DEPARTURE, SBX_CLR_DEPARTURE, "sid", z);
    if (by == SCL_DIRECT)
        return part(m, SCL_DEPARTURE, SBX_CLR_DEPARTURE, n == 0 ? "own" : "direct", z);
    if (n == 0)
        return part(m, SCL_DEPARTURE, SBX_CLR_DEPARTURE, "vectors", "");
    if (alike(z, "RWY") || alike(z, "RH"))
        return part(m, SCL_DEPARTURE, SBX_CLR_DEPARTURE, "rh", "");
    gm_str_init(&s, turned, sizeof turned);
    if (big(z[0]) == 'L' || big(z[0]) == 'R') { /* "L270": left */
        gm_str_putn(&s, z + 1, n - 1u);
        gm_str_puts(&s, big(z[0]) == 'L' ? " left" : " right");
    } else if (big(z[n - 1u]) == 'L' || big(z[n - 1u]) == 'R') {
        gm_str_putn(&s, z, n - 1u);
        gm_str_puts(&s, big(z[n - 1u]) == 'L' ? " left" : " right");
    } else
        gm_str_putn(&s, z, n);
    return part(m, SCL_DEPARTURE, SBX_CLR_DEPARTURE, "hdg", turned);
}

/* "lumix ux14 banor" where BANOR is on the filed route: from there on as filed. */
static int joins_filed(const v2_sbx_aircraft *a, const char *route)
{
    static char filed[SBF_ROUTE];
    size_t n = trim(&route), k, at;
    const char *p = filed;
    for (at = n; at > 0 && route[at - 1u] != ' '; at--) {}
    sbf_route(a, filed, sizeof filed);
    while (n > at && *p != '\0') {
        while (*p == ' ')
            p++;
        k = strcspn(p, " /"); /* "BANOR/N0450F350" */
        if (k == n - at) {
            size_t i;
            for (i = 0; i < k && big(p[i]) == big(route[at + i]); i++) {}
            if (i == k)
                return 1;
        }
        p += strcspn(p, " ");
    }
    return 0;
}

static int altitudes(making *m, const scl_form *f, const scl_seen *s)
{
    static const char *const UP[3] = {"cvia", "cm", "unr"};
    int up = scl_up(f), none = empty(f->altitude);
    char expect[24], z[WORDS];
    gm_str t;
    if ((up == SCL_VIA ? scl_by(f) == SCL_SID : !none || f->up == up) && part(m, SCL_ALTITUDE, SBX_CLR_ALTITUDE, UP[up], f->altitude) != 0)
        return -1;
    if (up == SCL_VIA && ((!empty(f->no_alts) && part(m, SCL_NO_ALTS, SBX_CLR_NO_ALTS, "xalt", f->no_alts) != 0) ||
                          (!empty(f->no_speeds) && part(m, SCL_NO_SPEEDS, SBX_CLR_NO_SPEEDS, "xspd", f->no_speeds) != 0)))
        return -1;
    if (up == SCL_MAINTAIN && !none && !empty(f->no_speeds) && part(m, SCL_NO_SPEEDS, SBX_CLR_NO_SPEEDS, "xspd", f->no_speeds) != 0)
        return -1;
    if (empty(f->expect) && empty(f->minutes))
        return 0;
    if (!empty(f->expect) && right(m, SCL_EXPECT, SBX_CLR_EXPECT, "expect", f->expect, z) != 0)
        return -1;
    altitude_of(s, (int)(s->a->atc_cruise_ft > 0 ? s->a->atc_cruise_ft : s->a->cruise_ft), expect); /* with the minutes alone: its cruising level */
    if (!empty(f->expect))
        copy(expect, sizeof expect, f->expect);
    gm_str_init(&t, z, sizeof z);
    gm_str_puts(&t, expect);
    gm_str_puts(&t, " ");
    gm_str_puts(&t, f->minutes);
    copy(expect, sizeof expect, z);
    return part(m, SCL_MINUTES, SBX_CLR_EXPECT, "expect", expect);
}

const char *scl_runway(const scl_form *f, const scl_seen *s)
{
    /* where it taxies to counts before what it planned, and that is a guess: a SID for another runway changes it */
    return !empty(f->runway) ? f->runway : s->a->runway[0] == '\0' && s->f != NULL ? s->f->rwy_dep : s->a->runway;
}

static int among(const sbn_proc *p, size_t n, const char *id)
{
    size_t i;
    for (i = 0; i < n && !alike(p[i].id, id); i++) {}
    return i < n;
}

/* A SID that there is, and that is not for the runway in use. What is not in the data is for the simulation to say. */
static int other_runway(const scl_form *f, const scl_seen *s, sbx_clr_bad *bad)
{
    static sbn_proc proc[160];
    const size_t most = sizeof proc / sizeof proc[0];
    const char *z = f->departure[SCL_SID], *apt = scl_airport(s), *rw = scl_runway(f, s);
    char id[16], on[8];
    size_t n = trim(&z), i;
    if (s->set == NULL || !s->a->on_ground || scl_by(f) != SCL_SID || n == 0 || empty(rw) || (empty(f->runway) && s->a->runway[0] == '\0'))
        return 0;
    n = n < strcspn(z, ".") ? n : strcspn(z, ".");
    for (i = 0; i < n && i + 1u < sizeof id; i++)
        id[i] = big(z[i]);
    id[i] = '\0';
    copy(on, sizeof on, rw);
    for (i = 0; on[i] != '\0'; i++)
        on[i] = big(on[i]);
    if (!among(proc, sbn_procs(s->set, apt, SBX_NP_SID, "", proc, most), id) || among(proc, sbn_procs(s->set, apt, SBX_NP_SID, on, proc, most), id))
        return 0;
    bad->why = SBX_CLR_SID_RUNWAY;
    bad->part = SBX_CLR_DEPARTURE;
    copy(bad->word, sizeof bad->word, id);
    copy(bad->runway, sizeof bad->runway, on);
    return 1;
}

int scl_line(const scl_form *f, const scl_form *was, const scl_seen *s, char *out, size_t cap, sbx_clearance *says, sbx_clr_bad *bad, int *field)
{
    making m;
    sbx_clearance had;
    char z[SBX_CLR_MAX + 1u];
    int amends = before(s->a, &had);
    gm_str o;
    memset(&m, 0, sizeof m);
    memset(bad, 0, sizeof *bad);
    memset(says, 0, sizeof *says);
    says->efc = -1;
    m.bad = bad;
    m.field = field;
    *field = SCL_TO;
    gm_str_init(&o, out, cap);
    if (amends && scl_same(f, was))
        return SCL_NOTHING;
    if ((!empty(f->to) && (part(&m, SCL_TO, SBX_CLR_LIMIT, "to", f->to) != 0 ||
                           (!empty(f->until) && part(&m, SCL_UNTIL, SBX_CLR_FURTHER, "efc", f->until) != 0))) ||
        (!empty(f->runway) && part(&m, SCL_RUNWAY, SBX_CLR_RUNWAY, "rwy", f->runway) != 0) || departure(&m, f) != 0 || altitudes(&m, f, s) != 0 ||
        (!empty(f->squawk) && part(&m, SCL_SQUAWK, SBX_CLR_SQUAWK, "sq", f->squawk) != 0) ||
        (!empty(f->frequency) && part(&m, SCL_FREQUENCY, SBX_CLR_FREQUENCY, "freq", f->frequency) != 0) ||
        (!empty(f->route) && part(&m, SCL_ROUTE, SBX_CLR_ROUTE, "rte", f->route) != 0))
        return SCL_WRONG;
    (void)sbx_clr_read(m.line, says, bad); /* each of them was right */
    if (other_runway(f, s, bad)) {
        *field = SCL_DEPARTURE;
        return SCL_WRONG;
    }
    if (says->route[0] != '\0' && !says->filed)
        says->filed = joins_filed(s->a, says->route);
    if (amends) {
        sbx_clr_changes(&had, says);
        if (!(had.has & SBX_CLR_DEPARTURE) && f->by == was->by && alike(f->departure[SCL_SID], was->departure[SCL_SID])) /* its plan's: nobody said it */
            says->has &= ~(unsigned)SBX_CLR_DEPARTURE;
        if (!(had.has & SBX_CLR_ALTITUDE) && f->up == was->up && alike(f->altitude, was->altitude) && alike(f->no_alts, was->no_alts) && alike(f->no_speeds, was->no_speeds) &&
            scl_by(f) == scl_by(was))
            says->has &= ~(unsigned)SBX_CLR_ALTITUDE;
        /* a field that was emptied: that is off now */
        if ((had.has & SBX_CLR_LIMIT) && empty(f->to))
            says->has |= SBX_CLR_LIMIT;
        else if ((had.has & SBX_CLR_FURTHER) && empty(f->until))
            says->has |= SBX_CLR_FURTHER;
        if ((had.has & SBX_CLR_RUNWAY) && empty(f->runway))
            says->has |= SBX_CLR_RUNWAY;
        if ((had.has & SBX_CLR_EXPECT) && empty(f->expect) && empty(f->minutes))
            says->has |= SBX_CLR_EXPECT;
        if ((had.has & SBX_CLR_FREQUENCY) && empty(f->frequency))
            says->has |= SBX_CLR_FREQUENCY;
        if ((had.has & SBX_CLR_ROUTE) && had.route[0] != '\0' && empty(f->route)) {
            says->has |= SBX_CLR_ROUTE;
            says->filed = 1;
        }
        if (says->has == 0)
            return SCL_NOTHING;
    } else if (says->has == 0) { /* cleared as filed, and that is all; in the air it is not said */
        if (!s->a->on_ground)
            return SCL_NOTHING;
        says->has = SBX_CLR_ROUTE;
        says->filed = 1;
    }
    if (sbx_clr_write(says, z, sizeof z) != 0) {
        bad->why = SBX_CLR_LONG;
        *field = SCL_ROUTE;
        return SCL_WRONG;
    }
    gm_str_puts(&o, "clr ");
    gm_str_puts(&o, z);
    return SCL_OK;
}

/* ---- what comes of it --------------------------------------------------------------------------------- */

/* The altitude that it stops at, 0: not known. */
static int stops_at(const scl_form *f, const scl_seen *s, sbx_clr_alt *a)
{
    char stem[16], its[16];
    const char *z = f->altitude;
    size_t n = trim(&z);
    memset(a, 0, sizeof *a);
    if (n > 0) {
        char w[12];
        if (n >= sizeof w)
            return 0;
        memcpy(w, z, n);
        w[n] = '\0';
        return sbx_clr_altitude(w, 1, a) == SBX_CLR_OK ? a->ft : 0;
    }
    if (scl_by(f) != SCL_SID || s->f == NULL || s->a->sid_top == 0)
        return 0;
    z = f->departure[SCL_SID];
    n = trim(&z);
    n = n < strcspn(z, ".") ? n : strcspn(z, ".");
    copy(stem, n + 1u < sizeof stem ? n + 1u : sizeof stem, z);
    copy(its, sizeof its, s->f->sid);
    if (!alike(stem, its)) /* another SID: its own top altitude is not here */
        return 0;
    a->ft = (int)s->a->sid_top;
    return a->ft;
}

void scl_does(const scl_form *f, const scl_seen *s, char *out, size_t cap)
{
    sbx_clr_alt a;
    char alt[24], sid[16];
    const char *z = f->departure[SCL_SID];
    size_t n = trim(&z), i;
    int up = scl_up(f), by = scl_by(f), ft = stops_at(f, s, &a);
    out[0] = '\0';
    if (s->no_data && by == SCL_SID && n > 0) {
        copy(out, cap, T(sweatbox_clearance_no_data));
        return;
    }
    n = n < strcspn(z, ".") ? n : strcspn(z, ".");
    for (i = 0; i < n && i + 1u < sizeof sid; i++)
        sid[i] = big(z[i]);
    sid[i] = '\0';
    if (ft == 0 ? by != SCL_SID || i == 0 || up != SCL_VIA || !empty(f->altitude) : !s->a->on_ground && ft < s->a->alt_ft)
        return;
    sbx_clr_alt_text(text_lang_now, &a, s->trans_ft, alt, sizeof alt);
    if (by != SCL_SID || i == 0)
        (void)text_snprintf(out, cap, T(gui_sweatbox_clearance_does_plain), alt);
    else if (ft == 0)
        (void)text_snprintf(out, cap, T(gui_sweatbox_clearance_does_top), sid);
    else if (up == SCL_MAINTAIN && empty(f->no_speeds))
        (void)text_snprintf(out, cap, T(gui_sweatbox_clearance_does_maintain), alt, sid);
    else if (up != SCL_VIA)
        (void)text_snprintf(out, cap, T(gui_sweatbox_clearance_does_free), alt, sid);
    else if (empty(f->no_alts) && empty(f->no_speeds))
        (void)text_snprintf(out, cap, T(gui_sweatbox_clearance_does_via), alt, sid);
    else
        (void)text_snprintf(out, cap, T(gui_sweatbox_clearance_does_less), alt, sid);
}

static int code_in(const scl_form *f)
{
    const char *z = f->squawk;
    size_t n = trim(&z), i;
    int v = 0;
    for (i = 0; i < n && digit(z[i]); i++)
        v = v * 10 + (z[i] - '0');
    return n == 4u && i == n ? v : -1;
}

/* Do these differ from what is in the form? 0: nothing was entered, too. */
static int other_code(const scl_form *f, const scl_seen *s)
{
    return s->a->atc_squawk > 0 && sbx_code_kind((int)s->a->atc_squawk) != SBX_CODE_EMERGENCY && (int)s->a->atc_squawk != code_in(f);
}

static int other_altitude(const scl_form *f, const scl_seen *s)
{
    sbx_clr_alt a;
    int ft = stops_at(f, s, &a);
    return s->a->on_ground && s->a->atc_temp_ft > 0 && (ft != 0 || !empty(f->altitude) || scl_up(f) != SCL_VIA) && (int)s->a->atc_temp_ft != ft;
}

void scl_differs(const scl_form *f, const scl_seen *s, char *out, size_t cap)
{
    char code[40] = "", alt[24] = "";
    sbx_clr_alt a;
    memset(&a, 0, sizeof a);
    a.ft = (int)s->a->atc_temp_ft;
    if (other_code(f, s))
        (void)text_snprintf(code, sizeof code, T(sweatbox_clearance_say_squawk), (int)s->a->atc_squawk);
    if (other_altitude(f, s))
        sbx_clr_alt_text(text_lang_now, &a, s->trans_ft, alt, sizeof alt);
    if (code[0] != '\0' && alt[0] != '\0')
        (void)text_snprintf(out, cap, T(sweatbox_clearance_join), code, alt);
    else
        copy(out, cap, code[0] != '\0' ? code : alt);
}

void scl_take(scl_form *f, const scl_seen *s)
{
    if (other_code(f, s))
        number(f->squawk, sizeof f->squawk, (int)s->a->atc_squawk, 4);
    if (other_altitude(f, s))
        altitude_of(s, (int)s->a->atc_temp_ft, f->altitude);
}

void scl_step(scl_form *f, const scl_seen *s, int by)
{
    sbx_clr_alt a;
    int ft = stops_at(f, s, &a);
    ft = ft > 0 ? sca_step(SCA_ALT, ft, by) : s->a->atc_temp_ft > 0 ? (int)s->a->atc_temp_ft : 5000;
    altitude_of(s, ft, f->altitude);
}
