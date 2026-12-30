/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Public key text, join links (src/crypto/keytext.c) and key files
 * (src/app/keys.c). */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#ifndef _WIN32
#include <dirent.h>
#include <sys/stat.h>
#else
#include <windows.h>
#endif

#include "harness.h"
#include "suites.h"

#include "app/keys.h"
#include "core/thread.h"
#include "crypto/crypto.h"
#include "crypto/keytext.h"
#include "crypto/noise.h"
#include "net/fs.h"

static void test_keytext(void)
{
    uint8_t k[32], back[32];
    char text[KEY_TEXT_LEN + 1], link[JOINLINK_MAX + 1];
    joinlink jl;
    size_t i;
    int n;

    T_CASE("key text: format and strict parse");
    memset(k, 0, sizeof k);
    key_text_format(text, k);
    T_EQ_STR(text, "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
    memset(k, 0xff, sizeof k);
    key_text_format(text, k);
    T_EQ_STR(text, "__________________________________________8");
    for (i = 0; i < 32; i++)
        k[i] = (uint8_t)(i * 37u + 11u);
    key_text_format(text, k);
    T_EQ_INT(strlen(text), KEY_TEXT_LEN);
    T_EQ_INT(key_text_parse(slice_cstr(text), back), 0);
    T_ASSERT(memcmp(k, back, 32) == 0);
    T_EQ_INT(key_text_parse(slice_make(text, 42), back), -1);
    T_EQ_INT(key_text_parse(slice_cstr("__________________________________________8="), back), -1);
    T_EQ_INT(key_text_parse(slice_cstr("__________________________________________9"), back), -1); /* low bits */
    T_EQ_INT(key_text_parse(slice_cstr("//////////////////////////////////////////8"), back), -1); /* std alphabet */
    T_EQ_INT(key_text_parse(slice_cstr("+_________________________________________8"), back), -1);
    T_EQ_INT(key_text_parse(slice_cstr("AAAAAAAAAAAAAAAAAAAAA AAAAAAAAAAAAAAAAAAAAA"), back), -1);
    T_EQ_INT(key_text_parse(slice_make("", 0), back), -1);

    T_CASE("key text: constant-time codec matches base64_encode; every byte value");
    {
        char ref[64];
        int c, bad = 0, j;
        for (j = 0; j < 200; j++) {
            for (i = 0; i < 32; i++)
                k[i] = (uint8_t)((unsigned)j * 131u + i * 29u + (unsigned)(j * (int)i));
            if (j == 0)
                memset(k, 0, 32);
            key_text_format(text, k);
            ref[base64_encode(k, 32, ref, 1)] = '\0';
            if (strcmp(text, ref) != 0 || key_text_parse(slice_cstr(text), back) != 0 || memcmp(back, k, 32) != 0)
                bad++;
        }
        T_EQ_INT(bad, 0);
        /* Each byte value in the first position: only the 64 url characters. */
        for (c = 0; c < 256; c++) {
            char t2[KEY_TEXT_LEN];
            int ok;
            memcpy(t2, "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", KEY_TEXT_LEN);
            t2[0] = (char)c;
            ok = key_text_parse(slice_make(t2, KEY_TEXT_LEN), back) == 0;
            if (ok != ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
                       c == '_'))
                bad++;
        }
        T_EQ_INT(bad, 0);
    }

    T_CASE("join links: format and parse");
    n = joinlink_format(link, sizeof link, "fsd.example.org", 6809, k);
    T_ASSERT(n > 0);
    T_EQ_INT((size_t)n, strlen(link));
    T_ASSERT(strncmp(link, "openfsd://fsd.example.org:6809#", 31) == 0);
    T_EQ_STR(link + 31, text);
    T_EQ_INT(joinlink_parse(slice_cstr(link), &jl), 0);
    T_EQ_STR(jl.host, "fsd.example.org");
    T_EQ_INT(jl.port, 6809);
    T_ASSERT(memcmp(jl.pub, k, 32) == 0);

    n = joinlink_format(link, sizeof link, "2001:db8::1", 65535, k);
    T_ASSERT(n > 0 && strncmp(link, "openfsd://[2001:db8::1]:65535#", 30) == 0);
    T_EQ_INT(joinlink_parse(slice_cstr(link), &jl), 0);
    T_EQ_STR(jl.host, "2001:db8::1");
    T_EQ_INT(jl.port, 65535);
    n = joinlink_format(link, sizeof link, "192.0.2.10", 1, k);
    T_ASSERT(n > 0);
    T_EQ_INT(joinlink_parse(slice_cstr(link), &jl), 0);
    T_EQ_STR(jl.host, "192.0.2.10");
    T_EQ_INT(jl.port, 1);

    T_EQ_INT(joinlink_format(link, sizeof link, "bad host", 6809, k), -1);
    T_EQ_INT(joinlink_format(link, sizeof link, "-a.example", 6809, k), -1);
    T_EQ_INT(joinlink_format(link, sizeof link, "a..example", 6809, k), -1);
    T_EQ_INT(joinlink_format(link, sizeof link, "", 6809, k), -1);
    T_EQ_INT(joinlink_format(link, 20, "x.org", 1, k), -1);
    n = joinlink_format(link, sizeof link, "x.org", 1, k);
    T_EQ_INT(joinlink_format(link, (size_t)n, "x.org", 1, k), -1); /* no room for the NUL */
    T_EQ_INT(joinlink_format(link, (size_t)n + 1, "x.org", 1, k), n);

    T_CASE("join links: the example in docs/crypto.md");
    for (i = 0; i < 32; i++)
        back[i] = (uint8_t)i;
    n = joinlink_format(link, sizeof link, "fsd.example.org", 6809, back);
    T_ASSERT(n > 0);
    T_EQ_STR(link, "openfsd://fsd.example.org:6809#AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8");

    T_CASE("join links: variants accepted and rejected");
    {
        char ok1[128], ok2[128];
        static const char *const bad[] = {
            "openfsd://x.org#",
            "openfsd://x.org:6809",
            "openfsd://x.org:#K",
            "openfsd://x.org:0#K",
            "openfsd://x.org:65536#K",
            "openfsd://x.org:06809#K",
            "openfsd://x.org:+6809#K",
            "openfsd://:6809#K",
            "openfsd://#K",
            "openfsd:///#K",
            "openfsd://x.org//#K",
            "openfsd://[::1]:#K",
            "openfsd://[::1#K",
            "openfsd://user@x.org:6809#K",
            "openfsd://x.org:6809/path#K",
            "openfsd://x.org:6809?q=1#K",
            "openfsd://[::1:6809#K",
            "openfsd://[x::1]:6809#K",
            "openfsd://[::1]6809#K",
            "http://x.org:6809#K",
            "openfsd:/x.org:6809#K",
            "openfsd://x.org:6809#K#K",
            "openfsd://x.org:6809#Kx",
        };
        joinlink_format(ok1, sizeof ok1, "x.org", 6809, k);
        memcpy(ok2, "OpenFSD://x.org:6809/#", 22);
        memcpy(ok2 + 22, text, KEY_TEXT_LEN + 1);
        T_EQ_INT(joinlink_parse(slice_cstr(ok2), &jl), 0); /* scheme case, trailing slash */
        T_EQ_STR(jl.host, "x.org");
        for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            /* Each "#K" becomes "#" and the real key text, so only the
             * defect under test differs from a good link. */
            char l[192];
            size_t o = 0, j;
            for (j = 0; bad[i][j] != '\0' && o + KEY_TEXT_LEN + 2 < sizeof l; j++) {
                if (bad[i][j] == 'K' && j > 0 && bad[i][j - 1] == '#') {
                    memcpy(l + o, text, KEY_TEXT_LEN);
                    o += KEY_TEXT_LEN;
                } else {
                    l[o++] = bad[i][j];
                }
            }
            l[o] = '\0';
            if (joinlink_parse(slice_cstr(l), &jl) != -1)
                t_fail(__FILE__, __LINE__, "accepted %s", l);
            else if (jl.port != 0 || jl.host[0] != '\0')
                t_fail(__FILE__, __LINE__, "output not cleared for %s", l);
            t_checks++;
        }
        T_EQ_INT(joinlink_parse(slice_cstr(ok1), &jl), 0);
    }
    T_CASE("a join link without a port");
    {
        static const char *const host[] = {"fsd.example.org", "2001:db8::1", "192.0.2.10"};
        static const char *const head[] = {"openfsd://fsd.example.org#", "openfsd://[2001:db8::1]#", "openfsd://192.0.2.10#"};
        joinlink a, b;
        char slash[192];
        for (i = 0; i < 3; i++) {
            n = joinlink_format(link, sizeof link, host[i], 0, k);
            T_EQ_INT(n, (long long)strlen(head[i]) + KEY_TEXT_LEN);
            T_ASSERT(strncmp(link, head[i], strlen(head[i])) == 0);
            T_EQ_INT(joinlink_format(link, (size_t)n, host[i], 0, k), -1);
            T_EQ_INT(joinlink_format(link, (size_t)n + 1, host[i], 0, k), n);
            T_EQ_INT(joinlink_parse(slice_cstr(link), &a), 0);
            T_ASSERT(a.port == 0 && strcmp(a.host, host[i]) == 0 && memcmp(a.pub, k, 32) == 0);
            memcpy(slash, link, strlen(head[i]) - 1);
            memcpy(slash + strlen(head[i]) - 1, "/#", 2);
            memcpy(slash + strlen(head[i]) + 1, link + strlen(head[i]), KEY_TEXT_LEN + 1);
            T_EQ_INT(joinlink_parse(slice_cstr(slash), &b), 0);
            T_ASSERT(joinlink_same(&a, &b));
        }
        (void)joinlink_format(link, sizeof link, "FSD.example.org", 6810, k);
        T_EQ_INT(joinlink_parse(slice_cstr(link), &a), 0);
        (void)joinlink_format(link, sizeof link, "fsd.example.org", 0, k);
        T_EQ_INT(joinlink_parse(slice_cstr(link), &b), 0);
        T_ASSERT(joinlink_same(&a, &b) && joinlink_same(&b, &a));
        a.port = 6811;
        T_ASSERT(!joinlink_same(&a, &b));
        a.port = 0;
        a.pub[31] ^= 1;
        T_ASSERT(!joinlink_same(&a, &b));
        a.pub[31] ^= 1;
        a.host[3] = '\0';
        T_ASSERT(!joinlink_same(&a, &b) && !joinlink_same(&b, &a));
    }
}

/* ---- key files --------------------------------------------------------------------- */

static void test_key_files(void)
{
    const char *path = "build/unit-keys-static.key", *idpath = "build/unit-keys-identity.key";
    noise_keypair kp, kp2, derived;
    uint8_t pub[32], secret[64], pub2[32], secret2[64], key[32], sig[64];
    char text[KEYS_FILE_MAX];
    int created = -1, n;

    T_CASE("key files: format and parse");
    memset(key, 0x21, sizeof key);
    x25519_public(pub, key);
    n = keys_format(text, sizeof text, "x25519", key, pub);
    T_ASSERT(n > 0);
    T_ASSERT(strstr(text, "openfsd-x25519-v1 ") != NULL);
    memset(key, 0, sizeof key);
    T_EQ_INT(keys_parse(text, (size_t)n, "x25519", key), 0);
    T_EQ_INT(key[0], 0x21);
    T_EQ_INT(keys_parse(text, (size_t)n, "ed25519", key), -1);
    T_EQ_INT(keys_parse(text, (size_t)n, "rsa", key), -1);
    T_EQ_INT(keys_format(text, 50, "x25519", key, pub), -1);
    {
        static const char two[] = "openfsd-x25519-v1 AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\n"
                                  "openfsd-x25519-v1 AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\n";
        static const char crlf[] = "# c\r\n\r\nopenfsd-x25519-v1 AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\r\n";
        static const char junk[] = "openfsd-x25519-v1 AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA extra\n";
        T_EQ_INT(keys_parse(two, sizeof two - 1, "x25519", key), -1);
        T_EQ_INT(keys_parse(crlf, sizeof crlf - 1, "x25519", key), 0);
        T_EQ_INT(keys_parse(junk, sizeof junk - 1, "x25519", key), -1);
        T_EQ_INT(keys_parse("# only a comment\n", 17, "x25519", key), -1);
        T_EQ_INT(keys_parse("", 0, "x25519", key), -1);
    }

    T_CASE("key files: static key created once, reloaded the same");
    remove(path);
    T_EQ_INT(keys_load_or_create_static(path, &kp, &created), 0);
    T_EQ_INT(created, 1);
    noise_keypair_from_private(&derived, kp.priv);
    T_ASSERT(memcmp(derived.pub, kp.pub, 32) == 0);
    T_EQ_INT(keys_load_or_create_static(path, &kp2, &created), 0);
    T_EQ_INT(created, 0);
    T_ASSERT(memcmp(&kp, &kp2, sizeof kp) == 0);
#ifndef _WIN32
    {
        struct stat st;
        T_EQ_INT(stat(path, &st), 0);
        T_EQ_INT(st.st_mode & 0777, 0600);
        T_CASE("key files: a key readable by others is refused");
        T_EQ_INT(chmod(path, 0644), 0);
        T_EQ_INT(keys_load_or_create_static(path, &kp2, &created), -1);
        T_EQ_INT(chmod(path, 0600), 0);
        T_EQ_INT(keys_load_or_create_static(path, &kp2, &created), 0);
    }
#endif
    T_CASE("key files: a malformed file is not overwritten");
    {
        FILE *f = fopen(path, "wb");
        T_ASSERT(f != NULL);
        if (f) {
            fputs("not a key\n", f);
            fclose(f);
        }
#ifndef _WIN32
        chmod(path, 0600);
#endif
        T_EQ_INT(keys_load_or_create_static(path, &kp2, &created), -1);
        T_EQ_INT(created, 0);
    }
    remove(path);

    T_CASE("key files: identity key created, reloaded, signs");
    remove(idpath);
    T_EQ_INT(keys_load_or_create_identity(idpath, pub, secret, &created), 0);
    T_EQ_INT(created, 1);
    T_EQ_INT(keys_load_or_create_identity(idpath, pub2, secret2, NULL), 0);
    T_ASSERT(memcmp(pub, pub2, 32) == 0 && memcmp(secret, secret2, 64) == 0);
    ed25519_sign(sig, secret, (const uint8_t *)"x", 1);
    T_EQ_INT(ed25519_verify(sig, pub2, (const uint8_t *)"x", 1), 0);
    T_EQ_INT(keys_load_or_create_static(idpath, &kp2, NULL), -1); /* wrong kind */
    remove(idpath);
    T_EQ_INT(keys_load_or_create_static("", &kp2, NULL), -1);
    T_EQ_INT(keys_load_or_create_static("build/no-such-dir/x.key", &kp2, NULL), -1);
}

/* Several at once, as servers started together on one folder: each has its own
 * temporary file, so nobody loses theirs or moves somebody else's into place. */
enum { RACERS = 8, RACE_ROUNDS = 40, RACE_TEXT = 3000 };
static const char RACE_KEY[] = "build/unit-keys-race.key", RACE_FILE[] = "build/unit-keys-race.state";

typedef struct {
    mutex_t mu;
    cond_t go;
    int waiting;
} race_gate;

typedef struct {
    race_gate *g;
    thread_t t;
    char letter;
    int created, key_rc, write_rc;
    noise_keypair kp;
} racer;

static void race_run(void *arg)
{
    racer *r = arg;
    char text[RACE_TEXT];
    memset(text, r->letter, sizeof text);
    mutex_lock(&r->g->mu);
    if (++r->g->waiting == RACERS)
        cond_broadcast(&r->g->go);
    while (r->g->waiting < RACERS)
        cond_wait(&r->g->go, &r->g->mu);
    mutex_unlock(&r->g->mu);
    r->key_rc = keys_load_or_create_static(RACE_KEY, &r->kp, &r->created);
    r->write_rc = keys_private_write(RACE_FILE, text, sizeof text - (size_t)(r->letter - 'a'));
}

static void test_key_race(void)
{
    int round, i, failed = 0, other_key = 0, creators_wrong = 0, torn = 0, write_failed = 0;
    T_CASE("key files: many at once agree on one key, and no file is torn");
    for (round = 0; round < RACE_ROUNDS; round++) {
        racer r[RACERS];
        race_gate g;
        noise_keypair disk;
        char text[RACE_TEXT + 1];
        size_t n = 0, k;
        int creators = 0;
        remove(RACE_KEY);
        remove(RACE_FILE);
        memset(r, 0, sizeof r);
        g.waiting = 0;
        mutex_init(&g.mu);
        cond_init(&g.go);
        for (i = 0; i < RACERS; i++) {
            r[i].g = &g;
            r[i].letter = (char)('a' + i);
            T_EQ_INT(thread_start(&r[i].t, race_run, &r[i]), 0);
        }
        for (i = 0; i < RACERS; i++)
            thread_join(r[i].t);
        cond_destroy(&g.go);
        mutex_destroy(&g.mu);
        if (keys_load_or_create_static(RACE_KEY, &disk, NULL) != 0)
            failed++;
        for (i = 0; i < RACERS; i++) {
            failed += r[i].key_rc != 0;
            other_key += r[i].key_rc == 0 && memcmp(&r[i].kp, &disk, sizeof disk) != 0;
            creators += r[i].created;
            write_failed += r[i].write_rc != 0;
        }
        creators_wrong += creators != 1;
        /* the whole text of one of them: its length goes with its letter */
        if (keys_private_read(RACE_FILE, text, sizeof text, &n) != 0 || n == 0 || text[0] < 'a' ||
            n != RACE_TEXT - (size_t)(text[0] - 'a')) {
            torn++;
        } else {
            for (k = 1; k < n && text[k] == text[0]; k++)
                ;
            torn += k != n;
        }
    }
    T_EQ_INT(failed, 0);
    T_EQ_INT(other_key, 0); /* a server on a key that is not the one on disk has another after a restart */
    T_EQ_INT(creators_wrong, 0);
    T_EQ_INT(torn, 0);
#ifndef _WIN32 /* Windows may refuse to replace a file that another is replacing */
    T_EQ_INT(write_failed, 0);
#else
    (void)write_failed;
#endif
    remove(RACE_KEY);
    remove(RACE_FILE);
#ifndef _WIN32
    {
        DIR *d = opendir("build");
        struct dirent *e;
        int left = 0;
        T_ASSERT(d != NULL);
        while (d != NULL && (e = readdir(d)) != NULL)
            left += strncmp(e->d_name, "unit-keys-race", 14) == 0;
        if (d != NULL)
            closedir(d);
        T_EQ_INT(left, 0); /* no temporary file stays behind */
    }
#endif
}

/* Which names a path has on Windows: as UTF-8, in the code page, or both. */
static void test_key_names(void)
{
    static const struct {
        const char *path;
        size_t n;
        keys_name first;
    } c[] = {
        {"C:\\Users\\Zoe\\device.key", 1, KEYS_UTF8},
        {"", 1, KEYS_UTF8},
        {"C:\\Users\\Zo\xc3\xab\\device.key", 2, KEYS_UTF8},           /* UTF-8 */
        {"C:\\Users\\Zo\xeb\\device.key", 1, KEYS_CODE_PAGE},          /* Windows-1252 */
        {"C:\\Users\\Zo\xeb", 1, KEYS_CODE_PAGE},                       /* cut short at the end */
        {"D:\\\xd0\x98\xd0\xb2\xd0\xb0\xd0\xbd", 2, KEYS_UTF8},
        {"D:\\\xc8\xe2\xe0\xed", 1, KEYS_CODE_PAGE},                    /* Windows-1251 */
        {"D:\\\xe2\x82\xac", 2, KEYS_UTF8},
        {"D:\\\xf0\x9f\x9b\xa9", 2, KEYS_UTF8},
        {"D:\\\xc0\xaf", 1, KEYS_CODE_PAGE},                            /* overlong */
        {"D:\\\xe0\x80\xaf", 1, KEYS_CODE_PAGE},
        {"D:\\\xf0\x80\x80\xaf", 1, KEYS_CODE_PAGE},
        {"D:\\\xed\xa0\x80", 1, KEYS_CODE_PAGE},                        /* a surrogate */
        {"D:\\\xf4\x90\x80\x80", 1, KEYS_CODE_PAGE},                    /* above U+10FFFF */
        {"D:\\\xe2\x82", 1, KEYS_CODE_PAGE},
        {"D:\\\x80", 1, KEYS_CODE_PAGE},
        {"D:\\\xc3\xab\\\xeb", 1, KEYS_CODE_PAGE},                      /* both kinds: not UTF-8 */
    };
    size_t i;
    T_CASE("key files: a path as UTF-8 or in the code page");
    for (i = 0; i < sizeof c / sizeof c[0]; i++) {
        keys_name as[2] = {KEYS_CODE_PAGE, KEYS_UTF8};
        T_EQ_INT((long long)keys_names(c[i].path, as), (long long)c[i].n);
        T_EQ_INT((int)as[0], (int)c[i].first);
        if (c[i].n == 2)
            T_EQ_INT((int)as[1], (int)KEYS_CODE_PAGE);
    }
}

#define ZOE "build/unit Zo\xc3\xab"

static void zoe_clean(void)
{
    static const char *const leaf[] = {"/device.key", "/note", "/moved", "/lock"};
    char path[80];
    size_t i;
    for (i = 0; i < sizeof leaf / sizeof leaf[0]; i++) {
        snprintf(path, sizeof path, "%s%s", ZOE, leaf[i]);
        (void)file_remove(path);
        (void)remove(path); /* on Windows: the same bytes in the code page */
    }
#ifdef _WIN32
    (void)RemoveDirectoryW(L"build/unit Zo\x00eb");
    (void)RemoveDirectoryA(ZOE);
#else
    (void)remove(ZOE);
#endif
}

/* A folder whose name has an accent, by its UTF-8 path. */
static void test_accent(void)
{
    uint8_t pub[32], secret[64], again[64];
    char back[16];
    size_t n = 0;
    int created = 0;
    FILE *f;
    T_CASE("files by UTF-8 path: open, move, remove, a device key");
    zoe_clean();
    T_EQ_INT(fs_mkdir_utf8(ZOE), 0);
    T_EQ_INT(fs_mkdir_utf8(ZOE), 0); /* there already */
    f = file_open(ZOE "/note", "wb");
    T_ASSERT(f != NULL);
    if (f != NULL) {
        T_EQ_INT((long long)fwrite("EIDW", 1, 4, f), 4);
        T_EQ_INT(fclose(f), 0);
    }
    T_EQ_INT(file_move(ZOE "/note", ZOE "/moved"), 0);
    errno = 0;
    T_ASSERT(file_open(ZOE "/note", "rb") == NULL);
    T_EQ_INT(errno, ENOENT);
    f = file_open(ZOE "/moved", "rb");
    T_ASSERT(f != NULL);
    if (f != NULL) {
        T_EQ_INT((long long)fread(back, 1, sizeof back, f), 4);
        fclose(f);
    }
    {
        int busy = 0;
        fs_lock *l = fs_lock_take(ZOE "/lock", &busy);
        T_ASSERT(l != NULL && !busy);
        fs_unlock(l);
    }
    T_EQ_INT(keys_load_or_create_identity(ZOE "/device.key", pub, secret, &created), 0);
    T_EQ_INT(created, 1);
    T_EQ_INT(keys_load_or_create_identity(ZOE "/device.key", pub, again, &created), 0);
    T_ASSERT(created == 0 && memcmp(secret, again, 64) == 0);
#ifdef _WIN32
    T_CASE("files by UTF-8 path on Windows: the folder has the right name");
    T_ASSERT(GetFileAttributesW(L"build/unit Zo\x00eb/device.key") != INVALID_FILE_ATTRIBUTES);
    T_ASSERT(GetFileAttributesW(L"build/unit Zo\x00eb/moved") != INVALID_FILE_ATTRIBUTES);
    T_ASSERT(GetFileAttributesW(L"build/unit Zo\x00eb/lock") != INVALID_FILE_ATTRIBUTES);
    if (GetACP() != CP_UTF8) {
        T_CASE("a device key an earlier release made in the code page is found, not made anew");
        T_ASSERT(GetFileAttributesA(ZOE) == INVALID_FILE_ATTRIBUTES);
        T_ASSERT(CreateDirectoryA(ZOE, NULL) != 0);
        T_ASSERT(MoveFileExW(L"build/unit Zo\x00eb/device.key", L"build/unit key", MOVEFILE_REPLACE_EXISTING) != 0);
        T_ASSERT(MoveFileExA("build/unit key", ZOE "/device.key", 0) != 0);
        memset(again, 0, sizeof again);
        T_EQ_INT(keys_load_or_create_identity(ZOE "/device.key", pub, again, &created), 0);
        T_ASSERT(created == 0 && memcmp(secret, again, 64) == 0);
        T_EQ_INT(keys_private_read(ZOE "/device.key", back, sizeof back, &n), -1); /* there, and too long */
        T_EQ_INT(keys_private_remove(ZOE "/device.key"), 0);
        T_EQ_INT(keys_private_read(ZOE "/device.key", back, sizeof back, &n), 1);
        T_CASE("the server's key stays in the code page");
        {
            noise_keypair kp;
            T_EQ_INT(keys_load_or_create_static(ZOE "/device.key", &kp, &created), 0);
            T_EQ_INT(created, 1);
            T_ASSERT(GetFileAttributesA(ZOE "/device.key") != INVALID_FILE_ATTRIBUTES);
            T_ASSERT(GetFileAttributesW(L"build/unit Zo\x00eb/device.key") == INVALID_FILE_ATTRIBUTES);
        }
    }
    T_CASE("files by UTF-8 path on Windows: an error, never another file");
    errno = 0;
    T_ASSERT(file_open("build/unit Zo\xeb", "wb") == NULL && errno == EINVAL);
    T_EQ_INT(file_remove("build/unit Zo\xeb"), -1);
    T_EQ_INT(file_move(ZOE "/moved", "build/unit Zo\xeb"), -1);
    T_EQ_INT(fs_mkdir_utf8("build/unit Zo\xeb"), -1);
    {
        char lng[400];
        memset(lng, 'a', sizeof lng);
        memcpy(lng, "build/", 6);
        lng[sizeof lng - 1] = '\0';
        errno = 0;
        T_ASSERT(file_open(lng, "wb") == NULL && errno != 0);
        T_EQ_INT(keys_private_write(lng, "x", 1), -1);
        lng[100] = '/'; /* a folder that is not there either */
        errno = 0;
        T_ASSERT(file_open(lng, "rb") == NULL && errno == ENAMETOOLONG);
        T_EQ_INT(keys_private_read(lng, back, sizeof back, &n), -1);
        T_EQ_INT(keys_load_or_create_identity(lng, pub, secret, &created), -1);
    }
#else
    (void)n;
#endif
    zoe_clean();
}

void suite_keys(void)
{
    test_keytext();
    test_key_files();
    test_key_race();
    test_key_names();
    test_accent();
}
