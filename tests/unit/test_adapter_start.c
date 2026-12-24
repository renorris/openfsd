/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The adapter library as a client starts it: its own thread, a log callback
 * and an empty state directory (src/adapter/adapter.h). The session itself
 * is tested in test_adapter.c, on the simulated network. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "adapter/adapter.h"
#include "transport/driver.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */

#define LINK "openfsd://127.0.0.1:1#qPnKiWkKfxvWZkcwaHbsYGzhBabVM___Udy7B-QixnE"

typedef struct {
    mutex_t mu;
    char dir[512], err[128];
    int lines, done, ok;
} start;

static void on_log(void *ud, int32_t level, const char *line)
{
    start *s = ud;
    (void)level;
    mutex_lock(&s->mu);
    s->lines += line[0] != '\0';
    mutex_unlock(&s->mu);
}

static void run(void *ud)
{
    start *s = ud;
    oa_config cfg;
    oa *k;
    oa_config_init(&cfg);
    cfg.join_link = LINK;
    cfg.state_dir = s->dir;
    cfg.client_name = "test";
    cfg.log = on_log;
    cfg.ud = s;
    k = oa_new(&cfg, s->err, sizeof s->err);
    oa_free(k);
    mutex_lock(&s->mu);
    s->ok = k != NULL;
    s->done = 1;
    mutex_unlock(&s->mu);
}

/* Start and stop once. The time limit is for a library that waits for itself. */
static int start_once(start *s)
{
    thread_t t;
    int i, done = 0;
    s->lines = s->done = s->ok = 0;
    if (thread_start(&t, run, s) != 0)
        return -1;
    for (i = 0; i < 1000 && !done; i++) {
        thread_sleep_ms(10);
        mutex_lock(&s->mu);
        done = s->done;
        mutex_unlock(&s->mu);
    }
    if (!done)
        return -1; /* the thread and s stay: it still uses them */
    thread_join(t);
    return 0;
}

static void remove_in(const char *dir, const char *name)
{
    char path[600];
    (void)snprintf(path, sizeof path, "%s/%s", dir, name);
    (void)remove(path);
}

static void test_first_start(void)
{
    static start s;
    static const char *const roots[] = {"TMPDIR", "TEMP", "TMP"};
    const char *root = NULL;
    size_t i;
    int r;
    for (i = 0; i < 3 && root == NULL; i++)
        root = getenv(roots[i]);
    (void)snprintf(s.dir, sizeof s.dir, "%s/openfsd-adapter-start-%llx", root ? root : "/tmp",
                   (unsigned long long)tp_driver_now());
    mutex_init(&s.mu);
    r = start_once(&s); /* makes the device key, and says so in the log */
    T_EQ_INT(r, 0);
    if (r != 0)
        return;
    T_ASSERT(s.ok);
    T_EQ_STR(s.err, "");
    T_ASSERT(s.lines > 0);
    T_EQ_INT(start_once(&s), 0); /* the key is there */
    T_ASSERT(s.ok);
    remove_in(s.dir, "device.key");
    remove_in(s.dir, "link.conf");
    (void)remove(s.dir);
    mutex_destroy(&s.mu);
}

void suite_adapter_start(void) { test_first_start(); }
