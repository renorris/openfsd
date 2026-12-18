/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* gui-demo: a demo network for the GUI client (docs/client.md). A v2
 * server on a UDP port with an in-memory store and simulated pilots
 * (tests/unit/gui_world.c) that fly circles, file flight plans and talk on
 * 122.800. Prints the join link; any CID logs in with the password "demo".
 *
 *   build/gui-demo [--listen ADDR] [--pilots N] [--center LAT,LON]
 *                  [--chatter] [--seconds S] [--link-file FILE]
 */
#include <stdio.h>
#include <string.h>

#include "core/center.h"
#include "core/log.h"
#include "core/slice.h"
#include "gui_world.h"
#include "net/loop.h"
#include "net/sock.h"

static int parse_center(const char *z, double *lat, double *lon)
{
    const char *c = strchr(z, ',');
    if (c == NULL)
        return -1;
    return slice_to_double(slice_make(z, (size_t)(c - z)), lat) == 0 && slice_to_double(slice_cstr(c + 1), lon) == 0
               ? 0
               : -1;
}

int main(int argc, char **argv)
{
    gw_config cfg;
    gw *w;
    loop *l;
    double seconds = 0;
    const char *link_file = NULL;
    long long end;
    int i;
    memset(&cfg, 0, sizeof cfg);
    cfg.listen = "127.0.0.1:6810";
    cfg.pilots = 24;
    cfg.lat = OPENFSD_CENTER_LAT;
    cfg.lon = OPENFSD_CENTER_LON;
    for (i = 1; i < argc; i++) {
        const char *o = argv[i], *v = i + 1 < argc ? argv[i + 1] : "";
        uint64_t n;
        if (strcmp(o, "--chatter") == 0) {
            cfg.chatter = 1;
            continue;
        }
        if (strcmp(o, "--listen") == 0) {
            cfg.listen = v;
        } else if (strcmp(o, "--pilots") == 0 && slice_to_u64(slice_cstr(v), 10, &n) == 0 && n >= 1 &&
                   n <= GW_MAX_PILOTS) {
            cfg.pilots = (size_t)n;
        } else if (strcmp(o, "--center") == 0 && parse_center(v, &cfg.lat, &cfg.lon) == 0) {
        } else if (strcmp(o, "--seconds") == 0 && slice_to_double(slice_cstr(v), &seconds) == 0) {
        } else if (strcmp(o, "--link-file") == 0 && v[0]) {
            link_file = v;
        } else {
            fprintf(stderr, "usage: gui-demo [--listen ADDR] [--pilots 1..%d] [--center LAT,LON] [--chatter] "
                            "[--seconds S] [--link-file FILE]\n",
                    GW_MAX_PILOTS);
            return 2;
        }
        i++;
    }
    if (sock_global_init() != 0)
        return 1;
    l = loop_new();
    if (l == NULL)
        return 1;
    cfg.l = l;
    w = gw_start(&cfg);
    if (w == NULL) {
        fprintf(stderr, "gui-demo: cannot start the server on %s\n", cfg.listen);
        loop_free(l);
        return 1;
    }
    printf("%s\n", gw_link(w));
    fflush(stdout);
    if (link_file != NULL) {
        FILE *f = fopen(link_file, "w");
        if (f != NULL) {
            fprintf(f, "%s\n", gw_link(w));
            fclose(f);
        }
    }
    end = seconds > 0 ? loop_now_ms() + (long long)(seconds * 1000.0) : 0;
    while (end == 0 || loop_now_ms() < end) {
        loop_run_once(l, gw_timeout_ms(w, 100));
        gw_service(w);
    }
    gw_stop(w);
    loop_free(l);
    return 0;
}
