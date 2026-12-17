/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Aircraft types (acdata.h). */
#include "nas/acdata.h"

#include <stdlib.h>
#include <string.h>

#include "core/json.h"

/* ---- the table ---------------------------------------------------------------------------- */

static int cmp_type(const void *a, const void *b)
{
    return strcmp(((const nas_actype *)a)->type, ((const nas_actype *)b)->type);
}

static nas_actype *find_or_add(nas_acdata *d, const char *type)
{
    size_t lo = 0, hi = d->n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2u;
        int c = strcmp(d->t[mid].type, type);
        if (c == 0)
            return &d->t[mid];
        if (c < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    if (d->n == d->cap) {
        size_t cap = d->cap ? d->cap * 2u : 64u;
        nas_actype *p = realloc(d->t, cap * sizeof *p);
        if (p == NULL)
            return NULL;
        d->t = p;
        d->cap = cap;
    }
    memmove(&d->t[lo + 1u], &d->t[lo], (d->n - lo) * sizeof *d->t);
    memset(&d->t[lo], 0, sizeof d->t[lo]);
    memcpy(d->t[lo].type, type, strlen(type) + 1u);
    d->n++;
    return &d->t[lo];
}

void nas_acdata_free(nas_acdata *d)
{
    free(d->t);
    memset(d, 0, sizeof *d);
}

void nas_actype_of(const char *aircraft, char out[8])
{
    const char *p = aircraft ? aircraft : "";
    size_t k = 0;
    /* a one-letter prefix ("H/", "T/") goes, then everything from the first '/' */
    if (p[0] && p[1] == '/')
        p += 2;
    while (p[k] && p[k] != '/' && p[k] != ' ' && k < 7u)
        k++;
    if (p[k] && p[k] != '/' && p[k] != ' ') {
        out[0] = '\0'; /* longer than a designator */
        return;
    }
    memcpy(out, p, k);
    out[k] = '\0';
    for (k = 0; out[k]; k++)
        if (out[k] >= 'a' && out[k] <= 'z')
            out[k] = (char)(out[k] - 32);
}

const nas_actype *nas_acdata_find(const nas_acdata *d, const char *aircraft)
{
    char type[8];
    nas_actype key;
    nas_actype_of(aircraft, type);
    if (type[0] == '\0' || d->n == 0)
        return NULL;
    memcpy(key.type, type, sizeof key.type);
    return bsearch(&key, d->t, d->n, sizeof *d->t, cmp_type);
}

/* ---- the documents ------------------------------------------------------------------------- */

static int str_of(const json_tok *t, int obj, const char *key, char *out, size_t cap)
{
    int i = json_get(t, obj, key);
    out[0] = '\0';
    if (i < 0 || t[i].kind != JSON_STRING || json_string(&t[i], out, cap) != 0) {
        out[0] = '\0';
        return -1;
    }
    return 0;
}

static int upper_letter(const char *s, const char *allowed)
{
    char c = s[0] >= 'a' && s[0] <= 'z' ? (char)(s[0] - 32) : s[0];
    return c && s[1] == '\0' && strchr(allowed, c) != NULL ? c : 0;
}

static int load(nas_acdata *d, const char *json, size_t n, int cwt)
{
    json_tok *t;
    int nt, cap = (int)(n / 2u + 8u), i, k, e;
    if (n > (64u << 20) || (t = malloc((size_t)cap * sizeof *t)) == NULL)
        return -1;
    nt = json_parse(slice_make(json, n), t, cap);
    if (nt <= 0 || t[0].kind != JSON_ARRAY) {
        free(t);
        return -1;
    }
    for (i = 0, e = 1; i < t[0].size; i++, e = t[e].end) {
        char type[16], v[16];
        nas_actype *x;
        if (t[e].kind != JSON_OBJECT)
            continue;
        if (str_of(t, e, cwt ? "typeCode" : "Designator", type, sizeof type) != 0 || type[0] == '\0' ||
            strlen(type) > 7u)
            continue;
        for (k = 0; type[k]; k++)
            if (type[k] >= 'a' && type[k] <= 'z')
                type[k] = (char)(type[k] - 32);
        if ((x = find_or_add(d, type)) == NULL) {
            free(t);
            return -1;
        }
        if (cwt) {
            if (str_of(t, e, "cwtCode", v, sizeof v) == 0 && upper_letter(v, "ABCDEFGHI"))
                x->cwt = (char)upper_letter(v, "ABCDEFGHI");
            if (str_of(t, e, "weightCode", v, sizeof v) == 0 && upper_letter(v, "JHLS"))
                x->weight = (char)upper_letter(v, "JHLS");
        } else {
            if (str_of(t, e, "WTC", v, sizeof v) == 0 && upper_letter(v, "JHML"))
                x->wtc = (char)upper_letter(v, "JHML");
            if (str_of(t, e, "EngineType", v, sizeof v) == 0)
                x->engine = nas_engine_type(v);
        }
    }
    free(t);
    return 0;
}

static int ieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a >= 'a' && *a <= 'z' ? (char)(*a - 32) : *a;
        char y = *b >= 'a' && *b <= 'z' ? (char)(*b - 32) : *b;
        if (x != y)
            return 0;
    }
    return *a == *b;
}

char nas_engine_type(const char *s)
{
    static const char *const NAMES[] = {"Piston", "Turboprop/Turboshaft", "Turboprop", "Turboshaft",
                                        "Jet",    "Electric",             "Rocket"};
    static const char CODES[] = "PTTTJER";
    size_t i;
    for (i = 0; s != NULL && i < sizeof NAMES / sizeof NAMES[0]; i++)
        if (ieq(s, NAMES[i]))
            return CODES[i];
    return 0;
}

int nas_acdata_load_cwt(nas_acdata *d, const char *json, size_t n) { return load(d, json, n, 1); }
int nas_acdata_load_specs(nas_acdata *d, const char *json, size_t n) { return load(d, json, n, 0); }

/* ---- built in ----------------------------------------------------------------------------- */

/* Common types: the FAA's consolidated wake turbulence category and weight
 * class, and the ICAO type designator data (wake category, description,
 * engines). An operator's facility data brings the full lists. */
typedef struct {
    const char *type, *maker, *model, *desc;
    char cwt, weight, wtc;
    const char *engines, *engine_type;
} builtin;

static const builtin BUILTIN[] = {
    {"A20N", "AIRBUS", "A-320neo", "L2J", 'F', 'L', 'M', "2", "Jet"},
    {"A21N", "AIRBUS", "A-321neo", "L2J", 'F', 'L', 'M', "2", "Jet"},
    {"A319", "AIRBUS", "A-319", "L2J", 'F', 'L', 'M', "2", "Jet"},
    {"A320", "AIRBUS", "A-320", "L2J", 'F', 'L', 'M', "2", "Jet"},
    {"A321", "AIRBUS", "A-321", "L2J", 'F', 'L', 'M', "2", "Jet"},
    {"A306", "AIRBUS", "A-300B4-600", "L2J", 'C', 'H', 'H', "2", "Jet"},
    {"A310", "AIRBUS", "A-310", "L2J", 'C', 'H', 'H', "2", "Jet"},
    {"A332", "AIRBUS", "A-330-200", "L2J", 'B', 'H', 'H', "2", "Jet"},
    {"A333", "AIRBUS", "A-330-300", "L2J", 'B', 'H', 'H', "2", "Jet"},
    {"A339", "AIRBUS", "A-330-900", "L2J", 'B', 'H', 'H', "2", "Jet"},
    {"A343", "AIRBUS", "A-340-300", "L4J", 'B', 'H', 'H', "4", "Jet"},
    {"A346", "AIRBUS", "A-340-600", "L4J", 'B', 'H', 'H', "4", "Jet"},
    {"A359", "AIRBUS", "A-350-900", "L2J", 'B', 'H', 'H', "2", "Jet"},
    {"A35K", "AIRBUS", "A-350-1000", "L2J", 'B', 'H', 'H', "2", "Jet"},
    {"A388", "AIRBUS", "A-380-800", "L4J", 'A', 'J', 'J', "4", "Jet"},
    {"AT72", "ATR", "ATR-72", "L2T", 'G', 'L', 'M', "2", "Turboprop/Turboshaft"},
    {"AT76", "ATR", "ATR-72-600", "L2T", 'G', 'L', 'M', "2", "Turboprop/Turboshaft"},
    {"B37M", "BOEING", "737 MAX 7", "L2J", 'F', 'L', 'M', "2", "Jet"},
    {"B38M", "BOEING", "737 MAX 8", "L2J", 'F', 'L', 'M', "2", "Jet"},
    {"B39M", "BOEING", "737 MAX 9", "L2J", 'F', 'L', 'M', "2", "Jet"},
    {"B737", "BOEING", "737-700", "L2J", 'F', 'L', 'M', "2", "Jet"},
    {"B738", "BOEING", "737-800", "L2J", 'F', 'L', 'M', "2", "Jet"},
    {"B739", "BOEING", "737-900", "L2J", 'F', 'L', 'M', "2", "Jet"},
    {"B744", "BOEING", "747-400", "L4J", 'B', 'H', 'H', "4", "Jet"},
    {"B748", "BOEING", "747-8", "L4J", 'B', 'H', 'H', "4", "Jet"},
    {"B752", "BOEING", "757-200", "L2J", 'E', 'L', 'M', "2", "Jet"},
    {"B753", "BOEING", "757-300", "L2J", 'E', 'L', 'M', "2", "Jet"},
    {"B762", "BOEING", "767-200", "L2J", 'C', 'H', 'H', "2", "Jet"},
    {"B763", "BOEING", "767-300", "L2J", 'C', 'H', 'H', "2", "Jet"},
    {"B764", "BOEING", "767-400", "L2J", 'C', 'H', 'H', "2", "Jet"},
    {"B772", "BOEING", "777-200", "L2J", 'B', 'H', 'H', "2", "Jet"},
    {"B773", "BOEING", "777-300", "L2J", 'B', 'H', 'H', "2", "Jet"},
    {"B77L", "BOEING", "777-200LR", "L2J", 'B', 'H', 'H', "2", "Jet"},
    {"B77W", "BOEING", "777-300ER", "L2J", 'B', 'H', 'H', "2", "Jet"},
    {"B788", "BOEING", "787-8", "L2J", 'B', 'H', 'H', "2", "Jet"},
    {"B789", "BOEING", "787-9", "L2J", 'B', 'H', 'H', "2", "Jet"},
    {"B78X", "BOEING", "787-10", "L2J", 'B', 'H', 'H', "2", "Jet"},
    {"BE20", "BEECH", "200 King Air", "L2T", 'I', 'S', 'L', "2", "Turboprop/Turboshaft"},
    {"BE36", "BEECH", "36 Bonanza", "L1P", 'I', 'S', 'L', "1", "Piston"},
    {"C152", "CESSNA", "152", "L1P", 'I', 'S', 'L', "1", "Piston"},
    {"C172", "CESSNA", "172 Skyhawk", "L1P", 'I', 'S', 'L', "1", "Piston"},
    {"C182", "CESSNA", "182 Skylane", "L1P", 'I', 'S', 'L', "1", "Piston"},
    {"C208", "CESSNA", "208 Caravan", "L1T", 'I', 'S', 'L', "1", "Turboprop/Turboshaft"},
    {"CRJ2", "BOMBARDIER", "CRJ-200", "L2J", 'G', 'L', 'M', "2", "Jet"},
    {"CRJ7", "BOMBARDIER", "CRJ-700", "L2J", 'G', 'L', 'M', "2", "Jet"},
    {"CRJ9", "BOMBARDIER", "CRJ-900", "L2J", 'G', 'L', 'M', "2", "Jet"},
    {"DA40", "DIAMOND", "DA-40 Diamond Star", "L1P", 'I', 'S', 'L', "1", "Piston"},
    {"E145", "EMBRAER", "ERJ-145", "L2J", 'G', 'L', 'M', "2", "Jet"},
    {"E170", "EMBRAER", "ERJ-170", "L2J", 'G', 'L', 'M', "2", "Jet"},
    {"E75L", "EMBRAER", "ERJ-175 (long wing)", "L2J", 'G', 'L', 'M', "2", "Jet"},
    {"P28A", "PIPER", "PA-28 Cherokee", "L1P", 'I', 'S', 'L', "1", "Piston"},
    {"SR22", "CIRRUS", "SR-22", "L1P", 'I', 'S', 'L', "1", "Piston"},
};

#define NBUILTIN (sizeof BUILTIN / sizeof BUILTIN[0])

int nas_acdata_builtin(nas_acdata *d)
{
    size_t i;
    for (i = 0; i < NBUILTIN; i++) {
        nas_actype *x = find_or_add(d, BUILTIN[i].type);
        if (x == NULL)
            return -1;
        x->cwt = BUILTIN[i].cwt;
        x->weight = BUILTIN[i].weight;
        x->wtc = BUILTIN[i].wtc;
        x->engine = nas_engine_type(BUILTIN[i].engine_type);
    }
    return 0;
}

static void put_member(buf *b, int first, const char *key, const char *val)
{
    if (!first)
        buf_putc(b, ',');
    json_put_string(b, key);
    buf_putc(b, ':');
    json_put_string(b, val);
}

void nas_acdata_builtin_cwt_json(buf *b)
{
    size_t i;
    buf_putc(b, '[');
    for (i = 0; i < NBUILTIN; i++) {
        char w[2] = {BUILTIN[i].weight, '\0'}, c[2] = {BUILTIN[i].cwt, '\0'};
        if (i)
            buf_putc(b, ',');
        buf_putc(b, '{');
        put_member(b, 1, "typeCode", BUILTIN[i].type);
        put_member(b, 0, "weightCode", w);
        put_member(b, 0, "cwtCode", c);
        buf_putc(b, '}');
    }
    buf_putc(b, ']');
}

void nas_acdata_builtin_specs_json(buf *b)
{
    size_t i;
    buf_putc(b, '[');
    for (i = 0; i < NBUILTIN; i++) {
        char w[2] = {BUILTIN[i].wtc, '\0'};
        if (i)
            buf_putc(b, ',');
        buf_putc(b, '{');
        put_member(b, 1, "Designator", BUILTIN[i].type);
        put_member(b, 0, "ManufacturerCode", BUILTIN[i].maker);
        put_member(b, 0, "ModelFullName", BUILTIN[i].model);
        put_member(b, 0, "Description", BUILTIN[i].desc);
        put_member(b, 0, "WTC", w);
        put_member(b, 0, "WTG", "");
        put_member(b, 0, "AircraftDescription", "LandPlane");
        put_member(b, 0, "EngineCount", BUILTIN[i].engines);
        put_member(b, 0, "EngineType", BUILTIN[i].engine_type);
        buf_putc(b, '}');
    }
    buf_putc(b, ']');
}
