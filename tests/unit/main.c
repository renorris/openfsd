/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "audio/audio.h"
#include "harness.h"
#include "net/sock.h"
#include "suites.h"

int t_checks = 0;
int t_failures = 0;
const char *t_current = "";
const char *t_program = "";

void t_fail(const char *file, int line, const char *fmt, ...)
{
    va_list ap;
    t_failures++;
    fprintf(stderr, "FAIL %s:%d [%s] ", file, line, t_current);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

/* With arguments, run only the named suites: unit-tests v2_msg v2_fsdmap.
 * `make test` runs each in a process of its own (tests/unit/run.sh), which
 * takes the names from --list. */
static int wanted(int argc, char **argv, const char *name)
{
    int i;
    if (argc < 2)
        return 1;
    for (i = 1; i < argc; i++)
        if (strcmp(argv[i], name) == 0)
            return 1;
    return 0;
}

int main(int argc, char **argv)
{
    t_program = argv[0];
    if (argc > 1 && strcmp(argv[1], "-q") == 0 && strstr(argv[argc - 1], "//airports.test/") != NULL)
        return airports_fake_curl(argc, argv);
    if (argc > 1 && strcmp(argv[1], "-q") == 0) /* run by the metar and winds suites in curl's place */
        return strstr(argv[argc - 1], "//winds.test/") != NULL ? winds_fake_curl(argc, argv) : metar_fake_curl(argc, argv);
    if (argc > 1 && (strcmp(argv[1], "addresses") == 0 || strcmp(argv[1], "point") == 0 || strcmp(argv[1], "late") == 0))
        return dnsname_fake(argc, argv);
    if (argc == 2 && strcmp(argv[1], "--list") == 0) {
#define X(name) puts(#name);
        TEST_SUITES
#undef X
        return 0;
    }
    audio_no_devices(); /* no test hears or plays anything on this computer, whatever goes wrong */
    /* Sockets work in any suite run alone (Winsock needs WSAStartup first). */
    if (sock_global_init() != 0) {
        fprintf(stderr, "sock_global_init failed\n");
        return 1;
    }
#define X(name)                     \
    if (wanted(argc, argv, #name))  \
        suite_##name();
    TEST_SUITES
#undef X
    printf("%d checks, %d failures\n", t_checks, t_failures);
    return t_failures == 0 ? 0 : 1;
}
