/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox window driven like a person does, without a display (bench.h,
 * desk.h): make sbx-check. With a directory it leaves pictures there. */
#include <stdio.h>
#include <string.h>

#include "bench.h"
#include "desk.h"

static const char *shots;

static void shot(const char *name)
{
    char z[600];
    if (shots == NULL)
        return;
    snprintf(z, sizeof z, "%s/%s.png", shots, name);
    (void)bn_shot(z);
}

int main(int argc, char **argv)
{
    shots = argc > 1 ? argv[1] : NULL;
    bn_open(1360, 860, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(16);
    bn_frames(5);
    shot("control");
    CHECK(bn_cut_text() == 0);
    bn_close();
    printf("sbxui: %d checks, %d failures\n", bn_checks, bn_fails);
    return bn_fails != 0;
}
