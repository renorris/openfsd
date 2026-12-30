/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* See world_ref.h. The pass is the server's own file, compiled once more
 * under other names, with only the index another one. */
#include <stdlib.h>
#include <string.h>

/* what interest.c defines */
#define world_clock_us ref_clock_us
#define world_hyst ref_hyst
#define world_reach ref_reach
#define world_prio ref_prio
#define world_pass ref_pass
#define world_pass_step ref_pass_step
#define world_round_done ref_round_done
#define world_step_tables ref_step_tables
#define world_each_change ref_each_change
#define world_each_demand_change ref_each_demand_change
/* what it uses of grid.c */
#define world_grid_build ref_grid_build
#define world_grid_pop ref_grid_pop
#define world_grid_eyes ref_grid_eyes
#define world_grid_each ref_grid_each
#define world_grid_each_eye ref_grid_each_eye
#define world_scopes_build ref_scopes_build
#define world_scopes_at ref_scopes_at
#include "world/interest.c"

#include "world_ref.h"

static uint32_t cell_start[WORLD_CELLS + 1u], scell_start[WORLD_CELLS + 1u];
static uint32_t *items, *sitems;

/* Counts at c + 1 into starts at c, and room for all. */
static uint32_t *sums(uint32_t *start, uint32_t *old)
{
    uint32_t c, *p;
    for (c = 0; c < WORLD_CELLS; c++)
        start[c + 1u] += start[c];
    p = realloc(old, ((size_t)start[WORLD_CELLS] + 1u) * sizeof *p);
    if (p == NULL)
        abort();
    return p;
}

/* Filling moved each start to its end. */
static void back(uint32_t *start)
{
    memmove(start + 1, start, WORLD_CELLS * sizeof *start);
    start[0] = 0;
}

void ref_grid_build(world *w)
{
    uint32_t s;
    memset(cell_start, 0, sizeof cell_start);
    for (s = 0; s < w->used; s++)
        if (w->phave[s])
            cell_start[world_cell_of(w->plat[s], w->plon[s]) + 1u]++;
    items = sums(cell_start, items);
    for (s = 0; s < w->used; s++)
        if (w->phave[s])
            items[cell_start[world_cell_of(w->plat[s], w->plon[s])]++] = s;
    back(cell_start);
}

static void scope_cells(const world *w, uint32_t at, int place)
{
    const world_ent *e = &w->e[at];
    uint32_t k, a, i;
    for (k = 0; k <= e->nvis; k++) {
        world_span sp;
        world_grid_span(k == 0 ? w->plat[at] : e->vis_lat[k - 1u], k == 0 ? w->plon[at] : e->vis_lon[k - 1u],
                        ref_reach(w, e, e->scope.range_cm), &sp);
        for (a = sp.a0; a <= sp.a1; a++)
            for (i = 0; i < sp.ospan; i++) {
                uint32_t cell = a * WORLD_LON_CELLS + (sp.o0 + i) % WORLD_LON_CELLS;
                if (place)
                    sitems[scell_start[cell]++] = at;
                else
                    scell_start[cell + 1u]++;
            }
    }
}

void ref_scopes_build(world *w)
{
    uint32_t i;
    memset(scell_start, 0, sizeof scell_start);
    for (i = 0; i < w->natc; i++)
        scope_cells(w, w->atc[i], 0);
    sitems = sums(scell_start, sitems);
    for (i = 0; i < w->natc; i++)
        scope_cells(w, w->atc[i], 1);
    back(scell_start);
}

const uint32_t *ref_cell(uint32_t cell, uint32_t *n)
{
    *n = cell_start[cell + 1u] - cell_start[cell];
    return items + cell_start[cell];
}

const uint32_t *ref_cell_scopes(uint32_t cell, uint32_t *n)
{
    *n = scell_start[cell + 1u] - scell_start[cell];
    return sitems + scell_start[cell];
}

/* Only right after the build: the position may be a newer one later. */
uint32_t ref_grid_pop(const world *w, uint32_t slot)
{
    uint32_t n = 0;
    if (w->phave[slot])
        (void)ref_cell(world_cell_of(w->plat[slot], w->plon[slot]), &n);
    return n;
}

uint32_t ref_grid_eyes(const world *w, uint32_t slot)
{
    uint32_t n = 0, i, eyes = 0;
    if (w->phave[slot]) {
        const uint32_t *p = ref_cell(world_cell_of(w->plat[slot], w->plon[slot]), &n);
        for (i = 0; i < n; i++)
            eyes += (w->e[p[i]].flags & (WE_V2 | WE_FSD)) != 0;
    }
    return eyes;
}

/* Everybody, as the search was before there was a list of observers: near_visit leaves the others out itself. */
size_t ref_grid_each_eye(const world *w, uint32_t lat, uint32_t lon, uint32_t radius_cm,
                         void (*fn)(void *ud, uint32_t slot), void *ud)
{
    return ref_grid_each(w, lat, lon, radius_cm, fn, ud);
}

size_t ref_grid_each(const world *w, uint32_t lat, uint32_t lon, uint32_t radius_cm,
                     void (*fn)(void *ud, uint32_t slot), void *ud)
{
    world_span sp;
    uint32_t a, i, j, n;
    size_t count = 0;
    (void)w;
    world_grid_span(lat, lon, radius_cm, &sp);
    for (a = sp.a0; a <= sp.a1; a++)
        for (i = 0; i < sp.ospan; i++) {
            const uint32_t *p = ref_cell(a * WORLD_LON_CELLS + (sp.o0 + i) % WORLD_LON_CELLS, &n);
            for (j = 0; j < n; j++)
                fn(ud, p[j]);
            count += n;
        }
    return count;
}

void ref_scopes_at(const world *w, uint32_t cell, world_scopes *it)
{
    (void)w;
    it->list = sitems;
    it->cell = cell;
    it->i = scell_start[cell];
    it->n = scell_start[cell + 1u];
}
