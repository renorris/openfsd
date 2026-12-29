/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "sweatbox/speedlaw.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "sweatbox/navdata.h"

#define A (1u << SBX_NA_A)
#define B (1u << SBX_NA_B)
#define C (1u << SBX_NA_C)
#define D (1u << SBX_NA_D)
#define ZONE (1u << SBX_NA_ZONE)
#define GROUND SPEEDLAW_GROUND
#define CONTROLLED (B | C | D | ZONE)  /* the airports of these have a tower */

#define SLACK_FT 50.0        /* one that keeps an altitude is not always exactly at it */
#define RULES 4

enum { FL = 1, LIFT = 2 };   /* rule.how: "below FL100"; a controller may lift it */

typedef struct {
    unsigned char why;       /* SPEEDLAW_*, 0: the end */
    unsigned char how;
    short kt, kt_piston;     /* kt_piston: for piston engines, 0: the same */
    short ft, nm;
    unsigned char of;        /* the airspaces that it is about; of SPEEDLAW_BELOW 0: everywhere */
    unsigned char not_ifr, not_vfr; /* it does not hold in these */
} rule;

typedef struct {
    const char *codes;       /* what regions and airports there begin with, blanks between; the longest one that fits counts */
    rule r[RULES];
} law;

#define BELOW(how, of, not_ifr, not_vfr) {SPEEDLAW_BELOW, how, 250, 0, 10000, 0, of, not_ifr, not_vfr}

/* As the laws were at the end of 2026. Airspace that the data does not have counts as class G. Where a country writes FL100 in
 * place of 10,000 ft it is the same here: the simulation has no air pressure.
 *
 * CHECK: known only second-hand, or from an old edition. Have a look at the law itself when there is a chance. */
static const law laws[] = {
    /* ICAO, Annex 11, appendix 4, and with it SERA.6001 in Europe: 250 kt below 10,000 ft but in A and B, and for IFR in C. For all
     * countries that are not below; ZK and ZM only because Z is one of them.
     * CHECK that nothing national differs: Netherlands, Switzerland, Sweden, Norway, New Zealand; Brazil (edition of 2009). */
    {"ZK ZM", {BELOW(0, 0, A | B | C, A | B)}},
    /* USA: 14 CFR 91.117 (a), (c), (b) */
    {"K PA PF PO PP PH PG TJ TI",
     {BELOW(0, 0, 0, 0), {SPEEDLAW_UNDER, 0, 200, 0, 0, 0, B, 0, 0}, {SPEEDLAW_NEAR, LIFT, 200, 0, 2500, 4, C | D, B, B}}},
    /* Canada: CAR 602.32. CHECK its wording */
    {"C", {BELOW(0, 0, 0, 0), {SPEEDLAW_NEAR, LIFT, 200, 0, 3000, 10, CONTROLLED, 0, 0}}},
    /* The same for the United Kingdom and Germany, who write FL100 */
    {"EG ED ET", {BELOW(FL, 0, A | B | C, A | B)}},
    /* France: SERA with FRA.5020, for IFR also in A and C, and there a controller may allow more */
    {"LF", {BELOW(0, 0, A | B | C, A | B), BELOW(LIFT, A | C, 0, A | B | C)}},
    /* Australia: Part 91 MOS, table 4.02(1) */
    {"Y", {BELOW(0, 0, A | B | C | D, A | B | D), {SPEEDLAW_IN, LIFT, 250, 0, 0, 0, D, 0, 0}, {SPEEDLAW_NEAR, LIFT, 200, 0, 2500, 4, D, 0, 0}}},
    /* Japan: Civil Aeronautics Act, article 82-2. Hong Kong and Macao: AIP ENR 1.4, CHECK, also whether a controller may allow more */
    {"RJ RO VH VM", {BELOW(0, 0, 0, 0)}},
    /* South Korea: AIP ENR 1.4. Only for aircraft that cannot fly slower may a controller allow more */
    {"RK", {BELOW(0, 0, A, A), {SPEEDLAW_NEAR, 0, 200, 0, 2500, 4, C | D, 0, 0}}},
    /* China: CCAR-91 91.323 */
    {"Z", {BELOW(0, 0, 0, 0), {SPEEDLAW_NEAR, LIFT, 200, 0, 2500, 4, CONTROLLED, 0, 0}}},
    /* Argentina: RAAC 91.117; Oman: AIP ENR 1.4, CHECK. A controller may allow more */
    {"SA OO", {BELOW(LIFT, 0, 0, 0)}},
    /* Singapore: AIP ENR 1.4 */
    {"WS", {BELOW(0, 0, A | B, A | B)}},
    /* Bahrain: AIP ENR 1.4 */
    {"OB", {BELOW(0, 0, A | B | C | D, A | B)}},
    /* South Africa: CAR 91.06.9. In control zones slower, unless a controller allows more; no limit in other controlled airspace */
    {"FA", {BELOW(FL, 0, A | B | C | D | ZONE, A | B | C | D | ZONE), {SPEEDLAW_IN, LIFT, 200, 160, 0, 0, GROUND, 0, 0}}},
};
#define LAWS (sizeof laws / sizeof laws[0])

int speedlaw_country(const char *code)
{
    size_t i, most = 0;
    int is = 0;
    for (i = 0; i < LAWS; i++) {
        const char *p = laws[i].codes;
        while (*p != '\0') {
            size_t n = strcspn(p, " ");
            if (n > most && strncmp(p, code, n) == 0) {
                most = n;
                is = (int)i;
            }
            p += n;
            p += *p == ' ';
        }
    }
    return is;
}

static const law *of(int country) { return &laws[country > 0 && (size_t)country < LAWS ? country : 0]; }

speedlaw_limit speedlaw_at(int country, const speedlaw_here *h)
{
    const law *l = of(country);
    speedlaw_limit out;
    size_t i;
    memset(&out, 0, sizeof out);
    for (i = 0; i < RULES && l->r[i].why != SPEEDLAW_NONE; i++) {
        const rule *r = &l->r[i];
        int holds = 0, kt = h->piston && r->kt_piston != 0 ? r->kt_piston : r->kt;
        if (((r->how & LIFT) && h->lifted) || (h->in & (h->vfr ? r->not_vfr : r->not_ifr)))
            continue;
        switch (r->why) {
        case SPEEDLAW_BELOW: holds = h->alt_ft < r->ft - SLACK_FT && (r->of == 0 || (h->in & r->of)); break;
        case SPEEDLAW_UNDER: holds = !(h->in & r->of) && (h->under & r->of); break;
        case SPEEDLAW_IN: holds = (h->in & r->of) != 0; break;
        case SPEEDLAW_NEAR: holds = h->near_nm >= 0.0 && h->near_nm <= r->nm && h->near_ft <= r->ft; break;
        default: break;
        }
        if (holds && (out.kt == 0 || kt < out.kt)) {
            out.kt = kt;
            out.why = r->why;
            out.ft = r->ft;
            out.level = (r->how & FL) != 0;
            out.nm = r->nm;
            out.may_lift = (r->how & LIFT) != 0;
        }
    }
    return out;
}

double speedlaw_kt(speedlaw_limit l, double least_kt) { return l.kt == 0 ? 1e9 : fmax(l.kt, least_kt); }

unsigned speedlaw_spaces(int country)
{
    const law *l = of(country);
    unsigned v = 0;
    size_t i;
    for (i = 0; i < RULES; i++)
        v |= (unsigned)l->r[i].not_ifr | l->r[i].not_vfr | (l->r[i].why != SPEEDLAW_NEAR ? l->r[i].of : 0u);
    return v;
}

unsigned speedlaw_zones(int country)
{
    const law *l = of(country);
    unsigned v = 0;
    size_t i;
    for (i = 0; i < RULES; i++)
        v |= l->r[i].why == SPEEDLAW_NEAR ? l->r[i].of : 0u;
    return v;
}

double speedlaw_top(int country)
{
    const law *l = of(country);
    double most = 0.0;
    size_t i;
    for (i = 0; i < RULES; i++)
        most = l->r[i].why == SPEEDLAW_BELOW ? fmax(most, l->r[i].ft) : most;
    return most;
}

int speedlaw_least(int piston)
{
    int least = 0;
    size_t i, k;
    for (i = 0; i < LAWS; i++) {
        for (k = 0; k < RULES && laws[i].r[k].why != SPEEDLAW_NONE; k++) {
            const rule *r = &laws[i].r[k];
            int kt = piston && r->kt_piston != 0 ? r->kt_piston : r->kt;
            least = least == 0 || kt < least ? kt : least;
        }
    }
    return least;
}
