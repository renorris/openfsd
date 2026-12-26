/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Nanoseconds per packet to seal and to open a batch of packets, each with its
 * own key (aead_seal_many and aead_open_many in src/crypto/aead.h), against
 * a loop over aead_seal and aead_open. One command, from the top of the tree:
 *
 *   cc -std=c99 -O2 -D_POSIX_C_SOURCE=200809L -Isrc -Ithird_party/monocypher -o /tmp/bench_seal \
 *      tests/bench/bench_seal.c src/crypto/aead_many.c src/crypto/aead.c third_party/monocypher/monocypher.c \
 *      third_party/monocypher/optional/monocypher-ed25519.c && /tmp/bench_seal
 *
 * It takes a few seconds on one core. Each figure is the best of many short
 * runs, so a little other load does not matter. "single" is the loop. The
 * columns after it are the implementations this processor can run, and
 * aead_seal_many uses the first: on x86-64 "avx2" has Poly1305 in vectors and
 * "avx2+poly64" in 64-bit registers. If the second is faster on a processor that
 * matters, swap them in IMPLS at the end of aead_many.c.
 *
 * All packets of a batch have the same plaintext, as a voice frame to many
 * listeners has, and 13 bytes of associated data. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "crypto/aead_many.h"

#define MAX_JOBS 200
#define MAX_LEN 1100
#define ROOM 1280 /* a packet's buffer: header, data, tag */
#define HEADER 13
#define RUNS 60
#define RUN_NS 200000.0

static uint8_t keys[MAX_JOBS][32], plain[MAX_LEN], sealed[MAX_JOBS][ROOM], opened[MAX_JOBS][ROOM];
static aead_job seal_jobs[MAX_JOBS], open_jobs[MAX_JOBS];
static uint8_t ok[MAX_JOBS];

static double now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e9 + (double)t.tv_nsec;
}

static void setup(size_t len)
{
    size_t i;
    for (i = 0; i < MAX_JOBS; i++) {
        aead_job *s = &seal_jobs[i], *o = &open_jobs[i];
        s->key = keys[i];
        s->n = 1000 + i;
        s->ad = sealed[i];
        s->ad_len = HEADER;
        s->pt = plain;
        s->len = len;
        s->ct = sealed[i] + HEADER;
        s->tag = sealed[i] + HEADER + len;
        *o = *s;
        o->pt = s->ct;
        o->ct = opened[i];
    }
}

/* what: 0 single calls, else implementation what - 1 */
static void work(const aead_many_impl *impl, int opening, size_t n)
{
    size_t i;
    if (impl != NULL && opening) {
        impl->open(open_jobs, n, ok);
    } else if (impl != NULL) {
        impl->seal(seal_jobs, n);
    } else {
        for (i = 0; i < n; i++) {
            const aead_job *j = opening ? &open_jobs[i] : &seal_jobs[i];
            if (opening)
                ok[i] = aead_open(j->key, j->n, j->ad, j->ad_len, j->pt, j->len, j->tag, j->ct) == 0;
            else
                aead_seal(j->key, j->n, j->ad, j->ad_len, j->pt, j->len, j->ct, j->tag);
        }
    }
}

static double measure(const aead_many_impl *impl, int opening, size_t n)
{
    double best = 1e30, t0, t;
    long reps = 1, i;
    int r;
    for (;;) { /* how many batches make a run */
        t0 = now_ns();
        for (i = 0; i < reps; i++)
            work(impl, opening, n);
        t = now_ns() - t0;
        if (t > RUN_NS || reps > 1000000)
            break;
        reps *= 2;
    }
    for (r = 0; r < RUNS; r++) {
        t0 = now_ns();
        for (i = 0; i < reps; i++)
            work(impl, opening, n);
        t = (now_ns() - t0) / (double)reps / (double)n;
        best = t < best ? t : best;
    }
    return best;
}

int main(void)
{
    static const size_t lens[] = {60, 90, 120, 1100}, batches[] = {1, 4, 8, 32, 200};
    const aead_many_impl *impls;
    const size_t nimpls = aead_many_impls(&impls);
    size_t i, l, b, k;
    int opening;

    for (i = 0; i < sizeof keys; i++)
        keys[i / 32][i % 32] = (uint8_t)(i * 167 + i / 32 + 13);
    for (i = 0; i < sizeof plain; i++)
        plain[i] = (uint8_t)(i * 31);

    printf("ns per packet, best of %d runs; %d bytes of associated data\n", RUNS, HEADER);
    for (opening = 0; opening < 2; opening++) {
        printf("\n%-5s bytes  jobs    single", opening ? "open" : "seal");
        for (k = 0; k < nimpls; k++)
            printf("  %12s", impls[k].name);
        printf("   single / %s\n", impls[0].name);
        for (l = 0; l < sizeof lens / sizeof lens[0]; l++) {
            for (b = 0; b < sizeof batches / sizeof batches[0]; b++) {
                double single, t, first = 0;
                setup(lens[l]);
                work(NULL, 0, batches[b]); /* something to open */
                single = measure(NULL, opening, batches[b]);
                printf("%11u %5u  %8.1f", (unsigned)lens[l], (unsigned)batches[b], single);
                for (k = 0; k < nimpls; k++) {
                    t = measure(&impls[k], opening, batches[b]);
                    first = k == 0 ? t : first;
                    printf("  %12.1f", t);
                }
                printf("   %6.2f\n", single / first);
                for (i = 0; opening && i < batches[b]; i++) {
                    if (!ok[i] || memcmp(opened[i], plain, lens[l]) != 0) {
                        printf("job %u was not opened\n", (unsigned)i);
                        return 1;
                    }
                }
            }
        }
    }
    return 0;
}
