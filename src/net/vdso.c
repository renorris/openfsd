/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The names of the ELF specification and of its GNU additions are in the
 * comments, with the values it gives them: <elf.h> is not everywhere. */
#include "net/vdso.h"

#define EHDR 64u   /* bytes of the ELF header */
#define PHDR 56u   /* of a program header */
#define SYM 24u    /* of a symbol */
#define VERDEF 20u /* of a version's definition */

/* The only way to the bytes. Offsets are 64 bits wide, and what is added up
 * here from numbers of 32 bits never wraps. */
typedef struct {
    const uint8_t *p;
    size_t n;
    int bad; /* something was asked for that is not in there */
} view;

static uint64_t get(view *m, uint64_t at, unsigned size)
{
    uint64_t v = 0;
    if (at > m->n || size > m->n - at) {
        m->bad = 1;
        return 0;
    }
    while (size-- > 0)
        v = v << 8 | m->p[at + size];
    return v;
}

/* Where things are in the image, 0: nowhere. */
typedef struct {
    uint64_t len;     /* of the segment, from the start of the image */
    uint64_t bias;    /* an address less this is a place in the image */
    uint64_t dynamic, ndynamic;
    uint64_t strings, nstrings, symbols, hash, gnu_hash, versym, verdef, nverdef;
} layout;

/* The program headers. 0, or -1. */
static int segments(view *m, layout *l)
{
    static const uint8_t magic[7] = {0x7f, 'E', 'L', 'F', 2, 1, 1}; /* 64 bits, little-endian, version 1 */
    uint64_t at = get(m, 32, 8), n = get(m, 56, 2), i;
    unsigned loads = 0;
    for (i = 0; i < sizeof magic; i++)
        if (get(m, i, 1) != magic[i])
            return -1;
    if (get(m, 16, 2) != 3 /* ET_DYN */ || get(m, 54, 2) != PHDR || at < EHDR || at > m->n)
        return -1;
    for (i = 0; i < n && !m->bad; i++, at += PHDR) {
        uint64_t type = get(m, at, 4), off = get(m, at + 8, 8), size = get(m, at + 32, 8);
        if (type == 1) { /* PT_LOAD */
            if (loads++ > 0 || off != 0 || size < EHDR || size > VDSO_LEN_MAX || (get(m, at + 4, 4) & 1u) == 0 /* PF_X */)
                return -1;
            l->len = size;
            l->bias = get(m, at + 16, 8);
        } else if (type == 2) { /* PT_DYNAMIC */
            l->dynamic = off;
            l->ndynamic = size / 16u;
        }
    }
    return m->bad || loads == 0 ? -1 : 0;
}

/* The tables that the dynamic section names. 0, or -1. */
static int tables(view *m, layout *l)
{
    uint64_t i;
    if (l->dynamic == 0 || l->dynamic > m->n)
        return -1;
    for (i = 0; i < l->ndynamic; i++) {
        uint64_t tag = get(m, l->dynamic + 16u * i, 8), v = get(m, l->dynamic + 16u * i + 8u, 8), *to = NULL;
        if (m->bad)
            return -1;
        if (tag == 0) /* DT_NULL */
            break;
        switch (tag) {
        case 4: to = &l->hash; break;             /* DT_HASH */
        case 5: to = &l->strings; break;          /* DT_STRTAB */
        case 6: to = &l->symbols; break;          /* DT_SYMTAB */
        case 0x6ffffef5: to = &l->gnu_hash; break; /* DT_GNU_HASH */
        case 0x6ffffff0: to = &l->versym; break;  /* DT_VERSYM */
        case 0x6ffffffc: to = &l->verdef; break;  /* DT_VERDEF */
        case 0x6ffffffd: l->nverdef = v; break;   /* DT_VERDEFNUM */
        case 10: l->nstrings = v; break;          /* DT_STRSZ */
        case 11:                                  /* DT_SYMENT */
            if (v != SYM)
                return -1;
            break;
        default: break;
        }
        if (to != NULL) {
            v -= l->bias;
            if (v == 0 || v >= m->n)
                return -1;
            *to = v;
        }
    }
    return l->strings == 0 || l->symbols == 0 || l->nstrings > m->n - l->strings ? -1 : 0;
}

/* Whether that string of the string table is s. */
static int is_string(view *m, const layout *l, uint64_t at, const char *s)
{
    for (; at < l->nstrings; at++, s++) {
        if (get(m, l->strings + at, 1) != (uint8_t)*s)
            return 0;
        if (*s == '\0')
            return 1;
    }
    return 0;
}

/* Whether symbol i has the version of that name. */
static int has_version(view *m, const layout *l, uint64_t i, const char *version)
{
    uint64_t at = l->verdef, left = m->n / VERDEF, want, next;
    if (l->versym == 0 || at == 0)
        return 0;
    want = get(m, l->versym + 2u * i, 2) & 0x7fffu; /* without the bit that hides it from linkers */
    left = l->nverdef < left ? l->nverdef : left;
    for (; left > 0 && !m->bad; left--, at += next) {
        if ((get(m, at + 2u, 2) & 1u) == 0 /* VER_FLG_BASE: the library's own name */ && (get(m, at + 4u, 2) & 0x7fffu) == want)
            return is_string(m, l, get(m, at + get(m, at + 12u, 4), 4), version) && !m->bad;
        next = get(m, at + 16u, 4);
        if (next == 0)
            break;
    }
    return 0;
}

/* Where symbol i begins if it is the function that is looked for, else 0. */
static uint64_t function(view *m, const layout *l, uint64_t i, const char *name, const char *version)
{
    uint64_t at = l->symbols + SYM * i, info = get(m, at + 4u, 1), section = get(m, at + 6u, 2);
    uint64_t begin = get(m, at + 8u, 8) - l->bias, size = get(m, at + 16u, 8);
    if ((info & 15u) != 2 /* STT_FUNC */ || (info >> 4 != 1 && info >> 4 != 2) /* STB_GLOBAL, STB_WEAK */ ||
        section == 0 || section >= 0xff00u /* undefined, or none of the image's own */)
        return 0;
    if (!is_string(m, l, get(m, at, 4), name) || !has_version(m, l, i, version) || m->bad)
        return 0;
    return begin >= EHDR && begin < l->len && size <= l->len - begin ? begin : 0;
}

static uint64_t by_gnu_hash(view *m, const layout *l, const char *name, const char *version)
{
    uint64_t buckets = get(m, l->gnu_hash, 4), first = get(m, l->gnu_hash + 4u, 4), words = get(m, l->gnu_hash + 8u, 4);
    uint64_t at = l->gnu_hash + 16u + 8u * words, i, begin; /* after the Bloom filter, which only saves time */
    uint32_t h = 5381;
    const char *c;
    for (c = name; *c != '\0'; c++)
        h = h * 33u + (uint8_t)*c;
    if (buckets == 0)
        return 0;
    i = get(m, at + 4u * (h % buckets), 4);
    if (i == 0 || i < first)
        return 0;
    for (at += 4u * buckets; !m->bad; i++) {
        uint32_t chain = (uint32_t)get(m, at + 4u * (i - first), 4);
        if (((chain ^ h) >> 1) == 0 && (begin = function(m, l, i, name, version)) != 0)
            return begin;
        if ((chain & 1u) != 0) /* the last of its bucket */
            break;
    }
    return 0;
}

static uint64_t by_hash(view *m, const layout *l, const char *name, const char *version)
{
    uint64_t buckets = get(m, l->hash, 4), chains = get(m, l->hash + 4u, 4), at = l->hash + 8u, i, left, begin;
    uint32_t h = 0;
    const char *c;
    for (c = name; *c != '\0'; c++) {
        h = (h << 4) + (uint8_t)*c;
        h = (h ^ (h >> 28 << 4)) & 0x0fffffffu;
    }
    if (buckets == 0)
        return 0;
    left = chains < m->n / 4u ? chains : m->n / 4u; /* a damaged chain may lead back into itself */
    i = get(m, at + 4u * (h % buckets), 4);
    for (at += 4u * buckets; i != 0 && left > 0 && !m->bad; left--, i = get(m, at + 4u * i, 4))
        if ((begin = function(m, l, i, name, version)) != 0)
            return begin;
    return 0;
}

size_t vdso_length(const uint8_t *p, size_t n)
{
    view m = {p, n, 0};
    layout l = {0};
    return segments(&m, &l) == 0 ? (size_t)l.len : 0;
}

size_t vdso_find(const uint8_t *image, size_t len, const char *name, const char *version)
{
    view m = {image, len, 0};
    layout l = {0};
    uint64_t begin = 0;
    if (segments(&m, &l) != 0 || l.len > len)
        return 0;
    m.n = (size_t)l.len; /* what is behind the segment does not count */
    if (tables(&m, &l) != 0)
        return 0;
    if (l.gnu_hash != 0)
        begin = by_gnu_hash(&m, &l, name, version);
    if (begin == 0 && l.hash != 0) {
        m.bad = 0;
        begin = by_hash(&m, &l, name, version);
    }
    return (size_t)begin;
}
