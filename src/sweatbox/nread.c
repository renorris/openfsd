/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Reading openfsd's own airport and scenario files (native.h). A member that
 * is wrong is left out with an issue; an object only when it is of no use
 * without that member. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/aptdat.h"
#include "sweatbox/geom.h"
#include "sweatbox/nformat.h"
#include "sweatbox/types.h"

#define COUNT(a) ((int)(sizeof(a) / sizeof *(a)))
#define ISSUE_MEMORY(is) sbx_issue_add((is), SBX_ERROR, 0, -1, -1, "There is not enough memory for the file.")

const char *const nf_uses[] = {"airline", "cargo", "general aviation", "military", "helicopter"};
const char *const nf_holds[] = {"runway", "ils", "intermediate"};
const char *const nf_rules[] = {"VFR", "IFR", "DVFR", "SVFR"};
const char nf_rule_letters[] = "VIDS";
const char *const nf_engines[] = {"piston", "turboprop", "jet", "helicopter"};
const char nf_engine_letters[] = "PTJH";

/* What is being read, for the issues. */
static void where(nj_doc *d, const char *kind, const char *name)
{
    char q[48];
    snprintf(d->where, sizeof d->where, "%s%s%.24s", kind, name[0] ? " " : "", sbxt_quote(slice_cstr(name), q, sizeof q));
}

/* An element of a list that should be an object. */
static int is_object(nj_doc *d, int tok, const char *kind)
{
    if (d->t[tok].kind == JSON_OBJECT)
        return 1;
    d->where[0] = '\0';
    nj_say(d, SBX_ERROR, tok, "A %s must be an object: { ... }. Left out.", kind);
    return 0;
}

/* The member that says what something is called. 0 or -1. */
static int read_name(nj_doc *d, int tok, int obj, const char *kind, char *out, size_t cap)
{
    char name[64];
    where(d, kind, "");
    if (tok < 0) {
        nj_say(d, SBX_ERROR, obj, "it has no name: left out.");
        return -1;
    }
    if (nj_text(d, tok, "name", name, sizeof name) != 0)
        return -1;
    if (name[0] == '\0' || strlen(name) >= cap) {
        nj_say(d, SBX_ERROR, tok, "a name has 1 to %d characters: left out.", (int)cap - 1);
        return -1;
    }
    memcpy(out, name, strlen(name) + 1u);
    where(d, kind, out);
    return 0;
}

/* A list of airlines. 0, or -1: there is none. */
static int read_airlines(nj_doc *d, int tok, const char *what, char *out, size_t cap)
{
    buf b;
    int i, bad = 0;
    if (nj_array(d, tok, what) != 0)
        return -1;
    buf_init(&b, NJ_TEXT_MAX);
    for (i = tok + 1; i < d->t[tok].end; i = d->t[i].end) {
        if (d->t[i].kind != JSON_STRING) {
            bad++;
            continue;
        }
        if (b.len > 0)
            buf_putc(&b, ',');
        buf_put_slice(&b, d->t[i].raw);
    }
    bad += sbxt_airlines(out, cap, buf_slice(&b));
    if (bad > 0)
        nj_say(d, SBX_WARN, tok, "%s: %d entries were left out: a code has two or three letters, and at most %d of them fit.", what,
               bad, (int)cap / 4);
    buf_free(&b);
    return 0;
}

/* ---- airport ------------------------------------------------------------------ */

typedef struct {
    nj_doc *d;
    sbx_apt *a;
    int memory;              /* there was not enough */
    int full;
    int much, much_line;     /* more than an airport may have: it is not taken */
    size_t points;           /* of runways and taxiways */
} airport;

static sbx_surface *add(airport *r, int tok, sbx_kind kind, const char *name, const char *name2)
{
    sbx_surface *s = sbx_apt_add(r->a, kind, name, name2);
    if (s == NULL) {
        if (r->a->ns < SBX_APT_MAX_SURFACES)
            r->memory = 1;
        else if (!r->full++)
            nj_say(r->d, SBX_ERROR, tok, "There are more than %u runways, taxiways, holds and stands: the rest was left out.",
                   SBX_APT_MAX_SURFACES);
    }
    return s;
}

/* Points of a list, at the end of s. Those that are wrong are left out. */
static void add_points(airport *r, sbx_surface *s, int tok, const char *what)
{
    const size_t max = SBX_APT_MAX_POINTS - (s->kind == SBX_RUNWAY); /* its other end comes after them */
    int i;
    sbx_pt p;
    if (nj_array(r->d, tok, what) != 0)
        return;
    for (i = tok + 1; i < r->d->t[tok].end; i = r->d->t[i].end) {
        if (nj_point(r->d, i, "a point", &p) != 0)
            continue;
        if (s->npt >= max) {
            nj_say(r->d, SBX_ERROR, i, "it has more than %u points: the rest was left out.", SBX_APT_MAX_POINTS);
            return;
        }
        if (++r->points > SBX_APT_MAX_WAY_POINTS) {
            r->much_line = nj_line(r->d, i);
            r->much = r->full = 1;
            return;
        }
        if (sbx_surface_insert(s, s->npt, p) != 0)
            r->memory = 1;
    }
}

static void read_runway(airport *r, int tok)
{
    static const char *const names[] = {"ends", "via", "width", "notes"};
    static const char *const end_names[] = {"name", "at", "exit", "displaced"};
    static const char *const sides[] = {"left", "right"};
    nj_doc *d = r->d;
    int at[4], e[2][4], k, tok_end[2], side;
    char name[2][SBX_NAME_MAX + 1];
    sbx_pt p[2];
    sbx_surface *s;
    double v;
    buf x, inner[2], ends;
    buf_init(&x, NJ_TEXT_MAX);
    buf_init(&ends, NJ_TEXT_MAX);
    buf_init(&inner[0], NJ_TEXT_MAX);
    buf_init(&inner[1], NJ_TEXT_MAX);
    where(d, "runway", "");
    nj_members(d, tok, "a runway", names, COUNT(names), at, &x);
    if (at[0] < 0 || d->t[at[0]].kind != JSON_ARRAY || d->t[at[0]].size != 2) {
        nj_say(d, SBX_ERROR, at[0] < 0 ? tok : at[0], "\"ends\" must be a list of its two ends: left out.");
        goto done;
    }
    tok_end[0] = at[0] + 1;
    tok_end[1] = d->t[tok_end[0]].end;
    for (k = 0; k < 2; k++) {
        if (nj_members(d, tok_end[k], "an end", end_names, COUNT(end_names), e[k], &inner[k]) != 0 ||
            read_name(d, e[k][0], tok_end[k], "runway", name[k], sizeof name[k]) != 0)
            goto done;
        if (e[k][1] < 0) {
            nj_say(d, SBX_ERROR, tok_end[k], "\"at\" is missing: left out.");
            goto done;
        }
        if (nj_point(d, e[k][1], "\"at\"", &p[k]) != 0)
            goto done;
        while (name[k][0] == '0' && name[k][1] != '\0')
            memmove(name[k], name[k] + 1, strlen(name[k]));
    }
    s = add(r, tok, SBX_RUNWAY, name[0], name[1]);
    if (s == NULL)
        goto done;
    if (sbx_surface_insert(s, 0, p[0]) != 0)
        r->memory = 1;
    if (at[1] >= 0)
        add_points(r, s, at[1], "\"via\"");
    if (sbx_surface_insert(s, s->npt, p[1]) != 0)
        r->memory = 1;
    for (k = 0; k < 2; k++) {
        if (nj_word(d, e[k][2], "\"exit\"", sides, 2, &side) == 0 && (k == 0 || s->turnoff == SBX_TURNOFF_NONE))
            s->turnoff = (side == 0) == (k == 0) ? SBX_TURNOFF_LEFT : SBX_TURNOFF_RIGHT;
        if (nj_number(d, e[k][3], "\"displaced\"", 0, 30000, 0, &v) == 0) {
            s->have_displaced |= v > 0;
            s->displaced_ft[k] = (int)v;
        }
        nj_nest(&ends, k ? "1" : "0", &inner[k]); /* not by name: that may change */
    }
    nj_number(d, at[2], "\"width\"", 0, 2000, SBX_DEC_NUM, &s->width_ft);
    s->lead = nj_lines(d, at[3], "\"notes\"");
    nj_nest(&x, "ends", &ends);
    s->extra = nj_extra(&x);
done:
    buf_free(&x);
    buf_free(&ends);
    buf_free(&inner[0]);
    buf_free(&inner[1]);
}

static void read_taxiway(airport *r, int tok)
{
    static const char *const names[] = {"name", "lines", "width", "notes"};
    nj_doc *d = r->d;
    int at[4], i, first = 1;
    char name[SBX_NAME_MAX + 1];
    double width = 0;
    buf x;
    buf_init(&x, NJ_TEXT_MAX);
    where(d, "taxiway", "");
    nj_members(d, tok, "a taxiway", names, COUNT(names), at, &x);
    if (read_name(d, at[0], tok, "taxiway", name, sizeof name) != 0)
        goto done;
    if (at[1] < 0) {
        nj_say(d, SBX_ERROR, tok, "\"lines\" is missing: left out.");
        goto done;
    }
    if (nj_array(d, at[1], "\"lines\"") != 0)
        goto done;
    nj_number(d, at[2], "\"width\"", 0, 2000, SBX_DEC_NUM, &width);
    for (i = at[1] + 1; i < d->t[at[1]].end; i = d->t[i].end) {
        sbx_surface *s = add(r, i, SBX_TAXIWAY, name, "");
        if (s == NULL)
            break;
        add_points(r, s, i, "a line");
        if (s->npt < 2) {
            nj_say(d, SBX_ERROR, i, "a line needs two points: left out.");
            sbx_apt_remove(r->a, r->a->ns - 1u);
            continue;
        }
        s->width_ft = width;
        if (first) {
            first = 0;
            s->lead = nj_lines(d, at[3], "\"notes\"");
            s->extra = nj_extra(&x);
        }
    }
    if (first && !r->full)
        nj_say(d, SBX_ERROR, tok, "it has no line: left out.");
done:
    buf_free(&x);
}

static void read_hold(airport *r, int tok)
{
    static const char *const names[] = {"name", "at", "runway", "kind", "notes"};
    nj_doc *d = r->d;
    int at[5], k;
    char name[SBX_NAME_MAX + 1];
    sbx_pt p;
    sbx_surface *s;
    buf x;
    buf_init(&x, NJ_TEXT_MAX);
    where(d, "hold", "");
    nj_members(d, tok, "a hold", names, COUNT(names), at, &x);
    if (read_name(d, at[0], tok, "hold", name, sizeof name) == 0) {
        if (at[1] < 0)
            nj_say(d, SBX_ERROR, tok, "\"at\" is missing: left out.");
        else if (nj_point(d, at[1], "\"at\"", &p) == 0 && (s = add(r, tok, SBX_HOLD, name, "")) != NULL) {
            if (sbx_surface_insert(s, 0, p) != 0)
                r->memory = 1;
            nj_text(d, at[2], "\"runway\"", s->hold_runway, sizeof s->hold_runway);
            if (nj_word(d, at[3], "\"kind\"", nf_holds, NF_HOLDS, &k) == 0)
                s->hold = k + 1;
            else if (at[3] < 0 && s->hold_runway[0] != '\0')
                s->hold = SBX_HOLD_RUNWAY;
            s->lead = nj_lines(d, at[4], "\"notes\"");
            s->extra = nj_extra(&x);
        }
    }
    buf_free(&x);
}

static void read_stand(airport *r, int tok)
{
    static const char *const names[] = {"name", "at", "heading", "size", "use", "airlines", "notes"};
    static const char *const sizes[] = {"A", "B", "C", "D", "E", "F"};
    nj_doc *d = r->d;
    int at[7], k;
    char name[SBX_NAME_MAX + 1];
    sbx_pt p;
    sbx_surface *s;
    buf x;
    buf_init(&x, NJ_TEXT_MAX);
    where(d, "stand", "");
    nj_members(d, tok, "a stand", names, COUNT(names), at, &x);
    if (read_name(d, at[0], tok, "stand", name, sizeof name) == 0) {
        if (at[1] < 0)
            nj_say(d, SBX_ERROR, tok, "\"at\" is missing: left out.");
        else if (nj_point(d, at[1], "\"at\"", &p) == 0 && (s = add(r, tok, SBX_PARKING, name, "")) != NULL) {
            if (sbx_surface_insert(s, 0, p) != 0)
                r->memory = 1;
            s->have_heading = nj_number(d, at[2], "\"heading\"", 0, 360, SBX_DEC_NUM, &s->heading) == 0;
            if (nj_word(d, at[3], "\"size\"", sizes, COUNT(sizes), &k) == 0)
                s->size = (char)('A' + k);
            if (nj_word(d, at[4], "\"use\"", nf_uses, NF_USES, &k) == 0)
                s->use = k + 1;
            read_airlines(d, at[5], "\"airlines\"", s->airlines, sizeof s->airlines);
            s->lead = nj_lines(d, at[6], "\"notes\"");
            s->extra = nj_extra(&x);
        }
    }
    buf_free(&x);
}

static void read_ring(airport *r, int tok, int hole, size_t *points, size_t *cap)
{
    sbx_apt *a = r->a;
    nj_doc *d = r->d;
    sbx_ring g;
    size_t max;
    int i;
    if (nj_array(d, tok, hole ? "a hole" : "\"outline\"") != 0)
        return;
    max = (size_t)d->t[tok].size;
    if (max > SBX_APT_MAX_RING_POINTS - *points || a->nring >= SBX_APT_MAX_RINGS) {
        if (!r->full++)
            nj_say(d, SBX_ERROR, tok, "There is more of it than %u outlines and holes or %u points: the rest was left out.",
                   SBX_APT_MAX_RINGS, SBX_APT_MAX_RING_POINTS);
        return;
    }
    memset(&g, 0, sizeof g);
    g.hole = hole;
    g.pt = malloc((max + 1u) * sizeof *g.pt);
    if (g.pt == NULL) {
        r->memory = 1;
        return;
    }
    for (i = tok + 1; i < d->t[tok].end; i = d->t[i].end)
        if (nj_point(d, i, "a point", &g.pt[g.npt]) == 0)
            g.npt++;
    if (g.npt < 3) {
        nj_say(d, SBX_ERROR, tok, "an outline needs three points: left out.");
        free(g.pt);
        return;
    }
    if (a->nring == *cap) {
        size_t c = *cap ? 2u * *cap : 32u;
        sbx_ring *v = realloc(a->ring, c * sizeof *v);
        if (v == NULL) {
            free(g.pt);
            r->memory = 1;
            return;
        }
        a->ring = v;
        *cap = c;
    }
    *points += g.npt;
    a->ring[a->nring++] = g;
}

static void read_pavement(airport *r, int tok)
{
    static const char *const names[] = {"outline", "holes"};
    nj_doc *d = r->d;
    size_t points = 0, cap = 0;
    int i, k, at[2];
    buf x;
    snprintf(d->where, sizeof d->where, "pavement");
    if (nj_array(d, tok, "\"pavement\"") != 0)
        return;
    r->full = 0;
    buf_init(&x, NJ_TEXT_MAX);
    for (i = tok + 1; i < d->t[tok].end; i = d->t[i].end) {
        size_t was = r->a->nring;
        buf_reset(&x);
        if (nj_members(d, i, "a piece of it", names, COUNT(names), at, &x) != 0)
            continue;
        if (at[0] < 0) {
            nj_say(d, SBX_ERROR, i, "\"outline\" is missing: left out.");
            continue;
        }
        read_ring(r, at[0], 0, &points, &cap);
        if (r->a->nring > was)
            r->a->ring[was].extra = nj_extra(&x);
        if (r->a->nring == was || at[1] < 0 || nj_array(d, at[1], "\"holes\"") != 0)
            continue;
        for (k = at[1] + 1; k < d->t[at[1]].end; k = d->t[k].end)
            read_ring(r, k, 1, &points, &cap);
    }
    buf_free(&x);
}

/* "118.605", with every figure: a frequency is text, so that no zero is lost. */
static int read_mhz(nj_doc *d, int tok, unsigned *khz)
{
    double v;
    if ((d->t[tok].kind != JSON_STRING && d->t[tok].kind != JSON_NUMBER) || slice_to_double(d->t[tok].raw, &v) != 0 ||
        !(v >= 0.1 && v < 1000)) {
        nj_say(d, SBX_ERROR, tok, "\"mhz\" must be a frequency such as \"118.600\": left out.");
        return -1;
    }
    *khz = (unsigned)floor(v * 1000 + 0.5);
    return 0;
}

static void read_frequencies(airport *r, int tok)
{
    static const char *const names[] = {"name", "mhz"};
    nj_doc *d = r->d;
    sbx_apt *a = r->a;
    int i, at[2];
    buf x;
    snprintf(d->where, sizeof d->where, "frequencies");
    if (nj_array(d, tok, "\"frequencies\"") != 0)
        return;
    buf_init(&x, NJ_TEXT_MAX);
    for (i = tok + 1; i < d->t[tok].end; i = d->t[i].end) {
        sbx_freq f;
        memset(&f, 0, sizeof f);
        buf_reset(&x);
        if (nj_members(d, i, "a frequency", names, COUNT(names), at, &x) != 0)
            continue;
        if (a->nfreq == sizeof a->freq / sizeof a->freq[0]) {
            nj_say(d, SBX_WARN, i, "there are more than %d: the rest was left out.", COUNT(a->freq));
            break;
        }
        nj_text(d, at[0], "\"name\"", f.name, sizeof f.name);
        if (read_mhz(d, at[1] < 0 ? i : at[1], &f.khz) != 0)
            continue;
        f.extra = nj_extra(&x);
        a->freq[a->nfreq++] = f;
    }
    buf_free(&x);
}

/* "2.4W": 0, or -1. */
static int read_variation(nj_doc *d, int tok, double *west)
{
    slice s = d->t[tok].raw;
    double v;
    char way = s.n > 0 ? sbxt_up(s.p[s.n - 1u]) : ' ';
    int ok;
    if (way == 'E' || way == 'W')
        s = sbxt_trim(slice_make(s.p, s.n - 1u));
    ok = (d->t[tok].kind == JSON_STRING || d->t[tok].kind == JSON_NUMBER) && slice_to_double(s, &v) == 0 && s.p[0] != '-' &&
         s.p[0] != '+' && v <= 180 && (way == 'E' || way == 'W' || v == 0);
    if (!ok) {
        nj_say(d, SBX_ERROR, tok, "\"variation\" must be text such as \"2.4W\" or \"13.1E\".");
        return -1;
    }
    v = sbxt_round(v, SBX_DEC_VAR);
    *west = way == 'E' && v != 0 ? -v : v;
    return 0;
}

static void given(sbx_apt *a, int what, int rc)
{
    if (rc == 0)
        a->unsaid &= ~what;
}

int nf_read_airport(nj_doc *d, int root, sbx_apt *a)
{
    enum { FORMAT, VERSION, ICAO, NAME, ELEVATION, VARIATION, PATTERN, CLIMB, CALLSIGNS, FREQUENCIES, RUNWAYS, TAXIWAYS, HOLDS,
           STANDS, PAVEMENT, NOTES, COUNT_ };
    static const char *const names[] = {"format", "version", "icao", "name", "elevation", "variation", "pattern", "climb",
        "callsigns", "frequencies", "runways", "taxiways", "holds", "stands", "pavement", "notes"};
    static const char *const pattern_names[] = {"altitude", "size"}, *const climb_names[] = {"props", "jets"},
                            *const callsign_names[] = {"jets", "turboprops", "registration"};
    static const struct {
        int at;
        const char *what;
        void (*read)(airport *, int);
    } lists[] = {{RUNWAYS, "runway", read_runway}, {TAXIWAYS, "taxiway", read_taxiway}, {HOLDS, "hold", read_hold},
                 {STANDS, "stand", read_stand}};
    int at[COUNT_], in[3], k, i;
    airport r;
    buf x, inner;
    memset(&r, 0, sizeof r);
    r.d = d;
    r.a = a;
    sbx_apt_init(a);
    buf_init(&x, NJ_TEXT_MAX);
    buf_init(&inner, NJ_TEXT_MAX);
    snprintf(d->where, sizeof d->where, "airport");
    if (nj_members(d, root, "it", names, COUNT_, at, &x) != 0)
        goto out;
    a->unsaid = SBX_APT_UNSAID; /* until it does say it */
    if (at[ICAO] < 0)
        nj_say(d, SBX_WARN, root, "\"icao\" is missing.");
    else if (nj_text(d, at[ICAO], "\"icao\"", a->icao, sizeof a->icao) == 0) {
        a->unsaid &= ~SBX_APT_UNSAID_ICAO;
        for (i = 0; a->icao[i] != '\0'; i++)
            a->icao[i] = sbxt_up(a->icao[i]);
    }
    nj_text(d, at[NAME], "\"name\"", a->name, sizeof a->name);
    if (at[ELEVATION] < 0)
        nj_say(d, SBX_WARN, root, "\"elevation\" is missing: taken as 0 ft.");
    given(a, SBX_APT_UNSAID_ELEVATION, nj_number(d, at[ELEVATION], "\"elevation\"", -2000, 30000, SBX_DEC_NUM, &a->field_ft));
    a->pattern_ft = sbxt_round(a->field_ft + 1000, SBX_DEC_NUM);
    if (at[PATTERN] >= 0 && nj_members(d, at[PATTERN], "\"pattern\"", pattern_names, 2, in, &inner) == 0) {
        given(a, SBX_APT_UNSAID_PATTERN_FT,
              nj_number(d, in[0], "\"altitude\" of the pattern", -2000, 60000, SBX_DEC_NUM, &a->pattern_ft));
        given(a, SBX_APT_UNSAID_PATTERN_NM,
              nj_number(d, in[1], "\"size\" of the pattern", 0.001, 100, SBX_DEC_NM, &a->pattern_nm));
        nj_nest(&x, "pattern", &inner);
    }
    buf_reset(&inner);
    if (at[CLIMB] >= 0 && nj_members(d, at[CLIMB], "\"climb\"", climb_names, 2, in, &inner) == 0) {
        given(a, SBX_APT_UNSAID_CLIMB_PROPS, nj_number(d, in[0], "\"props\"", 0, 100000, SBX_DEC_NUM, &a->climb_props_ft));
        given(a, SBX_APT_UNSAID_CLIMB_JETS, nj_number(d, in[1], "\"jets\"", 0, 100000, SBX_DEC_NUM, &a->climb_jets_ft));
        nj_nest(&x, "climb", &inner);
    }
    buf_reset(&inner);
    if (at[CALLSIGNS] >= 0 && nj_members(d, at[CALLSIGNS], "\"callsigns\"", callsign_names, 3, in, &inner) == 0) {
        given(a, SBX_APT_UNSAID_JETS, read_airlines(d, in[0], "\"jets\"", a->jets, sizeof a->jets));
        given(a, SBX_APT_UNSAID_TURBOPROPS, read_airlines(d, in[1], "\"turboprops\"", a->turboprops, sizeof a->turboprops));
        given(a, SBX_APT_UNSAID_REGISTRATION, nj_text(d, in[2], "\"registration\"", a->registration, sizeof a->registration));
        for (i = 0; a->registration[i] != '\0'; i++)
            a->registration[i] = sbxt_up(a->registration[i]);
        nj_nest(&x, "callsigns", &inner);
    }
    a->lead = nj_lines(d, at[NOTES], "\"notes\"");
    a->extra = nj_extra(&x);
    if (at[FREQUENCIES] >= 0)
        read_frequencies(&r, at[FREQUENCIES]);
    for (k = 0; k < COUNT(lists) && !r.memory; k++) {
        int list = at[lists[k].at];
        d->where[0] = '\0';
        if (list < 0 || nj_array(d, list, names[lists[k].at]) != 0)
            continue;
        for (i = list + 1; i < d->t[list].end && !r.memory && !r.full; i = d->t[i].end)
            if (is_object(d, i, lists[k].what))
                lists[k].read(&r, i);
    }
    if (at[PAVEMENT] >= 0 && !r.memory && !r.much)
        read_pavement(&r, at[PAVEMENT]);
    snprintf(d->where, sizeof d->where, "airport");
    /* where they meet is not in the file */
    k = r.memory || r.much ? 0 : sbx_apt_join(a, -1);
    r.much |= k == SBX_TOO_LARGE ? 2 : 0;
    r.memory |= k == -1;
    if (at[VARIATION] < 0 || read_variation(d, at[VARIATION], &a->magvar) != 0)
        a->magvar = nf_model_variation(a);
    else
        a->unsaid &= ~SBX_APT_UNSAID_VARIATION;
out:
    d->where[0] = '\0';
    if (x.err || inner.err)
        r.memory = 1;
    buf_free(&x);
    buf_free(&inner);
    if (!r.memory && !r.much)
        return 0;
    if (r.memory)
        ISSUE_MEMORY(d->is);
    else
        sbx_refuse_too_much(d->is, r.much_line, r.much == 1);
    sbx_apt_free(a);
    return -1;
}

/* ---- scenario ----------------------------------------------------------------- */

/* Where it is. 0, or -1: not said, or wrong. */
static int read_place(nj_doc *d, int tok, int obj, sbx_acdef *a, buf *extra)
{
    static const char *const names[] = {"stand", "final", "radial", "position", "distance", "altitude", "speed", "heading"};
    static const char goes_with[4][5] = {"---h", "das-", "das-", "-ash"}; /* the last four, by the first */
    int at[8], k, ways = 0, way = -1, bad = 0;
    double v;
    buf x;
    if (tok < 0) {
        nj_say(d, SBX_ERROR, obj, "\"at\" is missing: left out.");
        return -1;
    }
    buf_init(&x, NJ_TEXT_MAX);
    if (nj_members(d, tok, "\"at\"", names, COUNT(names), at, &x) != 0)
        return -1;
    nj_nest(extra, "at", &x);
    buf_free(&x);
    for (k = 0; k < 4; k++) {
        if (at[k] >= 0) {
            ways++;
            way = k;
        }
    }
    if (ways != 1) {
        nj_say(d, SBX_ERROR, tok, "\"at\" has one of \"stand\", \"final\", \"radial\" and \"position\": left out.");
        return -1;
    }
    for (k = 0; k < 4; k++)
        if (at[4 + k] >= 0 && goes_with[way][k] == '-')
            nj_say(d, SBX_WARN, at[4 + k], "\"%s\" does not go with \"%s\": left out.", names[4 + k], names[way]);
    a->have_alt = nj_number(d, at[5], "\"altitude\"", -2000, 100000, SBX_DEC_NUM, &a->alt_ft) == 0;
    a->have_speed = nj_number(d, at[6], "\"speed\"", 0, 2000, SBX_DEC_NUM, &a->speed_kt) == 0;
    a->have_heading = nj_number(d, at[7], "\"heading\"", 0, 360, SBX_DEC_NUM, &a->heading) == 0;
    if (a->heading <= 0)
        a->heading = 360;
    a->mode = 'N';
    if (way == 1 || way == 2) {
        if (at[4] < 0)
            nj_say(d, SBX_ERROR, tok, "\"distance\" is missing: left out.");
        if (nj_number(d, at[4], "\"distance\"", 0.001, 500, SBX_DEC_NM, &a->at_nm) != 0)
            return -1;
        a->have_heading = 0; /* to the runway, or the field */
    }
    switch (way) {
    case 0:
        a->at = SBX_AT_PARKING;
        a->have_alt = a->have_speed = 0;
        a->mode = 'S';
        bad = nj_text(d, at[0], "\"stand\"", a->at_name, sizeof a->at_name);
        break;
    case 1:
        a->at = SBX_AT_FINAL;
        bad = nj_text(d, at[1], "\"final\"", a->at_name, sizeof a->at_name);
        for (k = 0; a->at_name[k] != '\0'; k++)
            a->at_name[k] = sbxt_up(a->at_name[k]);
        while (a->at_name[0] == '0' && a->at_name[1] != '\0')
            memmove(a->at_name, a->at_name + 1, strlen(a->at_name));
        break;
    case 2:
        a->at = SBX_AT_RADIAL;
        bad = nj_number(d, at[2], "\"radial\"", 0, 360, SBX_DEC_NUM, &v);
        if (bad == 0)
            a->at_bearing = v <= 0 ? 360 : v;
        break;
    default:
        a->at = SBX_AT_POSITION;
        a->have_heading = 0; /* it always is */
        if (!a->have_alt)
            a->mode = 'S';
        sbx_acdef_leave_open(a, (a->have_alt ? 0 : SBX_AC_UNSAID_ALT) | (a->have_speed ? 0 : SBX_AC_UNSAID_SPEED));
        a->resolved = a->have_alt && a->have_speed;
        bad = nj_point(d, at[3], "\"position\"", &a->pos);
        break;
    }
    return bad;
}

static void read_plan(nj_doc *d, int tok, sbx_acdef *a, buf *extra)
{
    static const char *const names[] = {"rules", "from", "to", "altitude", "route", "remarks"};
    int at[6], k;
    double v;
    buf x;
    if (tok < 0)
        return;
    buf_init(&x, NJ_TEXT_MAX);
    if (nj_members(d, tok, "\"plan\"", names, COUNT(names), at, &x) == 0) {
        if (nj_word(d, at[0], "\"rules\"", nf_rules, NF_RULES, &k) == 0)
            a->rules = nf_rule_letters[k];
        else
            a->unsaid |= SBX_AC_UNSAID_RULES;
        nj_text(d, at[1], "\"from\"", a->dep, sizeof a->dep);
        nj_text(d, at[2], "\"to\"", a->arr, sizeof a->arr);
        for (k = 0; k < (int)sizeof a->dep; k++) {
            a->dep[k] = sbxt_up(a->dep[k]);
            a->arr[k] = sbxt_up(a->arr[k]);
        }
        if (nj_number(d, at[3], "\"altitude\" of the plan", 0, 100000, 0, &v) == 0)
            a->cruise_ft = (int)v;
        nj_text(d, at[4], "\"route\"", a->route, sizeof a->route);
        nj_text(d, at[5], "\"remarks\"", a->remarks, sizeof a->remarks);
        nj_nest(extra, "plan", &x);
    }
    buf_free(&x);
}

static void read_do(nj_doc *d, int tok, sbx_acdef *a)
{
    int i;
    char line[SBX_LINE_MAX + 1];
    if (nj_array(d, tok, "\"do\"") != 0)
        return;
    for (i = tok + 1; i < d->t[tok].end; i = d->t[i].end) {
        if (a->ncmd >= SBX_AIR_MAX_DO) {
            nj_say(d, SBX_ERROR, i, "\"do\" can have %u commands: the rest was left out.", SBX_AIR_MAX_DO);
            return;
        }
        if (nj_text(d, i, "a command", line, sizeof line) == 0 && line[0] != '\0')
            sbx_acdef_add_cmd(a, line);
    }
}

/* An entry that is only text: 1. */
static int read_heading(nj_doc *d, int tok, const int *at, int names, const buf *extra, sbx_air *s, int *full)
{
    int k;
    char *text;
    for (k = 0; k < names; k++)
        if (at[k] >= 0 && k != names - 1)
            return 0;
    if (at[names - 1] < 0)
        return 0;
    text = nj_lines(d, at[names - 1], "\"notes\"");
    if (!sbxt_blank(text) || (text != NULL && extra->len > 0)) {
        if (sbx_air_insert_text(s, s->n, text) != 0) {
            *full = 1;
        } else {
            s->e[s->n - 1u].line = nj_line(d, tok);
            s->e[s->n - 1u].extra = nj_extra(extra);
        }
    }
    free(text);
    return 1;
}

static void read_aircraft(nj_doc *d, int tok, sbx_air *s, int *full)
{
    enum { CALLSIGN, TYPE, ENGINE, AT, PLAN, SQUAWK, TRANSPONDER, AFTER, DO, NOTES, COUNT_ };
    static const char *const names[] = {"callsign", "type", "engine", "at", "plan", "squawk", "transponder", "after", "do",
        "notes"};
    static const char *const modes[] = {"normal", "standby"};
    int at[COUNT_], k;
    size_t i;
    char text[24];
    const sbx_type *type;
    sbx_acdef a;
    double v;
    buf x;
    sbx_acdef_init(&a);
    buf_init(&x, NJ_TEXT_MAX);
    where(d, "aircraft", "");
    nj_members(d, tok, "an aircraft", names, COUNT_, at, &x);
    if (read_heading(d, tok, at, COUNT_, &x, s, full))
        goto done;
    if (at[CALLSIGN] < 0) {
        nj_say(d, SBX_ERROR, tok, "it has no \"callsign\": left out.");
        goto done;
    }
    if (nj_text(d, at[CALLSIGN], "\"callsign\"", text, sizeof text) != 0)
        goto done;
    for (i = 0; text[i] != '\0'; i++)
        text[i] = sbxt_up(text[i]);
    if (i < 2 || i > SBX_CALLSIGN_MAX || strspn(text, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") != i) {
        nj_say(d, SBX_ERROR, at[CALLSIGN], "\"callsign\" needs 2 to %u letters or digits: left out.", SBX_CALLSIGN_MAX);
        goto done;
    }
    memcpy(a.callsign, text, i + 1u);
    where(d, "aircraft", a.callsign);
    if (at[TYPE] < 0) {
        nj_say(d, SBX_WARN, tok, "\"type\" is missing: it is a %s.", a.type);
        a.unsaid |= SBX_AC_UNSAID_TYPE;
    } else if (nj_text(d, at[TYPE], "\"type\"", a.type, sizeof a.type) == 0)
        for (i = 0; a.type[i] != '\0'; i++)
            a.type[i] = sbxt_up(a.type[i]);
    type = sbx_type_find(a.type);
    if (type != NULL)
        a.engine = type->engine;
    if (nj_word(d, at[ENGINE], "\"engine\"", nf_engines, NF_ENGINES, &k) == 0)
        a.engine = nf_engine_letters[k];
    else if (type == NULL) {
        if (at[ENGINE] < 0)
            nj_say(d, SBX_WARN, at[TYPE] < 0 ? tok : at[TYPE],
                   "its \"type\" is not known, so say its \"engine\": taken as piston.");
        a.unsaid |= SBX_AC_UNSAID_ENGINE;
    }
    if (read_place(d, at[AT], tok, &a, &x) != 0)
        goto done;
    read_plan(d, at[PLAN], &a, &x);
    if (at[SQUAWK] >= 0) {
        slice q = d->t[at[SQUAWK]].raw;
        if (d->t[at[SQUAWK]].kind != JSON_STRING || q.n != 4 || slice_to_int(q, 0, 9999, &a.squawk) != 0)
            nj_say(d, SBX_ERROR, at[SQUAWK], "\"squawk\" must be four digits in quotes: \"2000\".");
    }
    if (nj_word(d, at[TRANSPONDER], "\"transponder\"", modes, 2, &k) == 0)
        a.mode = k ? 'S' : 'N';
    if (nj_number(d, at[AFTER], "\"after\"", 0, 86400, 0, &v) == 0)
        a.delay_s = (int)v;
    if (at[DO] >= 0)
        read_do(d, at[DO], &a);
    nj_text(d, at[NOTES], "\"notes\"", a.note, sizeof a.note);
    a.extra = nj_extra(&x);
    if (sbx_air_insert(s, s->n, &a) != 0)
        *full = 1;
    else
        s->e[s->n - 1u].line = nj_line(d, tok);
done:
    sbx_acdef_free(&a);
    buf_free(&x);
}

int nf_read_scenario(nj_doc *d, sbx_air *a)
{
    enum { FORMAT, VERSION, TITLE, AIRPORT, BRIEFING, AIRCRAFT, COUNT_ };
    static const char *const names[] = {"format", "version", "title", "airport", "briefing", "aircraft"};
    int at[COUNT_], i, full = 0;
    buf x;
    sbx_air_init(a);
    buf_init(&x, NJ_TEXT_MAX);
    snprintf(d->where, sizeof d->where, "scenario");
    nj_members(d, 0, "it", names, COUNT_, at, &x);
    nj_text(d, at[TITLE], "\"title\"", a->title, sizeof a->title);
    a->briefing = nj_lines(d, at[BRIEFING], "\"briefing\"");
    a->extra = nj_extra(&x);
    buf_free(&x);
    if (at[AIRPORT] >= 0 && d->t[at[AIRPORT]].kind == JSON_OBJECT) {
        if (nf_version_ok(d, at[AIRPORT])) {
            a->own_airport = malloc(sizeof *a->own_airport);
            if (a->own_airport != NULL && nf_read_airport(d, at[AIRPORT], a->own_airport) != 0) {
                free(a->own_airport);
                a->own_airport = NULL;
            }
            if (a->own_airport == NULL) {
                sbx_air_free(a);
                return -1;
            }
            memcpy(a->airport, a->own_airport->icao, sizeof a->airport);
        }
    } else if (nj_text(d, at[AIRPORT], "\"airport\"", a->airport, sizeof a->airport) == 0) {
        for (i = 0; a->airport[i] != '\0'; i++)
            a->airport[i] = sbxt_up(a->airport[i]);
    }
    d->where[0] = '\0';
    if (at[AIRCRAFT] >= 0 && nj_array(d, at[AIRCRAFT], "\"aircraft\"") == 0)
        for (i = at[AIRCRAFT] + 1; i < d->t[at[AIRCRAFT]].end && !full; i = d->t[i].end)
            if (is_object(d, i, "aircraft"))
                read_aircraft(d, i, a, &full);
    d->where[0] = '\0';
    if (full && a->n < SBX_AIR_MAX_ENTRIES) {
        ISSUE_MEMORY(d->is);
        sbx_air_free(a);
        return -1;
    }
    if (full)
        sbx_issue_add(d->is, SBX_ERROR, 0, -1, -1, "There are more than %u aircraft and headings: the rest was left out.",
                      SBX_AIR_MAX_ENTRIES);
    return 0;
}
