/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Start one client through its adapter as the launcher does
 * (src/gui/clients.h), without a window, and print its row each time it
 * changes, until the adapter has ended:
 *
 *   build/clients-test DIR ID LINK CID [SECONDS] < password
 *   build/clients-test --install DIR ID VERSION
 *   build/clients-test --look ID [FOLDER]
 *
 * The second installs ID's adapter, or brings it up to date, as an openfsd
 * client of release VERSION does, and says how that went: from GitHub, or
 * from OPENFSD_CLIENT_UPDATE_URL (src/gui/fetch.h). The third prints where ID
 * is on this computer, and its version.
 *
 * DIR is a settings directory of its own. The adapter is the one installed
 * for ID (OPENFSD_CLIENT_ADAPTERS, src/gui/adchan.h) and the client the one
 * detected (OPENFSD_CLIENT_FIND). It works with the tests' fake adapter
 * (tests/gui/clients.sh) and with a real one. Exit code 0, or 1 when the
 * client could not be started.
 */
#include <stdio.h>
#include <stdlib.h>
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
    case GCS_PREPARING: return "preparing";
    case GCS_RUNNING: return "running";
    case GCS_ONLINE: return "online";
    case GCS_UNSUPPORTED: return "unsupported";
    case GCS_FAILED: return "failed";
    default: return "?";
    }
}

static int install(const char *dir, int i, const char *version)
{
    long long t0 = loop_now_ms();
    gadc *ch = gadc_new(dir, version, 1);
    gadc_view v;
    if (ch == NULL)
        return 1;
    gadc_install(ch, i);
    for (;;) {
        double now = (double)(loop_now_ms() - t0) / 1000.0;
        gadc_step(ch, now);
        gadc_view_get(ch, i, &v);
        if (v.state != GADC_WORKING || now > 300.0)
            break;
        thread_sleep_ms(20);
    }
    if (v.state == GADC_IDLE)
        printf("installed %s, works with %s\n", v.installed, v.supports);
    else
        printf("not installed: %s\n", v.state == GADC_FAILED ? text_get(text_lang_now, v.why) : "it takes too long");
    gadc_free(ch);
    return v.state == GADC_IDLE ? 0 : 1;
}

static int look(int i, const char *folder)
{
    static gset s;
    gadc *ch = gadc_new(".", "dev", 0);
    gcl *c = ch != NULL ? gcl_new(".", ch) : NULL;
    if (c == NULL)
        return 1;
    gset_defaults(&s);
    if (folder != NULL)
        snprintf(s.client_dir[i], sizeof s.client_dir[i], "%s", folder);
    gcl_detect(c, &s, 0.0, 1);
    printf("%s|%s\n", gcl_found(c, i)->dir, gcl_found(c, i)->version);
    gcl_free(c);
    gadc_free(ch);
    return 0;
}

int main(int argc, char **argv)
{
    static gset s;
    gcs_out row[GAD_COUNT];
    gset_net n;
    char pw[128], why[400], name[GSET_TITLE_MAX + 1], last[sizeof row[0].text + 16];
    uint64_t cid, most = 30, speed = 1;
    long long t0 = loop_now_ms();
    gadc *ch;
    gcl *c;
    int i, which, begun = 0, quiet = 0, busy, tried = -1;
    if (argc == 5 && strcmp(argv[1], "--install") == 0 && (i = gad_index(argv[3])) >= 0)
        return install(argv[2], i, argv[4]);
    if ((argc == 3 || argc == 4) && strcmp(argv[1], "--look") == 0 && (i = gad_index(argv[2])) >= 0)
        return look(i, argc == 4 ? argv[3] : NULL);
    if (argc < 5 || (i = gad_index(argv[2])) < 0 || slice_to_u64(slice_cstr(argv[4]), 10, &cid) != 0 ||
        (argc > 5 && slice_to_u64(slice_cstr(argv[5]), 10, &most) != 0) ||
        (argc > 6 && slice_to_u64(slice_cstr(argv[6]), 10, &speed) != 0)) {
        /* SPEED: the launcher's clock runs that much faster, to try its time limits */
        fputs("usage: clients-test DIR ID LINK CID [SECONDS [SPEED]] < password | --install DIR ID VERSION | --look ID [FOLDER]\n", stderr);
        return 2;
    }
    pw[0] = '\0';
    if (fgets(pw, (int)sizeof pw, stdin) != NULL)
        pw[strcspn(pw, "\r\n")] = '\0';
    (void)plat_mkdir(argv[1]);
    gset_defaults(&s);
    gset_net_init(&n, argv[3]);
    n.cid = (uint32_t)cid;
    if (getenv("CLIENTS_NETWORK") != NULL) /* what the server calls itself */
        (void)gset_net_named(&n, getenv("CLIENTS_NETWORK"));
    ch = gadc_new(argv[1], "v2.0.0", 0);
    c = ch != NULL ? gcl_new(argv[1], ch) : NULL;
    if (c == NULL)
        return 1;
    gcl_detect(c, &s, 0.0, 1);
    (void)gset_net_add(&s, &n);
    gset_net_shown(&s, 0, name);
    if (gcl_start(c, i, &n, name, pw, 0.0, why, sizeof why) != 0) {
        printf("not started: %s\n", why);
        return 1;
    }
    last[0] = '\0';
    for (;;) {
        double now = (double)(loop_now_ms() - t0) / 1000.0 * (double)speed;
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
        busy = row[i].state == GCS_STARTING || row[i].state == GCS_PREPARING || row[i].state == GCS_RUNNING ||
               row[i].state == GCS_ONLINE;
        begun |= busy;
        if (row[i].state != tried && busy) { /* a second --launch in every state: it must start nothing */
            tried = row[i].state;
            printf("again while %s: %s\n", state_name(tried),
                   row[i].enabled ? "the button is on" : gcl_start(c, i, &n, name, pw, now, why, sizeof why) != 0 ? why : "started");
        }
        /* its last status can be there before its process is gone, which is when the row says that it was closed */
        if (!busy && (begun || now > 1.0) && (row[i].text[0] || ++quiet > 100))
            break;
        if (now > (double)most * (double)speed)
            break;
        thread_sleep_ms(20);
    }
    gcl_free(c);
    gadc_free(ch);
    return 0;
}
