/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Are swift's value types as large as sw_abi.h says? Asked of the running program before anything is built. */
#include <stdio.h>
#include <string.h>

#include "sw_glue.h"
#include "text/swift.h"

static const struct { const char *name; size_t size; } sizes[] = {
#define V(name, type) {"swift::misc::" name, sizeof(type)}
    {"QString", sizeof(sw_str)}, {"QDateTime", sizeof(sw_time)}, {"QJsonObject", sizeof(sw_json)},
    V("aviation::CAircraftSituation", sw_sit), V("aviation::CCallsign", sw_callsign), V("aviation::CCallsignSet", sw_callsigns),
    V("aviation::CTransponder", sw_xpdr),
    V("aviation::CAircraftParts", sw_parts), V("aviation::CAircraftLights", sw_lights), V("aviation::CAircraftEngine", sw_engine),
    V("aviation::CAircraftEngineList", sw_engines), V("aviation::CAltitude", sw_alt), V("aviation::CHeading", sw_heading),
    V("aviation::COnGroundInfo", sw_ground), V("aviation::CAircraftVelocity", sw_velocity),
    V("aviation::CFlightPlan", sw_plan), V("aviation::CFlightPlanAircraftInfo", sw_plan_info),
    V("aviation::CAirportIcaoCode", sw_airport), V("aviation::CInformationMessage", sw_info),
    V("physical_quantities::CAngle", sw_num), V("physical_quantities::CLength", sw_num), V("physical_quantities::CSpeed", sw_num),
    V("physical_quantities::CFrequency", sw_num), V("physical_quantities::CTime", sw_num),
    V("geo::CCoordinateGeodetic", sw_coord), V("geo::CElevationPlane", sw_elev),
    V("simulation::CSimulatedAircraft", sw_aircraft),
    V("network::CTextMessage", sw_text), V("network::CTextMessageList", sw_texts), V("network::CUser", sw_user),
    V("network::CServer", sw_server), V("network::CFsdSetup", sw_setup), V("network::CEcosystem", sw_eco),
    V("network::CConnectionStatus", sw_status), V("network::CLoginMode", sw_mode), V("CStatusMessage", sw_msg),
#undef V
};

int sw_check_sizes(char *why, size_t cap)
{
    size_t i;
    for (i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        sw_bytes_view name;
        sw_qtype t;
        int64_t n;
        name.p = sizes[i].name;
        name.n = (int64_t)strlen(name.p);
        t.p = NULL;
        sw.q_type_name(&t, &name);
        n = t.p != NULL ? sw.q_type_size(&t) : -1;
        /* ours are rounded up to 8 */
        if (n <= 0 || ((size_t)n + 7) / 8 * 8 != sizes[i].size) {
            text_snprintf(why, cap, TE(swift_log_size), sizes[i].name, (long long)n, (unsigned)sizes[i].size);
            return -1;
        }
    }
    return 0;
}
