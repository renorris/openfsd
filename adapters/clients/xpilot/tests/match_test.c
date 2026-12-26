/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The places of the client's voice, found by the adapter's own resolver in the official program, read as data:
 *   match_test EXE_IMAGE   (the program laid out as in memory, from tools/image.py)
 * And that a program which is not quite that one gives no voice: the bytes of the places, the calls that lead to them, and
 * a name are changed in turn, and each time nothing may be found, or the right places all the same. Takes minutes.
 * Built with ../native/match.c, adapters/native/scan.c, src/core/text.c and build/gen/text/{langs,adapters}.c. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../native/match.h"
#include "../native/targets_302.inc"
#include "scan.h"

#define BASE 0x7ff612340000u /* not where the file wants to be */
static const oan_step S_voice[] = {SIG_voice_up};
static const oan_target GATE_FOUND = {"voice", NULL, 1u, S_voice, EXP_voice_up, NULL, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL};

static oan_image im;
static struct { const char *name; uint64_t va; } got[128];
static size_t ngot;
static const oan_image *module(void *ud, const char *name) { (void)ud; return name == NULL ? &im : NULL; }
static int symbol(void *ud, const char *m, const char *name, uint64_t *va) { (void)ud; (void)m; (void)name; (void)va; return -1; }
static int anchor(void *ud, const char *name, uint64_t *va)
{
    size_t i;
    (void)ud;
    for (i = 0; i < ngot; i++)
        if (strcmp(got[i].name, name) == 0) {
            *va = got[i].va;
            return 0;
        }
    return -1;
}
static uint64_t address(void *ud, const char *name)
{
    uint64_t va = 0;
    (void)anchor(ud, name, &va);
    return va;
}
static const uint8_t *bytes(void *ud, uint64_t va, size_t n) { (void)ud; return oan_image_at(&im, va, n); }

static int find(char *why, size_t cap)
{
    static const oan_env env = {NULL, module, symbol, anchor};
    static const voice_env v = {NULL, address, bytes};
    size_t i;
    ngot = 0;
    for (i = 0; i <= VOICE_NFOUND; i++) {
        const oan_target *t = i == 0 ? &GATE_FOUND : &VOICE_FOUND[i - 1];
        uint64_t va;
        if (oan_resolve(&env, t, &va, why, cap) != 0)
            return -1;
        got[ngot].name = t->name;
        got[ngot++].va = va;
    }
    return voice_match(&v, why, cap);
}

/* The pointers of the file are for where it wants to be: moved, as Windows does it. */
static int relocate(uint8_t *p, size_t n)
{
    uint32_t pe, at, end;
    uint64_t was, by;
    memcpy(&pe, p + 0x3c, 4);
    memcpy(&was, p + pe + 24 + 24, 8);
    memcpy(&at, p + pe + 24 + 112 + 5 * 8, 4);
    memcpy(&end, p + pe + 24 + 112 + 5 * 8 + 4, 4);
    by = BASE - was;
    if (at == 0 || (size_t)at + end > n)
        return -1;
    end += at;
    while (at + 8 <= end) {
        uint32_t page, size, i;
        memcpy(&page, p + at, 4);
        memcpy(&size, p + at + 4, 4);
        if (size < 8 || at + size > end)
            break;
        for (i = 8; i + 2 <= size; i += 2) {
            uint16_t e;
            uint64_t v;
            memcpy(&e, p + at + i, 2);
            if (e >> 12 == 10 && page + (e & 0xfffu) + 8 <= n) {
                memcpy(&v, p + page + (e & 0xfff), 8);
                v += by;
                memcpy(p + page + (e & 0xfff), &v, 8);
            }
        }
        at += size;
    }
    return 0;
}

int main(int argc, char **argv)
{
    static const char *const HOOKED[] = {"sound page opened", "sound page closed", "voice login", "voice account", "sound on",
        "microphone on", "headset on", "speaker on", "microphone chosen", "headset chosen", "speaker chosen", "radio volume",
        "radio effects", "HF squelch", "microphone volume", "headset or speaker", "radio tuned", "radio that transmits",
        "voice key", "microphone level", "radio heard"};
    enum { NH = sizeof HOOKED / sizeof HOOKED[0] };
    uint64_t right[NH];
    char why[300];
    uint8_t *p;
    size_t n, i, k, closed = 0, same = 0, wrong = 0;
    FILE *f = argc == 2 ? fopen(argv[1], "rb") : NULL;
    if (f == NULL) return 2;
    (void)fseek(f, 0, SEEK_END);
    n = (size_t)ftell(f);
    rewind(f);
    p = malloc(n);
    if (p == NULL || fread(p, 1, n, f) != n) return 2;
    (void)fclose(f);
    if (relocate(p, n) != 0 || oan_image_init(&im, p, n, BASE) != 0) { printf("FAILED: not a program\n"); return 1; }
    if (find(why, sizeof why) != 0) { printf("FAILED: %s\n", why); return 1; }
    for (i = 0; i < ngot; i++)
        if (strstr(got[i].name, ", again") == NULL)
            printf("%-24s %8llx\n", got[i].name, (unsigned long long)(got[i].va - BASE));
    for (i = 0; i < NH; i++)
        if ((right[i] = address(NULL, HOOKED[i])) == 0) { printf("FAILED: %s\n", HOOKED[i]); return 1; }
    /* The place itself is another one: a byte of it at a time. */
    for (i = 0; i < NH; i++) {
        for (k = 0; k < 16; k += 5) {
            size_t at = (size_t)(right[i] - BASE) + k, h;
            int moved = 0;
            p[at] ^= 0x15;
            if (find(why, sizeof why) != 0)
                closed++;
            else {
                for (h = 0; h < NH; h++)
                    moved |= address(NULL, HOOKED[h]) != right[h];
                if (moved) { printf("FAILED: %s byte %u changed: another place is taken for it\n", HOOKED[i], (unsigned)k); wrong++; }
                else same++;
            }
            p[at] ^= 0x15;
        }
    }
    /* Every call in the code of the object that leads to one of the places, led to some of the others instead. */
    for (i = 0x2a000; i < 0x33000; i++) {
        int32_t d;
        uint64_t to;
        size_t h, w;
        if (p[i] != 0xe8 && p[i] != 0xe9) continue;
        memcpy(&d, p + i + 1, 4);
        to = BASE + i + 5 + (uint64_t)(int64_t)d;
        for (h = 0; h < NH && right[h] != to; h++) ;
        if (h == NH) continue;
        for (w = i % 5; w < NH; w += 5) {
            int32_t other = (int32_t)(right[w] - (BASE + i + 5));
            size_t x;
            int moved = 0;
            if (w == h) continue;
            memcpy(p + i + 1, &other, 4);
            if (find(why, sizeof why) != 0) closed++;
            else {
                for (x = 0; x < NH; x++) moved |= address(NULL, HOOKED[x]) != right[x];
                if (moved) { printf("FAILED: the call at %x led to %s: another place is taken\n", (unsigned)i, HOOKED[w]); wrong++; }
                else same++;
            }
        }
        memcpy(p + i + 1, &d, 4);
    }
    /* Two methods that change their names. */
    for (i = 0; i + 16 < n; i++)
        if (memcmp(p + i, "\0setCom1Volume\0", 15) == 0) {
            p[i + 7] = '2';
            if (find(why, sizeof why) == 0) { printf("FAILED: a method of another name is taken\n"); wrong++; }
            else closed++;
            p[i + 7] = '1';
            break;
        }
    if (find(why, sizeof why) != 0) { printf("FAILED: %s\n", why); return 1; }
    printf("changed programs: %u without voice, %u with every place still right, %u wrong\n", (unsigned)closed, (unsigned)same, (unsigned)wrong);
    free(p);
    printf(wrong == 0 ? "ok\n" : "FAILED\n");
    return wrong != 0;
}
