/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What metar.c and winds.c have in common: they fetch with the program curl (net/child.h). A request for a weather report carries the
 * name "openfsd", one for a forecast curl's own. Neither says more of who asks. */
#ifndef OPENFSD_APP_CURL_H
#define OPENFSD_APP_CURL_H

/* What curl needs of our environment to get out through a proxy or with other CAs (child_spec.env). */
extern const char *const curl_env[];
/* Why it did not work, for a log line (TE): of child_run's result. NULL: there is no text for it. */
const char *curl_problem(int code);

#endif
