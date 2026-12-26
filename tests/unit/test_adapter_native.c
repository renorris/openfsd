/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The pure half of the native client adapters (adapters/native/): patterns,
 * targets in made-up Windows modules, the launcher's command line, its
 * messages to the DLL, status.json and the cleaning of displayed text. The
 * Windows half is tested by adapters/native/tests/ on Windows. */
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "../../adapters/native/layout.h"
#include "../../adapters/native/scan.h"
#include "../../adapters/native/wire.h"
#include "core/json.h"
#include "text/adapters.h"

/* A text of locale/ with its values. */
static char filled[600];
#define FILLED(...) ((void)text_snprintf(filled, sizeof filled, __VA_ARGS__), filled)

/* ---- patterns ------------------------------------------------------------ */

static void test_patterns(void)
{
    static const char *const bad[] = {"", " ", "5", "555", "55 8", "5G", "55,8B", "??", "?? ? ??", "0x55", "55 ???", NULL};
    static const uint8_t b[] = {0x55, 0x8b, 0xec, 0x55, 0x8b, 0xec, 0x55, 0x8b};
    static const uint8_t a[] = {0xaa, 0xaa, 0xaa, 0xaa, 0xaa};
    oan_pat p;
    size_t i;
    char big[3 * (OAN_PAT_MAX + 1u) + 1u];
    T_CASE("adapter_native patterns");
    for (i = 0; bad[i] != NULL; i++)
        T_EQ_INT(oan_pat_parse(bad[i], &p), -1);
    T_EQ_INT(oan_pat_parse(NULL, &p), -1);
    T_EQ_INT(oan_pat_parse("  55 8b EC ?? ? 4? ?5 ", &p), 0);
    T_EQ_INT(p.n, 7);
    T_EQ_INT(p.v[1], 0x8b);
    T_EQ_INT(p.m[3], 0);
    T_EQ_INT(p.m[4], 0);
    T_ASSERT(p.v[5] == 0x40 && p.m[5] == 0xf0 && p.v[6] == 0x05 && p.m[6] == 0x0f);
    for (i = 0; i <= OAN_PAT_MAX; i++)
        memcpy(big + 3u * i, "11 ", 3);
    big[sizeof big - 1u] = '\0';
    T_EQ_INT(oan_pat_parse(big, &p), -1);
    big[3u * OAN_PAT_MAX] = '\0';
    T_EQ_INT(oan_pat_parse(big, &p), 0);

    T_EQ_INT(oan_pat_parse("55 8B EC", &p), 0);
    T_EQ_INT(oan_pat_find(&p, b, sizeof b, 0), 0);
    T_EQ_INT(oan_pat_find(&p, b, sizeof b, 1), 3);
    T_ASSERT(oan_pat_find(&p, b, sizeof b, 4) == (size_t)-1); /* cut off at the end */
    T_EQ_INT(oan_pat_find(&p, b, 6, 3), 3);                   /* ends with the bytes */
    T_ASSERT(oan_pat_find(&p, b, 5, 1) == (size_t)-1);
    T_ASSERT(oan_pat_find(&p, b, 2, 0) == (size_t)-1);
    T_ASSERT(oan_pat_find(&p, b, 0, 0) == (size_t)-1);
    T_ASSERT(oan_pat_find(&p, b, sizeof b, 100) == (size_t)-1);
    T_EQ_INT(oan_pat_parse("AA AA AA", &p), 0); /* overlapping matches are three */
    T_EQ_INT(oan_pat_find(&p, a, sizeof a, 0), 0);
    T_EQ_INT(oan_pat_find(&p, a, sizeof a, 1), 1);
    T_EQ_INT(oan_pat_find(&p, a, sizeof a, 2), 2);
    T_ASSERT(oan_pat_find(&p, a, sizeof a, 3) == (size_t)-1);
    T_EQ_INT(oan_pat_parse("?? ?B E?", &p), 0); /* no whole byte */
    T_EQ_INT(oan_pat_find(&p, b, sizeof b, 0), 0);
    T_EQ_INT(oan_pat_find(&p, b, sizeof b, 1), 3);
    T_EQ_INT(oan_pat_parse("?? ?? 55", &p), 0); /* the whole byte is not the first */
    T_EQ_INT(oan_pat_find(&p, b, sizeof b, 0), 1);
    T_EQ_INT(oan_pat_find(&p, b, sizeof b, 2), 4);
}

/* ---- a made-up module ---------------------------------------------------- */

enum { TEXT = 0x1000, DATA = 0x2000, HIDDEN = 0x3000, SIZE = 0x4000 };

typedef struct {
    uint8_t *p; /* SIZE bytes on the heap: the address sanitizer sees a read past them */
    int ptr;
    uint64_t base;
    oan_image im;
    uint64_t anchor;
} mod;

static void w16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void w32(uint8_t *p, uint32_t v)
{
    w16(p, v & 0xffffu);
    w16(p + 2, v >> 16);
}

static void wptr(mod *m, uint32_t rva, uint64_t v)
{
    w32(m->p + rva, (uint32_t)v);
    if (m->ptr == 8)
        w32(m->p + rva + 4, (uint32_t)(v >> 32));
}

static void section(uint8_t *h, const char *name, uint32_t rva, uint32_t size, uint32_t flags)
{
    memcpy(h, name, strlen(name));
    w32(h + 8, size);
    w32(h + 12, rva);
    w32(h + 16, size);
    w32(h + 36, flags);
}

static void mod_new(mod *m, int ptr)
{
    uint32_t opt = 0x80 + 24, dirs = ptr == 8 ? 112 : 96, optsize = dirs + 16 * 8;
    memset(m, 0, sizeof *m);
    m->ptr = ptr;
    m->base = ptr == 8 ? 0x7ff612340000u : 0x00a50000u;
    m->p = calloc(1, SIZE);
    if (m->p == NULL)
        abort();
    memcpy(m->p, "MZ", 2);
    w32(m->p + 0x3c, 0x80);
    memcpy(m->p + 0x80, "PE\0\0", 4);
    w16(m->p + 0x86, 3);
    w16(m->p + 0x80 + 20, optsize);
    w16(m->p + opt, ptr == 8 ? 0x20b : 0x10b);
    w32(m->p + opt + 56, SIZE);
    w32(m->p + opt + dirs - 4, 16);
    w32(m->p + opt + dirs + 8, DATA + 0x400); /* imports */
    w32(m->p + opt + dirs + 12, 40);
    w32(m->p + opt + dirs + 24, DATA + 0x800); /* unwind table */
    w32(m->p + opt + dirs + 28, 2 * 12);
    section(m->p + opt + optsize, ".text", TEXT, 0x1000, 0x60000020u);
    section(m->p + opt + optsize + 40, ".rdata", DATA, 0x1000, 0x40000040u);
    section(m->p + opt + optsize + 80, ".reloc", HIDDEN, 0x1000, 0x42000040u); /* discardable: may not be there */
    memset(m->p + TEXT, 0xcc, 0x1000);
    T_EQ_INT(oan_image_init(&m->im, m->p, SIZE, m->base), 0);
}

static const oan_image *get_module(void *ud, const char *name)
{
    mod *m = ud;
    return name == NULL ? &m->im : NULL;
}

static int get_symbol(void *ud, const char *module, const char *name, uint64_t *va)
{
    mod *m = ud;
    (void)module;
    *va = m->base + TEXT + 0x10;
    return strcmp(name, "?known@@YAXXZ") == 0 ? 0 : -1;
}

static int get_anchor(void *ud, const char *name, uint64_t *va)
{
    mod *m = ud;
    *va = m->anchor;
    return strcmp(name, "first") == 0 && m->anchor != 0 ? 0 : -1;
}

static char why[300];

static uint64_t resolve(mod *m, const oan_step *steps, const char *expect, int hook)
{
    oan_env env;
    oan_target t;
    uint64_t va = 0;
    memset(&t, 0, sizeof t);
    t.name = "spot";
    t.steps = steps;
    t.expect = expect;
    t.hook = hook;
    env.ud = m;
    env.module = get_module;
    env.symbol = get_symbol;
    env.anchor = get_anchor;
    why[0] = '\0';
    if (oan_resolve(&env, &t, &va, why, sizeof why) != 0) {
        T_ASSERT(strncmp(why, "spot: ", 6) == 0);
        return 0;
    }
    return va - m->base;
}

#define STEPS(name, ...) static const oan_step name[] = {__VA_ARGS__, {OAN_S_END, NULL, 0}}

/* An operand at rva that refers to the address of dst. */
static void refer(mod *m, uint32_t rva, uint32_t dst, uint32_t after)
{
    w32(m->p + rva, m->ptr == 8 ? dst - rva - 4u - after : (uint32_t)m->base + dst);
}

static void test_images(void)
{
    mod m;
    oan_image im;
    size_t n;
    int ptr;
    T_CASE("adapter_native images");
    for (ptr = 4; ptr <= 8; ptr += 4) {
        mod_new(&m, ptr);
        T_EQ_INT(m.im.nsec, 3);
        T_ASSERT(oan_image_at(&m.im, m.base + TEXT, 0x1000) == m.p + TEXT);
        T_ASSERT(oan_image_at(&m.im, m.base + TEXT, 0x1001) == NULL);
        T_ASSERT(oan_image_at(&m.im, m.base + TEXT + 0xfff, 1) != NULL);
        T_ASSERT(oan_image_at(&m.im, m.base + TEXT + 0xfff, 2) == NULL); /* no reads across sections */
        T_ASSERT(oan_image_at(&m.im, m.base + HIDDEN, 1) == NULL);
        T_ASSERT(oan_image_at(&m.im, m.base - 1, 1) == NULL);
        T_ASSERT(oan_image_at(&m.im, m.base, 1) == NULL); /* the headers are no section */
        T_ASSERT(oan_image_at(&m.im, (uint64_t)-1, 1) == NULL);
        T_ASSERT(oan_image_exec(&m.im, m.base + TEXT) && !oan_image_exec(&m.im, m.base + DATA));
        /* every shorter piece: refused, or nothing outside it is used */
        for (n = 0; n < 0x400; n++) {
            uint8_t *cut = malloc(n ? n : 1u);
            if (cut == NULL)
                abort();
            memcpy(cut, m.p, n);
            if (oan_image_init(&im, cut, n, m.base) == 0) {
                T_ASSERT(im.size <= n);
                T_ASSERT(oan_image_at(&im, m.base + TEXT, 1) == NULL);
            }
            free(cut);
        }
        w32(m.p + 0x3c, 0xfffffff0u);
        T_EQ_INT(oan_image_init(&im, m.p, SIZE, m.base), -1);
        w32(m.p + 0x3c, 0x80);
        w16(m.p + 0x86, 0xffff);
        T_EQ_INT(oan_image_init(&im, m.p, SIZE, m.base), -1);
        free(m.p);
    }
    T_EQ_INT(oan_image_init(&im, NULL, 0, 0), -1);
}

STEPS(by_code, {OAN_S_CODE, "55 8B EC ?? 11", 0});
STEPS(by_data, {OAN_S_DATA, "DE AD BE EF", 0});
STEPS(by_symbol, {OAN_S_SYMBOL, "?known@@YAXXZ", 0});
STEPS(by_unknown, {OAN_S_SYMBOL, "?unknown@@YAXXZ", 0});
STEPS(by_anchor, {OAN_S_ANCHOR, "first", 0}, {OAN_S_ADD, NULL, -0x10});
STEPS(by_far, {OAN_S_ANCHOR, "first", 0}, {OAN_S_ADD, NULL, 0x7fffffff});
STEPS(by_string, {OAN_S_STRING, "Hello", 0}, {OAN_S_XREF, NULL, 0}, {OAN_S_BACK, "55 8B EC", 0x40});
STEPS(by_wide, {OAN_S_WSTRING, "Wide", 0}, {OAN_S_XREF, NULL, 1}, {OAN_S_ADD, NULL, -2});
STEPS(by_table, {OAN_S_STRING, "Hello", 0}, {OAN_S_DREF, NULL, 0}, {OAN_S_ADD, NULL, 8});
STEPS(by_call, {OAN_S_CODE, "E8 ?? ?? ?? ?? 77", 0}, {OAN_S_ADD, NULL, 1}, {OAN_S_REL32, NULL, 0});
STEPS(by_ptr, {OAN_S_DATA, "DE AD BE EF", 0}, {OAN_S_ADD, NULL, 8}, {OAN_S_PTR, NULL, 0});
STEPS(by_import, {OAN_S_IMPORT, "WS2_32.dll!connect", 0});
STEPS(by_ordinal, {OAN_S_IMPORT, "ws2_32.DLL!#23", 0});
STEPS(by_no_import, {OAN_S_IMPORT, "ws2_32.dll!conn", 0});
STEPS(by_bad_import, {OAN_S_IMPORT, "ws2_32.dll", 0});
STEPS(by_vtable, {OAN_S_VTABLE, ".?AVRadio@@", 0});
STEPS(by_vtable2, {OAN_S_VTABLE, ".?AVRadio@@", 8});
STEPS(by_func, {OAN_S_STRING, "Hello", 0}, {OAN_S_XREF, NULL, 0}, {OAN_S_FUNC, NULL, 0});
STEPS(by_fwd, {OAN_S_CODE, "55 8B EC ?? 11", 0}, {OAN_S_FWD, "C3", 0x20});
STEPS(by_fwd_short, {OAN_S_CODE, "55 8B EC ?? 11", 0}, {OAN_S_FWD, "C3", 0x0f});
STEPS(bad_map_first, {OAN_S_ADD, NULL, 1});
STEPS(bad_start_later, {OAN_S_CODE, "55", 0}, {OAN_S_CODE, "55", 0});
STEPS(bad_op, {OAN_S_CODE, "55 8B EC ?? 11", 0}, {99, NULL, 0});
STEPS(bad_text, {OAN_S_CODE, NULL, 0});
STEPS(bad_pattern, {OAN_S_CODE, "zz", 0});
STEPS(by_much, {OAN_S_CODE, "CC", 0});

static void test_resolve(int ptr)
{
    mod m;
    uint32_t w = (uint32_t)ptr;
    static const uint8_t fn[] = {0x55, 0x8b, 0xec, 0x90, 0x11};
    T_CASE(ptr == 8 ? "adapter_native targets x64" : "adapter_native targets x86");
    mod_new(&m, ptr);

    /* code patterns: once, none, twice, cut off at the end of the section, only in code */
    T_EQ_INT(resolve(&m, by_code, "55 8B EC", OAN_HOOK_INLINE), 0);
    T_EQ_STR(why, FILLED(T(adapters_fit_step_not_found), "spot", 1u));
    memcpy(m.p + DATA + 0x20, fn, sizeof fn);
    T_EQ_INT(resolve(&m, by_code, "55 8B EC", OAN_HOOK_INLINE), 0);
    memcpy(m.p + TEXT + 0x1000 - 4, fn, 4); /* 0x11 would be the next section's first byte */
    m.p[DATA] = 0x11;
    T_EQ_INT(resolve(&m, by_code, "55 8B EC", OAN_HOOK_INLINE), 0);
    m.p[DATA] = 0;
    memset(m.p + TEXT + 0x1000 - 4, 0xcc, 4);
    memcpy(m.p + TEXT + 0x100, fn, sizeof fn);
    m.p[TEXT + 0x110] = 0xc3;
    T_EQ_INT(resolve(&m, by_code, "55 8B EC", OAN_HOOK_INLINE), TEXT + 0x100);
    T_EQ_INT(resolve(&m, by_fwd, "C3", OAN_HOOK_NONE), TEXT + 0x110);
    T_EQ_INT(resolve(&m, by_fwd_short, "C3", OAN_HOOK_NONE), 0);
    T_EQ_INT(resolve(&m, by_code, "55 8B EC 91", OAN_HOOK_INLINE), 0);
    T_EQ_STR(why, FILLED(T(adapters_fit_other_bytes), "spot"));
    T_EQ_INT(resolve(&m, by_code, NULL, OAN_HOOK_INLINE), 0);
    T_EQ_STR(why, FILLED(T(adapters_fit_no_expected), "spot"));
    memcpy(m.p + TEXT + 0x300, fn, sizeof fn);
    T_EQ_INT(resolve(&m, by_code, "55 8B EC", OAN_HOOK_INLINE), 0);
    T_EQ_STR(why, FILLED(T(adapters_fit_found_times), "spot", 2u));
    memset(m.p + TEXT + 0x300, 0xcc, sizeof fn);

    /* data, symbols, anchors */
    memcpy(m.p + DATA + 0x40, "\xde\xad\xbe\xef", 4);
    memcpy(m.p + HIDDEN + 0x40, "\xde\xad\xbe\xef", 4); /* not looked at */
    T_EQ_INT(resolve(&m, by_data, "DE AD", OAN_HOOK_NONE), DATA + 0x40);
    T_EQ_INT(resolve(&m, by_data, "DE AD", OAN_HOOK_INLINE), 0);
    T_EQ_STR(why, FILLED(T(adapters_fit_not_in_code), "spot"));
    wptr(&m, DATA + 0x48, m.base + TEXT + 0x100);
    T_EQ_INT(resolve(&m, by_ptr, "55 8B", OAN_HOOK_INLINE), TEXT + 0x100);
    T_EQ_INT(resolve(&m, by_symbol, NULL, OAN_HOOK_INLINE), TEXT + 0x10);
    T_EQ_INT(resolve(&m, by_unknown, NULL, OAN_HOOK_INLINE), 0);
    T_EQ_INT(resolve(&m, by_anchor, "55", OAN_HOOK_INLINE), 0); /* no such target yet */
    m.anchor = m.base + TEXT + 0x110;
    T_EQ_INT(resolve(&m, by_anchor, "55", OAN_HOOK_INLINE), TEXT + 0x100);
    T_EQ_INT(resolve(&m, by_far, "55", OAN_HOOK_INLINE), 0); /* outside the module */
    T_EQ_INT(resolve(&m, by_far, "55", OAN_HOOK_NONE), 0);

    /* a text, what refers to it, the function that does */
    memcpy(m.p + DATA + 0x60, "Hello", 6);
    memcpy(m.p + DATA + 0x70, "Hello there", 12); /* another text: the NUL counts */
    T_EQ_INT(resolve(&m, by_string, "55", OAN_HOOK_INLINE), 0);
    T_EQ_STR(why, FILLED(T(adapters_fit_step_not_found), "spot", 2u));
    refer(&m, TEXT + 0x108, DATA + 0x60, 0);
    T_EQ_INT(resolve(&m, by_string, "55", OAN_HOOK_INLINE), TEXT + 0x100);
    refer(&m, TEXT + 0x120, DATA + 0x60, 0); /* a second use in the same function is the same function */
    T_EQ_INT(resolve(&m, by_string, "55", OAN_HOOK_INLINE), TEXT + 0x100);
    memcpy(m.p + TEXT + 0x200, fn, 3);
    refer(&m, TEXT + 0x208, DATA + 0x60, 0);
    T_EQ_INT(resolve(&m, by_string, "55", OAN_HOOK_INLINE), 0); /* in another one it is not */
    T_EQ_STR(why, FILLED(T(adapters_fit_found_times), "spot", 2u));
    memset(m.p + TEXT + 0x200, 0xcc, 16);
    memcpy(m.p + DATA + 0x90, "W\0i\0d\0e\0\0", 10);
    refer(&m, TEXT + 0x142, DATA + 0x90, 1); /* an instruction with a byte after the operand */
    T_EQ_INT(resolve(&m, by_wide, "CC", OAN_HOOK_NONE), TEXT + 0x140);
    wptr(&m, DATA + 0xa0, m.base + DATA + 0x60);
    T_EQ_INT(resolve(&m, by_table, "00", OAN_HOOK_NONE), DATA + 0xa8);
    wptr(&m, DATA + 0xb0 + 1, m.base + DATA + 0x60); /* not aligned: no pointer */
    T_EQ_INT(resolve(&m, by_table, "00", OAN_HOOK_NONE), DATA + 0xa8);

    /* where a call goes */
    m.p[TEXT + 0x400] = 0xe8;
    w32(m.p + TEXT + 0x401, 0x100u - 0x405u);
    m.p[TEXT + 0x405] = 0x77;
    T_EQ_INT(resolve(&m, by_call, "55 8B EC", OAN_HOOK_INLINE), TEXT + 0x100);
    w32(m.p + TEXT + 0x401, 0x70000000u); /* outside the module */
    T_EQ_INT(resolve(&m, by_call, "55 8B EC", OAN_HOOK_INLINE), 0);

    /* imports: one by ordinal, one by name; a name that only begins alike is not it */
    w32(m.p + DATA + 0x400, DATA + 0x480);
    w32(m.p + DATA + 0x400 + 12, DATA + 0x460);
    w32(m.p + DATA + 0x400 + 16, DATA + 0x4c0);
    memcpy(m.p + DATA + 0x460, "ws2_32.dll", 11);
    wptr(&m, DATA + 0x480, (ptr == 8 ? (uint64_t)1 << 63 : (uint64_t)1 << 31) | 23u);
    wptr(&m, DATA + 0x480 + w, DATA + 0x4a0);
    memcpy(m.p + DATA + 0x4a2, "connect", 8);
    T_EQ_INT(resolve(&m, by_import, NULL, OAN_HOOK_POINTER), DATA + 0x4c0 + w);
    T_EQ_INT(resolve(&m, by_ordinal, NULL, OAN_HOOK_POINTER), DATA + 0x4c0);
    T_EQ_INT(resolve(&m, by_no_import, NULL, OAN_HOOK_POINTER), 0);
    T_EQ_INT(resolve(&m, by_bad_import, NULL, OAN_HOOK_POINTER), 0);
    T_EQ_STR(why, FILLED(T(adapters_fit_step_import), "spot", 1u));
    w32(m.p + DATA + 0x400, 0xfffffff0u); /* a table that points nowhere */
    T_EQ_INT(resolve(&m, by_import, NULL, OAN_HOOK_POINTER), 0);

    /* a class: type descriptor, two locators (the second for a base at 8), their tables */
    {
        uint32_t td = DATA + 0x500, col = DATA + 0x540, k;
        memcpy(m.p + td + 2u * w, ".?AVRadio@@", 12);
        for (k = 0; k < 2u; k++, col += 0x20) {
            w32(m.p + col, ptr == 8);
            w32(m.p + col + 4, k * 8u);
            w32(m.p + col + 12, ptr == 8 ? td : (uint32_t)m.base + td);
            w32(m.p + col + 20, ptr == 8 ? col : 0);
            wptr(&m, DATA + 0x600 + k * 0x40, m.base + col);
        }
        T_EQ_INT(resolve(&m, by_vtable, "00", OAN_HOOK_NONE), DATA + 0x600 + w);
        T_EQ_INT(resolve(&m, by_vtable2, "00", OAN_HOOK_NONE), DATA + 0x640 + w);
        w32(m.p + DATA + 0x540 + 12, 0);
        T_EQ_INT(resolve(&m, by_vtable, "00", OAN_HOOK_NONE), 0);
    }

    /* the unwind table: a function and a part split off from it */
    w32(m.p + DATA + 0x800, TEXT + 0x100);
    w32(m.p + DATA + 0x804, TEXT + 0x118);
    w32(m.p + DATA + 0x808, DATA + 0x900);
    w32(m.p + DATA + 0x80c, TEXT + 0x118);
    w32(m.p + DATA + 0x810, TEXT + 0x140);
    w32(m.p + DATA + 0x814, DATA + 0x910);
    m.p[DATA + 0x910] = 4 << 3 | 1; /* chained */
    memcpy(m.p + DATA + 0x914, m.p + DATA + 0x800, 12);
    T_EQ_INT(resolve(&m, by_func, "55", OAN_HOOK_INLINE), ptr == 8 ? TEXT + 0x100 : 0);
    memcpy(m.p + DATA + 0x914, m.p + DATA + 0x80c, 12); /* a chain that never ends */
    T_EQ_INT(resolve(&m, by_func, "55", OAN_HOOK_INLINE), ptr == 8 ? TEXT + 0x100 : 0);

    /* steps that make no sense */
    T_EQ_INT(resolve(&m, bad_map_first, "55", 0), 0);
    T_EQ_INT(resolve(&m, bad_start_later, "55", 0), 0);
    T_EQ_INT(resolve(&m, bad_op, "55", 0), 0);
    T_EQ_INT(resolve(&m, bad_text, "55", 0), 0);
    T_EQ_INT(resolve(&m, bad_pattern, "55", 0), 0);
    T_EQ_INT(resolve(&m, by_code, "nonsense", 0), 0);
    T_EQ_INT(resolve(&m, by_much, "CC", 0), 0);
    T_EQ_STR(why, FILLED(T(adapters_fit_step_too_many), "spot", 1u));
    free(m.p);
}

/* ---- the launcher's side ------------------------------------------------- */

static const oan_build builds[] = {{"1.0", "aa", 1, NULL, 0}, {"1.1", "bb", 2, NULL, 0}, {"2.0", "cc", 4, NULL, 0}};
static const char *const refused[] = {"-host", "/server"};
static oan_product product(size_t nbuilds)
{
    oan_product p;
    memset(&p, 0, sizeof p);
    p.name = "Example";
    p.builds = builds;
    p.nbuilds = nbuilds;
    p.refused = refused;
    p.nrefused = 2;
    return p;
}

static int parse(const char *const *args, oan_opts *o)
{
    static char text[32][64]; /* the options point into it: good until the next call */
    char *argv[32];
    oan_product p = product(1);
    int n = 0;
    for (; args[n] != NULL; n++) {
        (void)snprintf(text[n], sizeof text[n], "%s", args[n]);
        argv[n] = text[n];
    }
    why[0] = '\0';
    if (oan_opts_parse(n, argv, &p, o, why, sizeof why) != 0)
        return -1;
    T_ASSERT(o->rest <= n);
    return 0;
}

#define ARGS(...) ((const char *const[]){"x.exe", __VA_ARGS__, NULL})

static void test_options(void)
{
    static const char *const own[TEXT_LANGS] = {"You find it at example.com."};
    const char *newer = T(adapters_launch_unsupported_newer);
    oan_opts o;
    char text[600], works[300], two[60];
    oan_product p;
    T_CASE("adapter_native options");
    T_EQ_INT(parse(ARGS("--headless", "--no-dialogs", "--join", "openfsd://h:1#k", "--state", "C:\\s", "--p2p", "group", "--p2p-group",
                        "AB", "--cid", "1000001", "--name", "A B", "--network", "Net", "--client", "D:\\c", "--password-stdin",
                        "--hold", "0", "--voice", "C:\\u\\voice.conf", "--language", "pt-BR", "--", "-x", "--join"), &o), 0);
    T_ASSERT(o.headless && o.no_dialogs && o.password_stdin && !o.no_prepare);
    T_EQ_STR(o.voice, "C:\\u\\voice.conf");
    T_EQ_STR(o.language, "pt-BR");
    T_EQ_INT(o.p2p, OA_P2P_GROUP);
    T_EQ_INT(o.cid, 1000001);
    T_EQ_INT(o.hold_s, 0);
    T_EQ_INT(o.rest, 27);
    T_EQ_INT(parse(ARGS("--headless", "--no-prepare"), &o), 0);
    T_ASSERT(o.headless && o.no_prepare);
    T_EQ_INT(parse(ARGS("--headless"), &o), 0);
    T_ASSERT(o.p2p == OA_P2P_UNSET && o.hold_s == 60 && o.join == NULL && o.voice == NULL && o.language == NULL && o.rest == 2);
    T_EQ_INT(parse(ARGS("--cid", "0"), &o), -1);
    T_EQ_INT(parse(ARGS("--cid", "12x"), &o), -1);
    T_EQ_INT(parse(ARGS("--cid", "99999999999"), &o), -1);
    T_EQ_INT(parse(ARGS("--hold", "-1"), &o), -1);
    T_EQ_INT(parse(ARGS("--p2p", "maybe"), &o), -1);
    T_EQ_INT(parse(ARGS("--join"), &o), -1);
    T_EQ_STR(why, FILLED(T(adapters_launch_option_no_value), "--join"));
    T_EQ_INT(parse(ARGS("--password", "x"), &o), -1); /* there is no such option, on purpose */
    T_EQ_INT(parse(ARGS("--", "-HOST"), &o), -1);
    T_EQ_INT(parse(ARGS("--", "--host=a"), &o), -1);
    T_EQ_INT(parse(ARGS("--", "-server:b"), &o), -1);
    T_EQ_INT(parse(ARGS("--", "-hostile", "host"), &o), 0);

    p = product(1);
    oan_unsupported_text(&p, text, sizeof text);
    (void)text_snprintf(works, sizeof works, TN(adapters_launch_unsupported, 1), "Example", "1.0");
    T_EQ_STR(text, FILLED("%s %s", works, newer));
    p.unsupported = own;
    oan_unsupported_text(&p, text, sizeof text);
    T_EQ_STR(text, FILLED("%s %s %s", works, own[TEXT_ENGLISH], newer));
    p = product(3);
    oan_unsupported_text(&p, text, sizeof text);
    (void)text_snprintf(two, sizeof two, T(adapters_launch_versions_more), "1.0", "1.1");
    (void)text_snprintf(works, sizeof works, TN(adapters_launch_unsupported, 3), "Example",
                        FILLED(T(adapters_launch_versions_last), two, "2.0"));
    T_EQ_STR(text, FILLED("%s %s", works, newer));
}

static void quoted(const char *arg, const char *want)
{
    buf b;
    buf_init(&b, 1024);
    oan_quote_arg(&b, arg);
    T_EQ_MEM(b.p, b.len, want);
    buf_free(&b);
}

static void test_quoting(void)
{
    buf b;
    T_CASE("adapter_native quoting");
    quoted("plain", "plain");
    quoted("", "\"\"");
    quoted("a b", "\"a b\"");
    quoted("C:\\a b\\", "\"C:\\a b\\\\\"");
    quoted("C:\\a\\", "C:\\a\\");
    quoted("say \"hi\"", "\"say \\\"hi\\\"\"");
    quoted("\\\"", "\"\\\\\\\"\"");
    quoted("a\\\\b c", "\"a\\\\b c\"");
    buf_init(&b, 1024);
    oan_quote_arg(&b, "a");
    oan_quote_arg(&b, "b c");
    T_EQ_MEM(b.p, b.len, "a \"b c\"");
    buf_free(&b);
}

static void test_settings(void)
{
    static oan_wire_settings s, r;
    buf b;
    size_t n;
    T_CASE("adapter_native settings");
    memset(&s, 0, sizeof s);
    (void)snprintf(s.join, sizeof s.join, "openfsd://h:1#k");
    (void)snprintf(s.client_dir, sizeof s.client_dir, "C:\\Program Files\\Ex\"ample");
    (void)snprintf(s.state_dir, sizeof s.state_dir, "C:\\st\xc3\xa4te");
    (void)snprintf(s.version, sizeof s.version, "1.0");
    (void)snprintf(s.name, sizeof s.name, "A \\ B");
    (void)snprintf(s.network, sizeof s.network, "Net");
    (void)snprintf(s.voice, sizeof s.voice, "C:\\Users\\J\xc3\xbcrgen\\voice.conf");
    (void)snprintf(s.language, sizeof s.language, "zh-Hant-TW");
    s.language_chosen = 1;
    memset(s.password, '"', OAN_PASSWORD_MAX); /* the longest, all of it escaped */
    s.p2p = OA_P2P_UNSET;
    s.hold_s = 60;
    s.cid = 2147483647u;
    s.build = 0x80000000u;
    buf_init(&b, OAN_FRAME_MAX);
    oan_settings_put(&b, &s);
    T_ASSERT(!b.err && b.len < OAN_FRAME_MAX / 2u); /* what inject.c reserves */
    T_EQ_INT(oan_settings_get(buf_slice(&b), &r), 0);
    T_ASSERT(memcmp(&s, &r, sizeof s) == 0);
    for (n = 0; n < b.len; n++)
        T_ASSERT(oan_settings_get(slice_make(b.p, n), &r) == -1);
    T_ASSERT(r.join[0] == '\0' && r.password[0] == '\0');
    buf_free(&b);
}

static void test_status(void)
{
    oa_status in;
    oan_status s;
    buf b;
    json_tok t[64];
    int n, v = 0;
    char text[32];
    T_CASE("adapter_native status");
    memset(&in, 0, sizeof in);
    in.state = 3;
    in.peers = 7;
    in.messages_in = 12;
    memset(in.callsign, 'A', sizeof in.callsign); /* not terminated */
    oan_status_from(&s, &in, NULL);
    T_ASSERT(s.voice == OA_VOICE_STOPPED && s.voice_error[0] == '\0');
    T_ASSERT(s.attached && s.client_connected && !s.online && s.reconnecting);
    T_EQ_INT(strlen(s.callsign), 15);
    memcpy(s.callsign, "EIN123", 7);
    buf_init(&b, 4096);
    oan_status_json(&b, &s, 1, "It \"stopped\".\n", NULL);
    n = json_parse(buf_slice(&b), t, 64);
    T_ASSERT(n > 0);
    T_ASSERT(json_bool(&t[json_get(t, 0, "stopped")], &v) == 0 && v);
    T_ASSERT(json_bool(&t[json_get(t, 0, "online")], &v) == 0 && !v);
    T_ASSERT(json_bool(&t[json_get(t, 0, "reconnecting")], &v) == 0 && v);
    T_ASSERT(json_bool(&t[json_get(t, 0, "client_connected")], &v) == 0 && v);
    T_ASSERT(json_string(&t[json_get(t, 0, "callsign")], text, sizeof text) == 0);
    T_EQ_STR(text, "EIN123");
    T_ASSERT(json_string(&t[json_get(t, 0, "error")], text, sizeof text) == 0);
    T_EQ_STR(text, "It \"stopped\".\n");
    T_ASSERT(json_get(t, 0, "lines_in") > 0 && json_get(t, 0, "positions_out") > 0 && json_get(t, 0, "resumes") > 0);
    T_ASSERT(json_get(t, 0, "preparing") < 0 && json_get(t, 0, "message") < 0);
    buf_free(&b);
    buf_init(&b, 4096);
    oan_status_json(&b, &s, 0, "", "Its own \"window\" opens now.");
    T_ASSERT(json_parse(buf_slice(&b), t, 64) > 0);
    T_ASSERT(json_bool(&t[json_get(t, 0, "preparing")], &v) == 0 && v);
    T_ASSERT(json_string(&t[json_get(t, 0, "message")], text, sizeof text) == 0);
    T_EQ_STR(text, "Its own \"window\" opens now.");
    T_ASSERT(json_bool(&t[json_get(t, 0, "stopped")], &v) == 0 && !v);
    T_ASSERT(json_string(&t[json_get(t, 0, "voice")], text, sizeof text) == 0);
    T_EQ_STR(text, "off");
    T_ASSERT(json_string(&t[json_get(t, 0, "voice_error")], text, sizeof text) == 0);
    T_EQ_STR(text, "");
    buf_free(&b);
    {
        static const char *const words[] = {"off", "offline", "none", "elsewhere", "listen", "ready", "muted", "cut", "off"};
        static oa_voice_status vs;
        memset(&vs, 0, sizeof vs);
        (void)snprintf(vs.text, sizeof vs.text, "The \"mic\" is gone.");
        for (n = 0; n < 9; n++) {
            vs.state = n;
            vs.problems = n == OA_VOICE_READY ? OA_VOICE_NO_MIC : 0; /* the sentence is for these alone */
            oan_status_from(&s, &in, &vs);
            buf_init(&b, 4096);
            oan_status_json(&b, &s, 0, "", NULL);
            T_ASSERT(json_parse(buf_slice(&b), t, 64) > 0);
            T_ASSERT(json_string(&t[json_get(t, 0, "voice")], text, sizeof text) == 0);
            T_EQ_STR(text, words[n]);
            T_ASSERT(json_string(&t[json_get(t, 0, "voice_error")], text, sizeof text) == 0);
            T_EQ_STR(text, n == OA_VOICE_READY ? "The \"mic\" is gone." : "");
            buf_free(&b);
        }
    }
}

static void cleaned(const char *in, size_t max, const char *want)
{
    char out[64];
    oan_clean_text(in, out, sizeof out, max);
    T_EQ_STR(out, want);
}

static void test_clean_text(void)
{
    char out[8];
    T_CASE("adapter_native clean text");
    cleaned("Dublin Net", 48, "Dublin Net");
    cleaned("  a \t\r\n  b  ", 48, "a b");
    cleaned("a\x1b[31mb\x07", 48, "a[31mb");
    cleaned(NULL, 48, "");
    cleaned("", 48, "");
    cleaned("abcdef", 3, "abc");
    cleaned("ab cd", 3, "ab"); /* no space at the cut */
    cleaned("\xc3\xa9\xe2\x9c\x88\xf0\x9f\x9b\xab", 48, "\xc3\xa9\xe2\x9c\x88\xf0\x9f\x9b\xab");
    cleaned("a\xe2\x80\xae" "b\xe2\x80\x8b" "c\xef\xbb\xbf", 48, "abc"); /* direction override, zero width, BOM */
    cleaned("a\xc0\xaf\xed\xa0\x80\xf5\x80\x80\x80\xff" "b", 48, "ab"); /* overlong, surrogate, too high */
    cleaned("a\xe2\x9c", 48, "a");                                     /* cut off */
    cleaned("a\xc2\xa0" "b\xe2\x80\xa8" "c", 48, "a b c");
    oan_clean_text("\xe2\x9c\x88\xe2\x9c\x88\xe2\x9c\x88", out, sizeof out, 48); /* whole characters only */
    T_EQ_STR(out, "\xe2\x9c\x88\xe2\x9c\x88");
    oan_clean_text("abc", out, 1, 48);
    T_EQ_STR(out, "");

    oan_network_name("My Net", "openfsd://h:1#k", out, sizeof out);
    T_EQ_STR(out, "My Net");
    oan_network_name(NULL, "openfsd://a.ie:6810#k", out, sizeof out);
    T_EQ_STR(out, "a.ie");
    oan_network_name("\x01", "openfsd://[::1]:1#k", out, sizeof out);
    T_EQ_STR(out, "[::1]");
    oan_network_name("", "a.ie", out, sizeof out);
    T_EQ_STR(out, "a.ie");
    oan_network_name(NULL, NULL, out, sizeof out);
    T_EQ_STR(out, "");
}

/* ---- dialogs and titles -------------------------------------------------- */

static void test_layout(void)
{
    /* two frames of two rows each, then buttons; the client area is 100 x 124 */
    static const oan_box start[] = {
        {5, 5, 90, 40, 0, 1},  {10, 15, 50, 10, 0, 0}, {10, 29, 50, 10, 0, 0}, {5, 50, 90, 40, 0, 1},
        {10, 60, 50, 10, 0, 0}, {10, 74, 50, 10, 0, 0}, {60, 100, 30, 14, 0, 0},
    };
    enum { N = sizeof start / sizeof start[0] };
    oan_box b[N], big[OAN_BOXES + 1u];
    size_t i;
    T_CASE("adapter_native layout");
    memcpy(b, start, sizeof b);
    T_EQ_INT(oan_close_gaps(b, N, 124), 0); /* nothing hidden, nothing moves */
    T_ASSERT(memcmp(b, start, sizeof b) == 0);

    b[1].hidden = 1; /* the first row: the second one moves up, its frame gets lower */
    T_EQ_INT(oan_close_gaps(b, N, 124), 14);
    T_EQ_INT(b[2].y, 15);
    T_ASSERT(b[0].y == 5 && b[0].h == 26);
    T_ASSERT(b[3].y == 36 && b[3].h == 40);
    T_EQ_INT(b[6].y, 86);

    memcpy(b, start, sizeof b); /* a whole frame */
    b[0].hidden = b[1].hidden = b[2].hidden = 1;
    T_EQ_INT(oan_close_gaps(b, N, 124), 45);
    T_EQ_INT(b[3].y, 5);
    T_EQ_INT(b[6].y, 55);

    memcpy(b, start, sizeof b); /* the last thing: the distance to the edge stays */
    b[6].hidden = 1;
    T_EQ_INT(oan_close_gaps(b, N, 124), 24);
    T_EQ_INT(b[3].y, 50);

    memcpy(b, start, sizeof b); /* something beside it keeps the row open */
    b[1].hidden = 1;
    b[5].x = 70;
    b[5].y = 15;
    T_EQ_INT(oan_close_gaps(b, N, 124), 0);

    memcpy(b, start, sizeof b); /* everything */
    for (i = 0; i < N; i++)
        b[i].hidden = 1;
    T_EQ_INT(oan_close_gaps(b, N, 124), 114);
    memset(big, 0, sizeof big);
    T_EQ_INT(oan_close_gaps(big, OAN_BOXES + 1u, 10), 0);
    T_EQ_INT(oan_close_gaps(big, OAN_BOXES, 10), 0);
    T_EQ_INT(oan_close_gaps(NULL, 0, 10), 0);

    memcpy(b, start, sizeof b);
    oan_make_room(b, N, 29, 12);
    T_ASSERT(b[0].h == 52 && b[1].y == 15 && b[2].y == 41 && b[3].y == 62 && b[3].h == 40 && b[6].y == 112);
}

static void titled(const char *title, const char *add, size_t cap, const char *want)
{
    uint16_t t[64], a[64], o[64];
    char got[64];
    size_t i, n;
    for (i = 0; i == 0 || title[i - 1u] != '\0'; i++)
        t[i] = (unsigned char)title[i];
    for (i = 0; i == 0 || add[i - 1u] != '\0'; i++)
        a[i] = (unsigned char)add[i];
    n = oan_title_text(t, a, o, cap);
    for (i = 0; i <= n; i++)
        got[i] = (char)o[i];
    T_ASSERT(n < cap && o[n] == 0);
    T_EQ_STR(got, want);
}

static void test_titles(void)
{
    static const uint16_t plane[] = {'a', 0xd83d, 0xdeeb, 0}, add[] = {'N', 0};
    uint16_t o[8];
    T_CASE("adapter_native titles");
    titled("Radar", "Net", 64, "Radar - Net");
    titled("Radar - Net", "Net", 64, "Radar - Net");
    titled("Radar - Net - Net", "Net", 64, "Radar - Net");
    titled("Radar-Net", "Net", 64, "Radar-Net - Net");
    titled("Net", "Net", 64, "Net - Net");
    titled("", "Net", 64, " - Net");
    titled("Radar", "", 64, "Radar");
    titled("A long title", "Net", 12, "A lon - Net");
    titled("Radar", "Net", 6, "Radar");
    titled("Radar", "Net", 1, "");
    T_EQ_INT(oan_title_text(plane, add, o, 7), 5); /* half a character does not stay */
    T_ASSERT(o[0] == 'a' && o[1] == ' ' && o[4] == 'N' && o[5] == 0);
    T_EQ_INT(oan_title_text(plane, add, o, 8), 7);
    T_EQ_INT(oan_title_text(plane, add, o, 0), 0);
}

/* ---- gates and passes ---------------------------------------------------- */

static void a_function(void) {}
static void its_refusal(void) {}

static void test_kinds(void)
{
    static oan_fn real;
    oan_target t[5];
    char names[200], small[24];
    T_CASE("adapter_native kinds");
    memset(t, 0, sizeof t);
    t[0].name = "none";
    t[1].name = "pass";
    t[1].hook = OAN_HOOK_INLINE;
    t[1].kind = OAN_PASS;
    t[2].name = "gate";
    t[2].hook = OAN_HOOK_POINTER;
    t[2].kind = OAN_GATE;
    t[2].refuse = its_refusal;
    t[2].real = &real;
    t[3] = t[1];
    t[4] = t[2];
    t[1].detour = t[2].detour = t[3].detour = t[4].detour = a_function;
    T_EQ_INT(oan_check_kinds(t, 5, names, sizeof names), 0);
    T_EQ_INT(oan_check_kinds(NULL, 0, names, sizeof names), 0);
    t[1].kind = 0; /* forgotten: every one is named */
    t[2].kind = 0;
    T_EQ_INT(oan_check_kinds(t, 5, names, sizeof names), -1);
    T_EQ_STR(names, FILLED(T(adapters_fit_neither), "pass, gate"));
    T_EQ_INT(oan_check_kinds(t, 5, small, sizeof small), -1); /* cut, not overrun */
    T_EQ_INT(strlen(small), sizeof small - 1u);
    t[1].kind = OAN_PASS;
    t[2].kind = OAN_GATE;
    t[2].refuse = NULL; /* a gate that cannot refuse */
    T_EQ_INT(oan_check_kinds(t, 5, names, sizeof names), -1);
    t[2].refuse = t[2].detour; /* or refuses with the detour */
    T_EQ_INT(oan_check_kinds(t, 5, names, sizeof names), -1);
    t[2].refuse = its_refusal;
    t[1].refuse = its_refusal; /* a pass never refuses: one of the two is a mistake */
    T_EQ_INT(oan_check_kinds(t, 5, names, sizeof names), -1);
    t[1].refuse = NULL;
    t[0].kind = OAN_GATE; /* no hook, so nothing would be closed */
    T_EQ_INT(oan_check_kinds(t, 5, names, sizeof names), -1);
    t[0].kind = 0;
    t[3].kind = 3;
    T_EQ_INT(oan_check_kinds(t, 5, names, sizeof names), -1);
}

static void test_seen(void)
{
    /* a jump over the first five bytes; the sixth never changed */
    static const unsigned char was[] = {0x55, 0x89, 0xe5, 0x83, 0xec, 0x10}, ours[] = {0xe9, 0x89, 0x01, 0x02, 0x03, 0x10};
    unsigned char now[6];
    T_CASE("adapter_native hooks seen");
    memcpy(now, ours, 6);
    T_EQ_INT(oan_seen(was, ours, now, 6), OAN_SEEN_OURS);
    T_EQ_INT(oan_seen(was, ours, was, 6), OAN_SEEN_ORIGINAL);
    memcpy(now, was, 6);
    now[5] = 0x20; /* a byte the hook had not touched */
    T_EQ_INT(oan_seen(was, ours, now, 6), OAN_SEEN_ORIGINAL);
    memcpy(now, ours, 6);
    now[2] = 0x77; /* another jump over ours */
    T_EQ_INT(oan_seen(was, ours, now, 6), OAN_SEEN_OTHER);
    memcpy(now, was, 6);
    now[0] = 0xe9;
    T_EQ_INT(oan_seen(was, ours, now, 6), OAN_SEEN_OTHER);
    T_EQ_INT(oan_seen(was, ours, now, 0), OAN_SEEN_OURS); /* nothing to compare */
}

void suite_adapter_native(void)
{
    test_patterns();
    test_images();
    test_resolve(4);
    test_resolve(8);
    test_options();
    test_quoting();
    test_settings();
    test_status();
    test_clean_text();
    test_layout();
    test_titles();
    test_kinds();
    test_seen();
}
