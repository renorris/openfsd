/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* openfsd-client: the GUI client (docs/client.md). With no options it
 * opens the launcher (launcher.c); with --map, a map window on one network
 * (mapwin.c), which is how the launcher starts each map: as a process of
 * its own.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/slice.h"
#include "gui/adapters.h"
#include "gui/app.h"
#include "gui/settings.h"
#include "gui_notices.h" /* generated: $(BUILD)/gen/gui_notices.h */
#include "net/sock.h"
#include "text/gui.h"

static void usage(void)
{
    fprintf(stderr, "%s\n%s\n", T(gui_cli_usage), T(gui_cli_usage_more));
}

static int parse_pair(const char *z, char sep, double *a, double *b)
{
    const char *c = strchr(z, sep);
    if (c == NULL)
        return -1;
    return slice_to_double(slice_make(z, (size_t)(c - z)), a) == 0 && slice_to_double(slice_cstr(c + 1), b) == 0
               ? 0
               : -1;
}

int main(int argc, char **argv)
{
    static gopts o;
    const char *opt_dir = NULL;
    char link[JOINLINK_MAX + 1];
    int i, rc;

    app_language(NULL);
    /* The terminal reads its own. A clicked link never comes this way: "--url" is first then. */
    if (argc > 1 && strcmp(argv[1], "--sweatbox-cli") == 0) {
        if (sock_global_init() != 0)
            return 1;
        return sbxcli_run(argc - 2, argv + 2);
    }
    /* First of all a clicked link: it is not trusted, and nothing may follow it. */
    switch (greq_args(argc, argv, link)) {
    case GREQ_ARGS_NONE: break;
    case GREQ_ARGS_REFUSED:
        app_complain("%s", T(gui_cli_url_not_last));
        return 2;
    default: /* one that is not a join link ("") is shown as that */
        o.req.kind = GREQ_JOIN;
        app_copy(o.req.link, sizeof o.req.link, link);
        argc -= argc == 2 ? 1 : 2;
        break;
    }
    o.p2p = o.tab = -1;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        int takes = 1;
        if (strcmp(a, "--map") == 0 || strcmp(a, "--connect") == 0) {
            o.map = 1;
            takes = 0;
        } else if (strcmp(a, "--sweatbox") == 0) {
            o.sweatbox = 1;
            takes = 0;
        } else if (o.sweatbox && a[0] != '-' && a[0] != '\0') {
            if (o.nfile < (int)(sizeof o.file / sizeof o.file[0]))
                o.file[o.nfile++] = a;
            takes = 0;
        } else if (strcmp(a, "--quiet") == 0) {
            o.quiet = 1;
            takes = 0;
        } else if (strcmp(a, "--password-stdin") == 0) {
            o.pw_stdin = 1;
            takes = 0;
        } else if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            usage();
            return 0;
        } else if (strcmp(a, "--version") == 0) {
            puts("openfsd-client " OPENFSD_VERSION);
            return 0;
        } else if (strcmp(a, "--licenses") == 0) {
            fputs(NOTICES_TXT, stdout);
            return 0;
        } else if (strcmp(a, "--programs") == 0) {
            o.programs = 1;
            takes = 0;
        } else if (strcmp(a, "--voice") == 0) {
            o.voice = 1;
            takes = 0;
        } else if (strcmp(a, "--all-clients") == 0) {
            o.show_all = 1;
            takes = 0;
        } else if (strcmp(a, "--sign-in") == 0) {
            o.sign_in = 1;
            takes = 0;
        } else if (strcmp(a, "--look") == 0) {
            o.look = 1;
            takes = 0;
        } else if (v == NULL) {
            app_complain(T(gui_cli_needs_value), a);
            return 2;
        } else if (strcmp(a, "--launch") == 0) {
            if (gad_find(v) == NULL && greq_window(v) < 0) {
                app_complain("%s", T(gui_cli_launch_values));
                return 2;
            }
            if (o.req.kind == GREQ_NONE) {
                o.req.kind = GREQ_LAUNCH;
                app_copy(o.req.id, sizeof o.req.id, v);
            }
        } else if (strcmp(a, "--link") == 0) {
            o.link = v;
        } else if (strcmp(a, "--cid") == 0) {
            if (slice_to_u64(slice_cstr(v), 10, &o.cid) != 0 || o.cid == 0 || o.cid > 0x7FFFFFFFu) {
                app_complain("%s", T(gui_cli_cid_values));
                return 2;
            }
        } else if (strcmp(a, "--label") == 0) {
            o.label = v;
        } else if (strcmp(a, "--name") == 0) {
            o.name = v;
        } else if (strcmp(a, "--title") == 0) {
            o.title = v;
        } else if (strcmp(a, "--password-env") == 0) {
            o.pw_env = v;
        } else if (strcmp(a, "--p2p") == 0) {
            o.p2p = gset_p2p_parse(v);
            if (o.p2p < 0) {
                app_complain("%s", T(gui_cli_p2p_values));
                return 2;
            }
        } else if (strcmp(a, "--group") == 0) {
            o.group = v;
        } else if (strcmp(a, "--center") == 0) {
            if (parse_pair(v, ',', &o.lat, &o.lon) != 0 || o.lat < -89.0 || o.lat > 89.0 || o.lon < -180.0 ||
                o.lon > 180.0) {
                app_complain("%s", T(gui_cli_center_values));
                return 2;
            }
            o.have_center = 1;
        } else if (strcmp(a, "--range") == 0) {
            if (slice_to_double(slice_cstr(v), &o.range) != 0 || o.range < 0.5 || o.range > 25000.0) {
                app_complain("%s", T(gui_cli_range_values));
                return 2;
            }
            o.have_range = 1;
        } else if (strcmp(a, "--select") == 0) {
            o.select = v;
        } else if (strcmp(a, "--tune") == 0) {
            o.tune = v;
        } else if (strcmp(a, "--tab") == 0) {
            o.tab = strcmp(v, "control") == 0 ? 0 : strcmp(v, "scenario") == 0 ? 1 : strcmp(v, "airport") == 0 ? 2 : -1;
            if (o.tab < 0) {
                app_complain("%s", T(gui_cli_tab_values));
                return 2;
            }
        } else if (strcmp(a, "--config") == 0) {
            opt_dir = v;
        } else if (strcmp(a, "--size") == 0) {
            double w = 0, h = 0;
            if (parse_pair(v, 'x', &w, &h) != 0 || w < 640 || h < 420 || w > 8192 || h > 8192) {
                app_complain("%s", T(gui_cli_size_values));
                return 2;
            }
            o.win_w = (int)w;
            o.win_h = (int)h;
        } else if (strcmp(a, "--scale") == 0) {
            if (slice_to_double(slice_cstr(v), &o.scale) != 0 || o.scale < 0.5 || o.scale > 4.0) {
                app_complain("%s", T(gui_cli_scale_values));
                return 2;
            }
        } else if (strcmp(a, "--screenshot") == 0) {
            o.shot = v;
        } else if (strcmp(a, "--press") == 0) {
            o.press = v;
        } else if (strcmp(a, "--exit-after") == 0) {
            if (slice_to_double(slice_cstr(v), &o.exit_after) != 0 || o.exit_after <= 0.0) {
                app_complain("%s", T(gui_cli_exit_after_values));
                return 2;
            }
        } else {
            app_complain(T(gui_cli_unknown_option), a);
            usage();
            return 2;
        }
        i += takes;
    }
    if ((o.shot != NULL || o.press != NULL) && o.exit_after <= 0.0) {
        app_complain("%s", T(gui_cli_needs_exit_after));
        return 2;
    }
    if ((o.map || o.sign_in || (o.sweatbox && o.link != NULL)) && (o.link == NULL || o.cid == 0)) {
        app_complain("%s", T(gui_cli_needs_link_cid));
        return 2;
    }
    if (o.look && o.link == NULL) {
        app_complain("%s", T(gui_cli_look_needs_link));
        return 2;
    }
    if (opt_dir != NULL) {
        app_copy(o.dir, sizeof o.dir, opt_dir);
        o.have_dir = 1;
    } else {
        o.have_dir = app_default_dir(o.dir, sizeof o.dir) == 0;
    }
    if (o.have_dir)
        app_language(o.dir);
    if (sock_global_init() != 0) {
        app_complain("%s", T(gui_cli_no_network));
        return 1;
    }
    rc = o.sign_in ? signin_run(&o)
         : o.look  ? look_run(&o)
         : o.sweatbox ? sbxwin_run(&o)
         : o.map ? mapwin_run(&o) : launcher_run(&o);
    return rc;
}
