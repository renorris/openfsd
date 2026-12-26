/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Resolves the real target table against EuroScope.exe laid out as Windows would load it, without Windows.
 * Reads the file only. After make build/gen/text/stamp: cc -I NATIVE -I SRC -I build/gen check.c targets_only.c scan.c
 * SRC/core/text.c build/gen/text/langs.c build/gen/text/adapters.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "scan.h"
extern const oan_target es_targets[];
extern const size_t es_ntargets;
static oan_image im;
static struct { const char *n; uint64_t va; } done[256];
static size_t ndone;
static const oan_image *mod(void *ud, const char *n) { (void)ud; return n ? NULL : &im; }
static int sym(void *ud, const char *m, const char *n, uint64_t *va) { (void)ud; (void)m; (void)n; (void)va; return -1; }
static int anc(void *ud, const char *n, uint64_t *va)
{
    (void)ud;
    for (size_t i = 0; i < ndone; i++) if (!strcmp(done[i].n, n)) { *va = done[i].va; return 0; }
    return -1;
}
int main(int argc, char **argv)
{
    FILE *f = argc > 1 ? fopen(argv[1], "rb") : NULL;
    if (!f) return 2;
    static unsigned char b[8 << 20];
    size_t n = fread(b, 1, sizeof b, f);
    fclose(f);
    unsigned pe = *(unsigned *)(b + 0x3c), ns = *(unsigned short *)(b + pe + 6), os = *(unsigned short *)(b + pe + 20);
    size_t size = *(unsigned *)(b + pe + 24 + 56), hdr = *(unsigned *)(b + pe + 24 + 60);
    uint64_t base = *(unsigned *)(b + pe + 24 + 28);
    unsigned char *m = calloc(1, size);
    memcpy(m, b, hdr);
    for (unsigned i = 0; i < ns; i++) {
        unsigned char *s = b + pe + 24 + os + 40 * i;
        unsigned va = *(unsigned *)(s + 12), rs = *(unsigned *)(s + 16), ro = *(unsigned *)(s + 20);
        if (va + (size_t)rs <= size && ro + (size_t)rs <= n) memcpy(m + va, b + ro, rs);
    }
    if (oan_image_init(&im, m, size, base)) { puts("not an image"); return 2; }
    oan_env env = {NULL, mod, sym, anc};
    int bad = 0;
    for (size_t i = 0; i < es_ntargets; i++) {
        char why[300]; uint64_t va = 0;
        if (oan_resolve(&env, &es_targets[i], &va, why, sizeof why)) { printf("FAIL %s: %s\n", es_targets[i].name, why); bad++; continue; }
        printf("%-22s %llx\n", es_targets[i].name, (unsigned long long)va);
        done[ndone].n = es_targets[i].name; done[ndone++].va = va;
    }
    printf("%zu targets, %d failed\n", es_ntargets, bad);
    return bad != 0;
}
