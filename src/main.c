/* openfsd — process entry point.
 *
 * The server is assembled phase by phase (see docs/design/c99-rewrite.md).
 * Until the event loop lands (P2) this only parses flags.
 */
#include <stdio.h>
#include <string.h>

#include "core/log.h"

#ifndef OPENFSD_VERSION
#define OPENFSD_VERSION "dev"
#endif

static void usage(FILE *out)
{
    fputs("usage: openfsd [--log-level debug|info|warn|error] [--version] [--help]\n", out);
}

int main(int argc, char **argv)
{
    int i;
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--version") == 0) {
            puts("openfsd " OPENFSD_VERSION);
            return 0;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(stdout);
            return 0;
        } else if (strcmp(argv[i], "--log-level") == 0 && i + 1 < argc) {
            log_level lvl;
            if (log_parse_level(argv[++i], &lvl) != 0) {
                usage(stderr);
                return 2;
            }
            log_set_level(lvl);
        } else {
            usage(stderr);
            return 2;
        }
    }
    log_info("openfsd %s: server core not built yet (phase P0)", OPENFSD_VERSION);
    return 0;
}
