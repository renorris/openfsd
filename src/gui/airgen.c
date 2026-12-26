/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The scenario editor's aircraft by the dozen (airedit.h): departures on free
 * stands, a stream of arrivals, traffic in the pattern. The same numbers make
 * the same aircraft: what the preview shows is what comes. */
#include "gui/airedit.h"

#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "gui/model.h"
#include "sweatbox/types.h"
#include "text/gui.h"

/* Airports with airline traffic, for places to come from and go to. Public
 * facts, rounded: good enough for a distance and a direction. */
typedef struct {
    char icao[5];
    float lat, lon;
} field;
static const field fields[] = {
    {"EIDW", 53.4f, -6.3f}, {"EICK", 51.8f, -8.5f}, {"EINN", 52.7f, -8.9f}, {"EGAA", 54.7f, -6.2f},
    {"EGLL", 51.5f, -0.5f}, {"EGKK", 51.1f, -0.2f}, {"EGSS", 51.9f, 0.2f}, {"EGCC", 53.4f, -2.3f},
    {"EGBB", 52.5f, -1.7f}, {"EGGD", 51.4f, -2.7f}, {"EGPH", 55.9f, -3.4f}, {"EGPF", 55.9f, -4.4f},
    {"EHAM", 52.3f, 4.8f}, {"EBBR", 50.9f, 4.5f}, {"LFPG", 49.0f, 2.5f}, {"LFMN", 43.7f, 7.2f},
    {"LFLL", 45.7f, 5.1f}, {"LFBO", 43.6f, 1.4f}, {"LFML", 43.4f, 5.2f}, {"EDDF", 50.0f, 8.6f},
    {"EDDM", 48.4f, 11.8f}, {"EDDB", 52.4f, 13.5f}, {"EDDH", 53.6f, 10.0f}, {"EDDL", 51.3f, 6.8f},
    {"EDDK", 50.9f, 7.1f}, {"LSZH", 47.5f, 8.5f}, {"LSGG", 46.2f, 6.1f}, {"LOWW", 48.1f, 16.6f},
    {"EKCH", 55.6f, 12.7f}, {"ENGM", 60.2f, 11.1f}, {"ENBR", 60.3f, 5.2f}, {"ESSA", 59.7f, 17.9f},
    {"EFHK", 60.3f, 25.0f}, {"EPWA", 52.2f, 21.0f}, {"LKPR", 50.1f, 14.3f}, {"LHBP", 47.4f, 19.3f},
    {"LROP", 44.6f, 26.1f}, {"LBSF", 42.7f, 23.4f}, {"LGAV", 37.9f, 23.9f}, {"LTFM", 41.3f, 28.8f},
    {"LTAI", 36.9f, 30.8f}, {"LEMD", 40.5f, -3.6f}, {"LEBL", 41.3f, 2.1f}, {"LEMG", 36.7f, -4.5f},
    {"LEPA", 39.6f, 2.7f}, {"LEAL", 38.3f, -0.6f}, {"GCTS", 28.0f, -16.6f}, {"GCLP", 27.9f, -15.4f},
    {"LPPT", 38.8f, -9.1f}, {"LPPR", 41.2f, -8.7f}, {"LPFR", 37.0f, -8.0f}, {"LIRF", 41.8f, 12.2f},
    {"LIMC", 45.6f, 8.7f}, {"LIPZ", 45.5f, 12.4f}, {"LIRN", 40.9f, 14.3f}, {"LMML", 35.9f, 14.5f},
    {"BIKF", 64.0f, -22.6f}, {"LLBG", 32.0f, 34.9f}, {"OMDB", 25.3f, 55.4f}, {"OMAA", 24.4f, 54.7f},
    {"OTHH", 25.3f, 51.6f}, {"OERK", 25.0f, 46.7f}, {"HECA", 30.1f, 31.4f}, {"GMMN", 33.4f, -7.6f},
    {"FAOR", -26.1f, 28.2f}, {"FACT", -34.0f, 18.6f}, {"HKJK", -1.3f, 36.9f}, {"HAAB", 9.0f, 38.8f},
    {"DNMM", 6.6f, 3.3f}, {"VIDP", 28.6f, 77.1f}, {"VABB", 19.1f, 72.9f}, {"VTBS", 13.7f, 100.7f},
    {"WSSS", 1.4f, 104.0f}, {"WMKK", 2.7f, 101.7f}, {"WIII", -6.1f, 106.7f}, {"RPLL", 14.5f, 121.0f},
    {"VVTS", 10.8f, 106.7f}, {"VHHH", 22.3f, 113.9f}, {"ZBAA", 40.1f, 116.6f}, {"ZSPD", 31.1f, 121.8f},
    {"ZGGG", 23.4f, 113.3f}, {"RCTP", 25.1f, 121.2f}, {"RKSI", 37.5f, 126.4f}, {"RJTT", 35.6f, 139.8f},
    {"RJAA", 35.8f, 140.4f}, {"RJBB", 34.4f, 135.2f}, {"YSSY", -33.9f, 151.2f}, {"YMML", -37.7f, 144.8f},
    {"YBBN", -27.4f, 153.1f}, {"YPPH", -31.9f, 116.0f}, {"NZAA", -37.0f, 174.8f}, {"NZCH", -43.5f, 172.5f},
    {"KATL", 33.6f, -84.4f}, {"KBOS", 42.4f, -71.0f}, {"KJFK", 40.6f, -73.8f}, {"KLGA", 40.8f, -73.9f},
    {"KEWR", 40.7f, -74.2f}, {"KPHL", 39.9f, -75.2f}, {"KDCA", 38.9f, -77.0f}, {"KIAD", 38.9f, -77.5f},
    {"KBWI", 39.2f, -76.7f}, {"KCLT", 35.2f, -80.9f}, {"KRDU", 35.9f, -78.8f}, {"KMIA", 25.8f, -80.3f},
    {"KFLL", 26.1f, -80.2f}, {"KMCO", 28.4f, -81.3f}, {"KTPA", 28.0f, -82.5f}, {"KORD", 42.0f, -87.9f},
    {"KMDW", 41.8f, -87.8f}, {"KDTW", 42.2f, -83.4f}, {"KMSP", 44.9f, -93.2f}, {"KSTL", 38.7f, -90.4f},
    {"KBNA", 36.1f, -86.7f}, {"KMEM", 35.0f, -90.0f}, {"KMCI", 39.3f, -94.7f}, {"KMSY", 30.0f, -90.3f},
    {"KDFW", 32.9f, -97.0f}, {"KIAH", 30.0f, -95.3f}, {"KAUS", 30.2f, -97.7f}, {"KSAT", 29.5f, -98.5f},
    {"KDEN", 39.9f, -104.7f}, {"KSLC", 40.8f, -112.0f}, {"KPHX", 33.4f, -112.0f}, {"KLAS", 36.1f, -115.2f},
    {"KLAX", 33.9f, -118.4f}, {"KSAN", 32.7f, -117.2f}, {"KSFO", 37.6f, -122.4f}, {"KSJC", 37.4f, -121.9f},
    {"KOAK", 37.7f, -122.2f}, {"KSMF", 38.7f, -121.6f}, {"KPDX", 45.6f, -122.6f}, {"KSEA", 47.4f, -122.3f},
    {"KCLE", 41.4f, -81.8f}, {"KCVG", 39.0f, -84.7f}, {"KPIT", 40.5f, -80.2f}, {"KIND", 39.7f, -86.3f},
    {"KMKE", 42.9f, -87.9f}, {"CYYZ", 43.7f, -79.6f}, {"CYUL", 45.5f, -73.7f}, {"CYOW", 45.3f, -75.7f},
    {"CYVR", 49.2f, -123.2f}, {"CYYC", 51.1f, -114.0f}, {"CYEG", 53.3f, -113.6f}, {"CYWG", 49.9f, -97.2f},
    {"CYHZ", 44.9f, -63.5f}, {"PANC", 61.2f, -150.0f}, {"PHNL", 21.3f, -157.9f}, {"MMMX", 19.4f, -99.1f},
    {"MMUN", 21.0f, -86.9f}, {"TJSJ", 18.4f, -66.0f}, {"MPTO", 9.1f, -79.4f}, {"SKBO", 4.7f, -74.1f},
    {"SEQM", -0.1f, -78.4f}, {"SPJC", -12.0f, -77.1f}, {"SCEL", -33.4f, -70.8f}, {"SAEZ", -34.8f, -58.5f},
    {"SBGR", -23.4f, -46.5f}, {"SBGL", -22.8f, -43.2f}, {"SBBR", -15.9f, -47.9f},
};
#define NFIELDS (sizeof fields / sizeof fields[0])

typedef enum { G_HEAVY = 0, G_NARROW, G_BIZ, G_TURBO, G_PROP, G_HELI } group;

/* Usual ones, the most usual more than once. */
static const char *const usual[] = {
    "", "", /* what airlines fly is in sweatbox/fleet.c, for the server and here */
    "C56X E55P CL60 GLF5 LJ45 C25B F2TH",
    "",
    "C172 C172 P28A C182 DA40 SR22 BE36 C152 PA44",
    "EC35 B407 AS50 R44",
};

typedef struct {
    const aed *e;
    const aed_gen *g;
    uint32_t r;
    sbx_air *out;
    sbx_pt centre;
    unsigned squawk;
} maker;

static uint32_t rnd(maker *m, uint32_t n) /* 0..n-1 */
{
    uint32_t z = (m->r += 0x9E3779B9u);
    z = (z ^ (z >> 16)) * 0x85EBCA6Bu;
    z = (z ^ (z >> 13)) * 0xC2B2AE35u;
    z ^= z >> 16;
    return n > 0 ? z % n : 0;
}

/* Lists as people type them: "EIN RYR", "EIN,RYR", in any case. */
static size_t list_count(const char *z)
{
    size_t n = 0;
    while (*z) {
        z += strspn(z, " ,;/");
        n += *z != '\0';
        z += strcspn(z, " ,;/");
    }
    return n;
}

static void list_at(const char *z, size_t i, char *out, size_t cap)
{
    size_t n, k;
    for (;;) {
        z += strspn(z, " ,;/");
        n = strcspn(z, " ,;/");
        if (i-- == 0 || n == 0)
            break;
        z += n;
    }
    for (k = 0; k < n && k + 1u < cap; k++)
        out[k] = z[k] >= 'a' && z[k] <= 'z' ? (char)(z[k] - 'a' + 'A') : z[k];
    out[k] = '\0';
}

static int list_has(const char *z, const char *word)
{
    size_t i, n = list_count(z);
    char w[16];
    for (i = 0; i < n; i++) {
        list_at(z, i, w, sizeof w);
        if (strcmp(w, word) == 0)
            return 1;
    }
    return 0;
}

static group group_of(const sbx_type *t)
{
    switch (t->engine) {
    case 'J':
        if (list_has(usual[G_BIZ], t->icao))
            return G_BIZ;
        return t->weight == 'H' ? G_HEAVY : t->weight == 'L' ? G_NARROW : G_BIZ;
    case 'T': return t->weight == 'S' && t->span_ft < 60.0 ? G_PROP : G_TURBO;
    case 'H': return G_HELI;
    default: return G_PROP;
    }
}

static int fits(const sbx_surface *s, const sbx_type *t, group g)
{
    if (s == NULL)
        return 1;
    if (s->size != 0 && sbx_type_size(t) > s->size)
        return 0;
    switch (aed_stand_use(s)) {
    case SBX_USE_AIRLINE: return g == G_HEAVY || g == G_NARROW || g == G_TURBO;
    case SBX_USE_CARGO: return g == G_HEAVY || g == G_NARROW || g == G_TURBO;
    case SBX_USE_GA: return g == G_BIZ || g == G_PROP;
    case SBX_USE_HELICOPTER: return g == G_HELI;
    case SBX_USE_MILITARY: return 0;
    default: return g != G_HELI && (s->size != 0 || g != G_HEAVY);
    }
}

static const char *region_airlines(const char *icao)
{
    switch (icao[0]) {
    case 'K':
    case 'P': return "AAL DAL UAL SWA JBU ASA NKS";
    case 'C': return "ACA WJA JZA POE";
    case 'E':
    case 'L':
    case 'B': return "EIN RYR BAW EZY DLH AFR KLM SAS";
    case 'O': return "UAE QTR ETD SVA";
    case 'Y':
    case 'N': return "QFA VOZ JST ANZ";
    case 'S':
    case 'M': return "TAM GLO AVA CMP";
    default: return "SIA CPA JAL ANA UAE DLH";
    }
}

/* One of the types that airline flies, by its share of them. engine 0: any. */
static const sbx_type *of_fleet(maker *m, const sbx_surface *s, const char *airline, char engine)
{
    uint32_t sum = 0, k = 0;
    size_t i;
    int pass;
    for (pass = 0; pass < 2; pass++) {
        for (i = 0; i < sbx_type_count(); i++) {
            const sbx_type *t = sbx_type_at(i);
            uint32_t n = (engine == 0 || t->engine == engine) && fits(s, t, group_of(t)) ? sbx_type_share(airline, t) : 0u;
            if (pass == 0)
                sum += n;
            else if (k < n)
                return t;
            else
                k -= n;
        }
        if (sum == 0)
            return NULL;
        k = pass == 0 ? rnd(m, sum) : k;
    }
    return NULL;
}

/* Whose it can be: those asked for, those of the stand, of the airport, of that part of the world. */
static const char *airlines_for(const maker *m, const sbx_surface *s, char engine)
{
    const sbx_apt *a = m->e->apt;
    const char *l = m->g->airlines;
    if (list_count(l) == 0)
        l = s != NULL && s->airlines[0] ? s->airlines : engine == 'T' ? a->turboprops : a->jets;
    return list_count(l) == 0 ? region_airlines(a->icao) : l;
}

/* The airline for a type somebody asked for: one that flies it; "": it goes by its registration. */
static void flown_by(maker *m, const sbx_surface *s, const sbx_type *t, char al[8])
{
    const char *l = airlines_for(m, s, t->engine);
    size_t n = list_count(l), k, i;
    al[0] = '\0';
    if (group_of(t) == G_BIZ || group_of(t) == G_PROP || group_of(t) == G_HELI)
        return; /* people and companies fly these */
    k = rnd(m, (uint32_t)n);
    for (i = 0; i < n; i++) {
        list_at(l, (k + i) % n, al, 8);
        if (sbx_type_share(al, t) > 0)
            return;
    }
    if (list_count(m->g->airlines) > 0)
        return; /* both were asked for */
    al[0] = '\0';
}

/* A type for that stand (NULL: anywhere), of the types asked for or by the
 * mix, and an airline that flies it ("": none). */
static const sbx_type *pick_type(maker *m, const sbx_surface *s, group *g, char al[8])
{
    char w[SBX_TYPE_MAX + 1];
    const sbx_type *t;
    int tries;
    al[0] = '\0';
    if (list_count(m->g->types) > 0) {
        size_t n = list_count(m->g->types), k = rnd(m, (uint32_t)n), i;
        for (i = 0; i < n; i++) {
            list_at(m->g->types, (k + i) % n, w, sizeof w);
            t = sbx_type_find(w);
            if (t != NULL && fits(s, t, group_of(t))) {
                *g = group_of(t);
                flown_by(m, s, t, al);
                return t;
            }
        }
        return NULL;
    }
    for (tries = 0; tries < 24; tries++) {
        int sum = m->g->jets + m->g->turboprops + m->g->props;
        int x = (int)rnd(m, sum > 0 ? (uint32_t)sum : 1u);
        char engine = x < m->g->jets ? 'J' : x < m->g->jets + m->g->turboprops ? 'T' : 'P';
        group own = engine == 'P' ? G_PROP : G_BIZ;
        if (s != NULL && aed_stand_use(s) == SBX_USE_HELICOPTER)
            own = G_HELI;
        if (engine == 'P' || (s != NULL && (aed_stand_use(s) == SBX_USE_GA || own == G_HELI))) {
            list_at(usual[own], rnd(m, (uint32_t)list_count(usual[own])), w, sizeof w);
            t = sbx_type_find(w);
        } else {
            const char *l = airlines_for(m, s, engine);
            size_t n = list_count(l), k = rnd(m, (uint32_t)n), i;
            int any;
            t = NULL;
            /* an airline asked for that has none of that kind: what it has */
            for (any = 0; t == NULL && any < (list_count(m->g->airlines) > 0 ? 2 : 1); any++)
                for (i = 0; t == NULL && i < n; i++) {
                    list_at(l, (k + i) % n, al, 8);
                    t = of_fleet(m, s, al, any ? '\0' : engine);
                }
            if (t == NULL) {
                al[0] = '\0';
                if (engine == 'T') { /* nobody there: a private one, as on the server */
                    static const char OWN_T[] = "PC12 TBM9 BE20 C208";
                    list_at(OWN_T, rnd(m, (uint32_t)list_count(OWN_T)), w, sizeof w);
                    t = sbx_type_find(w);
                }
            }
        }
        if (t != NULL && fits(s, t, group_of(t))) {
            *g = group_of(t);
            return t;
        }
    }
    return NULL;
}

static int north_america(const char *icao) { return icao[0] == 'K' || icao[0] == 'P' || icao[0] == 'C' || icao[0] == 'M'; }

int aed_vfr_code(const aed *e)
{
    const char *icao = e->apt != NULL ? e->apt->icao : e->head.airport;
    return icao[0] == '\0' || north_america(icao) ? 1200 : 2000;
}

static int is_free(const maker *m, const char *cs)
{
    size_t i;
    char next[SBX_CALLSIGN_MAX + 1];
    for (i = 0; i < m->out->n; i++)
        if (strcmp(m->out->e[i].ac.callsign, cs) == 0)
            return 0;
    aed_next_callsign(m->e, cs, next);
    return strcmp(next, cs) == 0;
}

static void callsign(maker *m, const char *airline, char out[SBX_CALLSIGN_MAX + 1])
{
    const sbx_apt *a = m->e->apt;
    int tries;
    for (tries = 0; tries < 200; tries++) {
        gm_str z;
        gm_str_init(&z, out, SBX_CALLSIGN_MAX + 1u);
        if (airline[0] == '\0') {
            const char *reg = a->registration[0] ? a->registration : north_america(a->icao) ? "N" : "G";
            size_t i, n = strlen(reg);
            gm_str_puts(&z, reg);
            if (reg[0] == 'N' && n == 1) {
                gm_str_u64(&z, 100u + rnd(m, 900));
                for (i = 0; i < 2; i++)
                    gm_str_putc(&z, "ABCDEFGHJKLMNPQRSTUVWXYZ"[rnd(m, 24)]);
            } else {
                for (i = n; i < 5; i++)
                    gm_str_putc(&z, "ABCDEFGHIJKLMNOPQRSTUVWXYZ"[rnd(m, 26)]);
            }
        } else {
            gm_str_puts(&z, airline);
            gm_str_u64(&z, rnd(m, 4) == 0 ? 1000u + rnd(m, 8000) : 100u + rnd(m, 900));
        }
        if (is_free(m, out))
            return;
    }
    aed_next_callsign(m->e, out, out);
}

/* A place to go to or come from, in reach of the type. "" when there is none. */
static double other_field(maker *m, group g, char out[8], double *bearing)
{
    static const double lo[] = {1500, 180, 100, 60, 10, 0}, hi[] = {6500, 2000, 1200, 450, 250, 0};
    double best = 0.0, b = 0.0;
    int tries;
    out[0] = '\0';
    if (list_count(m->g->places) > 0) {
        size_t i;
        char w[8];
        list_at(m->g->places, rnd(m, (uint32_t)list_count(m->g->places)), w, 5);
        memcpy(out, w, sizeof w);
        for (i = 0; i < NFIELDS; i++)
            if (strcmp(fields[i].icao, w) == 0) {
                sbx_pt p;
                p.lat = (double)fields[i].lat;
                p.lon = (double)fields[i].lon;
                *bearing = sbx_bearing(m->centre, p);
                return sbx_dist_nm(m->centre, p);
            }
        *bearing = 0.0;
        return 600.0;
    }
    /* of a few that are in reach the nearest: more short flights than long ones */
    for (tries = 0; tries < 400; tries++) {
        const field *f = &fields[rnd(m, NFIELDS)];
        sbx_pt p;
        double d;
        p.lat = (double)f->lat;
        p.lon = (double)f->lon;
        d = sbx_dist_nm(m->centre, p);
        if (d < lo[g] || d > hi[g] || strcmp(f->icao, m->e->apt->icao) == 0)
            continue;
        if (out[0] == '\0' || d < best) {
            memcpy(out, f->icao, sizeof f->icao);
            best = d;
            b = sbx_bearing(m->centre, p);
        }
        if (tries >= 2 * (int)NFIELDS / 10)
            break;
    }
    *bearing = b;
    return best;
}

/* Flight levels by direction: odd ones east, even ones west. */
static int cruise(maker *m, group g, double nm, double course)
{
    int east = course < 180.0, fl;
    switch (g) {
    case G_PROP:
    case G_HELI: return nm > 0.0 ? (east ? 3500 : 4500) : 2500;
    case G_TURBO: fl = nm < 120.0 ? 120 : nm < 250.0 ? 180 : 230; break;
    default: fl = nm < 250.0 ? 230 : nm < 450.0 ? 310 : 350 + 20 * (int)rnd(m, 2); break;
    }
    if (((fl / 10) % 2 != 0) != east)
        fl += 10;
    return fl * 100;
}

static void next_squawk(maker *m, sbx_acdef *d, int in_air)
{
    if (m->squawk > 0) {
        unsigned v = m->squawk - 1u; /* kept as a number, one more than the code */
        d->squawk = (int)(((v >> 9) & 7u) * 1000u + ((v >> 6) & 7u) * 100u + ((v >> 3) & 7u) * 10u + (v & 7u));
        m->squawk = v + 1u < 4096u ? m->squawk + 1u : 1u;
    } else
        d->squawk = aed_vfr_code(m->e);
    d->mode = in_air ? 'N' : 'S';
}

static void plan(maker *m, sbx_acdef *d, group g, int leaving)
{
    char other[8];
    double course = 0.0, nm = other_field(m, g, other, &course);
    const char *here = m->e->apt->icao;
    d->rules = g == G_PROP || g == G_HELI ? 'V' : 'I';
    if (!leaving)
        course = course < 180.0 ? course + 180.0 : course - 180.0;
    memcpy(leaving ? d->dep : d->arr, here, strlen(here) + 1u);
    if (other[0] == '\0') { /* nowhere in reach: around the field */
        memcpy(leaving ? d->arr : d->dep, here, strlen(here) + 1u);
        nm = 0.0;
    } else {
        memcpy(leaving ? d->arr : d->dep, other, sizeof other);
    }
    d->cruise_ft = cruise(m, g, nm, course);
    {
        gm_str s;
        gm_str_init(&s, d->route, sizeof d->route);
        gm_str_puts(&s, "DCT");
        gm_str_init(&s, d->remarks, sizeof d->remarks);
        gm_str_puts(&s, "/v/");
    }
}

static void put_type(sbx_acdef *d, const sbx_type *t)
{
    memcpy(d->type, t->icao, sizeof t->icao);
    d->engine = t->engine;
}

static int fail(char *why, size_t cap, const char *text)
{
    gm_str s;
    if (cap == 0)
        return -1;
    gm_str_init(&s, why, cap);
    gm_str_puts(&s, text);
    return -1;
}

/* The same with a text that has placeholders. */
static int fail_with(char *why, size_t cap, const char *fmt, ...) TEXT_PRINTF(3, 4);
static int fail_with(char *why, size_t cap, const char *fmt, ...)
{
    va_list ap;
    if (cap == 0)
        return -1;
    va_start(ap, fmt);
    (void)text_vsnprintf(why, cap, fmt, ap);
    va_end(ap);
    return -1;
}

static int departures(maker *m, char *why, size_t cap)
{
    const aed *e = m->e;
    size_t *v = malloc((e->apt->ns + 1u) * sizeof *v), n = 0, i, all = 0;
    int pass, rc = 0;
    if (v == NULL)
        return fail(why, cap, T(gui_scenario_why_no_memory));
    for (i = 0; i < e->apt->ns; i++)
        if (e->apt->s[i].kind == SBX_PARKING) {
            all++;
            if (aed_on_stand(e, e->apt->s[i].name, -1) < 0)
                v[n++] = i;
        }
    for (i = n; i > 1; i--) { /* in any order */
        size_t k = rnd(m, (uint32_t)i), t = v[i - 1u];
        v[i - 1u] = v[k];
        v[k] = t;
    }
    /* first the stands that belong to one of the airlines asked for, then any */
    for (pass = 0; pass < 2 && rc == 0; pass++)
        for (i = 0; i < n && rc == 0 && (int)m->out->n < m->g->count; i++) {
            const sbx_surface *s = v[i] < e->apt->ns ? &e->apt->s[v[i]] : NULL;
            const sbx_type *t;
            sbx_acdef d;
            group g = G_NARROW;
            char w[8], al[8];
            size_t k, want = list_count(m->g->airlines);
            int ours = want == 0;
            if (s == NULL)
                continue;
            for (k = 0; k < want && !ours; k++) {
                list_at(m->g->airlines, k, w, sizeof w);
                ours = list_has(s->airlines, w);
            }
            if (pass == 0 && !ours)
                continue;
            t = pick_type(m, s, &g, al);
            if (t == NULL)
                continue;
            sbx_acdef_init(&d);
            put_type(&d, t);
            callsign(m, al, d.callsign);
            plan(m, &d, g, 1);
            next_squawk(m, &d, 0);
            d.delay_s = m->g->first_s + (int)m->out->n * m->g->every_s;
            if (d.delay_s > 86399)
                d.delay_s = 86399;
            if (sbx_place_parking(&d, e->apt, s->name, text_lang_now, why, cap) != 0 ||
                sbx_air_insert(m->out, m->out->n, &d) != 0)
                rc = -1;
            d.have_alt = d.have_speed = 0;
            sbx_acdef_free(&d);
            v[i] = e->apt->ns; /* taken */
        }
    free(v);
    if (rc == 0 && m->out->n == 0)
        return all == 0 ? fail(why, cap, T(gui_scenario_why_make_no_stands))
               : n == 0 ? fail(why, cap, T(gui_scenario_why_make_stands_taken))
                        : fail(why, cap, T(gui_scenario_why_make_no_fit));
    return rc;
}

static int arrivals(maker *m, char *why, size_t cap)
{
    const aed_gen *g = m->g;
    int i;
    double at = 0.0;
    if (g->first_nm < 1.0 || g->first_nm > 100.0 || g->every_nm < 0.5 || g->every_nm > 50.0)
        return fail(why, cap, T(gui_scenario_why_make_arrivals));
    if (g->all_there && g->first_nm + g->every_nm * (g->count - 1) > 100.0)
        return fail(why, cap, T(gui_scenario_why_make_arrivals_too_far));
    for (i = 0; i < g->count; i++) {
        sbx_acdef d;
        group gr = G_NARROW;
        char al[8];
        const sbx_type *t = pick_type(m, NULL, &gr, al);
        double nm = g->all_there ? g->first_nm + g->every_nm * i : g->first_nm;
        int rc;
        if (t == NULL)
            return fail(why, cap, T(gui_scenario_why_make_no_aircraft));
        sbx_acdef_init(&d);
        put_type(&d, t);
        callsign(m, al, d.callsign);
        plan(m, &d, gr, 0);
        next_squawk(m, &d, 1);
        rc = sbx_place_final(&d, m->e->apt, g->runway, nm, text_lang_now, why, cap);
        d.have_alt = d.have_speed = 0;
        if (!g->all_there) {
            d.delay_s = g->first_s + (int)(at + 0.5);
            at += g->every_nm / (d.speed_kt > 60.0 ? d.speed_kt : 60.0) * 3600.0;
        }
        rc = rc == 0 ? sbx_air_insert(m->out, m->out->n, &d) : rc;
        sbx_acdef_free(&d);
        if (rc != 0)
            return -1;
    }
    return 0;
}

static int pattern(maker *m, char *why, size_t cap)
{
    const aed_gen *g = m->g;
    const sbx_apt *a = m->e->apt;
    sbx_runway r;
    int i;
    if (sbx_apt_runway(a, g->runway, &r) != 0)
        return fail_with(why, cap, T(gui_scenario_why_make_no_runway), g->runway);
    for (i = 0; i < g->count; i++) {
        /* inbound to the downwind, from its side of the field and at its height */
        sbx_acdef d;
        const sbx_type *t;
        group gr = G_PROP;
        char line[32], al[8];
        gm_str s;
        double nm = 5.0 + (g->every_s > 0 ? 0.0 : 1.5 * i), b;
        int rc;
        t = pick_type(m, NULL, &gr, al);
        if (t == NULL)
            return fail(why, cap, T(gui_scenario_why_make_no_aircraft));
        if (nm > 60.0)
            return fail(why, cap, T(gui_scenario_why_make_circuits_too_far));
        sbx_acdef_init(&d);
        put_type(&d, t);
        callsign(m, al, d.callsign);
        d.rules = 'V';
        memcpy(d.dep, a->icao, strlen(a->icao) + 1u);
        memcpy(d.arr, a->icao, strlen(a->icao) + 1u);
        d.cruise_ft = (int)a->pattern_ft;
        next_squawk(m, &d, 1);
        b = sbx_norm360(r.course + (g->right ? 45.0 : -45.0) + a->magvar);
        b = floor(b + 0.5);
        rc = sbx_place_radial(&d, a, b > 0.0 ? b : 360.0, nm, a->pattern_ft, text_lang_now, why, cap);
        d.have_alt = 1;
        d.have_speed = 0;
        gm_str_init(&s, line, sizeof line);
        gm_str_puts(&s, g->right ? "erd " : "eld ");
        gm_str_puts(&s, g->runway);
        rc = rc == 0 ? sbx_acdef_add_cmd(&d, line) : rc;
        rc = rc == 0 ? sbx_acdef_add_cmd(&d, g->land ? "fs" : "tg") : rc;
        d.delay_s = g->first_s + i * g->every_s;
        if (d.delay_s > 86399)
            d.delay_s = 86399;
        rc = rc == 0 ? sbx_air_insert(m->out, m->out->n, &d) : rc;
        sbx_acdef_free(&d);
        if (rc != 0)
            return -1;
    }
    return 0;
}

void aed_gen_defaults(const aed *e, aed_gen_kind kind, aed_gen *g)
{
    size_t i;
    memset(g, 0, sizeof *g);
    g->kind = kind;
    g->jets = kind == AED_G_PATTERN ? 0 : 7;
    g->turboprops = kind == AED_G_PATTERN ? 0 : 2;
    g->props = 1;
    g->count = kind == AED_G_DEPARTURES ? 10 : kind == AED_G_ARRIVALS ? 6 : 3;
    g->first_nm = 8.0;
    g->every_nm = 5.0;
    g->every_s = kind == AED_G_PATTERN ? 90 : 0;
    g->all_there = 1;
    g->seed = 1;
    if (e->apt == NULL)
        return;
    /* the runway of the last arrival there is, or the longest */
    for (i = e->d.n; i > 0 && g->runway[0] == '\0'; i--)
        if (e->d.e[i - 1u].is_ac && e->d.e[i - 1u].ac.at == SBX_AT_FINAL)
            memcpy(g->runway, e->d.e[i - 1u].ac.at_name, sizeof g->runway);
    if (g->runway[0] == '\0' || sbx_apt_find(e->apt, SBX_RUNWAY, g->runway, NULL) < 0) {
        double best = -1.0;
        for (i = 0; i < e->apt->ns; i++) {
            const sbx_surface *s = &e->apt->s[i];
            double d = s->kind == SBX_RUNWAY && s->npt > 1 ? sbx_dist_ft(s->pt[0], s->pt[s->npt - 1u]) : -1.0;
            if (d > best) {
                best = d;
                memcpy(g->runway, s->name, sizeof g->runway);
            }
        }
    }
}

int aed_generate(const aed *e, const aed_gen *g, sbx_air *out, char *why, size_t cap)
{
    maker m;
    int rc;
    size_t i, n = list_count(g->types);
    char w[SBX_TYPE_MAX + 1];
    sbx_air_init(out);
    if (cap > 0)
        why[0] = '\0';
    if (e->apt == NULL || sbx_apt_centre(e->apt, &m.centre) != 0)
        return fail(why, cap, T(gui_scenario_why_make_needs_airport));
    if (g->count < 1 || g->count > 100)
        return fail(why, cap, T(gui_scenario_why_make_count));
    for (i = 0; i < n; i++) {
        list_at(g->types, i, w, sizeof w);
        if (sbx_type_find(w) == NULL)
            return fail_with(why, cap, T(gui_scenario_why_make_type), w);
    }
    for (i = 0; i < list_count(g->airlines); i++) {
        size_t k;
        list_at(g->airlines, i, w, sizeof w);
        for (k = 0; w[k] >= 'A' && w[k] <= 'Z'; k++)
            ;
        if (k != 3 || w[k])
            return fail_with(why, cap, T(gui_scenario_why_make_airlines), w);
    }
    for (i = 0; i < list_count(g->places); i++) {
        list_at(g->places, i, w, sizeof w);
        if (strlen(w) != 4)
            return fail_with(why, cap, T(gui_scenario_why_make_airports), w);
    }
    if (n == 0 && g->jets + g->turboprops + g->props <= 0)
        return fail(why, cap, T(gui_scenario_why_make_kinds));
    if (g->kind != AED_G_DEPARTURES && sbx_apt_find(e->apt, SBX_RUNWAY, g->runway, NULL) < 0)
        return g->runway[0] ? fail_with(why, cap, T(gui_scenario_why_make_no_runway), g->runway) : fail(why, cap, T(gui_scenario_why_make_runway));
    m.e = e;
    m.g = g;
    m.r = g->seed * 2654435761u + (uint32_t)g->kind;
    m.out = out;
    m.squawk = 0;
    if (g->squawk > 0) {
        unsigned v = (unsigned)g->squawk;
        m.squawk = ((v / 1000u % 10u) << 9) + ((v / 100u % 10u) << 6) + ((v / 10u % 10u) << 3) + v % 10u + 1u;
    }
    rc = g->kind == AED_G_DEPARTURES ? departures(&m, why, cap) : g->kind == AED_G_ARRIVALS ? arrivals(&m, why, cap)
                                                                                           : pattern(&m, why, cap);
    if (rc != 0) {
        if (cap > 0 && why[0] == '\0')
            (void)fail(why, cap, T(gui_scenario_why_no_memory));
        sbx_air_free(out);
        sbx_air_init(out);
    }
    return rc;
}
