/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Target resolution: patterns, PE images, steps (scan.h). Pure. */
#include "scan.h"

#include <stdio.h>
#include <string.h>

#define NONE ((size_t)-1)

/* ---- patterns ------------------------------------------------------------ */

static int nibble(char c, unsigned *v, unsigned *m)
{
    *m = 0xfu;
    if (c >= '0' && c <= '9')
        *v = (unsigned)(c - '0');
    else if (c >= 'a' && c <= 'f')
        *v = (unsigned)(c - 'a') + 10u;
    else if (c >= 'A' && c <= 'F')
        *v = (unsigned)(c - 'A') + 10u;
    else if (c == '?')
        *v = *m = 0;
    else
        return -1;
    return 0;
}

int oan_pat_parse(const char *s, oan_pat *out)
{
    unsigned hv, hm, lv, lm;
    int fixed = 0;
    out->n = 0;
    if (s == NULL)
        return -1;
    for (;;) {
        while (*s == ' ')
            s++;
        if (*s == '\0')
            break;
        if (out->n >= OAN_PAT_MAX || nibble(s[0], &hv, &hm) != 0)
            return -1;
        if (s[0] == '?' && (s[1] == ' ' || s[1] == '\0')) {
            lv = lm = 0;
            s += 1;
        } else {
            if (nibble(s[1], &lv, &lm) != 0)
                return -1;
            s += 2;
            if (*s != ' ' && *s != '\0')
                return -1;
        }
        out->v[out->n] = (uint8_t)(hv << 4 | lv);
        out->m[out->n] = (uint8_t)(hm << 4 | lm);
        fixed |= out->m[out->n];
        out->n++;
    }
    return out->n > 0 && fixed ? 0 : -1;
}

int oan_pat_at(const oan_pat *p, const uint8_t *b, size_t n)
{
    size_t i;
    if (n < p->n)
        return 0;
    for (i = 0; i < p->n; i++)
        if ((b[i] & p->m[i]) != p->v[i])
            return 0;
    return 1;
}

size_t oan_pat_find(const oan_pat *p, const uint8_t *b, size_t n, size_t from)
{
    size_t k = 0, i, last;
    if (p->n == 0 || n < p->n || from > n - p->n)
        return NONE;
    last = n - p->n;
    while (k < p->n && p->m[k] != 0xffu)
        k++;
    if (k == p->n) { /* no whole byte to look for */
        for (i = from; i <= last; i++)
            if (oan_pat_at(p, b + i, n - i))
                return i;
        return NONE;
    }
    for (i = from; i <= last; i++) {
        const uint8_t *hit = memchr(b + i + k, p->v[k], last - i + 1u);
        if (hit == NULL)
            return NONE;
        i = (size_t)(hit - b) - k;
        if (oan_pat_at(p, b + i, n - i))
            return i;
    }
    return NONE;
}

/* ---- images -------------------------------------------------------------- */

static uint32_t le16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }
static uint64_t le64(const uint8_t *p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }
static uint64_t leptr(const oan_image *im, const uint8_t *p) { return im->ptr == 8 ? le64(p) : le32(p); }

#define SCN_DISCARDABLE 0x02000000u
#define SCN_EXECUTE 0x20000000u
#define SCN_READ 0x40000000u

int oan_image_init(oan_image *im, const void *mem, size_t size, uint64_t base)
{
    const uint8_t *p = mem;
    size_t pe, opt, optsize, dirs, sect, i, nsec;
    uint32_t ndirs, imgsize;
    memset(im, 0, sizeof *im);
    if (p == NULL || size < 0x40u || p[0] != 'M' || p[1] != 'Z')
        return -1;
    pe = le32(p + 0x3c);
    if (pe > size || size - pe < 24u || memcmp(p + pe, "PE\0\0", 4) != 0)
        return -1;
    nsec = le16(p + pe + 6);
    optsize = le16(p + pe + 20);
    opt = pe + 24u;
    if (size - opt < optsize || optsize < 96u)
        return -1;
    if (le16(p + opt) == 0x10bu) {
        im->ptr = 4;
        dirs = 96;
    } else if (le16(p + opt) == 0x20bu) {
        im->ptr = 8;
        dirs = 112;
    } else {
        return -1;
    }
    if (optsize < dirs)
        return -1;
    imgsize = le32(p + opt + 56);
    im->base = base;
    im->p = p;
    im->size = imgsize < size ? imgsize : size;
    ndirs = le32(p + opt + dirs - 4u);
    if (ndirs > (optsize - dirs) / 8u)
        ndirs = (uint32_t)((optsize - dirs) / 8u);
    if (ndirs > 1u) {
        im->import_rva = le32(p + opt + dirs + 8u);
        im->import_size = le32(p + opt + dirs + 12u);
    }
    if (ndirs > 3u) {
        im->pdata_rva = le32(p + opt + dirs + 24u);
        im->pdata_size = le32(p + opt + dirs + 28u);
    }
    sect = opt + optsize;
    if (nsec == 0 || nsec > OAN_SECTIONS || (size - sect) / 40u < nsec)
        return -1;
    for (i = 0; i < nsec; i++) {
        const uint8_t *h = p + sect + i * 40u;
        uint32_t vs = le32(h + 8), rva = le32(h + 12), raw = le32(h + 16), fl = le32(h + 36);
        oan_section *s = &im->sec[im->nsec];
        if (vs == 0)
            vs = raw;
        if (rva >= im->size)
            continue;
        s->rva = rva;
        s->size = vs < im->size - rva ? vs : (uint32_t)(im->size - rva);
        s->exec = (fl & SCN_EXECUTE) != 0;
        s->readable = (fl & SCN_READ) != 0 && (fl & SCN_DISCARDABLE) == 0;
        im->nsec++;
    }
    return 0;
}

static const oan_section *section_of(const oan_image *im, uint64_t va, size_t n)
{
    size_t i;
    uint64_t rva;
    if (va < im->base)
        return NULL;
    rva = va - im->base;
    for (i = 0; i < im->nsec; i++) {
        const oan_section *s = &im->sec[i];
        if (rva >= s->rva && rva - s->rva <= s->size && n <= s->size - (size_t)(rva - s->rva))
            return s->readable ? s : NULL;
    }
    return NULL;
}

const uint8_t *oan_image_at(const oan_image *im, uint64_t va, size_t n)
{
    return section_of(im, va, n) != NULL ? im->p + (size_t)(va - im->base) : NULL;
}

int oan_image_exec(const oan_image *im, uint64_t va)
{
    const oan_section *s = section_of(im, va, 1);
    return s != NULL && s->exec;
}

/* ---- sets of addresses --------------------------------------------------- */

typedef struct {
    uint64_t va[OAN_SET_MAX];
    size_t n;
    int over;
} vaset;

static void set_add(vaset *s, uint64_t va)
{
    size_t i;
    for (i = 0; i < s->n; i++)
        if (s->va[i] == va)
            return;
    if (s->n == OAN_SET_MAX) {
        s->over = 1;
        return;
    }
    s->va[s->n++] = va;
}

enum { IN_CODE = 1, IN_DATA = 2 };

static int wanted(const oan_section *s, int where)
{
    return s->readable && (where & (s->exec ? IN_CODE : IN_DATA)) != 0;
}

static void find_pat(const oan_image *im, const oan_pat *pat, int where, vaset *out)
{
    size_t i, at;
    for (i = 0; i < im->nsec && !out->over; i++) {
        const oan_section *s = &im->sec[i];
        if (!wanted(s, where))
            continue;
        for (at = 0; !out->over && (at = oan_pat_find(pat, im->p + s->rva, s->size, at)) != NONE; at++)
            set_add(out, im->base + s->rva + at);
    }
}

static void find_bytes(const oan_image *im, const uint8_t *b, size_t n, vaset *out)
{
    size_t i, at;
    for (i = 0; i < im->nsec && !out->over; i++) {
        const oan_section *s = &im->sec[i];
        const uint8_t *p = im->p + s->rva;
        if (!s->readable)
            continue;
        for (at = 0; n <= s->size && at <= s->size - n && !out->over; at++) {
            const uint8_t *hit = memchr(p + at, b[0], s->size - n - at + 1u);
            if (hit == NULL)
                break;
            at = (size_t)(hit - p);
            if (memcmp(hit, b, n) == 0)
                set_add(out, im->base + s->rva + at);
        }
    }
}

static int in_set(const vaset *s, uint64_t va)
{
    size_t i;
    for (i = 0; i < s->n; i++)
        if (s->va[i] == va)
            return 1;
    return 0;
}

/* 32-bit operands in code that refer to one of `to`. */
static void code_refs(const oan_image *im, const vaset *to, int64_t after, vaset *out)
{
    size_t i, at;
    for (i = 0; i < im->nsec; i++) {
        const oan_section *s = &im->sec[i];
        const uint8_t *p = im->p + s->rva;
        uint64_t va = im->base + s->rva;
        if (!wanted(s, IN_CODE))
            continue;
        for (at = 0; s->size >= 4u && at <= s->size - 4u && !out->over; at++) {
            uint32_t v = le32(p + at);
            uint64_t dst = v;
            if (im->ptr == 8)
                dst = va + at + 4u + (uint64_t)after + (uint64_t)(int64_t)(int32_t)v;
            if (in_set(to, dst))
                set_add(out, va + at);
        }
    }
}

static void data_refs(const oan_image *im, const vaset *to, vaset *out)
{
    size_t i, at, w = (size_t)im->ptr;
    for (i = 0; i < im->nsec; i++) {
        const oan_section *s = &im->sec[i];
        if (!wanted(s, IN_DATA))
            continue;
        for (at = (0u - s->rva) & (w - 1u); s->size >= w && at <= s->size - w && !out->over; at += w)
            if (in_set(to, leptr(im, im->p + s->rva + at)))
                set_add(out, im->base + s->rva + at);
    }
}

/* ---- starts -------------------------------------------------------------- */

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* A NUL-terminated string in the image equal to s[0..n). */
static int image_str_eq(const oan_image *im, uint64_t va, const char *s, size_t n, int fold)
{
    const uint8_t *p = oan_image_at(im, va, n + 1u);
    size_t i;
    if (p == NULL || p[n] != 0)
        return 0;
    for (i = 0; i < n; i++)
        if (fold ? lower(p[i]) != lower((unsigned char)s[i]) : p[i] != (unsigned char)s[i])
            return 0;
    return 1;
}

/* "library.dll!name" or "library.dll!#ordinal" in the import directory. */
static int find_import(const oan_image *im, const char *spec, vaset *out)
{
    const char *bang = strchr(spec, '!');
    size_t dn, nn, w = (size_t)im->ptr;
    uint32_t ord = 0, d, k;
    int by_ord;
    const char *name;
    if (bang == NULL || bang == spec || bang[1] == '\0')
        return -1;
    dn = (size_t)(bang - spec);
    name = bang + 1;
    nn = strlen(name);
    by_ord = name[0] == '#';
    if (by_ord) {
        size_t i;
        if (nn < 2u || nn > 6u)
            return -1;
        for (i = 1; i < nn; i++) {
            if (name[i] < '0' || name[i] > '9')
                return -1;
            ord = ord * 10u + (uint32_t)(name[i] - '0');
        }
        if (ord > 0xffffu)
            return -1;
    }
    if (im->import_rva == 0)
        return 0;
    for (d = 0; d < 4096u; d++) {
        const uint8_t *e = oan_image_at(im, im->base + im->import_rva + (uint64_t)d * 20u, 20);
        uint32_t names, cells;
        if (e == NULL || le32(e + 12) == 0)
            break;
        names = le32(e);
        cells = le32(e + 16);
        if (names == 0 || !image_str_eq(im, im->base + le32(e + 12), spec, dn, 1))
            continue;
        for (k = 0; k < 65536u; k++) {
            const uint8_t *t = oan_image_at(im, im->base + names + (uint64_t)k * w, w);
            uint64_t v, top = im->ptr == 8 ? (uint64_t)1 << 63 : (uint64_t)1 << 31;
            if (t == NULL || (v = leptr(im, t)) == 0)
                break;
            if (by_ord ? (v & top) != 0 && (v & 0xffffu) == ord
                       : (v & top) == 0 && image_str_eq(im, im->base + v + 2u, name, nn, 0))
                set_add(out, im->base + cells + (uint64_t)k * w);
        }
    }
    return 0;
}

/* The virtual table of a class by its RTTI name (MSVC): type descriptor <-
 * complete object locator <- the pointer just before the table. */
static void find_vtable(const oan_image *im, const char *name, uint32_t offset, vaset *out)
{
    static vaset str, col, ref; /* resolution runs on one thread */
    size_t i, j, at, w = (size_t)im->ptr;
    memset(&str, 0, sizeof str);
    memset(&col, 0, sizeof col);
    memset(&ref, 0, sizeof ref);
    find_bytes(im, (const uint8_t *)name, strlen(name) + 1u, &str);
    for (i = 0; i < str.n; i++) {
        uint64_t td = str.va[i] - 2u * w;
        for (j = 0; j < im->nsec; j++) {
            const oan_section *s = &im->sec[j];
            const uint8_t *p = im->p + s->rva;
            size_t len = w == 8u ? 24u : 20u;
            uint32_t want = w == 8u ? (uint32_t)(td - im->base) : (uint32_t)td;
            if (!wanted(s, IN_DATA))
                continue;
            for (at = (0u - s->rva) & 3u; s->size >= len && at <= s->size - len; at += 4u) {
                if (le32(p + at + 12) != want || le32(p + at + 4) != offset || le32(p + at) != (w == 8u ? 1u : 0u))
                    continue;
                if (w == 8u && le32(p + at + 20) != s->rva + at)
                    continue;
                set_add(&col, im->base + s->rva + at);
            }
        }
    }
    data_refs(im, &col, &ref);
    for (i = 0; i < ref.n; i++)
        set_add(out, ref.va[i] + w);
    out->over |= str.over | col.over | ref.over;
}

/* ---- maps ---------------------------------------------------------------- */

/* The function an address is in, from the x64 unwind table. */
static int func_start(const oan_image *im, uint64_t va, uint64_t *out)
{
    const uint8_t *t;
    size_t lo = 0, hi = im->pdata_size / 12u;
    uint32_t rva;
    int hops;
    if (im->ptr != 8 || im->pdata_rva == 0 || va < im->base || va - im->base > 0xffffffffu)
        return -1;
    t = oan_image_at(im, im->base + im->pdata_rva, hi * 12u);
    if (t == NULL)
        return -1;
    rva = (uint32_t)(va - im->base);
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        if (rva < le32(t + mid * 12u))
            hi = mid;
        else if (rva >= le32(t + mid * 12u + 4u))
            lo = mid + 1u;
        else {
            t += mid * 12u;
            break;
        }
    }
    if (lo >= hi)
        return -1;
    /* parts of a function that was split are chained to its first part */
    for (hops = 0; hops < 32; hops++) {
        uint32_t uw = le32(t + 8);
        const uint8_t *u = (uw & 3u) == 0 ? oan_image_at(im, im->base + uw, 4) : NULL;
        if (u == NULL || (u[0] >> 3 & 4u) == 0) {
            *out = im->base + le32(t);
            return 0;
        }
        t = oan_image_at(im, im->base + uw + 4u + (((uint32_t)u[2] + 1u) & ~1u) * 2u, 12);
        if (t == NULL)
            return -1;
    }
    return -1;
}

static int near_pat(const oan_image *im, const oan_pat *pat, uint64_t va, int64_t reach, int back, uint64_t *out)
{
    const oan_section *s = section_of(im, va, 1);
    const uint8_t *p;
    size_t at, k;
    if (s == NULL || reach < 0)
        return -1;
    p = im->p + s->rva;
    at = (size_t)(va - im->base) - s->rva;
    for (k = 0; k <= (uint64_t)reach; k++) {
        size_t i;
        if (back ? k > at : k >= s->size - at)
            return -1;
        i = back ? at - k : at + k;
        if (oan_pat_at(pat, p + i, s->size - i)) {
            *out = im->base + s->rva + i;
            return 0;
        }
    }
    return -1;
}

/* ---- resolution ---------------------------------------------------------- */

static int fail(const oan_target *t, size_t step, const char *what, char *why, size_t cap)
{
    if (step == NONE)
        (void)snprintf(why, cap, "%s: %s", t->name, what);
    else
        (void)snprintf(why, cap, "%s: step %u: %s", t->name, (unsigned)step + 1u, what);
    return -1;
}

int oan_resolve(const oan_env *env, const oan_target *t, uint64_t *out, char *why, size_t cap)
{
    static vaset cur, next; /* 4 KB each: not on the client's stack; resolution runs on one thread */
    const oan_image *im = env->module(env->ud, t->module);
    const oan_step *s;
    oan_pat pat;
    size_t i, k;
    char msg[96];
    if (im == NULL)
        return fail(t, NONE, "its module is not loaded", why, cap);
    if (t->steps == NULL || t->steps[0].op == OAN_S_END)
        return fail(t, NONE, "no steps", why, cap);
    if (t->expect == NULL && (t->steps[1].op != OAN_S_END || (t->steps[0].op != OAN_S_SYMBOL && t->steps[0].op != OAN_S_IMPORT)))
        return fail(t, NONE, "gives no expected bytes", why, cap);
    memset(&cur, 0, sizeof cur);
    for (k = 0; t->steps[k].op != OAN_S_END; k++) {
        uint64_t va = 0;
        s = &t->steps[k];
        if ((k == 0) != (s->op <= OAN_S_VTABLE))
            return fail(t, k, "the first step starts, the others map", why, cap);
        if (s->s == NULL && (s->op <= OAN_S_VTABLE || s->op == OAN_S_BACK || s->op == OAN_S_FWD))
            return fail(t, k, "has no text", why, cap);
        if ((s->op == OAN_S_CODE || s->op == OAN_S_DATA || s->op == OAN_S_BACK || s->op == OAN_S_FWD) &&
            oan_pat_parse(s->s, &pat) != 0)
            return fail(t, k, "not a pattern", why, cap);
        memset(&next, 0, sizeof next);
        switch (s->op) {
        case OAN_S_SYMBOL:
            if (env->symbol(env->ud, t->module, s->s, &va) == 0)
                set_add(&next, va);
            break;
        case OAN_S_ANCHOR:
            if (env->anchor(env->ud, s->s, &va) == 0)
                set_add(&next, va);
            break;
        case OAN_S_IMPORT:
            if (find_import(im, s->s, &next) != 0)
                return fail(t, k, "not library!name", why, cap);
            break;
        case OAN_S_CODE: find_pat(im, &pat, IN_CODE, &next); break;
        case OAN_S_DATA: find_pat(im, &pat, IN_DATA, &next); break;
        case OAN_S_STRING: find_bytes(im, (const uint8_t *)s->s, strlen(s->s) + 1u, &next); break;
        case OAN_S_WSTRING: {
            uint8_t w[2 * OAN_PAT_MAX];
            size_t n = strlen(s->s) + 1u;
            if (n > OAN_PAT_MAX)
                return fail(t, k, "text too long", why, cap);
            for (i = 0; i < n; i++) {
                if ((unsigned char)s->s[i] > 0x7fu)
                    return fail(t, k, "UTF-16 text is ASCII only here", why, cap);
                w[2u * i] = (uint8_t)s->s[i];
                w[2u * i + 1u] = 0;
            }
            find_bytes(im, w, 2u * n, &next);
            break;
        }
        case OAN_S_VTABLE:
            if (s->n < 0 || s->n > 0x7fffffff)
                return fail(t, k, "bad offset", why, cap);
            find_vtable(im, s->s, (uint32_t)s->n, &next);
            break;
        case OAN_S_XREF: code_refs(im, &cur, s->n, &next); break;
        case OAN_S_DREF: data_refs(im, &cur, &next); break;
        default:
            for (i = 0; i < cur.n; i++) {
                const uint8_t *b;
                va = cur.va[i];
                switch (s->op) {
                case OAN_S_ADD: set_add(&next, va + (uint64_t)s->n); break;
                case OAN_S_BACK:
                case OAN_S_FWD:
                    if (near_pat(im, &pat, va, s->n, s->op == OAN_S_BACK, &va) == 0)
                        set_add(&next, va);
                    break;
                case OAN_S_FUNC:
                    if (func_start(im, va, &va) == 0)
                        set_add(&next, va);
                    break;
                case OAN_S_REL32:
                    if ((b = oan_image_at(im, va, 4)) != NULL) {
                        va += 4u + (uint64_t)s->n + (uint64_t)(int64_t)(int32_t)le32(b);
                        set_add(&next, im->ptr == 8 ? va : (va & 0xffffffffu));
                    }
                    break;
                case OAN_S_PTR:
                    if ((b = oan_image_at(im, va, (size_t)im->ptr)) != NULL)
                        set_add(&next, leptr(im, b));
                    break;
                default: return fail(t, k, "unknown step", why, cap);
                }
            }
            break;
        }
        if (next.over)
            return fail(t, k, "too many matches", why, cap);
        if (next.n == 0)
            return fail(t, k, "not found", why, cap);
        cur = next;
    }
    if (cur.n != 1u) {
        (void)snprintf(msg, sizeof msg, "found %u times, not once", (unsigned)cur.n);
        return fail(t, NONE, msg, why, cap);
    }
    if (t->hook == OAN_HOOK_INLINE && t->steps[0].op != OAN_S_SYMBOL && !oan_image_exec(im, cur.va[0]))
        return fail(t, NONE, "not in code", why, cap);
    if (t->hook == OAN_HOOK_POINTER &&
        ((cur.va[0] & ((uint64_t)im->ptr - 1u)) != 0 || oan_image_at(im, cur.va[0], (size_t)im->ptr) == NULL))
        return fail(t, NONE, "not a pointer in the module", why, cap);
    if (t->expect != NULL && t->hook != OAN_HOOK_POINTER) {
        const uint8_t *b;
        if (oan_pat_parse(t->expect, &pat) != 0)
            return fail(t, NONE, "the expected bytes are not a pattern", why, cap);
        b = oan_image_at(im, cur.va[0], pat.n);
        if (b == NULL || !oan_pat_at(&pat, b, pat.n))
            return fail(t, NONE, "other bytes there than expected", why, cap);
    }
    *out = cur.va[0];
    return 0;
}

/* ---- gates and passes ---------------------------------------------------- */

static int kind_ok(const oan_target *t)
{
    if (t->hook == OAN_HOOK_NONE)
        return t->kind == 0 && t->refuse == NULL;
    if (t->kind == OAN_GATE)
        return t->refuse != NULL && t->refuse != t->detour;
    return t->kind == OAN_PASS && t->refuse == NULL && t->real == NULL;
}

int oan_check_kinds(const oan_target *t, size_t n, char *why, size_t cap)
{
    size_t i, at = 0;
    int bad = 0;
    for (i = 0; i < n; i++) {
        int w;
        if (kind_ok(&t[i]))
            continue;
        w = snprintf(why + at, cap - at, "%s%s", bad ? ", " : "neither a gate with a refusal nor a pass: ", t[i].name);
        bad = 1;
        if (w < 0 || (size_t)w >= cap - at)
            break; /* cut: the rest shows the next time */
        at += (size_t)w;
    }
    return bad ? -1 : 0;
}

/* ---- hooks that are still there ------------------------------------------ */

int oan_seen(const void *was, const void *ours, const void *now, size_t n)
{
    const unsigned char *a = was, *b = ours, *c = now;
    size_t i;
    int original = 1;
    if (memcmp(b, c, n) == 0)
        return OAN_SEEN_OURS;
    for (i = 0; i < n; i++) /* only the bytes the hook changed say anything */
        if (a[i] != b[i] && a[i] != c[i])
            original = 0;
    return original ? OAN_SEEN_ORIGINAL : OAN_SEEN_OTHER;
}
