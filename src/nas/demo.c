/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "nas/demo.h"

#include <stdint.h>
#include <string.h>

/* Pieces stay under 4095 characters each (the longest string literal C99
 * promises); the document is put together at run time. */

static void put_filter_menu(buf *b)
{
    int i;
    buf_puts(b, "\"filterMenu\":[");
    for (i = 1; i <= 40; i++) {
        if (i > 1)
            buf_putc(b, ',');
        buf_puts(b, "{\"id\":\"f");
        buf_put_u64(b, (uint64_t)i);
        buf_puts(b, i == 1 ? "\",\"labelLine1\":\"RWYS\",\"labelLine2\":\"\"}" : "\",\"labelLine1\":\"\",\"labelLine2\":\"\"}");
    }
    buf_puts(b, "],\"bcgMenu\":[\"MAP\"");
    for (i = 2; i <= 40; i++)
        buf_puts(b, ",\"\"");
    buf_putc(b, ']');
}

void nas_demo_artcc(buf *b)
{
    buf_puts(b, "{\"id\":\"EISN\",\"lastUpdatedAt\":\"2026-12-16T00:00:00Z\",\"facility\":{"
                "\"id\":\"EISN\",\"type\":\"Artcc\",\"name\":\"Shannon Test Centre\","
                "\"eramConfiguration\":{\"nasId\":\"S\",\"sectors\":[],\"internalAirports\":[\"EIDW\"],"
                "\"beaconCodeBanks\":[{\"id\":\"eisn-bcb1\",\"category\":\"Internal\",\"priority\":\"Primary\","
                "\"subset\":1,\"start\":2201,\"end\":2277}],"
                "\"geoMaps\":[{\"id\":\"eisn-gm1\",\"name\":\"EISN\",\"labelLine1\":\"EISN\",\"labelLine2\":\"TEST\","
                "\"videoMapIds\":[\"eisn-radar\"],");
    put_filter_menu(b);
    buf_puts(b, "}]},"
                "\"positions\":[{\"id\":\"eisn-ctr\",\"name\":\"Shannon Centre\",\"starred\":true,"
                "\"radioName\":\"Shannon Control\",\"callsign\":\"EISN_CTR\",\"frequency\":127500000,"
                "\"eramConfiguration\":{\"sectorId\":\"01\"},\"transceiverIds\":[]},"
                "{\"id\":\"eisn-n\",\"name\":\"Shannon North\",\"starred\":false,"
                "\"radioName\":\"Shannon Control\",\"callsign\":\"EISN_N_CTR\",\"frequency\":124700000,"
                "\"eramConfiguration\":{\"sectorId\":\"02\"},\"transceiverIds\":[]}],"
                "\"neighboringFacilityIds\":[],\"nonNasFacilityIds\":[],"
                "\"childFacilities\":[{\"id\":\"DUB\",\"type\":\"Tracon\",\"name\":\"Dublin Approach\","
                "\"starsConfiguration\":{\"areas\":[{\"id\":\"dub-a\",\"name\":\"DUBLIN\","
                "\"visibilityCenter\":{\"lat\":53.4213,\"lon\":-6.2701},\"surveillanceRange\":60,"
                "\"underlyingAirports\":[\"EIDW\"],\"ssaAirports\":[\"EIDW\"],"
                "\"towerListConfigurations\":[{\"id\":\"dub-tl1\",\"airportId\":\"EIDW\",\"range\":30}]}],"
                "\"internalAirports\":[\"EIDW\"],\"videoMapIds\":[\"eisn-radar\"],"
                "\"mapGroups\":[{\"id\":\"dub-mg1\",\"mapIds\":[1],\"tcps\":[\"1A\",\"1D\"]}],"
                "\"tcps\":[{\"subset\":1,\"sectorId\":\"A\",\"id\":\"dub-tcp-1a\",\"parentTcpId\":null,"
                "\"terminalSector\":null},"
                "{\"subset\":1,\"sectorId\":\"D\",\"id\":\"dub-tcp-1d\",\"parentTcpId\":\"dub-tcp-1a\","
                "\"terminalSector\":null}],"
                "\"beaconCodeBanks\":[{\"id\":\"dub-bcb1\",\"type\":\"Any\",\"subset\":null,\"start\":4601,"
                "\"end\":4677}]},");
    buf_puts(b, "\"flightStripsConfiguration\":{\"stripBays\":[{\"id\":\"dub-arr\",\"name\":\"ARRIVALS\","
                "\"numberOfRacks\":2,\"defaultRack\":0}],\"externalBays\":[],\"displayDestinationAirportIds\":true,"
                "\"displayBarcodes\":false,\"enableArrivalStrips\":true,\"enableSeparateArrDepPrinters\":false,"
                "\"lockSeparators\":false},");
    buf_puts(b, "\"positions\":[{\"id\":\"dub-app\",\"name\":\"Dublin Approach\",\"starred\":true,"
                "\"radioName\":\"Dublin Approach\",\"callsign\":\"EIDW_APP\",\"frequency\":121100000,"
                "\"starsConfiguration\":{\"areaId\":\"dub-a\",\"colorSet\":\"Tcw\",\"tcpId\":\"dub-tcp-1a\"},"
                "\"transceiverIds\":[]},"
                "{\"id\":\"dub-dir\",\"name\":\"Dublin Director\",\"starred\":false,"
                "\"radioName\":\"Dublin Director\",\"callsign\":\"EIDW_F_APP\",\"frequency\":119550000,"
                "\"starsConfiguration\":{\"areaId\":\"dub-a\",\"colorSet\":\"Tcw\",\"tcpId\":\"dub-tcp-1d\"},"
                "\"transceiverIds\":[]}],"
                "\"neighboringFacilityIds\":[],\"nonNasFacilityIds\":[],"
                "\"childFacilities\":[{\"id\":\"EIDW\",\"type\":\"Atct\",\"name\":\"Dublin Tower\","
                "\"asdexConfiguration\":{\"videoMapId\":\"eidw-surface\",\"defaultRotation\":0,"
                "\"defaultZoomRange\":100,\"targetVisibilityRange\":15,\"targetVisibilityCeiling\":1500,"
                "\"fixRules\":[{\"id\":\"eidw-fr1\",\"searchPattern\":\"SUROX\",\"fixId\":\"SUR\"}],"
                "\"useDestinationIdAsFix\":true,\"runwayConfigurations\":[{\"id\":\"west\",\"name\":\"WEST\","
                "\"arrivalRunwayIds\":[\"28L\"],\"departureRunwayIds\":[\"28L\"],\"holdShortRunwayPairs\":[]}],"
                "\"positions\":[{\"id\":\"eidw-asdex-lc\",\"name\":\"LC\",\"runwayIds\":[\"10R-28L\"]}],"
                "\"defaultPositionId\":\"eidw-asdex-lc\",\"towerLocation\":{\"lat\":53.4275,\"lon\":-6.256}},");
    buf_puts(b, "\"saidConfiguration\":{\"vendor\":\"Saab\",\"saabConfiguration\":{\"videoMapId\":\"eidw-surface\","
                "\"defaultRotation\":0,\"defaultZoomRange\":100,"
                "\"fixRules\":[{\"id\":\"eidw-sfr1\",\"searchPattern\":\"SUROX\",\"fixId\":\"SUR\"}],"
                "\"useDestinationIdAsFix\":true,\"towerLocation\":{\"lat\":53.4275,\"lon\":-6.256}}},"
                "\"flightStripsConfiguration\":{\"stripBays\":[{\"id\":\"eidw-cd\",\"name\":\"DELIVERY\","
                "\"numberOfRacks\":2,\"defaultRack\":0},{\"id\":\"eidw-gc\",\"name\":\"GROUND\","
                "\"numberOfRacks\":3,\"defaultRack\":null}],"
                "\"externalBays\":[{\"facilityId\":\"DUB\",\"bayId\":\"dub-arr\"}],"
                "\"displayDestinationAirportIds\":true,\"displayBarcodes\":false,\"enableArrivalStrips\":true,"
                "\"enableSeparateArrDepPrinters\":true,\"lockSeparators\":false},"
                "\"towerCabConfiguration\":{\"videoMapId\":\"eidw-surface\",\"defaultRotation\":0,"
                "\"defaultZoomRange\":150,\"aircraftVisibilityCeiling\":6000,"
                "\"towerLocation\":{\"lat\":53.4275,\"lon\":-6.256}},"
                "\"positions\":[{\"id\":\"eidw-twr\",\"name\":\"Dublin Tower\",\"starred\":true,"
                "\"radioName\":\"Dublin Tower\",\"callsign\":\"EIDW_TWR\",\"frequency\":118600000,"
                "\"transceiverIds\":[]},"
                "{\"id\":\"eidw-gnd\",\"name\":\"Dublin Ground\",\"starred\":false,"
                "\"radioName\":\"Dublin Ground\",\"callsign\":\"EIDW_GND\",\"frequency\":121800000,"
                "\"transceiverIds\":[]}],"
                "\"neighboringFacilityIds\":[],\"nonNasFacilityIds\":[],\"childFacilities\":[]}]}]},");
    buf_puts(b, "\"visibilityCenters\":[{\"lat\":53.4213,\"lon\":-6.2701}],"
                "\"aliasesLastUpdatedAt\":\"2026-12-16T00:00:00Z\","
                "\"videoMaps\":[{\"id\":\"eisn-radar\",\"name\":\"EISN TEST RADAR MAP\",\"shortName\":\"RWYS\","
                "\"sourceFileName\":\"eisn-radar.geojson\",\"tags\":[],\"lastUpdatedAt\":\"2026-12-16T00:00:00Z\","
                "\"starsBrightnessCategory\":\"A\",\"starsId\":1,\"starsAlwaysVisible\":false,\"tdmOnly\":false},"
                "{\"id\":\"eidw-surface\",\"name\":\"EIDW SURFACE\",\"shortName\":null,"
                "\"sourceFileName\":\"eidw-surface.geojson\",\"tags\":[],\"lastUpdatedAt\":\"2026-12-16T00:00:00Z\","
                "\"starsBrightnessCategory\":\"A\",\"starsId\":null,\"starsAlwaysVisible\":false,\"tdmOnly\":false}],"
                "\"transceivers\":[],\"restrictions\":[],\"airportGroups\":[],\"autoAtcRules\":[],"
                "\"commonUrls\":[],\"airspaceConfigurations\":[]}");
}

int nas_demo_video_map(const char *id, buf *b)
{
    if (strcmp(id, "eisn-radar") == 0) {
        buf_puts(b, "{\"type\":\"FeatureCollection\",\"features\":["
                    "{\"type\":\"Feature\",\"geometry\":{\"type\":\"Point\",\"coordinates\":[-6.2701,53.4213]},"
                    "\"properties\":{\"isLineDefaults\":true,\"filters\":[1],\"bcg\":1,\"style\":\"Solid\","
                    "\"thickness\":1}},"
                    "{\"type\":\"Feature\",\"geometry\":{\"type\":\"LineString\","
                    "\"coordinates\":[[-6.2897,53.4213],[-6.2505,53.4213]]},\"properties\":{}},"
                    "{\"type\":\"Feature\",\"geometry\":{\"type\":\"LineString\","
                    "\"coordinates\":[[-6.2701,53.338],[-6.2701,53.5046]]},\"properties\":{\"style\":\"ShortDashed\"}}"
                    "]}");
        return 0;
    }
    if (strcmp(id, "eidw-surface") == 0) {
        buf_puts(b, "{\"type\":\"FeatureCollection\",\"features\":["
                    "{\"type\":\"Feature\",\"geometry\":{\"type\":\"Polygon\",\"coordinates\":[["
                    "[-6.2897,53.4211],[-6.2505,53.4211],[-6.2505,53.4215],[-6.2897,53.4215],[-6.2897,53.4211]"
                    "]]},\"properties\":{\"asdex\":\"Runway\",\"color\":\"#404040\",\"zIndex\":1}},"
                    "{\"type\":\"Feature\",\"geometry\":{\"type\":\"LineString\","
                    "\"coordinates\":[[-6.2897,53.4213],[-6.2505,53.4213]]},"
                    "\"properties\":{\"color\":\"#FFFF00\",\"thickness\":1,\"zIndex\":2}}"
                    "]}");
        return 0;
    }
    return -1;
}

/* ---- the nav data file: protobuf (strings and messages length-delimited,
 * doubles fixed64 little-endian) ---- */

static void pb_key(buf *b, unsigned field, unsigned wire) { buf_putc(b, (char)(field << 3 | wire)); }

static void pb_len(buf *b, size_t n)
{
    do {
        unsigned char c = (unsigned char)(n & 0x7f);
        n >>= 7;
        if (n)
            c |= 0x80;
        buf_putc(b, (char)c);
    } while (n);
}

static void pb_str(buf *b, unsigned field, const char *s)
{
    pb_key(b, field, 2);
    pb_len(b, strlen(s));
    buf_puts(b, s);
}

static void pb_double(buf *b, unsigned field, double v)
{
    uint64_t u;
    unsigned i;
    memcpy(&u, &v, sizeof u);
    pb_key(b, field, 1);
    for (i = 0; i < 8; i++)
        buf_putc(b, (char)(u >> (8 * i) & 0xff));
}

static void pb_msg(buf *b, unsigned field, const buf *m)
{
    pb_key(b, field, 2);
    pb_len(b, m->len);
    buf_put(b, m->p, m->len);
}

static void pb_geo(buf *b, unsigned field, double lat, double lon)
{
    buf g;
    buf_init(&g, 64);
    pb_double(&g, 1, lat);
    pb_double(&g, 2, lon);
    pb_msg(b, field, &g);
    buf_free(&g);
}

static void pb_airport(buf *b, const char *id, const char *artcc, const char *name, double elev, double lat, double lon)
{
    buf a;
    buf_init(&a, 1024);
    pb_str(&a, 1, id); /* the FAA id: outside the US, the ICAO code too */
    pb_str(&a, 2, id);
    pb_str(&a, 3, artcc);
    pb_str(&a, 4, name);
    pb_double(&a, 5, elev);
    pb_geo(&a, 6, lat, lon);
    pb_msg(b, 1, &a);
    buf_free(&a);
}

static void pb_fix(buf *b, const char *id, double lat, double lon)
{
    buf f;
    buf_init(&f, 256);
    pb_str(&f, 1, id);
    pb_geo(&f, 2, lat, lon);
    pb_msg(b, 2, &f);
    buf_free(&f);
}

void nas_demo_navdata(buf *out)
{
    pb_airport(out, "EIDW", "EISN", "DUBLIN", 242.0, 53.4213, -6.2701);
    pb_fix(out, "DUBTS", 53.5, -6.0);
}

const char *nas_demo_aliases(void)
{
    return "; EISN test aliases\n"
           ".tw contact Dublin Tower 118.6\n"
           ".dct proceed direct $1\n";
}
