/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "app/curl.h"

#include <stddef.h>

#include "net/child.h"
#include "text/server.h"

const char *const curl_env[] = {"http_proxy", "https_proxy", "HTTPS_PROXY", "all_proxy", "ALL_PROXY", "no_proxy",
                                "NO_PROXY", "SSL_CERT_FILE", "SSL_CERT_DIR", "CURL_CA_BUNDLE", NULL};

const char *curl_problem(int code)
{
    switch (code) {
    case CHILD_ESTART: return TE(server_metar_log_why_not_started);
    case CHILD_ETIME:
    case 28: return TE(server_metar_log_why_no_answer);
    case CHILD_ESIZE:
    case 63: return TE(server_metar_log_why_too_long);
    case CHILD_ESTOP: return TE(server_metar_log_why_stopping);
    case CHILD_ECRASH: return TE(server_metar_log_why_crashed);
    case 5:
    case 6: return TE(server_metar_log_why_not_resolved);
    case 7: return TE(server_metar_log_why_connection_refused);
    case 35:
    case 58:
    case 60: return TE(server_metar_log_why_tls);
    default: return NULL;
    }
}
