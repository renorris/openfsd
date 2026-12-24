/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Start one client through its adapter as the launcher does
 * (src/gui/clients.h), without a window, and print its row each time it
 * changes, until the adapter has ended:
 *
 *   build/clients-test DIR ID LINK CID [SECONDS] < password
 *
 * DIR is a settings directory of its own. The adapter is the one installed
 * for ID (OPENFSD_CLIENT_ADAPTERS, src/gui/adchan.h) and the client the one
 * detected (OPENFSD_CLIENT_FIND). It works with the tests' fake adapter
 * (tests/gui/clients.sh) and with a real one. Exit code 0, or 1 when the
 * client could not be started.
 */
#include <stdio.h>
#include <string.h>

#include "core/slice.h"
#include "core/thread.h"
#include "gui/adchan.h"
#include "gui/clients.h"
#include "gui/platform.h"
#include "gui/settings.h"
#include "net/loop.h"

static const char *state_name(int st)
{
    switch (st) {
    case GCS_ABSENT: return "absent";
    case GCS_NONE: return "none";
    case GCS_READY: return "ready";
    case GCS_WORKING: return "working";
    case GCS_STARTING: return "starting";
    case GCS_RUNNING: return "running";
    case GCS_ONLINE: return "online";
    case GCS_UNSUPPORTED: return "unsupported";
    case GCS_FAILED: return "failed";
    default: return "?";
    }
}

int main(int argc, char **argv)
{
    static gset s;
    gcs_out row[GAD_COUNT];
    gset_net n;
    char pw[128], why[200], last[sizeof row[0].text + 16];
    uint64_t cid, most = 30;
    long long t0 = loop_now_ms();
    gadc *ch;
    gcl *c;
    int i, which, begun = 0;
    if (argc < 5 || (i = gad_index(argv[2])) < 0 || slice_to_u64(slice_cstr(argv[4]), 10, &cid) != 0 ||
        (argc > 5 && slice_to_u64(slice_cstr(argv[5]), 10, &most) != 0)) {
        fputs("usage: clients-test DIR ID LINK CID [SECONDS] < password\n", stderr);
        return 2;
    }
    pw[0] = '\0';
    if (fgets(pw, (int)sizeof pw, stdin) != NULL)
        pw[strcspn(pw, "\r\n")] = '\0';
    (void)plat_mkdir(argv[1]);
    gset_defaults(&s);
    gset_net_init(&n, argv[3]);
    n.cid = (uint32_t)cid;
    ch = gadc_new(argv[1], "v2.0.0", 0);
    c = ch != NULL ? gcl_new(argv[1], ch) : NULL;
    if (c == NULL)
        return 1;
    gcl_detect(c, &s, 0.0, 1);
    if (gcl_start(c, i, &n, pw, 0.0, why, sizeof why) != 0) {
        printf("not started: %s\n", why);
        return 1;
    }
    last[0] = '\0';
    for (;;) {
        double now = (double)(loop_now_ms() - t0) / 1000.0;
        char line[sizeof last];
        int ev = gcl_poll(c, &n, now, row, &which);
        gadc_step(ch, now);
        snprintf(line, sizeof line, "%s: %s", state_name(row[i].state), row[i].text);
        if (strcmp(line, last) != 0) {
            puts(line);
            fflush(stdout);
            memcpy(last, line, sizeof last);
        }
        if (ev == GCL_ONLINE)
            puts("(online with this account)");
        begun |= row[i].state == GCS_STARTING || row[i].state == GCS_RUNNING || row[i].state == GCS_ONLINE;
        if (row[i].state != GCS_STARTING && row[i].state != GCS_RUNNING && row[i].state != GCS_ONLINE &&
            (begun || now > 1.0))
            break;
        if (now > (double)most)
            break;
        thread_sleep_ms(20);
    }
    gcl_free(c);
    gadc_free(ch);
    return 0;
}
