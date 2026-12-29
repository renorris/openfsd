/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Which types an airline flies, for generated traffic. */
#include <string.h>

#include "sweatbox/internal.h"

/* Types with their shares, roughly by the number of aircraft in the middle of
 * the 2020s. An airline that is not here gets the usual types. */
static const struct {
    char airline[4];
    const char *types;
} FLEET[] = {
    /* Ireland and Britain */
    {"EIN", "A320:10 A20N:6 A21N:5 A333:5 A332:2"},
    {"EAI", "AT76:1"},
    {"EUK", "AT76:1"},
    {"RYR", "B738:12 B38M:8"},
    {"BAW", "A319:4 A320:8 A321:2 A20N:5 A21N:3 B772:4 B77W:2 B788:2 B789:3 B78X:2 A35K:3 A388:2"},
    {"CFE", "E190:1"},
    {"EZY", "A319:5 A320:8 A20N:6 A21N:2"},
    {"EJU", "A319:5 A320:8 A20N:5 A21N:1"},
    {"VIR", "B789:5 A333:2 A339:3 A35K:4"},
    {"EXS", "B738:8 A321:1 A21N:3"},
    {"TOM", "B738:4 B38M:5 B788:2 B789:1"},
    {"LOG", "AT76:4 AT46:1 E145:2"},
    {"BCY", "CRJ9:1"},
    /* the rest of Europe */
    {"DLH", "A319:4 A320:8 A321:6 A20N:6 A21N:4 A333:3 A343:3 A346:1 A359:6 A388:1 B744:1 B748:3 B789:2"},
    {"CLH", "CRJ9:5 E190:1"},
    {"EWG", "A319:4 A320:5 A20N:2 A21N:1"},
    {"CFG", "A320:3 A321:3 A20N:1 A21N:3 A339:5"},
    {"TUI", "B738:4 B38M:4"},
    {"SWR", "A320:3 A321:1 A20N:2 A21N:2 BCS1:2 BCS3:5 A333:3 A343:1 B77W:3"},
    {"AUA", "A320:6 A321:1 A20N:1 E195:3 B772:1 B789:1"},
    {"BEL", "A319:3 A320:4 A333:2"},
    {"AFR", "A319:1 A320:6 A321:2 BCS3:7 A332:2 A359:5 B772:3 B77W:6 B789:2"},
    {"HOP", "E170:2 E190:4"},
    {"KLM", "B737:1 B738:7 B739:1 A21N:2 A332:1 A333:1 B772:2 B77W:3 B789:3 B78X:2"},
    {"KLC", "E190:4 E295:3 E75L:3"},
    {"TRA", "B737:1 B738:6 A20N:1 A21N:2"},
    {"TVF", "B738:6 A20N:2"},
    {"SAS", "A319:1 A320:2 A20N:8 CRJ9:2 A333:1 A359:1"},
    {"NAX", "B738:5 B38M:3"},
    {"NOZ", "B738:5 B38M:3"},
    {"WIF", "DH8A:5 DH8D:2 E290:1"},
    {"FIN", "A319:1 A320:2 A321:3 E190:2 AT76:2 A333:1 A359:3"},
    {"ICE", "B38M:4 B39M:1 B752:2 B763:1 A21N:1"},
    {"IBE", "A319:1 A320:3 A321:3 A20N:3 A21N:2 A332:3 A333:2 A359:4"},
    {"IBS", "A320:2 A20N:3 A21N:2"},
    {"VLG", "A320:6 A20N:4 A321:1 A21N:1"},
    {"AEA", "B738:4 B788:2 B789:4"},
    {"TAP", "A319:1 A320:3 A20N:3 A21N:4 A339:5"},
    {"AZA", "A319:1 A320:3 A20N:2 A21N:1 BCS1:1 BCS3:2 A332:1 A339:2 A359:1"},
    {"ITY", "A319:1 A320:3 A20N:2 A21N:1 BCS1:1 BCS3:2 A332:1 A339:2 A359:1"},
    {"WZZ", "A320:2 A321:4 A20N:1 A21N:9"},
    {"WUK", "A321:1 A21N:4"},
    {"LOT", "E170:1 E75L:2 E190:1 E195:2 B738:1 B38M:3 B788:2 B789:1"},
    {"AEE", "A320:3 A20N:3 A21N:2 AT76:1"},
    {"LGL", "DH8D:5 B737:1 B738:3 B38M:1"},
    {"THY", "A320:1 A321:4 A21N:5 B738:4 B38M:2 A332:1 A333:3 A359:3 B77W:3 B789:3"},
    {"PGT", "A20N:4 A21N:6 B738:1"},
    /* North America */
    {"AAL", "A319:5 A320:2 A321:9 A21N:4 B738:12 B38M:4 B772:2 B77W:1 B788:2 B789:2"},
    {"DAL", "A319:2 A320:2 A321:6 A21N:4 BCS1:2 BCS3:2 B712:3 B738:3 B739:6 B752:3 B753:1 B763:2 B764:1 A332:1 A333:2 A339:2 A359:2"},
    {"UAL", "A319:3 A320:3 A21N:3 B737:2 B738:5 B739:5 B38M:5 B39M:5 B752:1 B753:1 B763:1 B764:1 B772:2 B77W:1 B788:1 B789:2 B78X:1"},
    {"SWA", "B737:6 B738:4 B38M:5"},
    {"JBU", "A320:6 A321:3 A21N:2 BCS3:4"},
    {"ASA", "B737:1 B738:3 B739:5 B39M:4"},
    {"QXE", "E75L:1"},
    {"FFT", "A320:1 A321:1 A20N:5 A21N:4"},
    {"NKS", "A320:3 A321:2 A20N:4 A21N:2"},
    {"AAY", "A319:2 A320:5 B38M:1"},
    {"MXY", "BCS3:1"},
    {"HAL", "A332:2 A21N:2 B712:2 B789:1"},
    {"SCX", "B738:1"},
    {"SKW", "CRJ2:3 CRJ7:3 CRJ9:1 E75L:6"},
    {"RPA", "E170:2 E75L:5"},
    {"ENY", "E170:2 E75L:4"},
    {"JIA", "CRJ7:2 CRJ9:3"},
    {"EDV", "CRJ7:1 CRJ9:4"},
    {"PDT", "E145:1"},
    {"UCA", "E145:1"},
    {"SIL", "AT46:1 AT76:1"},
    {"CSQ", "SF34:1"},
    {"EJA", "C56X:2 C68A:5 C700:3 E55P:4 CL35:4 GL5T:1"},
    {"LXJ", "C25B:1 CL30:2 CL35:3 E55P:3 E545:3"},
    {"ACA", "A319:1 A320:2 A321:3 BCS3:5 B38M:6 A333:3 B77L:1 B77W:3 B788:1 B789:4"},
    {"JZA", "E75L:3 CRJ9:4 DH8D:4"},
    {"WJA", "B737:4 B738:6 B38M:6 B789:1"},
    {"WEN", "DH8D:1"},
    {"TSC", "A321:2 A21N:3 A332:3 A333:1"},
    {"POE", "E295:4 DH8D:2"},
    /* Latin America and the Caribbean */
    {"AMX", "B738:3 B38M:4 B39M:2 B788:1 B789:2"},
    {"VOI", "A319:1 A320:4 A321:1 A20N:5 A21N:3"},
    {"VIV", "A320:3 A321:1 A20N:4 A21N:2"},
    {"CMP", "B737:1 B738:5 B39M:3"},
    {"AVA", "A319:1 A320:5 A20N:3 B788:2"},
    {"LAN", "A319:2 A320:6 A321:2 A20N:2 B763:1 B788:1 B789:2"},
    {"TAM", "A319:2 A320:6 A321:3 A20N:1 A21N:1 B77W:1"},
    {"GLO", "B737:1 B738:4 B38M:4"},
    {"AZU", "A20N:4 A21N:1 E195:2 E295:3 A332:1 A339:1 AT76:3"},
    {"ARG", "B737:1 B738:4 B38M:2 E190:3 A332:2"},
    {"BWA", "B38M:2 AT76:1"},
    {"BHS", "B737:1 B738:1 DH8C:1 AT76:2"},
    {"SWG", "B738:2 B38M:2"},
    /* the Gulf, Africa, Asia, the Pacific */
    {"UAE", "A388:4 B77W:6 B77L:1 A359:1"},
    {"QTR", "A320:2 A332:1 A333:1 A359:3 A35K:3 A388:1 B77W:4 B77L:2 B788:2 B789:2"},
    {"ETD", "A320:2 A321:1 A35K:1 A388:1 B77W:1 B789:4 B78X:1"},
    {"SVA", "A320:3 A321:1 A333:3 B77W:3 B789:2 B78X:1"},
    {"ELY", "B738:2 B739:1 B772:1 B788:1 B789:2"},
    {"RAM", "B738:3 B38M:1 E190:1 B788:1 B789:1 AT76:1"},
    {"ETH", "B738:2 B38M:2 A359:3 B77L:2 B77W:1 B788:3 B789:1 DH8D:4"},
    {"AIC", "A320:3 A20N:6 A21N:2 A359:1 B77W:1 B788:2 B789:1"},
    {"IGO", "A320:1 A20N:6 A21N:5 AT76:2"},
    {"SIA", "B738:1 B38M:1 A359:6 A388:1 B77W:2 B78X:2"},
    {"CPA", "A21N:2 A333:4 A359:3 A35K:2 B77W:5 B748:1"},
    {"JAL", "B738:4 B763:2 B788:2 B789:2 A359:2 A35K:1 B77W:1"},
    {"ANA", "B738:3 A20N:1 A21N:2 B763:2 B788:3 B789:4 B78X:1 B772:1 B77W:1 DH8D:2"},
    {"KAL", "B738:2 B739:1 A21N:2 BCS3:1 A333:2 A332:1 B772:1 B77W:3 B789:2 B78X:1 B748:1"},
    {"QFA", "B738:6 A332:2 A333:1 A388:1 B789:2"},
    {"VOZ", "B737:1 B738:6 B38M:2"},
    {"JST", "A320:5 A20N:2 A21N:3 B788:2"},
    {"ANZ", "A320:2 A20N:1 A21N:2 B77W:1 B789:3 AT76:4 DH8C:3"},
    /* freight */
    {"FDX", "B752:3 B763:5 B77L:3 A306:2 C208:4 AT76:1"},
    {"UPS", "B752:4 B763:5 A306:3 B744:1 B748:3"},
    {"GTI", "B744:4 B748:3 B763:1 B77L:1"},
    {"CLX", "B744:1 B748:1"},
    {"BOX", "B77L:1"},
    {"BCS", "A306:2 A333:2"},
    {"AJT", "B763:3 B752:1"},
    {"DAE", "B752:1 B763:1"},
    /* private flying */
    {"NJE", "C56X:2 C68A:2 E55P:3 CL35:2 F2TH:1 GLEX:1"},
    {"VJT", "CL35:2 CL60:2 GLEX:3 GL7T:1"},
};

static const char *fleet(const char *airline)
{
    size_t i;
    for (i = 0; i < sizeof FLEET / sizeof FLEET[0]; i++)
        if (FLEET[i].airline[0] == airline[0] && strcmp(FLEET[i].airline, airline) == 0) /* the letter alone is quicker: asked for every type */
            return FLEET[i].types;
    return NULL;
}

unsigned sbx_type_share(const char *airline, const sbx_type *t)
{
    const char *p = fleet(airline);
    size_t n = strlen(t->icao);
    if (p == NULL)
        return type_private(t) ? 0u : t->common;
    while (*p != '\0') {
        if (strncmp(p, t->icao, n) == 0 && p[n] == ':') {
            unsigned v = 0;
            for (p += n + 1u; *p >= '0' && *p <= '9'; p++)
                v = v * 10u + (unsigned)(*p - '0');
            return v;
        }
        while (*p != '\0' && *p != ' ')
            p++;
        while (*p == ' ')
            p++;
    }
    return 0;
}

const char *fleet_at(size_t i, const char **types)
{
    if (i >= sizeof FLEET / sizeof FLEET[0])
        return NULL;
    *types = FLEET[i].types;
    return FLEET[i].airline;
}

/* Flown by owners, companies and clubs, under its registration. */
int type_private(const sbx_type *t)
{
    static const char large[][5] = {"CL60", "GLF2", "GLF3", "GLF4", "GLF5", "GLF6", "GA5C", "GLEX", "GL5T", "GL7T", "FA7X", "FA8X", "F900"};
    static const char lines[][5] = {"C208", "DHC6", "BE99", "J328"};
    size_t i;
    if (t->engine == 'P' || t->engine == 'H')
        return 1;
    if (t->weight == 'H')
        return 0;
    if (t->weight == 'L') {
        for (i = 0; i < sizeof large / sizeof large[0]; i++)
            if (strcmp(large[i], t->icao) == 0)
                return 1;
        return 0;
    }
    if (t->engine == 'T' && t->weight == 'M')
        return strcmp(t->icao, "B350") == 0 || strcmp(t->icao, "BE30") == 0;
    for (i = 0; i < sizeof lines / sizeof lines[0]; i++)
        if (strcmp(lines[i], t->icao) == 0)
            return 0;
    return 1;
}
