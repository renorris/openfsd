/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Who is in which cell of the grid, and which scopes reach into it: built
 * anew at the start of each round, read by the builders. The cells are
 * those of world_cell_of, 256 x 512.
 *
 * Few of the 131,072 cells ever have somebody in them, so the lists are of
 * the cells in use only, one after another in the order of the grid: a row
 * and a range of columns is one run of items, however many empty cells are
 * in it. Which cells are in use is a bit each (world_word), and the number
 * of a cell, its place among them, is a count of bits in one word. So a
 * build costs what the aircraft cost, an empty world costs nothing, and
 * neither time nor memory goes into the empty cells. */
#include <stdlib.h>
#include <string.h>

#include "world/internal.h"

#define ROW_WORDS (WORLD_LON_CELLS / 64u)

static uint32_t bits_set(uint64_t v)
{
    v -= (v >> 1) & 0x5555555555555555u;
    v = (v & 0x3333333333333333u) + ((v >> 2) & 0x3333333333333333u);
    v = (v + (v >> 4)) & 0x0f0f0f0f0f0f0f0fu;
    return (uint32_t)((v * 0x0101010101010101u) >> 56);
}

/* The number of a cell: how many cells in use come before it. Of a row
 * without anybody it means nothing. */
static uint32_t cell_number(const world *w, uint32_t cell)
{
    const world_word *d = &w->cells[cell / 64u];
    return d->first + bits_set(d->used & (((uint64_t)1 << (cell % 64u)) - 1u));
}

static int cell_used(const world *w, uint32_t cell) { return (int)(w->cells[cell / 64u].used >> (cell % 64u) & 1u); }

/* Room for n; what was in it is lost. */
static int fit(uint32_t **p, uint32_t *cap, uint32_t n)
{
    uint32_t *np;
    if (n <= *cap)
        return 0;
    np = realloc(*p, (size_t)n * 2u * sizeof *np);
    if (np == NULL)
        return -1;
    *p = np;
    *cap = n * 2u;
    return 0;
}

/* ---- the aircraft ----------------------------------------------------------------------- */

static void grid_clear(world *w)
{
    if (w->row_end > w->row0)
        memset(w->cells + w->row0 * ROW_WORDS, 0, (size_t)(w->row_end - w->row0) * ROW_WORDS * sizeof *w->cells);
    w->row0 = w->row_end = 0;
    w->ncells = w->ngitems = w->neyes = 0;
}

/* A counting sort of the slots that count into the k cells in use: how many
 * are in cell c is counted at c + 2, so that the sums leave its start at
 * c + 1, which moves on to its end, the start of the next, as the slots are
 * put in, in their order. */
static void sort_in(const world *w, uint32_t *start, uint32_t *items, uint32_t k, unsigned flags)
{
    uint32_t s, i;
    memset(start, 0, (k + 2u) * sizeof *start);
    for (s = 0; s < w->used; s++)
        if (w->phave[s] && (flags == 0 || (w->e[s].flags & flags)))
            start[w->gcell[s] + 2u]++;
    for (i = 2; i < k + 2u; i++)
        start[i] += start[i - 1u];
    for (s = 0; s < w->used; s++)
        if (w->phave[s] && (flags == 0 || (w->e[s].flags & flags)))
            items[start[w->gcell[s] + 1u]++] = s;
}

/* Without memory the grid is empty until the next round. */
void world_grid_build(world *w)
{
    uint32_t s, n = 0, eyes = 0, k, i;
    grid_clear(w);
    for (s = 0; s < w->used; s++) {
        uint32_t cell, row;
        if (!w->phave[s])
            continue;
        if (w->cells == NULL && (w->cells = calloc(WORLD_LAT_CELLS * ROW_WORDS, sizeof *w->cells)) == NULL)
            return;
        cell = world_cell_of(w->plat[s], w->plon[s]);
        row = cell / WORLD_LON_CELLS;
        if (n == 0 || row < w->row0)
            w->row0 = row;
        if (row >= w->row_end)
            w->row_end = row + 1u;
        w->cells[cell / 64u].used |= (uint64_t)1 << (cell % 64u);
        w->gcell[s] = cell;
        n++;
        eyes += (w->e[s].flags & (WE_V2 | WE_FSD)) != 0;
    }
    if (n == 0)
        return;
    for (i = w->row0 * ROW_WORDS, k = 0; i < w->row_end * ROW_WORDS; i++) {
        w->cells[i].first = k;
        if (w->cells[i].used != 0)
            k += bits_set(w->cells[i].used);
    }
    if (fit(&w->cell_start, &w->cell_cap, k + 2u) != 0 || fit(&w->gitems, &w->gitems_cap, n) != 0 ||
        (eyes > 0 && (fit(&w->eye_start, &w->eye_cap, k + 2u) != 0 || fit(&w->eyes, &w->eyes_cap, eyes) != 0)))
        return; /* the marks stay until the next clear; without numbers nobody looks at them */
    w->ncells = k;
    w->ngitems = n;
    w->neyes = eyes;
    for (s = 0; s < w->used; s++)
        if (w->phave[s])
            w->gcell[s] = cell_number(w, w->gcell[s]);
    sort_in(w, w->cell_start, w->gitems, k, 0);
    if (eyes > 0)
        sort_in(w, w->eye_start, w->eyes, k, WE_V2 | WE_FSD);
}

uint32_t world_grid_pop(const world *w, uint32_t s)
{
    if (w->ngitems == 0 || !w->phave[s])
        return 0;
    return w->cell_start[w->gcell[s] + 1u] - w->cell_start[w->gcell[s]];
}

uint32_t world_grid_eyes(const world *w, uint32_t s)
{
    if (w->neyes == 0 || !w->phave[s])
        return 0;
    return w->eye_start[w->gcell[s] + 1u] - w->eye_start[w->gcell[s]];
}

/* The runs of cells in use that a span covers, row by row: of each row the
 * columns from o0 on, then those on the other side of the date line. Each
 * is the cells numbered *k0 up to, not including, *k1. */
typedef struct {
    uint32_t row, row_end, o0, ospan;
    int wrapped;
} span_iter;

static void span_first(const world *w, const world_span *sp, span_iter *it)
{
    it->row = sp->a0 > w->row0 ? sp->a0 : w->row0;
    it->row_end = sp->a1 < w->row_end ? sp->a1 + 1u : w->row_end;
    it->o0 = sp->o0;
    it->ospan = sp->ospan;
    it->wrapped = 0;
}

static int span_next(const world *w, span_iter *it, uint32_t *k0, uint32_t *k1)
{
    uint32_t a, last;
    if (it->row >= it->row_end)
        return 0;
    a = it->row * WORLD_LON_CELLS;
    if (it->wrapped) {
        *k0 = w->cells[a / 64u].first;
        last = a + it->o0 + it->ospan - WORLD_LON_CELLS - 1u;
    } else {
        *k0 = cell_number(w, a + it->o0);
        last = a + (it->o0 + it->ospan < WORLD_LON_CELLS ? it->o0 + it->ospan : WORLD_LON_CELLS) - 1u;
    }
    *k1 = cell_number(w, last) + (uint32_t)cell_used(w, last);
    it->wrapped = !it->wrapped && it->o0 + it->ospan > WORLD_LON_CELLS;
    it->row += !it->wrapped;
    return 1;
}

static size_t each_in(const world *w, const uint32_t *start, const uint32_t *items, uint32_t lat, uint32_t lon, uint32_t radius_cm,
                      void (*fn)(void *ud, uint32_t slot), void *ud)
{
    world_span sp;
    span_iter it;
    uint32_t k0, k1, j;
    size_t count = 0;
    world_grid_span(lat, lon, radius_cm, &sp);
    for (span_first(w, &sp, &it); span_next(w, &it, &k0, &k1);) {
        for (j = start[k0]; j < start[k1]; j++)
            fn(ud, items[j]);
        count += start[k1] - start[k0];
    }
    return count;
}

/* Calls fn for every slot in the cells that cover radius_cm around a point. */
size_t world_grid_each(const world *w, uint32_t lat, uint32_t lon, uint32_t radius_cm,
                       void (*fn)(void *ud, uint32_t slot), void *ud)
{
    return w->ngitems == 0 ? 0 : each_in(w, w->cell_start, w->gitems, lat, lon, radius_cm, fn, ud);
}

size_t world_grid_each_eye(const world *w, uint32_t lat, uint32_t lon, uint32_t radius_cm,
                           void (*fn)(void *ud, uint32_t slot), void *ud)
{
    return w->neyes == 0 ? 0 : each_in(w, w->eye_start, w->eyes, lat, lon, radius_cm, fn, ud);
}

/* ---- the scopes ------------------------------------------------------------------------- */

/* Index the scopes of the round by cell (loop thread, after the grid): an
 * entity then checks only those listed in its own cell instead of every
 * scope on the network. The lists are of the cells in use; whoever comes
 * into another cell before the next round (a newcomer, a jump) looks
 * through the spans, which has the same result in the same order. */
void world_scopes_build(world *w)
{
    uint32_t i, k, k0, k1, *start;
    uint64_t n = 0;
    span_iter it;
    w->nsspans = w->nsitems = 0;
    for (i = 0; i < w->natc; i++) {
        const world_ent *e = &w->e[w->atc[i]];
        uint32_t r = world_reach(w, e, e->scope.range_cm);
        if (w->nsspans + e->nvis + 1u > w->sspans_cap) {
            uint32_t ncap = (w->nsspans + e->nvis + 1u) * 2u;
            world_sspan *ns = realloc(w->sspans, ncap * sizeof *ns);
            if (ns == NULL) {
                w->nsspans = 0; /* no index: no scope sees anything this round */
                return;
            }
            w->sspans = ns;
            w->sspans_cap = ncap;
        }
        for (k = 0; k <= e->nvis; k++) {
            world_sspan *ss = &w->sspans[w->nsspans++];
            ss->at = w->atc[i];
            world_grid_span(k == 0 ? w->plat[ss->at] : e->vis_lat[k - 1u], k == 0 ? w->plon[ss->at] : e->vis_lon[k - 1u],
                            r, &ss->sp);
        }
    }
    if (w->nsspans == 0 || w->ncells == 0)
        return;
    if (fit(&w->scell_start, &w->scell_cap, w->ncells + 2u) != 0) {
        w->nsspans = 0;
        return;
    }
    start = w->scell_start; /* sorted like the slots above */
    memset(start, 0, (w->ncells + 2u) * sizeof *start);
    for (i = 0; i < w->nsspans; i++)
        for (span_first(w, &w->sspans[i].sp, &it); span_next(w, &it, &k0, &k1); n += k1 - k0)
            for (k = k0; k < k1; k++)
                start[k + 2u]++;
    if (n > UINT32_MAX / 2u || fit(&w->sitems, &w->sitems_cap, (uint32_t)n) != 0) {
        w->nsspans = 0;
        return;
    }
    w->nsitems = (uint32_t)n;
    for (k = 2; k < w->ncells + 2u; k++)
        start[k] += start[k - 1u];
    for (i = 0; i < w->nsspans; i++)
        for (span_first(w, &w->sspans[i].sp, &it); span_next(w, &it, &k0, &k1);)
            for (k = k0; k < k1; k++)
                w->sitems[start[k + 1u]++] = w->sspans[i].at;
}

void world_scopes_at(const world *w, uint32_t cell, world_scopes *it)
{
    it->list = NULL;
    it->cell = cell;
    it->i = 0;
    it->n = w->nsspans;
    if (w->nsspans > 0 && w->ncells > 0 && cell_used(w, cell)) {
        uint32_t k = cell_number(w, cell);
        it->list = w->sitems;
        it->i = w->scell_start[k];
        it->n = w->scell_start[k + 1u];
    }
}

uint32_t world_scopes_search(const world *w, world_scopes *it)
{
    while (it->i < it->n) {
        const world_sspan *ss = &w->sspans[it->i++];
        uint32_t row = it->cell / WORLD_LON_CELLS, o = it->cell % WORLD_LON_CELLS;
        if (row >= ss->sp.a0 && row <= ss->sp.a1 && (o - ss->sp.o0) % WORLD_LON_CELLS < ss->sp.ospan)
            return ss->at;
    }
    return WORLD_NONE;
}
