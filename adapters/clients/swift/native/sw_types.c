/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Are swift's value types as large as sw_abi.h says? Asked of the running program before anything is built. */
#include <stdio.h>
#include <string.h>

#include "sw_glue.h"

static const struct { const char *name; size_t size; } sizes[] = {
#define T(name, type) {"swift::misc::" name, sizeof(type)}
    {"QString", sizeof(sw_str)}, {"QDateTime", sizeof(sw_time)}, {"QJsonObject", sizeof(sw_json)},
    T("aviation::CAircraftSituation", sw_sit), T("aviation::CCallsign", sw_callsign), T("aviation::CCallsignSet", sw_callsigns), T("aviation::CTransponder", sw_xpdr),
    T("aviation::CAircraftParts", sw_parts), T("aviation::CAircraftLights", sw_lights), T("aviation::CAircraftEngine", sw_engine),
    T("aviation::CAircraftEngineList", sw_engines), T("aviation::CAltitude", sw_alt), T("aviation::CHeading", sw_heading),
    T("aviation::COnGroundInfo", sw_ground), T("aviation::CAircraftVelocity", sw_velocity),
    T("aviation::CFlightPlan", sw_plan), T("aviation::CFlightPlanAircraftInfo", sw_plan_info),
    T("aviation::CAirportIcaoCode", sw_airport), T("aviation::CInformationMessage", sw_info),
    T("physical_quantities::CAngle", sw_num), T("physical_quantities::CLength", sw_num), T("physical_quantities::CSpeed", sw_num),
    T("physical_quantities::CFrequency", sw_num), T("physical_quantities::CTime", sw_num),
    T("geo::CCoordinateGeodetic", sw_coord), T("geo::CElevationPlane", sw_elev),
    T("simulation::CSimulatedAircraft", sw_aircraft),
    T("network::CTextMessage", sw_text), T("network::CTextMessageList", sw_texts), T("network::CUser", sw_user),
    T("network::CServer", sw_server), T("network::CFsdSetup", sw_setup), T("network::CEcosystem", sw_eco),
    T("network::CConnectionStatus", sw_status), T("network::CLoginMode", sw_mode), T("CStatusMessage", sw_msg),
#undef T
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
            (void)snprintf(why, cap, "%s has %lld bytes, not %u", sizes[i].name, (long long)n, (unsigned)sizes[i].size);
            return -1;
        }
    }
    return 0;
}
