/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Which blocks of a file changed. SQLite writes whole pages in place, so
 * little changes from one copy of a database to the next. */
#include <stdlib.h>
#include <string.h>

#include "crypto/aead.h"
#include "handoff/wire.h"

#define STEP (64u * HO_BLOCK)

/* The hash is a chain over steps of the file: h = BLAKE2b(h || step). */
typedef struct {
    uint8_t h[64];
    uint64_t size;
} chain;

static void chain_add(chain *c, const uint8_t *p, size_t n)
{
    uint8_t next[64];
    blake2b_cat(next, c->h, sizeof c->h, p, n);
    memcpy(c->h, next, sizeof next);
    c->size += n;
}

/* As fread, but short only at the end of the file. */
static size_t read_step(FILE *f, uint8_t *p)
{
    size_t n = 0, k;
    while (n < STEP && (k = fread(p + n, 1, STEP - n, f)) > 0)
        n += k;
    return n;
}

int ho_pages_diff(FILE *before, FILE *now, ho_pages_fn fn, void *ctx, uint64_t *size, uint8_t hash[32])
{
    uint8_t *a = malloc(2u * STEP), *b = a != NULL ? a + STEP : NULL;
    uint32_t base = 0;
    size_t na, nb, at, run;
    chain c;
    int rc = 0;
    if (a == NULL)
        return -1;
    memset(&c, 0, sizeof c);
    while (rc == 0 && (nb = read_step(now, b)) > 0) {
        na = read_step(before, a);
        chain_add(&c, b, nb);
        for (at = 0; rc == 0 && at < nb; at += run) {
            size_t end;
            run = 0;
            while (run < HO_RUN * HO_BLOCK && at + run < nb) {
                end = at + run + HO_BLOCK < nb ? at + run + HO_BLOCK : nb;
                if (end <= na && memcmp(a + at + run, b + at + run, end - at - run) == 0)
                    break;
                run = end - at;
            }
            if (run > 0)
                rc = fn(ctx, base + (uint32_t)(at / HO_BLOCK), b + at, run);
            else
                run = HO_BLOCK; /* the same */
        }
        base += STEP / HO_BLOCK;
        if (nb < STEP)
            break;
    }
    if (ferror(before) || ferror(now))
        rc = -1;
    free(a);
    *size = c.size;
    memcpy(hash, c.h, 32);
    return rc != 0 ? -1 : 0;
}

int ho_file_hash(FILE *f, uint64_t *size, uint8_t hash[32])
{
    uint8_t *p = malloc(STEP);
    chain c;
    size_t n;
    if (p == NULL)
        return -1;
    memset(&c, 0, sizeof c);
    while ((n = read_step(f, p)) > 0) {
        chain_add(&c, p, n);
        if (n < STEP)
            break;
    }
    free(p);
    *size = c.size;
    memcpy(hash, c.h, 32);
    return ferror(f) ? -1 : 0;
}
