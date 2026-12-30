/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A clearance as words: read, written, put together, said (clearance.h). */
#include "sweatbox/clearance.h"

#include <stdio.h>
#include <string.h>

#include "text/sweatbox.h"

#define WORD 24u
#define FT_IN_M 0.3048

static int digit(char c) { return c >= '0' && c <= '9'; }
static int letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static char big(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c; }
static char small(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }
static int blank(char c) { return c == ' ' || c == '\t' || c == ','; }

/* ---- words ------------------------------------------------------------------------------- */

typedef struct {
    const char *p;           /* what is not read yet */
    char w[WORD];            /* the next word, in small letters; "": none is left */
    int cut;                 /* it is longer than that */
    const char *behind;
} words;

static void look(words *t)
{
    size_t n = 0;
    while (blank(*t->p))
        t->p++;
    t->behind = t->p;
    t->cut = 0;
    while (*t->behind != '\0' && !(blank(*t->behind) && !(*t->behind == ',' && n > 0 && digit(t->behind[-1]) && digit(t->behind[1])))) {
        if (*t->behind != ',') { /* "10,000" */
            if (n + 1u < WORD)
                t->w[n++] = small(*t->behind);
            else
                t->cut = 1;
        }
        t->behind++;
    }
    t->w[n] = '\0';
}

static void go_on(words *t)
{
    t->p = t->behind;
    look(t);
}

static int is_one(const char *w, const char *list)
{
    size_t n = strlen(w);
    while (*list != '\0') {
        size_t m = strcspn(list, " ");
        if (m == n && n > 0 && memcmp(list, w, n) == 0)
            return 1;
        list += m + (list[m] == ' ');
    }
    return 0;
}

static int take(words *t, const char *list)
{
    if (!is_one(t->w, list))
        return 0;
    go_on(t);
    return 1;
}

static const char OFF[] = "off none cancel -";

static void copy_big(char *out, size_t cap, const char *z)
{
    size_t n = 0;
    for (; z[n] != '\0' && n + 1u < cap; n++)
        out[n] = big(z[n]);
    out[n] = '\0';
}

/* All figures, at most 6 of them: the number; else -1. */
static int figures(const char *z)
{
    int v = 0;
    size_t n = 0;
    for (; digit(z[n]) && n < 7u; n++)
        v = v * 10 + (z[n] - '0');
    return n == 0 || n > 6u || z[n] != '\0' ? -1 : v;
}

/* ---- values --------------------------------------------------------------------------------- */

static int hundreds_of(double ft) { return (int)(ft / 100.0 + 0.5) * 100; }

int sbx_clr_altitude(const char *word, int hundreds, sbx_clr_alt *out)
{
    char z[WORD];
    size_t n = 0, k = 0;
    int v;
    out->ft = out->metres = 0;
    out->as = SBX_CLR_FEET;
    for (; *word != '\0'; word++)
        if (*word != ',') {
            if (n + 1u >= sizeof z)
                return SBX_CLR_ALTITUDE_WHAT;
            z[n++] = small(*word);
        }
    z[n] = '\0';
    if ((z[0] == 's' || z[0] == 'm') && n == 5u && (v = figures(z + 1)) > 0) { /* S1130: 11300 m */
        out->as = SBX_CLR_METRES;
        out->metres = v * 10;
    } else if (z[0] == 'f' || z[0] == 'a') {
        k = z[0] == 'f' && z[1] == 'l' ? 2 : 1;
        if (n > k + 3u || (v = figures(z + k)) < 1)
            return SBX_CLR_ALTITUDE_WHAT;
        out->as = z[0] == 'f' ? SBX_CLR_LEVEL : SBX_CLR_FEET;
        out->ft = v * 100;
    } else {
        while (digit(z[k]))
            k++;
        if (k == 0 || k > 5u)
            return SBX_CLR_ALTITUDE_WHAT;
        if (is_one(z + k, "m metres meters")) {
            z[k] = '\0';
            out->as = SBX_CLR_METRES;
            out->metres = figures(z);
        } else if (z[k] == '\0' || is_one(z + k, "ft feet")) {
            hundreds = hundreds && z[k] == '\0' && k <= 3u;
            z[k] = '\0';
            out->ft = figures(z) * (hundreds ? 100 : 1);
        } else
            return SBX_CLR_ALTITUDE_WHAT;
    }
    if (out->as == SBX_CLR_METRES)
        out->ft = hundreds_of(out->metres / FT_IN_M);
    if (out->ft < 100 || out->ft > 60000)
        return SBX_CLR_ALTITUDE_WHAT;
    return out->ft % 50 != 0 ? SBX_CLR_ALTITUDE_ODD : SBX_CLR_OK;
}

void sbx_clr_alt_word(const sbx_clr_alt *a, char out[12])
{
    if (a->as == SBX_CLR_METRES)
        snprintf(out, 12, "%dm", a->metres % 100000);
    else if (a->as == SBX_CLR_LEVEL && a->ft % 100 == 0)
        snprintf(out, 12, "FL%d", a->ft / 100 % 1000);
    else
        snprintf(out, 12, "%d", a->ft % 100000);
}

void sbx_clr_alt_text(text_lang lang, const sbx_clr_alt *a, int trans_ft, char *out, size_t cap)
{
    if (a->as == SBX_CLR_METRES)
        text_snprintf(out, cap, TL(lang, sweatbox_clearance_metres), a->metres);
    else if ((a->as == SBX_CLR_LEVEL || (trans_ft > 0 && a->ft > trans_ft)) && a->ft % 100 == 0)
        text_snprintf(out, cap, TL(lang, sweatbox_clearance_level), a->ft / 100);
    else
        text_snprintf(out, cap, TL(lang, sweatbox_clearance_feet), a->ft);
}

static int runway(const char *z, char out[4])
{
    int n = 0, v = 0;
    z += strncmp(z, "rwy", 3) == 0 ? 3 : strncmp(z, "rw", 2) == 0 ? 2 : 0;
    for (; digit(z[n]) && n < 3; n++)
        v = v * 10 + (z[n] - '0');
    if (n < 1 || n > 2 || v < 1 || v > 36 || (z[n] != '\0' && (strchr("lrc", z[n]) == NULL || z[n + 1] != '\0')))
        return -1;
    out[0] = (char)('0' + v / 10);
    out[1] = (char)('0' + v % 10);
    out[2] = big(z[n]);
    out[3] = '\0';
    return 0;
}

/* A name of letters and figures, at least one letter, at most `most` long. */
static int is_name(const char *z, size_t n, size_t most)
{
    size_t i, some = 0;
    for (i = 0; i < n; i++) {
        if (!letter(z[i]) && !digit(z[i]))
            return 0;
        some += (size_t)letter(z[i]);
    }
    return n >= 2u && n <= most && some > 0;
}

static int is_procedure(const char *z) /* "lumi1a", "lumi1a.lumix" */
{
    size_t n = strcspn(z, ".");
    return is_name(z, n, 7) && (z[n] == '\0' || is_name(z + n + 1u, strlen(z + n + 1u), 5));
}

/* One that nothing else can be: letters, a figure, and at most one letter behind it. */
static int looks_like_sid(const char *z)
{
    size_t n = strcspn(z, "."), k = 0;
    while (letter(z[k]))
        k++;
    return is_procedure(z) && k >= 2u && digit(z[k]) && (k + 1u == n || (k + 2u == n && letter(z[k + 1u])));
}

static int mhz(const char *z, int *khz) /* "124.3", "118.175" */
{
    int v = 0, frac = 0, scale = 100;
    size_t n = 0;
    for (; digit(z[n]) && n < 4u; n++)
        v = v * 10 + (z[n] - '0');
    if (n != 3u || (z[n] != '\0' && z[n] != '.'))
        return -1;
    for (n += z[n] == '.'; digit(z[n]) && scale > 0; n++, scale /= 10)
        frac += (z[n] - '0') * scale;
    *khz = v * 1000 + frac;
    return z[n] == '\0' && *khz >= 118000 && *khz < 137000 ? 0 : -1;
}

static int code(const char *z)
{
    return strlen(z) == 4u && strspn(z, "01234567") == 4u ? figures(z) : -1;
}

/* ---- reading -------------------------------------------------------------------------------- */

static const char KEYS[] = "to efc rwy runway sid vectors vector rh hdg heading direct dct own cvia cm climb unr unrestricted xalt xspd expect exp sq squawk "
                           "freq frequency rte route filed asfiled";

static int wrong(sbx_clr_bad *bad, int why, unsigned part, const char *word)
{
    bad->why = why;
    bad->part = part;
    snprintf(bad->word, sizeof bad->word, "%.*s", (int)sizeof bad->word - 1, word);
    return -1;
}

/* The altitude that is next: "5000", "fl 80". */
static int next_altitude(words *t, sbx_clr_alt *a, unsigned part, sbx_clr_bad *bad)
{
    char z[WORD + 2u], was[WORD];
    int why;
    snprintf(was, sizeof was, "%s", t->w);
    if (t->w[0] == '\0')
        return wrong(bad, SBX_CLR_ALTITUDE_MISSING, part, "");
    snprintf(z, sizeof z, "%s", t->w);
    if (is_one(t->w, "fl f a")) {
        go_on(t);
        if (strlen(was) + strlen(t->w) < sizeof z)
            snprintf(z, sizeof z, "%s%.*s", was, (int)(sizeof z - 1u - strlen(was)), t->w);
    }
    why = sbx_clr_altitude(z, 1, a);
    if (why != SBX_CLR_OK)
        return wrong(bad, is_one(z, KEYS) ? SBX_CLR_ALTITUDE_MISSING : why, part, z);
    go_on(t);
    if (a->as == SBX_CLR_FEET)
        (void)take(t, "ft feet");
    return 0;
}

static int next_fixes(words *t, char fix[SBX_CLR_FIXES][SBX_CLR_NAME], unsigned part, sbx_clr_bad *bad)
{
    size_t n = 0;
    (void)take(t, "all at");
    for (; t->w[0] != '\0' && !is_one(t->w, KEYS) && code(t->w) < 0; n++) {
        if (!is_name(t->w, strlen(t->w), SBX_CLR_NAME - 1u))
            return wrong(bad, SBX_CLR_FIX_WHAT, part, t->w);
        if (n == SBX_CLR_FIXES)
            return wrong(bad, SBX_CLR_FIXES_MANY, part, t->w);
        copy_big(fix[n], SBX_CLR_NAME, t->w);
        go_on(t);
    }
    return 0;
}

/* The route is all that is left, or all up to "filed". */
static int the_route(words *t, sbx_clearance *c, sbx_clr_bad *bad)
{
    size_t n = 0;
    while (t->w[0] != '\0') {
        size_t k = (size_t)(t->behind - t->p), i;
        if (is_one(t->w, "filed asfiled")) { /* that is its end: something else may follow */
            go_on(t);
            c->filed = 1;
            break;
        }
        for (i = 0; i < k; i++)
            if ((unsigned char)t->p[i] <= ' ' || (unsigned char)t->p[i] > '~' || t->p[i] == ';')
                return wrong(bad, SBX_CLR_ROUTE_WHAT, SBX_CLR_ROUTE, t->w);
        if (n + k + 2u > sizeof c->route)
            return wrong(bad, SBX_CLR_LONG, SBX_CLR_ROUTE, "");
        if (n > 0)
            c->route[n++] = ' ';
        for (i = 0; i < k; i++)
            if (t->p[i] != ',')
                c->route[n++] = big(t->p[i]);
        c->route[n] = '\0';
        go_on(t);
    }
    return c->filed || n > 0 ? 0 : wrong(bad, SBX_CLR_ROUTE_WHAT, SBX_CLR_ROUTE, "");
}

static int again(const sbx_clearance *c, unsigned part) { return (c->has & part) != 0; }

int sbx_clr_read(const char *line, sbx_clearance *c, sbx_clr_bad *bad)
{
    sbx_clr_bad none;
    words t;
    bad = bad != NULL ? bad : &none;
    memset(bad, 0, sizeof *bad);
    memset(c, 0, sizeof *c);
    c->efc = -1;
    t.p = line;
    look(&t);
    while (t.w[0] != '\0') {
        char key[WORD];
        unsigned part = 0;
        snprintf(key, sizeof key, "%s", t.w);
        if (t.cut && !is_one(key, "rte route"))
            return wrong(bad, SBX_CLR_WORD, 0, key);
        if (is_one(key, "to"))
            part = SBX_CLR_LIMIT;
        else if (is_one(key, "efc"))
            part = SBX_CLR_FURTHER;
        else if (is_one(key, "rwy runway"))
            part = SBX_CLR_RUNWAY;
        else if (is_one(key, "sid vectors vector rh hdg heading direct dct own") || (code(key) < 0 && !is_one(key, KEYS) && looks_like_sid(key)))
            part = SBX_CLR_DEPARTURE;
        else if (is_one(key, "cvia cm climb unr unrestricted"))
            part = SBX_CLR_ALTITUDE;
        else if (is_one(key, "xalt"))
            part = SBX_CLR_NO_ALTS;
        else if (is_one(key, "xspd"))
            part = SBX_CLR_NO_SPEEDS;
        else if (is_one(key, "expect exp"))
            part = SBX_CLR_EXPECT;
        else if (is_one(key, "sq squawk") || code(key) >= 0)
            part = SBX_CLR_SQUAWK;
        else if (is_one(key, "freq frequency"))
            part = SBX_CLR_FREQUENCY;
        else if (is_one(key, "rte route filed asfiled"))
            part = SBX_CLR_ROUTE;
        else
            return wrong(bad, SBX_CLR_WORD, 0, key);
        if (again(c, part))
            return wrong(bad, SBX_CLR_TWICE, part, key);
        c->has |= part;
        if (is_one(key, KEYS) && !is_one(key, "filed asfiled"))
            go_on(&t);
        switch (part) {
        case SBX_CLR_LIMIT:
            if (take(&t, "off none destination dest"))
                break;
            if (!is_name(t.w, strlen(t.w), SBX_CLR_NAME - 1u) || is_one(t.w, KEYS))
                return wrong(bad, SBX_CLR_LIMIT_WHAT, part, t.w);
            copy_big(c->limit, sizeof c->limit, t.w);
            go_on(&t);
            break;
        case SBX_CLR_FURTHER: {
            char z[WORD];
            size_t n = 0, i;
            if (take(&t, OFF))
                break;
            for (i = 0; t.w[i] != '\0'; i++)
                if (t.w[i] != ':' && !(t.w[i] == 'z' && t.w[i + 1u] == '\0'))
                    z[n++] = t.w[i];
            z[n] = '\0';
            c->efc = n == 4u ? figures(z) : -1;
            if (c->efc < 0 || c->efc > 2359 || c->efc % 100 > 59)
                return wrong(bad, SBX_CLR_TIME, part, t.w);
            go_on(&t);
            break;
        }
        case SBX_CLR_RUNWAY:
            if (take(&t, OFF))
                break;
            if (runway(t.w, c->runway) != 0)
                return wrong(bad, SBX_CLR_RUNWAY_WHAT, part, t.w);
            go_on(&t);
            break;
        case SBX_CLR_DEPARTURE:
            if (is_one(key, "vectors vector"))
                c->by = SBX_CLR_BY_VECTORS;
            else if (is_one(key, "rh"))
                c->by = SBX_CLR_BY_RUNWAY_HEADING;
            else if (is_one(key, "own"))
                c->by = SBX_CLR_BY_ITSELF;
            else if (is_one(key, "hdg heading")) {
                int v = strlen(t.w) <= 3u ? figures(t.w) : -1;
                if (v < 0 || v > 360)
                    return wrong(bad, SBX_CLR_HEADING_WHAT, part, t.w);
                c->by = SBX_CLR_BY_HEADING;
                c->heading = v == 0 ? 360 : v;
                go_on(&t);
                c->turn = take(&t, "l left") ? -1 : take(&t, "r right") ? 1 : 0;
            } else if (is_one(key, "direct dct")) {
                if (!is_name(t.w, strlen(t.w), SBX_CLR_NAME - 1u) || is_one(t.w, KEYS))
                    return wrong(bad, SBX_CLR_DIRECT_WHAT, part, t.w);
                c->by = SBX_CLR_BY_DIRECT;
                copy_big(c->direct, sizeof c->direct, t.w);
                go_on(&t);
            } else {
                if (!is_procedure(t.w) || is_one(t.w, KEYS))
                    return wrong(bad, SBX_CLR_SID_WHAT, part, t.w);
                c->by = SBX_CLR_BY_SID;
                copy_big(c->sid, sizeof c->sid, t.w);
                go_on(&t);
            }
            break;
        case SBX_CLR_ALTITUDE:
            c->up = is_one(key, "cvia") ? SBX_CLR_VIA : is_one(key, "cm") ? SBX_CLR_MAINTAIN : is_one(key, "climb") ? SBX_CLR_CLIMB : SBX_CLR_UNRESTRICTED;
            if ((c->up != SBX_CLR_VIA || digit(t.w[0]) || is_one(t.w, "fl") || sbx_clr_altitude(t.w, 1, &c->alt) == SBX_CLR_OK) &&
                next_altitude(&t, &c->alt, part, bad) != 0)
                return -1;
            if (c->alt.ft == 0) /* what was looked at was none */
                memset(&c->alt, 0, sizeof c->alt);
            break;
        case SBX_CLR_NO_ALTS:
            if (next_fixes(&t, c->no_alt, part, bad) != 0)
                return -1;
            break;
        case SBX_CLR_NO_SPEEDS:
            if (next_fixes(&t, c->no_speed, part, bad) != 0)
                return -1;
            break;
        case SBX_CLR_EXPECT:
            if (take(&t, OFF))
                break;
            if (next_altitude(&t, &c->expect, part, bad) != 0) {
                bad->why = SBX_CLR_EXPECT_WHAT;
                return -1;
            }
            if (digit(t.w[0]) && code(t.w) < 0) {
                size_t n = strspn(t.w, "0123456789");
                int min = 0, more = is_one(t.w + n, "min mins minutes");
                if (t.w[n] == '\0' || more) {
                    t.w[n] = '\0';
                    min = figures(t.w);
                }
                if (min < 1 || min > 60)
                    return wrong(bad, SBX_CLR_MINUTES, part, t.w);
                c->expect_min = min;
                go_on(&t);
                if (!more)
                    (void)take(&t, "min mins minutes minute");
            }
            break;
        case SBX_CLR_SQUAWK:
            c->squawk = code(t.w);
            if (c->squawk < 0)
                return wrong(bad, SBX_CLR_SQUAWK_WHAT, part, t.w);
            if (sbx_code_kind(c->squawk) == SBX_CODE_EMERGENCY)
                return wrong(bad, SBX_CLR_SQUAWK_EMERGENCY, part, t.w);
            go_on(&t);
            break;
        case SBX_CLR_FREQUENCY:
            if (take(&t, OFF))
                break;
            if (mhz(t.w, &c->khz) != 0)
                return wrong(bad, SBX_CLR_FREQUENCY_WHAT, part, t.w);
            go_on(&t);
            break;
        default:
            if (the_route(&t, c, bad) != 0)
                return -1;
            break;
        }
    }
    return 0;
}

void sbx_clr_why(text_lang l, const sbx_clr_bad *bad, char *out, size_t cap)
{
    const char *w = bad->word;
    switch (bad->why) {
    case SBX_CLR_TWICE: text_snprintf(out, cap, TL(l, sweatbox_clearance_bad_twice), w); break;
    case SBX_CLR_LIMIT_WHAT: text_snprintf(out, cap, "%s", TL(l, sweatbox_clearance_bad_limit)); break;
    case SBX_CLR_TIME: text_snprintf(out, cap, "%s", TL(l, sweatbox_clearance_bad_time)); break;
    case SBX_CLR_RUNWAY_WHAT: text_snprintf(out, cap, "%s", TL(l, sweatbox_clearance_bad_runway)); break;
    case SBX_CLR_SID_WHAT: text_snprintf(out, cap, "%s", TL(l, sweatbox_clearance_bad_sid)); break;
    case SBX_CLR_HEADING_WHAT: text_snprintf(out, cap, "%s", TL(l, sweatbox_clearance_bad_heading)); break;
    case SBX_CLR_DIRECT_WHAT: text_snprintf(out, cap, "%s", TL(l, sweatbox_clearance_bad_direct)); break;
    case SBX_CLR_ALTITUDE_WHAT: text_snprintf(out, cap, TL(l, sweatbox_clearance_bad_altitude), w); break;
    case SBX_CLR_ALTITUDE_ODD: text_snprintf(out, cap, TL(l, sweatbox_clearance_bad_altitude_odd), w); break;
    case SBX_CLR_ALTITUDE_MISSING: text_snprintf(out, cap, "%s", TL(l, sweatbox_clearance_bad_altitude_missing)); break;
    case SBX_CLR_FIX_WHAT: text_snprintf(out, cap, TL(l, sweatbox_clearance_bad_fix), w); break;
    case SBX_CLR_FIXES_MANY: text_snprintf(out, cap, TL(l, sweatbox_clearance_bad_fixes), (int)SBX_CLR_FIXES); break;
    case SBX_CLR_EXPECT_WHAT: text_snprintf(out, cap, "%s", TL(l, sweatbox_clearance_bad_expect)); break;
    case SBX_CLR_MINUTES: text_snprintf(out, cap, "%s", TL(l, sweatbox_clearance_bad_minutes)); break;
    case SBX_CLR_SQUAWK_WHAT: text_snprintf(out, cap, "%s", TL(l, sweatbox_clearance_bad_squawk)); break;
    case SBX_CLR_SQUAWK_EMERGENCY: text_snprintf(out, cap, TL(l, sweatbox_clearance_bad_emergency), w); break;
    case SBX_CLR_FREQUENCY_WHAT: text_snprintf(out, cap, "%s", TL(l, sweatbox_clearance_bad_frequency)); break;
    case SBX_CLR_ROUTE_WHAT: text_snprintf(out, cap, "%s", TL(l, sweatbox_clearance_bad_route)); break;
    case SBX_CLR_LONG: text_snprintf(out, cap, TL(l, sweatbox_clearance_bad_long), (int)SBX_CLR_ROUTE_MAX); break;
    case SBX_CLR_SID_RUNWAY: text_snprintf(out, cap, TL(l, sweatbox_fms_not_for_runway), w, bad->runway); break;
    default: text_snprintf(out, cap, TL(l, sweatbox_clearance_bad_word), w); break;
    }
}

/* ---- writing ---------------------------------------------------------------------------------- */

typedef struct {
    char *p;
    size_t n, cap;
    int over;
} line;

static void put(line *o, const char *key, const char *value)
{
    size_t k = strlen(key), v = strlen(value);
    if (o->n + k + v + 3u > o->cap) {
        o->over = 1;
        return;
    }
    if (o->n > 0)
        o->p[o->n++] = ' ';
    memcpy(o->p + o->n, key, k);
    o->n += k;
    if (v > 0) {
        if (k > 0)
            o->p[o->n++] = ' ';
        memcpy(o->p + o->n, value, v);
        o->n += v;
    }
    o->p[o->n] = '\0';
}

static void put_fixes(line *o, const char *key, const char fix[SBX_CLR_FIXES][SBX_CLR_NAME])
{
    size_t i;
    put(o, key, "");
    for (i = 0; i < SBX_CLR_FIXES && fix[i][0] != '\0'; i++)
        put(o, fix[i], "");
}

int sbx_clr_write(const sbx_clearance *c, char *out, size_t cap)
{
    line o;
    char z[16];
    memset(&o, 0, sizeof o);
    o.p = out;
    o.cap = cap;
    if (cap == 0)
        return -1;
    out[0] = '\0';
    if (c->has & SBX_CLR_LIMIT)
        put(&o, "to", c->limit[0] != '\0' ? c->limit : "off");
    if (c->has & SBX_CLR_FURTHER) {
        snprintf(z, sizeof z, "%04d", c->efc % 10000);
        put(&o, "efc", c->efc >= 0 ? z : "off");
    }
    if (c->has & SBX_CLR_RUNWAY)
        put(&o, "rwy", c->runway[0] != '\0' ? c->runway : "off");
    if (c->has & SBX_CLR_DEPARTURE)
        switch (c->by) {
        case SBX_CLR_BY_SID: put(&o, "sid", c->sid); break;
        case SBX_CLR_BY_VECTORS: put(&o, "vectors", ""); break;
        case SBX_CLR_BY_RUNWAY_HEADING: put(&o, "rh", ""); break;
        case SBX_CLR_BY_HEADING:
            snprintf(z, sizeof z, "%03d", c->heading % 1000);
            put(&o, "hdg", z);
            if (c->turn != 0)
                put(&o, c->turn < 0 ? "left" : "right", "");
            break;
        case SBX_CLR_BY_DIRECT: put(&o, "direct", c->direct); break;
        default: put(&o, "own", ""); break;
        }
    if (c->has & SBX_CLR_ALTITUDE) {
        z[0] = '\0';
        if (c->alt.ft > 0)
            sbx_clr_alt_word(&c->alt, z);
        put(&o, c->up == SBX_CLR_VIA ? "cvia" : c->up == SBX_CLR_MAINTAIN ? "cm" : "unr", z);
    }
    if (c->has & SBX_CLR_NO_ALTS)
        put_fixes(&o, "xalt", c->no_alt);
    if (c->has & SBX_CLR_NO_SPEEDS)
        put_fixes(&o, "xspd", c->no_speed);
    if (c->has & SBX_CLR_EXPECT) {
        if (c->expect.ft > 0) {
            sbx_clr_alt_word(&c->expect, z);
            put(&o, "expect", z);
            if (c->expect_min > 0) {
                snprintf(z, sizeof z, "%d", c->expect_min % 100);
                put(&o, "", z);
            }
        } else
            put(&o, "expect", "off");
    }
    if (c->has & SBX_CLR_SQUAWK) {
        snprintf(z, sizeof z, "%04d", c->squawk % 10000);
        put(&o, "sq", z);
    }
    if (c->has & SBX_CLR_FREQUENCY) {
        int frac = c->khz % 1000;
        snprintf(z, sizeof z, frac % 100 == 0 ? "%d.%d" : "%d.%03d", c->khz / 1000 % 1000, frac % 100 == 0 ? frac / 100 : frac);
        put(&o, "freq", c->khz > 0 ? z : "off");
    }
    if (c->has & SBX_CLR_ROUTE) {
        put(&o, "rte", c->route);
        if (c->filed)
            put(&o, "filed", "");
    }
    if (o.over)
        out[0] = '\0';
    return o.over ? -1 : 0;
}

/* ---- two of them ------------------------------------------------------------------------------- */

void sbx_clr_merge(sbx_clearance *b, const sbx_clearance *now)
{
    unsigned has = now->has;
    if (has & SBX_CLR_LIMIT) {
        memcpy(b->limit, now->limit, sizeof b->limit);
        b->efc = -1; /* that was for the other one */
        b->has &= ~(unsigned)SBX_CLR_FURTHER;
    }
    if (has & SBX_CLR_FURTHER)
        b->efc = now->efc;
    if (has & SBX_CLR_RUNWAY)
        memcpy(b->runway, now->runway, sizeof b->runway);
    if (has & SBX_CLR_DEPARTURE) {
        b->by = now->by;
        memcpy(b->sid, now->sid, sizeof b->sid);
        b->heading = now->heading;
        b->turn = now->turn;
        memcpy(b->direct, now->direct, sizeof b->direct);
    }
    if (has & SBX_CLR_ALTITUDE) { /* a new one brings back what was cancelled: Doc 4444, 6.3.2.4 */
        b->up = now->up;
        b->alt = now->alt;
        b->has &= ~(unsigned)(SBX_CLR_NO_ALTS | SBX_CLR_NO_SPEEDS);
    }
    if (has & SBX_CLR_NO_ALTS)
        memcpy(b->no_alt, now->no_alt, sizeof b->no_alt);
    if (has & SBX_CLR_NO_SPEEDS)
        memcpy(b->no_speed, now->no_speed, sizeof b->no_speed);
    if (has & SBX_CLR_EXPECT) {
        b->expect = now->expect;
        b->expect_min = now->expect_min;
    }
    if (has & SBX_CLR_SQUAWK)
        b->squawk = now->squawk;
    if (has & SBX_CLR_FREQUENCY)
        b->khz = now->khz;
    if (has & SBX_CLR_ROUTE) {
        b->filed = now->filed;
        memcpy(b->route, now->route, sizeof b->route);
    }
    b->has |= has;
    if (b->limit[0] == '\0') { /* what takes away has done so */
        b->has &= ~(unsigned)(SBX_CLR_LIMIT | SBX_CLR_FURTHER);
        b->efc = -1;
    }
    if (b->efc < 0)
        b->has &= ~(unsigned)SBX_CLR_FURTHER;
    if (b->runway[0] == '\0')
        b->has &= ~(unsigned)SBX_CLR_RUNWAY;
    if (b->expect.ft == 0)
        b->has &= ~(unsigned)SBX_CLR_EXPECT;
    if (b->khz == 0)
        b->has &= ~(unsigned)SBX_CLR_FREQUENCY;
}

static int same_alt(const sbx_clr_alt *a, const sbx_clr_alt *b) { return a->ft == b->ft; }

void sbx_clr_changes(const sbx_clearance *b, sbx_clearance *now)
{
    const unsigned limit = SBX_CLR_LIMIT | SBX_CLR_FURTHER, up = SBX_CLR_ALTITUDE | SBX_CLR_NO_ALTS | SBX_CLR_NO_SPEEDS;
    unsigned out = 0, both = b->has & now->has;
    if ((b->has & limit) == (now->has & limit) && strcmp(b->limit, now->limit) == 0 && b->efc == now->efc)
        out |= limit;
    if ((both & SBX_CLR_RUNWAY) && strcmp(b->runway, now->runway) == 0)
        out |= SBX_CLR_RUNWAY;
    if ((both & SBX_CLR_DEPARTURE) && b->by == now->by && strcmp(b->sid, now->sid) == 0 && b->heading == now->heading && b->turn == now->turn &&
        strcmp(b->direct, now->direct) == 0)
        out |= SBX_CLR_DEPARTURE;
    if ((b->has & up) == (now->has & up) && b->up == now->up && same_alt(&b->alt, &now->alt) && memcmp(b->no_alt, now->no_alt, sizeof b->no_alt) == 0 &&
        memcmp(b->no_speed, now->no_speed, sizeof b->no_speed) == 0)
        out |= up;
    if ((both & SBX_CLR_EXPECT) && same_alt(&b->expect, &now->expect) && b->expect_min == now->expect_min)
        out |= SBX_CLR_EXPECT;
    if ((both & SBX_CLR_SQUAWK) && b->squawk == now->squawk)
        out |= SBX_CLR_SQUAWK;
    if ((both & SBX_CLR_FREQUENCY) && b->khz == now->khz)
        out |= SBX_CLR_FREQUENCY;
    if ((both & SBX_CLR_ROUTE) && b->filed == now->filed && strcmp(b->route, now->route) == 0)
        out |= SBX_CLR_ROUTE;
    now->has &= ~out;
}

/* ---- whose words ---------------------------------------------------------------------------------- */

static int begins(const char *icao, const char *list)
{
    while (*list != '\0') {
        size_t m = strcspn(list, " ");
        if (strncmp(icao, list, m) == 0)
            return 1;
        list += m + (list[m] == ' ');
    }
    return 0;
}

int sbx_clr_words(const char *icao) /* as in speedlaw.c, and Canada */
{
    return begins(icao, "K PA PF PO PP PH PG TJ TI C") ? SBX_CLR_US : SBX_CLR_ICAO;
}

int sbx_clr_trans_ft(const char *icao) { return sbx_clr_words(icao) == SBX_CLR_US ? 18000 : 0; }

int sbx_clr_climb_cancels(const char *icao) { return sbx_clr_words(icao) == SBX_CLR_US || begins(icao, "EG"); }

/* ---- said -------------------------------------------------------------------------------------------- */

typedef struct {
    text_lang lang;
    int us, trans_ft;
    char *out;
    size_t cap;
} saying;

static void and_then(saying *s, const char *phrase)
{
    char was[600];
    if (s->out[0] == '\0') {
        snprintf(s->out, s->cap, "%s", phrase);
        return;
    }
    snprintf(was, sizeof was, "%s", s->out);
    text_snprintf(s->out, s->cap, TL(s->lang, sweatbox_clearance_join), was, phrase);
}

#define US_OR_ICAO(s, key) ((s)->us ? TL((s)->lang, sweatbox_clearance_say_us_##key) : TL((s)->lang, sweatbox_clearance_say_icao_##key))

static void say_limit(saying *s, const sbx_clearance *c, const char *dest)
{
    char z[120];
    const char *to = (c->has & SBX_CLR_LIMIT) && c->limit[0] != '\0' ? c->limit : dest;
    if (to[0] == '\0')
        return;
    text_snprintf(z, sizeof z, TL(s->lang, sweatbox_clearance_say_limit), to);
    and_then(s, z);
}

static void say_departure(saying *s, const sbx_clearance *c)
{
    char z[120], name[8];
    const char *dot = strchr(c->sid, '.');
    if (c->has & SBX_CLR_DEPARTURE) {
        z[0] = '\0';
        switch (c->by) {
        case SBX_CLR_BY_SID:
            snprintf(name, sizeof name, "%.*s", (int)strcspn(c->sid, "."), c->sid);
            if (dot != NULL)
                text_snprintf(z, sizeof z, TL(s->lang, sweatbox_clearance_say_sid_transition), name, dot + 1);
            else
                text_snprintf(z, sizeof z, TL(s->lang, sweatbox_clearance_say_sid), name);
            break;
        case SBX_CLR_BY_VECTORS: snprintf(z, sizeof z, "%s", TL(s->lang, sweatbox_clearance_say_vectors)); break;
        case SBX_CLR_BY_RUNWAY_HEADING: snprintf(z, sizeof z, "%s", US_OR_ICAO(s, runway_heading)); break;
        case SBX_CLR_BY_HEADING:
            text_snprintf(z, sizeof z, c->turn < 0 ? TL(s->lang, sweatbox_clearance_say_heading_left) : c->turn > 0 ? TL(s->lang, sweatbox_clearance_say_heading_right)
                                                                                                          : TL(s->lang, sweatbox_clearance_say_heading), c->heading);
            break;
        case SBX_CLR_BY_DIRECT: text_snprintf(z, sizeof z, TL(s->lang, sweatbox_clearance_say_direct), c->direct); break;
        case SBX_CLR_BY_ITSELF: snprintf(z, sizeof z, "%s", TL(s->lang, sweatbox_clearance_say_own)); break;
        default: break;
        }
        and_then(s, z);
    }
    if ((c->has & SBX_CLR_RUNWAY) && c->runway[0] != '\0') {
        text_snprintf(z, sizeof z, TL(s->lang, sweatbox_clearance_say_runway), c->runway);
        and_then(s, z);
    }
}

static void say_route(saying *s, const sbx_clearance *c, int whole)
{
    char z[SBX_CLR_ROUTE_MAX + 100u];
    if (!(c->has & SBX_CLR_ROUTE)) {
        if (whole)
            and_then(s, US_OR_ICAO(s, filed));
        return;
    }
    if (c->route[0] == '\0')
        and_then(s, US_OR_ICAO(s, filed));
    else {
        text_snprintf(z, sizeof z, c->filed ? US_OR_ICAO(s, route_filed) : TL(s->lang, sweatbox_clearance_say_route), c->route);
        and_then(s, z);
    }
}

static void names(const char fix[SBX_CLR_FIXES][SBX_CLR_NAME], char *out, size_t cap)
{
    size_t i, n = 0;
    out[0] = '\0';
    for (i = 0; i < SBX_CLR_FIXES && fix[i][0] != '\0' && n < cap; i++)
        n += (size_t)snprintf(out + n, cap - n, i > 0 ? ", %s" : "%s", fix[i]);
}

static void say_altitude(saying *s, const sbx_clearance *c, int sid)
{
    char z[160], alt[40], at[80];
    if (c->has & SBX_CLR_ALTITUDE) {
        sbx_clr_alt_text(s->lang, &c->alt, s->trans_ft, alt, sizeof alt);
        if (c->up == SBX_CLR_VIA && c->alt.ft == 0)
            snprintf(z, sizeof z, "%s", TL(s->lang, sweatbox_clearance_say_via));
        else
            text_snprintf(z, sizeof z, c->up == SBX_CLR_VIA ? US_OR_ICAO(s, via_to) : c->up == SBX_CLR_MAINTAIN ? US_OR_ICAO(s, maintain)
                                                                                                             : TL(s->lang, sweatbox_clearance_say_unrestricted), alt);
        and_then(s, z);
    }
    if (c->has & SBX_CLR_NO_ALTS) {
        names(c->no_alt, at, sizeof at);
        if (at[0] != '\0')
            text_snprintf(z, sizeof z, TL(s->lang, sweatbox_clearance_say_no_altitudes_at), at);
        else
            snprintf(z, sizeof z, "%s", US_OR_ICAO(s, no_altitudes));
        and_then(s, z);
    } else if ((c->has & SBX_CLR_ALTITUDE) && c->up == SBX_CLR_MAINTAIN && !s->us && sid)
        and_then(s, TL(s->lang, sweatbox_clearance_say_icao_no_altitudes));
    if (c->has & SBX_CLR_NO_SPEEDS) {
        names(c->no_speed, at, sizeof at);
        if (at[0] != '\0')
            text_snprintf(z, sizeof z, TL(s->lang, sweatbox_clearance_say_no_speeds_at), at);
        else
            snprintf(z, sizeof z, "%s", TL(s->lang, sweatbox_clearance_say_no_speeds));
        and_then(s, z);
    }
    if ((c->has & SBX_CLR_EXPECT) && c->expect.ft > 0) {
        sbx_clr_alt_text(s->lang, &c->expect, s->trans_ft, alt, sizeof alt);
        if (c->expect_min > 0)
            text_snprintf(z, sizeof z, TNL(s->lang, sweatbox_clearance_say_expect_minutes, c->expect_min), alt, c->expect_min);
        else
            text_snprintf(z, sizeof z, TL(s->lang, sweatbox_clearance_say_expect), alt);
        and_then(s, z);
    }
}

static void say_codes(saying *s, const sbx_clearance *c)
{
    char z[120];
    int i;
    for (i = 0; i < 2; i++) { /* the FAA's order has the frequency in front of the code, ICAO's the code first */
        if ((i == 0) == !s->us && (c->has & SBX_CLR_SQUAWK)) {
            text_snprintf(z, sizeof z, TL(s->lang, sweatbox_clearance_say_squawk), c->squawk);
            and_then(s, z);
        }
        if ((i == 0) == (s->us != 0) && (c->has & SBX_CLR_FREQUENCY) && c->khz > 0) {
            text_snprintf(z, sizeof z, US_OR_ICAO(s, frequency), c->khz / 1000, c->khz % 1000);
            and_then(s, z);
        }
    }
    if ((c->has & SBX_CLR_FURTHER) && c->efc >= 0) {
        text_snprintf(z, sizeof z, TL(s->lang, sweatbox_clearance_say_further), c->efc);
        and_then(s, z);
    }
}

void sbx_clr_say(text_lang lang, const sbx_clearance *c, int whose, int trans_ft, const char *dest, int whole, int sid, char *out, size_t cap)
{
    saying s;
    s.lang = lang;
    s.us = whose == SBX_CLR_US;
    s.trans_ft = trans_ft;
    s.out = out;
    s.cap = cap;
    out[0] = '\0';
    say_limit(&s, c, dest);
    say_departure(&s, c);
    say_route(&s, c, whole);
    say_altitude(&s, c, sid);
    say_codes(&s, c);
}

void sbx_clr_short(text_lang lang, const sbx_clearance *c, int trans_ft, char *out, size_t cap)
{
    saying s;
    char z[120], alt[40];
    s.lang = lang;
    s.us = 0;
    s.trans_ft = trans_ft;
    s.out = out;
    s.cap = cap;
    out[0] = '\0';
    if ((c->has & SBX_CLR_LIMIT) && c->limit[0] != '\0') {
        text_snprintf(z, sizeof z, TL(lang, sweatbox_clearance_short_limit), c->limit);
        and_then(&s, z);
    }
    if (c->has & SBX_CLR_DEPARTURE) {
        switch (c->by) {
        case SBX_CLR_BY_SID: and_then(&s, c->sid); break;
        case SBX_CLR_BY_VECTORS: and_then(&s, TL(lang, sweatbox_clearance_short_vectors)); break;
        case SBX_CLR_BY_RUNWAY_HEADING: and_then(&s, TL(lang, sweatbox_clearance_short_runway_heading)); break;
        case SBX_CLR_BY_HEADING:
            text_snprintf(z, sizeof z, TL(lang, sweatbox_clearance_short_heading), c->heading);
            and_then(&s, z);
            break;
        case SBX_CLR_BY_DIRECT:
            text_snprintf(z, sizeof z, TL(lang, sweatbox_clearance_short_direct), c->direct);
            and_then(&s, z);
            break;
        default: and_then(&s, TL(lang, sweatbox_clearance_short_own)); break;
        }
    } else if (!(c->has & SBX_CLR_ROUTE) || c->filed)
        and_then(&s, TL(lang, sweatbox_clearance_short_filed));
    if (c->has & SBX_CLR_ALTITUDE) {
        sbx_clr_alt_text(lang, &c->alt, trans_ft, alt, sizeof alt);
        if (c->up == SBX_CLR_VIA && c->alt.ft == 0)
            and_then(&s, TL(lang, sweatbox_clearance_short_via));
        else {
            text_snprintf(z, sizeof z, c->up == SBX_CLR_VIA ? TL(lang, sweatbox_clearance_short_via_to) : c->up == SBX_CLR_MAINTAIN ? TL(lang, sweatbox_clearance_short_maintain)
                                                                                                                       : TL(lang, sweatbox_clearance_short_unrestricted), alt);
            and_then(&s, z);
        }
    }
    if (c->has & SBX_CLR_SQUAWK) {
        snprintf(z, sizeof z, "%04d", c->squawk % 10000);
        and_then(&s, z);
    }
}

/* ---- squawk codes --------------------------------------------------------------------------------------- */

int sbx_code_kind(int c)
{
    switch (c) {
    case 7500: case 7600: case 7700: return SBX_CODE_EMERGENCY;
    case 1200: case 7000: return SBX_CODE_VFR;
    case 1000: case 2000: return SBX_CODE_SHARED;
    default: return SBX_CODE_FREE;
    }
}

int sbx_code_free(const int *used, size_t n, unsigned seed)
{
    unsigned i, v = seed * 2654435761u >> 7;
    for (i = 0; i < 4096u; i++, v += 1237u) { /* odd: comes past all of them */
        unsigned x = v & 4095u, a = x >> 9, b = x >> 6 & 7u, last = x & 63u;
        int is = (int)(a * 1000u + b * 100u + (last >> 3) * 10u + (last & 7u));
        size_t k = 0;
        if (a == 0 || a == 7u || last == 0 || (a == 1u && b == 2u)) /* not 12xx, 75xx to 77xx, and none for a whole group: 4300 */
            continue;
        while (k < n && used[k] != is)
            k++;
        if (k == n)
            return is;
    }
    return 0;
}
