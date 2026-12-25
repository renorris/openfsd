/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The client with nothing but the sweatbox terminal (src/gui/sbxcli.c), so that tests/gui/cli.py runs where there is no
 * OpenGL: make clients-check. */
#include <stdio.h>
#include <string.h>

#include "gui/app.h"
#include "net/sock.h"

int main(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "--sweatbox-cli") != 0) {
        fputs("this has the terminal only: --sweatbox-cli ...\n", stderr);
        return 2;
    }
    return sock_global_init() == 0 ? sbxcli_run(argc - 2, argv + 2) : 1;
}
