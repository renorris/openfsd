/* Fixed-capacity sets of disjoint [s, e) ranges, kept sorted ascending. */
#include <string.h>

#include "transport/internal.h"

void rset_init(rset *rs, tp_rng *store, uint32_t cap)
{
    rs->r = store;
    rs->n = 0;
    rs->cap = cap;
}

/* First index whose end is >= s (ranges that touch or follow [s, ..)). */
static uint32_t lower(const rset *rs, uint64_t s)
{
    uint32_t lo = 0, hi = rs->n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (rs->r[mid].e < s)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

uint32_t rset_count_after_add(const rset *rs, uint64_t s, uint64_t e)
{
    uint32_t i, j;
    if (s >= e)
        return rs->n;
    i = lower(rs, s);
    j = i;
    while (j < rs->n && rs->r[j].s <= e)
        j++;
    /* ranges i..j-1 merge with the new one into one */
    return rs->n - (j - i) + 1u;
}

int rset_add(rset *rs, uint64_t s, uint64_t e)
{
    uint32_t i, j;
    if (s >= e)
        return 0;
    i = lower(rs, s);
    j = i;
    while (j < rs->n && rs->r[j].s <= e)
        j++;
    if (j == i) { /* no overlap: insert at i */
        if (rs->n >= rs->cap)
            return -1;
        memmove(rs->r + i + 1, rs->r + i, (rs->n - i) * sizeof *rs->r);
        rs->r[i].s = s;
        rs->r[i].e = e;
        rs->n++;
        return 0;
    }
    /* merge i..j-1 with [s, e) into slot i */
    if (rs->r[i].s < s)
        s = rs->r[i].s;
    if (rs->r[j - 1].e > e)
        e = rs->r[j - 1].e;
    rs->r[i].s = s;
    rs->r[i].e = e;
    memmove(rs->r + i + 1, rs->r + j, (rs->n - j) * sizeof *rs->r);
    rs->n -= j - i - 1u;
    return 0;
}

void rset_add_merge(rset *rs, uint64_t s, uint64_t e)
{
    while (rset_add(rs, s, e) != 0) {
        /* Full: join the two neighbours with the smallest gap and retry. */
        uint32_t k, best = 0;
        uint64_t gap = UINT64_MAX;
        for (k = 0; k + 1u < rs->n; k++) {
            uint64_t g = rs->r[k + 1u].s - rs->r[k].e;
            if (g < gap) {
                gap = g;
                best = k;
            }
        }
        if (rs->n < 2) { /* cap 1: widen the single range */
            if (rs->n == 1) {
                if (s < rs->r[0].s)
                    rs->r[0].s = s;
                if (e > rs->r[0].e)
                    rs->r[0].e = e;
            }
            return;
        }
        rs->r[best].e = rs->r[best + 1u].e;
        memmove(rs->r + best + 1, rs->r + best + 2, (rs->n - best - 2u) * sizeof *rs->r);
        rs->n--;
    }
}

void rset_remove(rset *rs, uint64_t s, uint64_t e)
{
    uint32_t i;
    if (s >= e)
        return;
    i = lower(rs, s);
    while (i < rs->n && rs->r[i].s < e) {
        tp_rng *r = &rs->r[i];
        if (r->e <= s) {
            i++;
            continue;
        }
        if (r->s >= s && r->e <= e) { /* fully covered: delete */
            memmove(rs->r + i, rs->r + i + 1, (rs->n - i - 1u) * sizeof *rs->r);
            rs->n--;
            continue;
        }
        if (r->s < s && r->e > e) { /* split */
            if (rs->n >= rs->cap)
                return;
            memmove(rs->r + i + 2, rs->r + i + 1, (rs->n - i - 1u) * sizeof *rs->r);
            rs->r[i + 1u].s = e;
            rs->r[i + 1u].e = r->e;
            r->e = s;
            rs->n++;
            return;
        }
        if (r->s < s) { /* trim the tail */
            r->e = s;
            i++;
            continue;
        }
        r->s = e; /* trim the head */
        return;
    }
}

int rset_contains(const rset *rs, uint64_t x)
{
    uint32_t i = lower(rs, x + 1u);
    /* lower(x+1) finds the first range with e >= x+1, i.e. e > x */
    return i < rs->n && rs->r[i].s <= x;
}

void rset_drop_first(rset *rs)
{
    if (rs->n == 0)
        return;
    memmove(rs->r, rs->r + 1, (rs->n - 1u) * sizeof *rs->r);
    rs->n--;
}
