/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Finding targets (client.h) in a loaded Windows module. Pure: works on bytes
 * and addresses it is given, so it is tested everywhere. Nothing is read
 * outside the image, whatever its headers say. */
#ifndef OPENFSD_ADAPTERS_NATIVE_SCAN_H
#define OPENFSD_ADAPTERS_NATIVE_SCAN_H

#include <stddef.h>
#include <stdint.h>

#include "client.h"

#define OAN_PAT_MAX 256u
#define OAN_SECTIONS 96u
#define OAN_SET_MAX 256u

typedef struct {
    uint8_t v[OAN_PAT_MAX], m[OAN_PAT_MAX]; /* a byte b matches when (b & m) == v */
    size_t n;
} oan_pat;

/* 0, or -1: empty, malformed, too long, or nothing but wildcards. */
int oan_pat_parse(const char *s, oan_pat *out);
int oan_pat_at(const oan_pat *p, const uint8_t *b, size_t n); /* matches at b, all of it within n */
/* The first match at or after from (matches may overlap), or (size_t)-1. */
size_t oan_pat_find(const oan_pat *p, const uint8_t *b, size_t n, size_t from);

typedef struct {
    uint32_t rva, size;
    int exec, readable;
} oan_section;

/* A module as it is in memory: base is where it is loaded (addresses in it
 * are base + rva), p its bytes. */
typedef struct {
    uint64_t base;
    const uint8_t *p;
    size_t size;
    int ptr;                /* 4 or 8: size of its pointers */
    oan_section sec[OAN_SECTIONS];
    size_t nsec;
    uint32_t import_rva, import_size, pdata_rva, pdata_size;
} oan_image;

/* Reads the PE headers. 0, or -1: not a loaded x86 or x64 module. */
int oan_image_init(oan_image *im, const void *p, size_t size, uint64_t base);
/* n readable bytes at an address, or NULL. */
const uint8_t *oan_image_at(const oan_image *im, uint64_t va, size_t n);
int oan_image_exec(const oan_image *im, uint64_t va);

typedef struct {
    void *ud;
    /* a loaded module by name (NULL: the program), or NULL */
    const oan_image *(*module)(void *ud, const char *name);
    /* an exported symbol: 0 and its address, or -1 */
    int (*symbol)(void *ud, const char *module, const char *name, uint64_t *va);
    /* an earlier target: 0 and its address, or -1 */
    int (*anchor)(void *ud, const char *name, uint64_t *va);
} oan_env;

/* The one address of a target, its expected bytes checked. 0, or -1 with the
 * reason (which begins with the target's name). For OAN_HOOK_POINTER the
 * expected bytes are the caller's to check: they are in another module. */
/* Does every hook say what it is (OAN_GATE with a refuse function, or OAN_PASS)?
 * 0, or -1 with all that do not. */
int oan_check_kinds(const oan_target *t, size_t n, char *why, size_t cap);
/* A hook as it was found, as it was left, and as it is now: n bytes each. */
enum { OAN_SEEN_OURS, OAN_SEEN_ORIGINAL, OAN_SEEN_OTHER };
int oan_seen(const void *was, const void *ours, const void *now, size_t n);
int oan_resolve(const oan_env *env, const oan_target *t, uint64_t *out, char *why, size_t cap);

#endif
