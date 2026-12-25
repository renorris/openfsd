/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */
/* Resolves every target of targets.c in the program file, read as
 * data: sections laid out as the loader does, relocations applied for the
 * base given. Uses the engine's own resolver (adapters/native/scan.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "scan.h"

extern const oan_target vrc_targets[];
#include "ntargets.h"
static uint32_t r32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t r16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static oan_image im;
static uint64_t found[256];
static const oan_image *module(void *ud, const char *n) { (void)ud; (void)n; return &im; }
static int symbol(void *ud, const char *m, const char *n, uint64_t *va) { (void)ud; (void)m; (void)n; (void)va; return -1; }
static int anchor(void *ud, const char *n, uint64_t *va)
{
    size_t i;
    (void)ud;
    for (i = 0; i < VRC_NTARGETS; i++)
        if (strcmp(vrc_targets[i].name, n) == 0 && found[i]) { *va = found[i]; return 0; }
    return -1;
}
int main(int argc, char **argv)
{
    FILE *f = fopen(argv[1], "rb");
    uint32_t base = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 16) : 0x400000u, pref, size, i, bad = 0;
    uint8_t *d, *m;
    const uint8_t *pe, *sec;
    oan_env env = {NULL, module, symbol, anchor};
    long n;
    if (f == NULL) return 2;
    fseek(f, 0, SEEK_END); n = ftell(f); rewind(f);
    d = malloc((size_t)n);
    if (d == NULL || fread(d, 1, (size_t)n, f) != (size_t)n) return 2;
    pe = d + r32(d + 0x3c);
    pref = r32(pe + 0x34); size = r32(pe + 0x50);
    m = calloc(1, size);
    memcpy(m, d, r32(pe + 0x54));
    sec = pe + 24 + r16(pe + 20);
    for (i = 0; i < r16(pe + 6); i++, sec += 40) {
        uint32_t raw = r32(sec + 16), vs = r32(sec + 8);
        memcpy(m + r32(sec + 12), d + r32(sec + 20), raw < vs ? raw : vs);
    }
    { uint32_t at = r32(pe + 0xa0), end = at + r32(pe + 0xa4);
      while (at + 8 <= end) { uint32_t page = r32(m + at), sz = r32(m + at + 4), k;
        if (sz < 8) break;
        for (k = 8; k < sz; k += 2) { uint16_t e = r16(m + at + k);
          if (e >> 12 == 3) { uint8_t *q = m + page + (e & 0xfff); uint32_t v = r32(q) - pref + base;
            q[0] = (uint8_t)v; q[1] = (uint8_t)(v >> 8); q[2] = (uint8_t)(v >> 16); q[3] = (uint8_t)(v >> 24); } }
        at += sz; } }
    if (oan_image_init(&im, m, size, base) != 0) { puts("not an image"); return 2; }
    for (i = 0; i < VRC_NTARGETS; i++) {
        char why[256] = "";
        if (oan_resolve(&env, &vrc_targets[i], &found[i], why, sizeof why) != 0) { printf("FAIL %s\n", why); bad++; }
        else printf("%-18s %08lx\n", vrc_targets[i].name, (unsigned long)(found[i] - base + pref));
    }
    printf("%u targets, %u failed, base %08lx\n", (unsigned)VRC_NTARGETS, (unsigned)bad, (unsigned long)base);
    return bad != 0;
}
