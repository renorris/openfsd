/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* X-Plane's airports on the server (src/app/airports.c): the licence before anything else, the download with everything that can go
 * wrong with it, reading, a file that others look after, and that nothing is left running. The source is never the real one: curl is
 * this very program, which main() turns into airports_fake_curl, and the pack has the invented airports of
 * tests/fixtures/sweatbox/made-up.apt.dat. */
#include "app/airports.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apt_pack.h"
#include "core/log.h"
#include "crypto/crypto.h"
#include "harness.h"
#include "net/fs.h"
#include "store/backend.h"
#include "store_env.h"
#include "suites.h"
#include "text/server.h"
#include "v2srv/v2srv.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */

#define DAT "tests/fixtures/sweatbox/made-up.apt.dat"
#define T0 INT64_C(1000000)

/* ---- the source ------------------------------------------------------------------------------- */

/* The pack, or an older one with its first airport only. */
static void pack_of(int old, buf *out)
{
    static char dat[100000];
    FILE *f = fopen(DAT, "rb");
    size_t n = f != NULL ? fread(dat, 1, sizeof dat - 1u, f) : 0;
    if (f != NULL)
        fclose(f);
    dat[n] = '\0';
    if (old) {
        const char *end = strstr(dat, "ZZMA") != NULL ? strstr(strstr(dat, "ZZMA"), "\n1 ") : NULL;
        if (end != NULL)
            n = (size_t)(end - dat) + 1u;
    }
    if (n == 0 || apt_pack_make(slice_make(dat, n), old ? "Old airports" : "New airports", out) != 0)
        exit(9);
}

/* This program as curl: "-o FILE", "-C -" or not, "--url https://airports.test/MODE/new.bin". */
int airports_fake_curl(int argc, char **argv)
{
    const char *url = argv[argc - 1], *out = NULL;
    int i, go_on = 0;
    size_t from = 0, to;
    fs_id id;
    FILE *f;
    buf b;
    for (i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "-o") == 0)
            out = argv[i + 1];
        if (strcmp(argv[i], "-C") == 0)
            go_on = 1;
    }
    if (out == NULL)
        return 2;
    if (strstr(url, "/none/") != NULL)
        return 22;
    if (strstr(url, "/offline/") != NULL)
        return 7;
    if (go_on && fs_identify(out, &id) == 0)
        from = (size_t)id.size;
    if (from > 0 && strstr(url, "/start-only/") != NULL)
        return 33;
    buf_init(&b, 1u << 20);
    pack_of(0, &b);
    to = b.len;
    if (from > to) {
        buf_free(&b);
        return 33;
    }
    if (strstr(url, "/wrong/") != NULL)
        b.p[b.len - 9u] ^= 1;
    if (strstr(url, "/long/") != NULL)
        buf_puts(&b, "more than there should be"), to = b.len;
    if ((strstr(url, "/breaks/") != NULL && from == 0) || strstr(url, "/hangs/") != NULL)
        to = b.len / 2u;
    f = fopen(out, from > 0 ? "ab" : "wb");
    if (f != NULL && to > from)
        fwrite(b.p + from, 1, to - from, f);
    if (f != NULL)
        fclose(f);
    go_on = to < b.len;
    buf_free(&b); /* a leak would be an exit code of its own (LeakSanitizer) */
    if (f == NULL)
        return 23;
    if (strstr(url, "/hangs/") != NULL)
        thread_sleep_ms(30000);
    return go_on ? 18 : 0;
}

/* ---- helpers ------------------------------------------------------------------------------------ */

/* A file in the directory of these tests, "" for the directory: beside the program, so that another build's run at the same
 * time has its own. Good until the fourth call after it. */
static const char *in_dir(const char *name)
{
    static char path[5][1024];
    static unsigned k;
    const char *a = strrchr(t_program, '/');
    char *out = path[name[0] ? k++ % 4u : 4u];
#ifdef _WIN32
    if (strrchr(t_program, '\\') > a)
        a = strrchr(t_program, '\\');
#endif
    snprintf(out, sizeof path[0], "%.*stest-airports%s%s", a != NULL ? (int)(a - t_program) + 1 : 0, t_program, name[0] ? "/" : "", name);
    return out;
}

static long long fake_now;
static long long fake_clock(void) { return fake_now; }

static const char *self(void)
{
#ifdef _WIN32
    static char path[1024];
    if (GetModuleFileNameA(NULL, path, sizeof path) > 0)
        return path;
#endif
    return t_program;
}

static airports_pin pins[2]; /* the newest first */
static char sums[2][65];
static loop *l;
static workers *w;
static store *db;

static void make_pins(void)
{
    static const char *const name[2] = {"airports-2.bin", "airports-1.bin"};
    static const char *const title[2] = {"New airports", "Old airports"};
    int i;
    for (i = 0; i < 2; i++) {
        unsigned char sum[32];
        buf b;
        buf_init(&b, 1u << 20);
        pack_of(i, &b);
        sha256(b.p, b.len, sum);
        hex_encode(sum, sizeof sum, sums[i]);
        pins[i].name = name[i];
        pins[i].title = title[i];
        pins[i].date = "2026-12-29";
        pins[i].url = "https://airports.test/ok/new.bin";
        pins[i].size = b.len;
        pins[i].sha256 = sums[i];
        buf_free(&b);
    }
}

static airports *start(int mode, const char *how, const char *file)
{
    char url[128];
    airports_config c;
    airports *a;
    memset(&c, 0, sizeof c);
    snprintf(url, sizeof url, "https://airports.test/%s/new.bin", how);
    c.mode = mode;
    c.dir = in_dir("");
    c.file = file;
    c.url = url;
    c.pins = pins;
    c.npins = 2;
    c.curl = strcmp(how, "no-curl") == 0 ? "" : self();
    c.now_ms = fake_clock;
    a = airports_new(l, w, db, &c);
    T_ASSERT(a != NULL);
    return a;
}

/* As the server's main loop does it. until: how long it may take. */
static void pass(airports *a)
{
    int wait = airports_threads_wait_ms(a, fake_now, 20);
    loop_run_once(l, wait);
    airports_threads_tick(a, fake_now);
}

static int busy(airports *a)
{
    workers_stats s;
    airports_info i;
    workers_get_stats(w, &s);
    memset(&i, 0, sizeof i);
    if (a != NULL)
        airports_get(a, &i);
    /* the download has a thread of its own. Without a file, the tests wait for the state; beside the file from before,
     * the state is the same all the time. */
    return s.queued > 0 || s.running > 0 || airports_threads_wait_ms(a, fake_now, 1000000) == 0 ||
           (i.state == AIRPORTS_READY && i.newer && i.why == AIRPORTS_WHY_NONE);
}

/* Until it has nothing to do, or is in this state. */
static int until(airports *a, int want)
{
    long long end = loop_now_ms() + 20000;
    airports_info i;
    do {
        pass(a);
        airports_get(a, &i);
    } while (i.state != want && loop_now_ms() < end);
    T_EQ_INT(i.state, want);
    return i.why;
}
static void quiet(airports *a)
{
    long long end = loop_now_ms() + 20000;
    int still = 0;
    while (still < 3 && loop_now_ms() < end) {
        pass(a);
        still = busy(a) ? 0 : still + 1;
    }
    T_EQ_INT(still, 3);
}

static void finish(airports *a)
{
    airports_stop(a);
    airports_threads_tick(a, fake_now);
    while (busy(NULL)) /* what still runs has its memory */
        loop_run_once(l, 10);
    loop_run_once(l, 10);
    airports_free(a);
}

static void record(airports *a, int accept)
{
    airports_record r;
    T_EQ_INT(airports_record_write(db, accept, 1000001, 1798545600 + accept, &r), 0);
    airports_set_record(a, &r);
}

static void forget(void) { T_EQ_INT(store_config_set(db, AIRPORTS_KEY, ""), 0); }

static int files;
static void count_file(void *ctx, const char *name)
{
    (void)ctx;
    (void)name;
    files++;
}
static int there(void)
{
    files = 0;
    (void)fs_list_dir(in_dir(""), count_file, NULL);
    return files;
}
static void remove_one(void *ctx, const char *name)
{
    (void)ctx;
    (void)remove(in_dir(name));
}
static void empty(void) { (void)fs_list_dir(in_dir(""), remove_one, NULL); }
static unsigned long long size_of(const char *name)
{
    fs_id id;
    (void)fs_identify(in_dir(name), &id);
    return id.size;
}

static void put(const char *name, int old, size_t change)
{
    const char *path = in_dir(name), *next = in_dir("next");
    FILE *f;
    buf b;
    buf_init(&b, 1u << 20);
    pack_of(old, &b);
    if (change > 0)
        b.p[b.len - change] ^= 1;
    (void)fs_mkdir(in_dir(""));
    f = fopen(next, "wb");
    T_ASSERT(f != NULL && fwrite(b.p, 1, b.len, f) == b.len);
    fclose(f);
    T_EQ_INT(file_replace(next, path), 0);
    buf_free(&b);
}

static int text(airports *a, const char *id, char **out, size_t *n)
{
    long long end = loop_now_ms() + 20000;
    int rc;
    while ((rc = airports_text(a, id, out, n)) == 0 && loop_now_ms() < end)
        pass(a);
    return rc;
}
static int list(airports *a, const aptdat_index **x)
{
    long long end = loop_now_ms() + 20000;
    int rc;
    while ((rc = airports_index(a, x)) == 0 && loop_now_ms() < end)
        pass(a);
    return rc;
}

/* The list and an airport of it are what the apt.dat has. */
static void works(airports *a, size_t count)
{
    const aptdat_index *x = NULL;
    const aptdat_entry *e;
    aptdat_airport apt;
    char *t = NULL;
    size_t n = 0;
    T_EQ_INT(list(a, &x), 1);
    if (x == NULL)
        return;
    T_EQ_INT(aptdat_index_count(x), count);
    e = aptdat_index_find(x, "ZZMA");
    T_ASSERT(e != NULL);
    T_EQ_STR(e != NULL ? e->name : "", "Merrow Field");
    T_EQ_INT(text(a, "ZZMA", &t, &n), 1);
    T_ASSERT(t != NULL && strlen(t) == n && strncmp(t, "I\n1200 Made up", 14) == 0);
    if (t != NULL) {
        T_EQ_INT(aptdat_parse(slice_make(t, n), &apt), 0);
        T_EQ_STR(apt.info.id, "ZZMA");
        T_ASSERT(apt.nrw > 0 && apt.nedge > 0);
        aptdat_free(&apt);
    }
    free(t);
    airports_index_done(a, x);
}

/* ---- the tests ------------------------------------------------------------------------------------- */

static void test_settings(void)
{
    static const char *const good[] = {"https://github.com/a/b.bin", "https://h:8443/x", "http://localhost/x", "http://localhost:81/x",
                                       "http://127.0.0.1:8000/a.bin", "http://[::1]:8000/a.bin"};
    static const char *const bad[] = {"", "off", "ftp://h/x", "http://h/x", "http://localhost.example/x", "http://127.0.0.1.example/x",
                                      "http://127.0.0.10/x", "https://h", "https:///x", "https://u:p@h/x", "https://h/a b", "https://h/\"x",
                                      "file:///etc/passwd", "HTTP://h/x", "http://localhost@h/x", "http://localhost?@h/x"};
    size_t i;
    T_CASE("what the settings can say");
    T_EQ_INT(airports_mode(NULL), AIRPORTS_ASK);
    T_EQ_INT(airports_mode(""), AIRPORTS_ASK);
    T_EQ_INT(airports_mode("ask"), AIRPORTS_ASK);
    T_EQ_INT(airports_mode("off"), AIRPORTS_NEVER);
    T_EQ_INT(airports_mode("accept-gpl-2.0"), AIRPORTS_ACCEPTED);
    T_EQ_INT(airports_mode("accept"), -1);
    T_EQ_INT(airports_mode("on"), -1);
    T_EQ_INT(airports_mode("yes"), -1);
    for (i = 0; i < sizeof good / sizeof good[0]; i++)
        T_ASSERT(airports_url_problem(good[i]) == NULL);
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++)
        if (airports_url_problem(bad[i]) == NULL)
            t_fail(__FILE__, __LINE__, "%s was taken", bad[i]);
    T_ASSERT(V2SRV_APTS_OFF == (int)AIRPORTS_OFF && V2SRV_APTS_COMING == (int)AIRPORTS_COMING && V2SRV_APTS_READY == (int)AIRPORTS_READY &&
             V2SRV_APTS_FAILED == (int)AIRPORTS_FAILED);
    T_ASSERT(airports_licence().n > 17000 && strstr(airports_licence().p, "GNU GENERAL PUBLIC LICENSE") != NULL);
}

static void test_nothing_without_the_licence(void)
{
    static const int modes[] = {AIRPORTS_ASK, AIRPORTS_NEVER};
    const aptdat_index *x;
    char *t;
    size_t n, i;
    T_CASE("without the licence nothing is fetched, and nothing waits for anything");
    for (i = 0; i < 2; i++) {
        airports *a = start(modes[i], "ok", NULL);
        int percent = 7, k;
        for (k = 0; k < 5; k++)
            pass(a);
        T_EQ_INT(airports_state(a, &percent), AIRPORTS_OFF);
        T_EQ_INT(percent, 0);
        T_EQ_INT(airports_index(a, &x), -1);
        T_EQ_INT(airports_text(a, "ZZMA", &t, &n), -2);
        quiet(a);
        T_EQ_INT(airports_threads_wait_ms(a, fake_now, -1), -1);
        T_EQ_INT(there(), 0);
        finish(a);
    }
}

static void test_download(void)
{
    airports *a = start(AIRPORTS_ASK, "ok", NULL);
    airports_info i;
    airports_record r;
    store_audit log[4];
    int n = 0;
    T_CASE("an administrator accepts, and then it is fetched");
    record(a, 1);
    airports_get(a, &i);
    T_EQ_INT(i.state, AIRPORTS_COMING);
    T_ASSERT(i.record.accepted && i.record.cid == 1000001 && !i.by_setting && !i.own_file);
    T_EQ_STR(i.title, "New airports");
    T_EQ_STR(i.host, "airports.test");
    until(a, AIRPORTS_READY);
    T_EQ_INT(there(), 1);
    T_EQ_INT(size_of("airports-2.bin"), pins[0].size);
    works(a, 4);
    T_EQ_INT(store_audit_list(db, 0, log, 4, &n), 0);
    T_ASSERT(n >= 1 && strcmp(log[0].action, "airports.accept") == 0 && log[0].actor_cid == 1000001);

    T_CASE("the list stays for a minute, and then nothing is left that waits");
    airports_threads_tick(a, fake_now);
    T_EQ_INT(airports_threads_wait_ms(a, fake_now, -1), AIRPORTS_KEEP_MS);
    fake_now += AIRPORTS_KEEP_MS;
    T_EQ_INT(airports_threads_wait_ms(a, fake_now, -1), 0);
    airports_threads_tick(a, fake_now);
    T_EQ_INT(airports_threads_wait_ms(a, fake_now, -1), -1);
    works(a, 4);
    airports_threads_rest(a);
    T_EQ_INT(airports_threads_wait_ms(a, fake_now, -1), -1);
    finish(a);

    T_CASE("after a restart it is there, without curl");
    a = start(AIRPORTS_ASK, "no-curl", NULL);
    airports_get(a, &i);
    T_EQ_INT(i.state, AIRPORTS_READY);
    T_EQ_INT(i.airports, 4);
    T_EQ_INT(airports_threads_wait_ms(a, fake_now, -1), -1);
    works(a, 4);

    T_CASE("taken back, it is deleted");
    T_EQ_INT(airports_record_write(db, 0, 1000002, 1798549200, &r), 0);
    airports_reload(a); /* as if another server of the cluster had written it */
    until(a, AIRPORTS_OFF);
    quiet(a);
    T_EQ_INT(there(), 0);
    airports_get(a, &i);
    T_ASSERT(!i.record.accepted && i.record.cid == 1000002 && i.record.at == 1798549200);
    T_EQ_INT(airports_threads_wait_ms(a, fake_now, -1), -1);
    finish(a);

    T_CASE("also when this server was off at that time");
    put("airports-2.bin", 0, 0);
    a = start(AIRPORTS_ASK, "ok", NULL);
    quiet(a);
    T_EQ_INT(there(), 0);
    finish(a);
    forget();
}

static void test_failures(void)
{
    static const struct { const char *how; int why; long long pause; } bad[] = {
        {"none", AIRPORTS_WHY_NOT_THERE, AIRPORTS_PAUSE_MS},
        {"offline", AIRPORTS_WHY_CONNECTION, AIRPORTS_PAUSE_MS},
        {"no-curl", AIRPORTS_WHY_NO_CURL, AIRPORTS_PAUSE_MS},
        {"wrong", AIRPORTS_WHY_CHECKSUM, AIRPORTS_PAUSE_WRONG_MS},
        {"long", AIRPORTS_WHY_CHECKSUM, AIRPORTS_PAUSE_WRONG_MS}};
    size_t i;
    airports *a;
    airports_info info;
    char why[256];
    int k;
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        long long pause = bad[i].pause;
        T_CASE(bad[i].how);
        a = start(AIRPORTS_ASK, bad[i].how, NULL);
        record(a, 1);
        for (k = 0; k < 12; k++) {
            T_EQ_INT(until(a, AIRPORTS_FAILED), bad[i].why);
            quiet(a);
            T_EQ_INT(airports_threads_wait_ms(a, fake_now, -1), pause);
            fake_now += pause;
            airports_threads_tick(a, fake_now); /* it is fetched again now */
            airports_get(a, &info);
            T_EQ_INT(info.state, AIRPORTS_COMING);
            pause = pause * 2 < AIRPORTS_PAUSE_MAX_MS ? pause * 2 : AIRPORTS_PAUSE_MAX_MS;
        }
        until(a, AIRPORTS_FAILED);
        airports_get(a, &info);
        airports_why(&info, TEXT_ENGLISH, why, sizeof why);
        T_ASSERT(why[0] != '\0');
        T_EQ_INT(there(), 0);
        airports_again(a); /* an administrator does not wait */
        T_EQ_INT(airports_threads_wait_ms(a, fake_now, -1), 0);
        finish(a);
        forget();
    }
}

static void test_goes_on(void)
{
    airports *a = start(AIRPORTS_ASK, "breaks", NULL);
    T_CASE("a download that breaks off goes on from there");
    record(a, 1);
    T_EQ_INT(until(a, AIRPORTS_FAILED), AIRPORTS_WHY_CONNECTION);
    T_EQ_INT(size_of("airports-2.bin.part"), pins[0].size / 2u);
    T_EQ_INT(size_of("airports-2.bin"), 0);
    finish(a);
    a = start(AIRPORTS_ASK, "breaks", NULL); /* also after a restart */
    until(a, AIRPORTS_READY);
    T_EQ_INT(there(), 1);
    works(a, 4);
    finish(a);
    empty();

    T_CASE("and where the source cannot do that, from the start");
    put("x", 0, 0);
    T_EQ_INT(file_replace(in_dir("x"), in_dir("airports-2.bin.part")), 0);
    {
        FILE *f = fopen(in_dir("airports-2.bin.part"), "wb");
        fputs("something else", f);
        fclose(f);
    }
    a = start(AIRPORTS_ASK, "start-only", NULL);
    until(a, AIRPORTS_READY);
    works(a, 4);
    finish(a);
    empty();

    T_CASE("nobody waits for a download that hangs");
    a = start(AIRPORTS_ASK, "hangs", NULL);
    {
        long long end = loop_now_ms() + 20000, t;
        int percent = 0;
        while (percent == 0 && loop_now_ms() < end) {
            pass(a);
            T_EQ_INT(airports_state(a, &percent), AIRPORTS_COMING);
        }
        T_ASSERT(percent >= 49 && percent <= 50);
        t = loop_now_ms();
        record(a, 0);
        until(a, AIRPORTS_OFF);
        quiet(a);
        T_EQ_INT(there(), 0);
        record(a, 1);
        until(a, AIRPORTS_COMING);
        pass(a);
        finish(a);
        T_ASSERT(loop_now_ms() - t < 10000);
    }
    empty();
    forget();
}

static void test_there_already(void)
{
    airports *a;
    airports_info i;
    T_CASE("a file that somebody put there needs no download");
    a = start(AIRPORTS_ASK, "offline", NULL);
    put("airports-2.bin", 0, 0);
    record(a, 1);
    until(a, AIRPORTS_READY);
    works(a, 4);
    finish(a);
    empty();
    T_CASE("one that is not the right one is deleted");
    a = start(AIRPORTS_ASK, "offline", NULL);
    put("airports-2.bin", 0, 0);
    record(a, 0);
    quiet(a);
    put("airports-2.bin", 0, 9);
    record(a, 1);
    until(a, AIRPORTS_FAILED);
    T_EQ_INT(there(), 0);
    finish(a);
    empty();

    T_CASE("a newer version of openfsd: the old file until the new one is there");
    put("airports-1.bin", 1, 0);
    a = start(AIRPORTS_ASK, "offline", NULL);
    airports_get(a, &i);
    T_ASSERT(i.state == AIRPORTS_READY && i.newer);
    T_EQ_STR(i.title, "Old airports");
    quiet(a);
    airports_get(a, &i);
    T_ASSERT(i.state == AIRPORTS_READY && i.newer && i.why == AIRPORTS_WHY_CONNECTION);
    works(a, 1);
    finish(a);
    a = start(AIRPORTS_ASK, "ok", NULL);
    {
        const aptdat_index *x = NULL;
        T_EQ_INT(list(a, &x), 1); /* before the download is over */
        T_EQ_INT(aptdat_index_count(x), 1);
        quiet(a);
        airports_get(a, &i);
        T_ASSERT(i.state == AIRPORTS_READY && !i.newer);
        T_EQ_STR(i.title, "New airports");
        T_EQ_INT(size_of("airports-1.bin"), 0);
        T_EQ_INT(aptdat_index_count(x), 1); /* whoever holds the old list keeps it */
        works(a, 4);
        airports_index_done(a, x);
        airports_threads_tick(a, fake_now);
        works(a, 4);
    }
    finish(a);
    empty();
    forget();
}

static void test_damaged(void)
{
    airports *a = start(AIRPORTS_ASK, "ok", NULL);
    airports_info i;
    char *t;
    size_t n;
    T_CASE("a file that is damaged later is fetched again");
    record(a, 1);
    until(a, AIRPORTS_READY);
    put("airports-2.bin", 0, 9); /* the last airport's */
    works(a, 4);
    T_EQ_INT(text(a, "ZZHP", &t, &n) == 1, 0);
    until(a, AIRPORTS_READY);
    quiet(a);
    works(a, 4);
    T_EQ_INT(text(a, "nowhere", &t, &n), -1);
    airports_get(a, &i);
    T_EQ_INT(i.why, 0);
    finish(a);
    empty();
    forget();
}

static void test_limits(void)
{
    static const char *const ids[AIRPORTS_TEXTS + 1] = {"ZZMA", "zzma", "ZzMA", "Merrow", "ZZMa"};
    airports *a = start(AIRPORTS_ACCEPTED, "ok", NULL);
    char *t;
    size_t n;
    int i;
    T_CASE("only a few airports are read at the same time, and nobody has to come back for one");
    until(a, AIRPORTS_READY);
    quiet(a);
    for (i = 0; i < AIRPORTS_TEXTS; i++)
        T_EQ_INT(airports_text(a, ids[i], &t, &n), 0);
    T_EQ_INT(airports_text(a, ids[AIRPORTS_TEXTS], &t, &n), 0); /* later: a saved session can need more at once */
    quiet(a);
    T_EQ_INT(airports_text(a, "ZZMA", &t, &n), 1);
    free(t);
    T_EQ_INT(airports_text(a, ids[AIRPORTS_TEXTS], &t, &n), 0); /* now there is room for it */
    quiet(a);
    T_EQ_INT(airports_text(a, ids[AIRPORTS_TEXTS], &t, &n), 1);
    free(t);
    T_EQ_INT(airports_text(a, "Merrow", &t, &n), -1);
    T_EQ_INT(airports_text(a, "sixteen letters!", &t, &n), -1);
    T_EQ_INT(airports_text(a, "", &t, &n), -1);
    fake_now += AIRPORTS_UNCLAIMED_MS;
    airports_threads_tick(a, fake_now);
    T_EQ_INT(airports_threads_wait_ms(a, fake_now, -1), -1);
    T_EQ_INT(airports_text(a, "zzma", &t, &n), 0); /* read anew */
    finish(a);
    empty();
}

/* The administrator decides otherwise when the file has just been put in its place, and the loop has not heard of it. */
static void test_taken_back_late(void)
{
    airports *a = start(AIRPORTS_ASK, "ok", NULL);
    long long end = loop_now_ms() + 20000;
    fs_id id;
    airports_info i;
    T_CASE("the licence is taken back as the download ends: no file stays");
    record(a, 1);
    airports_threads_tick(a, fake_now);
    while (fs_identify(in_dir("airports-2.bin"), &id) != 0 && loop_now_ms() < end)
        thread_sleep_ms(5);
    T_EQ_INT(there(), 1);
    record(a, 0);
    quiet(a);
    airports_get(a, &i);
    T_EQ_INT(i.state, AIRPORTS_OFF);
    T_EQ_INT(there(), 0);
    finish(a);
    empty();
    forget();
}

static int no_get(store *d, const char *key, char *out, size_t cap)
{
    (void)d;
    (void)key;
    (void)out;
    (void)cap;
    return -1;
}

static void test_store_away(void)
{
    const store_ops *real = db->ops;
    store_ops ops = *real;
    airports *a;
    airports_info i;
    T_CASE("the store cannot be read at the start: who accepted the licence is written down when it can");
    ops.config_get = no_get;
    db->ops = &ops;
    a = start(AIRPORTS_ACCEPTED, "offline", NULL);
    quiet(a);
    airports_get(a, &i);
    T_ASSERT(!i.record.accepted && i.record.cid == 0 && i.record.at == 0);
    db->ops = real;
    fake_now += 60000;
    airports_get(a, &i);
    quiet(a);
    airports_get(a, &i);
    T_ASSERT(i.record.accepted && i.record.cid == 0 && i.record.at > 1700000000 && i.record.at < 4000000000);
    finish(a);
    empty();
    forget();
}

static void test_setting(void)
{
    char first[96] = "", again[96] = "";
    airports *a;
    airports_info i;
    T_CASE("the server's settings can accept the licence: that is written down once");
    T_EQ_INT(store_config_set(db, AIRPORTS_KEY_SETTING, ""), 0);
    a = start(AIRPORTS_ACCEPTED, "ok", NULL);
    until(a, AIRPORTS_READY);
    quiet(a);
    airports_get(a, &i);
    T_ASSERT(i.by_setting && i.record.accepted && i.record.cid == 0 && i.record.at > 1700000000);
    T_EQ_INT(store_config_get(db, AIRPORTS_KEY_SETTING, first, sizeof first), 0);
    T_ASSERT(strncmp(first, "gpl-2.0 accepted 0 ", 19) == 0);
    record(a, 0); /* the web's buttons do not count */
    quiet(a);
    airports_get(a, &i);
    T_EQ_INT(i.state, AIRPORTS_READY);
    finish(a);
    a = start(AIRPORTS_ACCEPTED, "ok", NULL);
    quiet(a);
    finish(a);
    T_EQ_INT(store_config_get(db, AIRPORTS_KEY_SETTING, again, sizeof again), 0);
    T_EQ_STR(again, first);
    empty();
    forget();
}

static void test_record(void)
{
    static const char *const nothing[] = {"", "yes", "gpl-2.0 accepted", "gpl-2.0 accepted 7", "gpl-2.0 accepted x 1798545600",
                                          "gpl-2.0 accepted 7 0", "gpl-2.0 accepted 7 1798545600 1", "gpl-3.0 accepted 7 1798545600",
                                          "gpl-2.0 accepted -7 1798545600"};
    size_t i;
    airports *a;
    T_CASE("a record that nobody can read is none");
    for (i = 0; i < sizeof nothing / sizeof nothing[0]; i++) {
        T_EQ_INT(store_config_set(db, AIRPORTS_KEY, nothing[i]), 0);
        a = start(AIRPORTS_ASK, "ok", NULL);
        pass(a);
        T_EQ_INT(airports_threads_wait_ms(a, fake_now, -1), -1);
        finish(a);
    }
    T_EQ_INT(there(), 0);

    T_CASE("an old answer from the store does not undo what an administrator just did");
    forget();
    a = start(AIRPORTS_ASK, "hangs", NULL);
    airports_reload(a);
    record(a, 1);
    until(a, AIRPORTS_COMING);
    quiet(a);
    until(a, AIRPORTS_COMING);
    finish(a);
    empty();

    T_CASE("somebody who asks sees what another server wrote, after a minute at most");
    forget();
    a = start(AIRPORTS_ASK, "ok", NULL);
    T_EQ_INT(store_config_set(db, AIRPORTS_KEY, "gpl-2.0 accepted 7 1798545600"), 0);
    quiet(a);
    T_EQ_INT(airports_threads_wait_ms(a, fake_now, -1), -1);
    fake_now += 60000;
    until(a, AIRPORTS_READY);
    finish(a);
    empty();
    forget();
}

static void test_own_file(void)
{
    char path[1024];
    airports *a;
    airports_info i;
    memcpy(path, in_dir("shared.bin"), sizeof path);
    T_CASE("a file that others look after: not without the licence");
    put("shared.bin", 1, 0);
    a = start(AIRPORTS_ASK, "ok", path);
    quiet(a);
    airports_get(a, &i);
    T_ASSERT(i.state == AIRPORTS_OFF && i.own_file);
    record(a, 1);
    until(a, AIRPORTS_READY);
    works(a, 1);
    T_CASE("the web's button does not delete it");
    record(a, 0);
    quiet(a);
    airports_get(a, &i);
    T_EQ_INT(i.state, AIRPORTS_OFF);
    T_EQ_INT(there(), 1);
    finish(a);
    forget();

    T_CASE("with it, it is read where it is, and nothing is written");
    a = start(AIRPORTS_ACCEPTED, "ok", path);
    airports_get(a, &i);
    T_EQ_INT(i.state, AIRPORTS_READY);
    T_EQ_STR(i.title, "Old airports");
    T_EQ_STR(i.host, "");
    works(a, 1);
    quiet(a);
    T_EQ_INT(there(), 1);

    T_CASE("a new one in its place is noticed by whoever asks");
    put("shared.bin", 0, 0);
    works(a, 1);
    fake_now += AIRPORTS_LOOK_MS;
    airports_get(a, &i);
    quiet(a);
    works(a, 4);
    airports_get(a, &i);
    T_EQ_STR(i.title, "New airports");

    T_CASE("one that is away for a moment is used again when it is back");
    {
        const aptdat_index *x;
        char *t;
        size_t n;
        T_EQ_INT(rename(path, in_dir("away.bin")), 0);
        fake_now += AIRPORTS_KEEP_MS + 1; /* nobody has the list any more */
        airports_threads_tick(a, fake_now);
        (void)airports_index(a, &x);
        T_ASSERT(text(a, "ZZMA", &t, &n) != 1);
        quiet(a);
        T_EQ_INT(rename(in_dir("away.bin"), path), 0);
        fake_now += AIRPORTS_LOOK_MS;
        airports_get(a, &i);
        quiet(a);
        airports_get(a, &i);
        T_EQ_INT(i.state, AIRPORTS_READY);
        fake_now += 10000; /* so long the list is not asked for again */
        works(a, 4);
    }

    T_CASE("one that is damaged is left alone, until there is another");
    put("shared.bin", 0, 9);
    fake_now += AIRPORTS_LOOK_MS;
    airports_get(a, &i);
    quiet(a);
    {
        char *t;
        size_t n;
        T_EQ_INT(text(a, "ZZHP", &t, &n) == 1, 0);
        fake_now += AIRPORTS_LOOK_MS;
        airports_get(a, &i);
        quiet(a);
        airports_get(a, &i);
        T_EQ_INT(i.state, AIRPORTS_FAILED);
        T_EQ_INT(i.why, AIRPORTS_WHY_BAD_FILE);
    }
    remove(path);
    fake_now += AIRPORTS_LOOK_MS;
    airports_get(a, &i);
    quiet(a);
    airports_get(a, &i);
    T_EQ_INT(i.why, AIRPORTS_WHY_NO_FILE);
    T_EQ_INT(there(), 0);
    put("shared.bin", 0, 0);
    fake_now += AIRPORTS_LOOK_MS;
    airports_get(a, &i);
    quiet(a);
    works(a, 4);
    fake_now += AIRPORTS_KEEP_MS;
    airports_threads_tick(a, fake_now);
    T_EQ_INT(airports_threads_wait_ms(a, fake_now, -1), -1);
    finish(a);
    empty();
}

static void test_metrics(void)
{
    buf b;
    airports *a = start(AIRPORTS_ASK, "ok", NULL);
    T_CASE("metrics");
    buf_init(&b, 65536);
    airports_metrics_cb(a, &b);
    T_EQ_INT(b.len, 0);
    record(a, 1);
    until(a, AIRPORTS_READY);
    airports_metrics_cb(a, &b);
    buf_putc(&b, '\0');
    T_ASSERT(strstr(b.p, "openfsd_airports_ready 1\n") != NULL);
    T_ASSERT(strstr(b.p, "openfsd_airports_fetches_total{result=\"fetched\"} 1\n") != NULL);
    T_ASSERT(strstr(b.p, "openfsd_airports_bytes_total ") != NULL);
    buf_free(&b);
    finish(a);
    empty();
    forget();
}

void suite_airports(void)
{
    tstore ts;
    fake_now = T0;
    db = tstore_open(&ts, tstore_backends() - 1);
    l = loop_new();
    w = workers_start(l, 2);
    T_ASSERT(db != NULL && l != NULL && w != NULL);
    if (db == NULL || l == NULL || w == NULL)
        return;
    make_pins();
    (void)fs_mkdir("build");
    empty();
    test_settings();
    test_nothing_without_the_licence();
    test_download();
    test_failures();
    test_goes_on();
    test_there_already();
    test_damaged();
    test_limits();
    test_taken_back_late();
    test_store_away();
    test_setting();
    test_record();
    test_own_file();
    test_metrics();
    workers_stop(w);
    loop_free(l);
    tstore_close(&ts);
}
