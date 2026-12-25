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
#include "net/sock.h"

static void usage(void)
{
    fputs("usage: openfsd-client [options]          the launcher\n"
          "       openfsd-client --map [options]    a map window on one network\n"
          "       openfsd-client --sweatbox [options] [FILE...]\n"
          "                                         the sweatbox: training aircraft; without --link, its editors\n"
          "  --link URL          join link openfsd://host:port#key\n"
          "  --cid N             account (CID)\n"
          "  --label CALLSIGN    callsign shown to others\n"
          "  --name TEXT         real name\n"
          "  --password-env VAR  read the password from environment variable VAR\n"
          "  --password-stdin    read the password from the first line of standard input\n"
          "  --p2p off|group|nearby, --group CODE\n"
          "  --config DIR        settings directory (default ~/.openfsd-client)\n"
          "  --size WxH          window size\n"
          "  --scale F           UI scale (default: the screen's)\n"
          "  --screenshot FILE   write a PNG of the window, then exit (with --exit-after)\n"
          "  --exit-after S      exit after S seconds\n"
          "  --quiet             no log on stderr\n"
          "  --version           print the version and exit\n"
          "launcher:\n"
          "  --programs          open on updates and adapters\n"
          "  --all-clients       show the clients that are not on this computer too\n"
          "  --launch CLIENT     press that client's button: vpilot, xpilot, swift, euroscope, vatsys, vrc,\n"
          "                      map or sweatbox\n"
          "  --url LINK          a join link the user clicked; must come last\n"
          "map window (--map; --connect is the same):\n"
          "  --title TEXT        the network's name, for the window\n"
          "  --center LAT,LON    map centre (degrees)\n"
          "  --range NM          map radius\n"
          "  --select CALLSIGN   select this aircraft once it is in view\n"
          "  --tune FREQ         open a frequency channel (122.800)\n"
          "sweatbox (--sweatbox):\n"
          "  --tab NAME          control, scenario or airport\n"
          "  FILE                an airport or scenario to open\n",
          stderr);
}

static int default_dir(char *out, size_t cap)
{
#ifdef _WIN32
    const char *base = getenv("APPDATA");
    const char *leaf = "\\openfsd-client";
#else
    const char *base = getenv("HOME");
    const char *leaf = "/.openfsd-client";
#endif
    size_t bn, ln = strlen(leaf);
    if (base == NULL || base[0] == '\0')
        return -1;
    bn = strlen(base);
    if (bn + ln + 1u > cap)
        return -1;
    memcpy(out, base, bn);
    memcpy(out + bn, leaf, ln + 1u);
    return 0;
}

void app_copy(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (cap == 0)
        return;
    if (n >= cap)
        n = cap - 1u;
    memmove(dst, src, n);
    dst[n] = '\0';
}

int app_write_file(const char *path, const buf *b)
{
    FILE *f = fopen(path, "wb");
    int rc = 0;
    if (f == NULL)
        return -1;
    if (fwrite(b->p, 1, b->len, f) != b->len)
        rc = -1;
    if (fclose(f) != 0)
        rc = -1;
    return rc;
}

const char *app_log_line(int quiet, const char *line)
{
    if (!quiet) {
        fputs(line, stderr);
        fputc('\n', stderr);
    }
    if (strlen(line) > 11u && line[10] == 'T')
        line += 11; /* keep the time of day, drop the date */
    return line;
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

    /* First of all a clicked link: it is not trusted, and nothing may follow it. */
    switch (greq_args(argc, argv, link)) {
    case GREQ_ARGS_NONE: break;
    case GREQ_ARGS_REFUSED:
        fputs("openfsd-client: --url LINK must be the last option\n", stderr);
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
        } else if (strcmp(a, "--programs") == 0) {
            o.programs = 1;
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
            fprintf(stderr, "openfsd-client: %s needs a value\n", a);
            return 2;
        } else if (strcmp(a, "--launch") == 0) {
            if (gad_find(v) == NULL && greq_window(v) < 0) {
                fputs("openfsd-client: --launch takes vpilot, xpilot, swift, euroscope, vatsys, vrc, map or sweatbox\n",
                      stderr);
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
                fputs("openfsd-client: --cid takes a number\n", stderr);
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
                fputs("openfsd-client: --p2p takes off, group or nearby\n", stderr);
                return 2;
            }
        } else if (strcmp(a, "--group") == 0) {
            o.group = v;
        } else if (strcmp(a, "--center") == 0) {
            if (parse_pair(v, ',', &o.lat, &o.lon) != 0 || o.lat < -89.0 || o.lat > 89.0 || o.lon < -180.0 ||
                o.lon > 180.0) {
                fputs("openfsd-client: --center takes LAT,LON in degrees\n", stderr);
                return 2;
            }
            o.have_center = 1;
        } else if (strcmp(a, "--range") == 0) {
            if (slice_to_double(slice_cstr(v), &o.range) != 0 || o.range < 0.5 || o.range > 25000.0) {
                fputs("openfsd-client: --range takes nautical miles (0.5 to 25000)\n", stderr);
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
                fputs("openfsd-client: --tab takes control, scenario or airport\n", stderr);
                return 2;
            }
        } else if (strcmp(a, "--config") == 0) {
            opt_dir = v;
        } else if (strcmp(a, "--size") == 0) {
            double w = 0, h = 0;
            if (parse_pair(v, 'x', &w, &h) != 0 || w < 640 || h < 420 || w > 8192 || h > 8192) {
                fputs("openfsd-client: --size takes WxH (at least 640x420)\n", stderr);
                return 2;
            }
            o.win_w = (int)w;
            o.win_h = (int)h;
        } else if (strcmp(a, "--scale") == 0) {
            if (slice_to_double(slice_cstr(v), &o.scale) != 0 || o.scale < 0.5 || o.scale > 4.0) {
                fputs("openfsd-client: --scale takes 0.5 to 4\n", stderr);
                return 2;
            }
        } else if (strcmp(a, "--screenshot") == 0) {
            o.shot = v;
        } else if (strcmp(a, "--exit-after") == 0) {
            if (slice_to_double(slice_cstr(v), &o.exit_after) != 0 || o.exit_after <= 0.0) {
                fputs("openfsd-client: --exit-after takes seconds\n", stderr);
                return 2;
            }
        } else {
            fprintf(stderr, "openfsd-client: unknown option %s\n", a);
            usage();
            return 2;
        }
        i += takes;
    }
    if (o.shot != NULL && o.exit_after <= 0.0) {
        fputs("openfsd-client: --screenshot needs --exit-after\n", stderr);
        return 2;
    }
    if ((o.map || o.sign_in || (o.sweatbox && o.link != NULL)) && (o.link == NULL || o.cid == 0)) {
        fputs("openfsd-client: this needs --link and --cid\n", stderr);
        return 2;
    }
    if (o.look && o.link == NULL) {
        fputs("openfsd-client: --look needs --link\n", stderr);
        return 2;
    }
    if (opt_dir != NULL) {
        app_copy(o.dir, sizeof o.dir, opt_dir);
        o.have_dir = 1;
    } else {
        o.have_dir = default_dir(o.dir, sizeof o.dir) == 0;
    }
    if (sock_global_init() != 0) {
        fputs("openfsd-client: cannot start networking\n", stderr);
        return 1;
    }
    rc = o.sign_in ? signin_run(&o)
         : o.look  ? look_run(&o)
         : o.sweatbox ? sbxwin_run(&o)
         : o.map ? mapwin_run(&o) : launcher_run(&o);
    return rc;
}
