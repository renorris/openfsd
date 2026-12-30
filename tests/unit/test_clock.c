/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The clocks, and finding the kernel's function for them: in made-up images,
 * whole and damaged, and in the one that this system has. */

#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef __linux__
#include <sys/auxv.h>
#endif

#include "harness.h"
#include "suites.h"

#include "net/loop.h"
#include "core/atomic.h"
#include "core/thread.h"
#include "net/clock.h"
#include "net/clock_impl.h"
#include "net/vdso.h"

/* ---- an image, as a linker would make it --------------------------------------------- */

#define NAME "__kernel_clock_gettime"
#define VERSION "LINUX_2.6.39"

enum { GNU = 1, SYSV = 2 };

typedef struct {
    unsigned tables;      /* which hash tables there are */
    uint64_t base;        /* the address it was linked for */
    int no_versions;      /* neither DT_VERSYM nor DT_VERDEF */
    const char *version;  /* that of the function; NULL: VERSION */
    const char *name;     /* its name; NULL: NAME */
    unsigned info;        /* type and binding; 0: a global function */
    int undefined;
    int twice;            /* and once more before it, with another version, elsewhere */
    uint64_t begin;       /* not where it is */
} recipe;

typedef struct {
    uint8_t p[4096];
    size_t n;
    size_t begin, other; /* of the function, and of the one with the other version */
    size_t dynamic, sysv, gnu, versym, verdef, symbols;
} made;

static void le(uint8_t *p, uint64_t v, unsigned size)
{
    for (; size > 0; size--, v >>= 8)
        *p++ = (uint8_t)v;
}

/* The two hashes, written as their specifications have them. */
static uint32_t gnu_hash(const char *s)
{
    uint32_t h = 5381;
    while (*s != '\0')
        h = (h << 5) + h + (uint8_t)*s++;
    return h;
}

static uint32_t sysv_hash(const char *s)
{
    uint32_t h = 0, g;
    while (*s != '\0') {
        h = (h << 4) + (uint8_t)*s++;
        g = h & 0xf0000000u;
        if (g != 0)
            h ^= g >> 24;
        h &= ~g;
    }
    return h;
}

static size_t text(made *m, size_t strings, size_t *n, const char *s)
{
    size_t at = *n;
    memcpy(m->p + strings + at, s, strlen(s) + 1u);
    *n += strlen(s) + 1u;
    return at;
}

#define NSYM 8u
#define NBUCKET 3u

static void make(made *m, const recipe *r)
{
    static const char *const others[NSYM] = {"", "__kernel_rt_sigreturn", "__kernel_gettimeofday", "__kernel_clock_getres",
                                             "__kernel_getrandom", "clock_gettime", "", ""};
    const char *name[NSYM], *version = r->version != NULL ? r->version : VERSION;
    size_t strings, nstrings = 1, at, i, k, vname[3], nsym = r->twice ? NSYM : NSYM - 1u, code, d;
    size_t order[NSYM], ours = 6, second = 7;
    memset(m, 0, sizeof *m);
    for (i = 0; i < NSYM; i++) {
        name[i] = i >= ours ? (r->name != NULL ? r->name : NAME) : others[i];
        order[i] = i;
    }
    /* DT_GNU_HASH wants them by bucket. The null symbol stays first; those that are equal keep their order. */
    for (i = 2; i < nsym; i++)
        for (k = i; k > 1 && gnu_hash(name[order[k]]) % NBUCKET < gnu_hash(name[order[k - 1u]]) % NBUCKET; k--) {
            size_t t = order[k];
            order[k] = order[k - 1u];
            order[k - 1u] = t;
        }
    /* The headers, then 700 bytes for the strings, then the tables, each from a multiple of 8 on. */
    strings = 64u + 3u * 56u;
    m->symbols = strings + 704u;
    m->versym = m->symbols + 24u * nsym;
    m->verdef = (m->versym + 2u * nsym + 7u) & ~(size_t)7;
    m->gnu = m->verdef + 3u * 28u + 4u;
    m->sysv = m->gnu + 16u + 8u + 4u * NBUCKET + 4u * (nsym - 1u);
    m->sysv = (m->sysv + 7u) & ~(size_t)7;
    m->dynamic = (m->sysv + 8u + 4u * NBUCKET + 4u * nsym + 7u) & ~(size_t)7;
    code = m->dynamic + 16u * 12u;
    m->n = code + 32u * NSYM;

    vname[0] = text(m, strings, &nstrings, "linux-vdso.so.1");
    vname[1] = text(m, strings, &nstrings, "LINUX_9.9");
    vname[2] = text(m, strings, &nstrings, version);

    for (i = 0; i < nsym; i++) {
        size_t s = order[i];
        uint8_t *y = m->p + m->symbols + 24u * i;
        uint64_t begin = code + 32u * s;
        if (i == 0)
            continue;
        le(y, text(m, strings, &nstrings, name[s]), 4);
        y[4] = (uint8_t)(s == ours && r->info != 0 ? r->info : s == 5u ? 0x22 : 0x12); /* a function: weak, global */
        le(y + 6, s == ours && r->undefined ? 0 : 9, 2);
        if (s == ours)
            m->begin = (size_t)begin;
        if (s == second)
            m->other = (size_t)begin;
        if (s == ours && r->begin != 0)
            begin = r->begin;
        le(y + 8, r->base + begin, 8);
        le(y + 16, 32, 8);
        le(m->p + m->versym + 2u * i, s == second ? 2 : 3, 2);
    }
    for (i = 0; i < 3; i++) { /* the base, which is the library's own name, and two versions */
        uint8_t *v = m->p + m->verdef + 28u * i;
        le(v, 1, 2);
        le(v + 2, i == 0, 2);
        le(v + 4, i + 1u, 2);
        le(v + 6, 1, 2);
        le(v + 12, 20, 4);
        le(v + 16, i < 2 ? 28 : 0, 4);
        le(v + 20, vname[i], 4);
    }
    le(m->p + m->gnu, NBUCKET, 4);
    le(m->p + m->gnu + 4, 1, 4); /* the null symbol is not in it */
    le(m->p + m->gnu + 8, 1, 4);
    le(m->p + m->gnu + 12, 6, 4);
    memset(m->p + m->gnu + 16, 0xff, 8); /* the filter lets all through */
    for (i = 1; i < nsym; i++) {
        uint32_t h = gnu_hash(name[order[i]]);
        uint8_t *bucket = m->p + m->gnu + 24 + 4u * (h % NBUCKET);
        int last = i + 1u == nsym || gnu_hash(name[order[i + 1u]]) % NBUCKET != h % NBUCKET;
        if (bucket[0] == 0)
            le(bucket, i, 4);
        le(m->p + m->gnu + 24 + 4u * NBUCKET + 4u * (i - 1u), (h & ~1u) | (last ? 1u : 0u), 4);
    }
    le(m->p + m->sysv, NBUCKET, 4);
    le(m->p + m->sysv + 4, nsym, 4);
    for (i = 1; i < nsym; i++) { /* each goes to the front of its chain */
        uint8_t *bucket = m->p + m->sysv + 8 + 4u * (sysv_hash(name[order[i]]) % NBUCKET);
        memcpy(m->p + m->sysv + 8 + 4u * NBUCKET + 4u * i, bucket, 4);
        le(bucket, i, 4);
    }

    d = m->dynamic;
#define DYN(tag, v) (le(m->p + d, (tag), 8), le(m->p + d + 8, (v), 8), d += 16u)
    DYN(14, vname[0]); /* DT_SONAME */
    if (r->tables & SYSV)
        DYN(4, r->base + m->sysv);
    if (r->tables & GNU)
        DYN(0x6ffffef5, r->base + m->gnu);
    DYN(5, r->base + strings);
    DYN(6, r->base + m->symbols);
    DYN(10, nstrings);
    DYN(11, 24);
    if (!r->no_versions) {
        DYN(0x6ffffffc, r->base + m->verdef);
        DYN(0x6ffffffd, 3);
        DYN(0x6ffffff0, r->base + m->versym);
    }
#undef DYN

    memcpy(m->p, "\177ELF\2\1\1", 7);
    le(m->p + 16, 3, 2);
    le(m->p + 18, 183, 2);
    le(m->p + 20, 1, 4);
    le(m->p + 32, 64, 8);
    le(m->p + 52, 64, 2);
    le(m->p + 54, 56, 2);
    le(m->p + 56, 3, 2);
    for (i = 0; i < 3; i++) { /* PT_LOAD: all of it; PT_DYNAMIC; PT_NOTE, which is nowhere */
        uint8_t *h = m->p + 64u + 56u * i;
        at = i == 1 ? m->dynamic : 0;
        le(h, i == 0 ? 1 : i == 1 ? 2 : 4, 4);
        le(h + 4, i == 0 ? 5 : 4, 4);
        le(h + 8, at, 8);
        le(h + 16, r->base + at, 8);
        le(h + 24, r->base + at, 8);
        le(h + 32, i == 0 ? m->n : i == 1 ? 16u * 12u : 0u, 8);
        le(h + 40, i == 0 ? m->n : i == 1 ? 16u * 12u : 0u, 8);
        le(h + 48, i == 0 ? 4096 : 8, 8);
    }
}

/* In a block of exactly that length, so that a sanitizer sees each byte that is read behind it. */
static size_t find_in(const uint8_t *p, size_t n, const char *name, const char *version)
{
    uint8_t *own = malloc(n > 0 ? n : 1u);
    size_t at = 0, len;
    if (own == NULL)
        return 0;
    if (n > 0)
        memcpy(own, p, n);
    len = vdso_length(own, n);
    if (len <= n) /* as clock.c, but there the rest is known to be there */
        at = vdso_find(own, n, name, version);
    free(own);
    return at;
}

static size_t found(const recipe *r)
{
    made m;
    make(&m, r);
    T_EQ_INT(vdso_length(m.p, m.n), (long long)m.n);
    return find_in(m.p, m.n, NAME, VERSION);
}

static size_t place(const recipe *r)
{
    made m;
    make(&m, r);
    return m.begin;
}

static void test_find(void)
{
    static const unsigned tables[3] = {GNU, SYSV, GNU | SYSV};
    static const uint64_t bases[3] = {0, 0x10000, UINT64_C(0xffffffffff700000)};
    unsigned i, k;
    T_CASE("vdso: the hashes, by their published examples");
    T_EQ_INT(gnu_hash("printf"), 0x156b2bb8);
    T_EQ_INT(gnu_hash("syscall"), 0xbac212a0);
    T_EQ_INT(sysv_hash("printf"), 0x077905a6);
    T_EQ_INT(sysv_hash("syscall"), 0x0b09985c);
    T_CASE("vdso: a function by either hash table, wherever the image was linked for");
    for (i = 0; i < 3; i++)
        for (k = 0; k < 3; k++) {
            recipe r = {0};
            made m;
            r.tables = tables[i];
            r.base = bases[k];
            make(&m, &r);
            T_ASSERT(m.begin != 0);
            T_EQ_INT(found(&r), (long long)m.begin);
            T_EQ_INT(find_in(m.p, m.n, "__kernel_getrandom", VERSION), (long long)(m.begin - 32u * 2u));
            T_EQ_INT(find_in(m.p, m.n, "clock_gettime", VERSION), (long long)(m.begin - 32u)); /* weak */
            T_EQ_INT(find_in(m.p, m.n, "__kernel_clock_gettim", VERSION), 0);
            T_EQ_INT(find_in(m.p, m.n, "__kernel_clock_gettime6", VERSION), 0);
            T_EQ_INT(find_in(m.p, m.n, "", VERSION), 0);
            T_EQ_INT(find_in(m.p, m.n, NAME, "LINUX_2.6"), 0);
            T_EQ_INT(find_in(m.p, m.n, NAME, "LINUX_9.9"), 0); /* there is this version, but not of it */
            T_EQ_INT(find_in(m.p, m.n, NAME, "linux-vdso.so.1"), 0);
        }
    T_CASE("vdso: no hash table, no version, no such symbol");
    for (i = 0; i < 3; i++) {
        recipe r = {0};
        made m;
        T_EQ_INT(found(&r), 0);
        r.tables = tables[i];
        r.no_versions = 1;
        T_EQ_INT(found(&r), 0);
        r.no_versions = 0;
        r.version = "LINUX_2.6.40";
        T_EQ_INT(found(&r), 0);
        r.version = NULL;
        r.name = "__kernel_clock_gettimf";
        T_EQ_INT(found(&r), 0);
        r.name = NULL;
        r.undefined = 1;
        T_EQ_INT(found(&r), 0);
        r.undefined = 0;
        r.info = 0x11; /* data */
        T_EQ_INT(found(&r), 0);
        r.info = 0x02; /* local */
        T_EQ_INT(found(&r), 0);
        r.info = 0;
        r.begin = 1; /* in the header */
        T_EQ_INT(found(&r), 0);
        r.begin = 4000; /* behind the end, and with its end there */
        T_EQ_INT(found(&r), 0);
        make(&m, &r);
        r.begin = m.n - 31u;
        T_EQ_INT(found(&r), 0);
        r.begin = m.n - 32u;
        T_EQ_INT(found(&r), (long long)r.begin);
        r.begin = 0;
        T_EQ_INT(found(&r), (long long)place(&r));

        T_CASE("vdso: one name with two versions");
        r.twice = 1;
        make(&m, &r);
        T_ASSERT(m.begin != 0 && m.other != 0 && m.begin != m.other);
        T_EQ_INT(find_in(m.p, m.n, NAME, VERSION), (long long)m.begin);
        T_EQ_INT(find_in(m.p, m.n, NAME, "LINUX_9.9"), (long long)m.other);
    }
}

static void test_headers(void)
{
    recipe r = {0};
    made m, x;
    r.tables = GNU | SYSV;
    make(&m, &r);
    T_CASE("vdso: an image that is none, or not one of ours");
#define BAD(at, v, size)                                                             \
    do {                                                                             \
        x = m;                                                                       \
        le(x.p + (at), (v), (size));                                                 \
        T_EQ_INT(vdso_length(x.p, x.n), 0);                                          \
        T_EQ_INT(find_in(x.p, x.n, NAME, VERSION), 0);                               \
    } while (0)
    BAD(0, 0, 1);
    BAD(4, 1, 1);  /* 32 bits */
    BAD(5, 2, 1);  /* big-endian */
    BAD(16, 2, 2); /* a program */
    BAD(54, 32, 2);
    BAD(32, 0, 8);
    BAD(32, 4096, 8);
    BAD(32, UINT64_MAX - 8u, 8);
    BAD(56, 0, 2);
    BAD(56, 0xffff, 2);
    BAD(64 + 4, 4, 4);        /* nothing in it may be run */
    BAD(64 + 8, 64, 8);       /* does not begin with the file */
    BAD(64 + 32, 0, 8);
    BAD(64 + 32, 1u << 30, 8);
    BAD(64 + 32, UINT64_MAX, 8);
    BAD(64 + 56, 1, 4);       /* two to load */
#undef BAD
    T_CASE("vdso: the segment is longer than what is there");
    T_EQ_INT(find_in(m.p, m.n - 1u, NAME, VERSION), 0);
    T_EQ_INT(vdso_length(m.p, 64u + 3u * 56u), (long long)m.n); /* the headers are enough for that */
    T_EQ_INT(vdso_length(m.p, 64u + 3u * 56u - 24u), 0);
    T_EQ_INT(vdso_length(NULL, 0), 0);
    T_CASE("vdso: damaged tables: the other one is used, or none");
    x = m;
    le(x.p + x.gnu, 0, 4); /* no buckets */
    T_EQ_INT(find_in(x.p, x.n, NAME, VERSION), (long long)m.begin);
    le(x.p + x.gnu, 0xffffffffu, 4);
    T_EQ_INT(find_in(x.p, x.n, NAME, VERSION), (long long)m.begin);
    le(x.p + x.sysv, 0, 4);
    T_EQ_INT(find_in(x.p, x.n, NAME, VERSION), 0);
    x = m;
    le(x.p + x.sysv, 0xffffffffu, 4);
    T_EQ_INT(find_in(x.p, x.n, NAME, VERSION), (long long)m.begin);
}

/* A chain and a list of versions that lead back into themselves come to an end. */
static void test_circles(void)
{
    recipe r = {0};
    made m;
    unsigned i;
    T_CASE("vdso: tables that go round in circles");
    r.tables = SYSV;
    r.name = "something_else";
    make(&m, &r);
    le(m.p + m.sysv + 4, 0xffffffffu, 4); /* as many as you like */
    for (i = 0; i < NSYM - 1u; i++)
        le(m.p + m.sysv + 8 + 4u * NBUCKET + 4u * i, 1u + i % 3u, 4);
    for (i = 0; i < NBUCKET; i++)
        le(m.p + m.sysv + 8 + 4u * i, 1, 4);
    T_EQ_INT(find_in(m.p, m.n, NAME, VERSION), 0);
    r.name = NULL;
    r.version = "LINUX_2.6.40";
    make(&m, &r);
    for (i = 0; i < NSYM - 1u; i++)
        le(m.p + m.versym + 2u * i, 77, 2);
    le(m.p + m.verdef + 28 * 2 + 16, 0x80000000u, 4);
    T_EQ_INT(find_in(m.p, m.n, NAME, VERSION), 0);
}

static uint64_t g_rnd = 1;
static uint32_t rnd(void)
{
    g_rnd ^= g_rnd << 13;
    g_rnd ^= g_rnd >> 7;
    g_rnd ^= g_rnd << 17;
    return (uint32_t)(g_rnd >> 16);
}

/* What the damaged image in p gives is a place in it, or nothing. */
static unsigned wrong(const uint8_t *p, size_t n)
{
    size_t at = vdso_length(p, n) <= n ? vdso_find(p, n, NAME, VERSION) : 0;
    return at >= n && at != 0;
}

static void test_damaged(void)
{
    static const unsigned tables[3] = {GNU, SYSV, GNU | SYSV};
    static const uint64_t odd[] = {0, 1, 0x7f, 0xff, 0x7fff, 0xffff, 0x7fffffff, 0x80000000u, 0xffffffffu, 0xfffffff0u,
                                   UINT64_C(0x7fffffffffffffff), UINT64_C(0xffffffffffffffff), UINT64_C(0xfffffffffffffff0)};
    unsigned t, bad = 0, v;
    for (t = 0; t < 3; t++) {
        recipe r = {0};
        made m;
        uint8_t *own;
        size_t i, k;
        r.tables = tables[t];
        make(&m, &r);
        T_CASE("vdso: cut short anywhere, also with headers that say so");
        for (i = 0; i <= m.n; i++) {
            uint8_t *cut = malloc(i > 0 ? i : 1u);
            T_ASSERT(cut != NULL);
            if (cut == NULL)
                return;
            memcpy(cut, m.p, i);
            bad += wrong(cut, i);
            if (i < m.n)
                bad += vdso_length(cut, i) <= i && vdso_find(cut, i, NAME, VERSION) != 0;
            if (i >= 64u + 56u) {
                le(cut + 64 + 32, i, 8);
                bad += wrong(cut, i);
            }
            free(cut);
        }
        own = malloc(m.n);
        T_ASSERT(own != NULL);
        if (own == NULL)
            return;
        T_CASE("vdso: any byte is another one");
        memcpy(own, m.p, m.n);
        for (i = 0; i < m.n; i++) {
            for (v = 1; v < 256; v++) {
                own[i] = (uint8_t)(m.p[i] ^ v);
                bad += wrong(own, m.n);
            }
            own[i] = m.p[i];
        }
        T_EQ_INT(vdso_find(own, m.n, NAME, VERSION), (long long)m.begin);
        T_CASE("vdso: any number is a strange one");
        for (i = 0; i < m.n; i += 2)
            for (k = 2; k <= 8 && k <= m.n - i; k *= 2) {
                for (v = 0; v < sizeof odd / sizeof odd[0]; v++) {
                    le(own + i, odd[v], (unsigned)k);
                    bad += wrong(own, m.n);
                }
                memcpy(own + i, m.p + i, k);
            }
        T_CASE("vdso: many bytes are others");
        for (i = 0; i < 100000; i++) {
            size_t at[6];
            for (k = 0; k < 6; k++) {
                /* mostly in the headers and tables */
                at[k] = rnd() % 4u ? rnd() % (64u + 3u * 56u) : rnd() % m.n;
                if (rnd() % 2u)
                    at[k] = m.symbols + rnd() % (m.n - m.symbols);
                own[at[k]] = rnd() % 2u ? (uint8_t)rnd() : (uint8_t)(rnd() % 32u);
            }
            bad += wrong(own, m.n);
            for (k = 0; k < 6; k++)
                own[at[k]] = m.p[at[k]];
        }
        free(own);
    }
    T_EQ_INT(bad, 0);
}

/* ---- the clocks ------------------------------------------------------------------------ */

#ifndef _WIN32

static int64_t libc_ns(clockid_t c)
{
    struct timespec ts = {0, 0};
    T_EQ_INT(clock_gettime(c, &ts), 0);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

/* What the C library says before and after has it in between, and the other way round. */
static void agrees(void)
{
    unsigned i, bad = 0, stepped = 0;
    int64_t a, b, c, d;
    for (i = 0; i < 20000; i++) {
        a = libc_ns(CLOCK_MONOTONIC);
        b = clock_mono_ns();
        c = libc_ns(CLOCK_MONOTONIC);
        d = clock_mono_ns();
        bad += a > b || b > c || c > d;
        a = libc_ns(CLOCK_REALTIME);
        b = clock_unix_ns();
        c = libc_ns(CLOCK_REALTIME);
        d = clock_unix_ns();
        stepped += a > b || b > c || c > d;
    }
    T_EQ_INT(bad, 0);
    T_ASSERT(stepped <= 1); /* somebody may set the clock at that moment */
}

static unsigned g_calls;

static int gives_error(clockid_t c, struct timespec *ts)
{
    (void)c;
    g_calls++;
    ts->tv_sec = 5;
    ts->tv_nsec = 5;
    return -38;
}

static int gives_seven(clockid_t c, struct timespec *ts)
{
    g_calls++;
    ts->tv_sec = c == CLOCK_REALTIME ? 1700000007 : 7;
    ts->tv_nsec = 123456789;
    return 0;
}

static void test_functions(void)
{
    T_CASE("clock: the function that was found is the one that is called");
    g_calls = 0;
    clock_use(gives_seven);
    T_EQ_INT(clock_mono_ns(), 7123456789LL);
    T_EQ_INT(clock_unix_ns(), 1700000007123456789LL);
    T_EQ_INT(clock_unix_s(), 1700000007);
    T_EQ_INT(loop_now_ms(), 7123);
    T_EQ_INT(loop_now_us(), 7123456);
    T_EQ_INT(loop_unix_us(), 1700000007123456LL);
    T_EQ_INT(g_calls, 6);
    T_CASE("clock: when it gives an error, the C library's is asked");
    clock_use(gives_error);
    g_calls = 0;
    agrees();
    T_EQ_INT(g_calls, 4 * 20000);
    clock_use(NULL);
}

typedef struct {
    a32 go;
    mutex_t m;
    int64_t last;
    unsigned back;
} race;

static void read_together(void *arg)
{
    race *r = arg;
    unsigned i;
    while (a32_load(&r->go) == 0)
        ;
    for (i = 0; i < 2000; i++) {
        int64_t t;
        if (i > 0)
            mutex_lock(&r->m);
        t = clock_mono_ns();
        if (i == 0)
            mutex_lock(&r->m); /* the first of each thread come at once */
        else
            r->back += t < r->last;
        r->last = t > r->last ? t : r->last;
        mutex_unlock(&r->m);
    }
}

static void test_threads(void)
{
    unsigned round, i;
    T_CASE("clock: threads that come first at the same time; no thread sees it go back");
    for (round = 0; round < 50; round++) {
        thread_t t[4];
        race r;
        int64_t before, after;
        memset(&r, 0, sizeof r);
        mutex_init(&r.m);
        clock_use(NULL);
        for (i = 0; i < 4; i++)
            T_EQ_INT(thread_start(&t[i], read_together, &r), 0);
        before = libc_ns(CLOCK_MONOTONIC);
        a32_store(&r.go, 1);
        for (i = 0; i < 4; i++)
            thread_join(t[i]);
        after = libc_ns(CLOCK_MONOTONIC);
        T_EQ_INT(r.back, 0);
        T_ASSERT(r.last >= before && r.last <= after);
        mutex_destroy(&r.m);
    }
}

#endif

static void test_clock(void)
{
    int64_t a, b;
    T_CASE("clock: where it comes from");
#ifdef _WIN32
    T_EQ_STR(clock_backend(), "windows");
#elif defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__)) && defined(__LP64__)
    /* The kernel has it for us: then it has to be found. */
    T_EQ_STR(clock_backend(), getauxval(AT_SYSINFO_EHDR) != 0 ? "vdso" : "libc");
#elif !defined(__linux__)
    T_EQ_STR(clock_backend(), "libc");
#endif
#ifndef _WIN32
    T_CASE("clock: the same as the C library's");
    agrees();
#endif
    T_CASE("clock: Unix time is that of time(), and loop.h has the same clocks");
    a = (int64_t)time(NULL);
    b = clock_unix_s();
    T_ASSERT(b - a >= 0 && b - a <= 1); /* time() may be a tick behind */
    b = clock_unix_ns() / 1000;
    a = loop_unix_us();
    T_ASSERT(a >= b && a - b < 1000000);
    b = clock_mono_ns() / 1000;
    a = loop_now_us();
    T_ASSERT(a >= b && a - b < 1000000);
    b = clock_mono_ns() / 1000000; /* on every system: what one has stamped is compared with the other */
    a = loop_now_ms();
    T_ASSERT(a >= b && a - b < 1000);
}

void suite_clock(void)
{
    test_find();
    test_headers();
    test_circles();
    test_damaged();
    test_clock();
#ifndef _WIN32
    test_functions();
    test_threads();
#endif
    test_clock();
}
