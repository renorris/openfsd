/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The interest pass on a plain index: a list for each of the grid's cells,
 * empty or not, filled anew from end to end. What src/world/grid.c has to
 * agree with (test_world_grid.c). There is one index, of the world that
 * built it last. */
#ifndef OPENFSD_TEST_WORLD_REF_H
#define OPENFSD_TEST_WORLD_REF_H

#include "world/internal.h"

/* src/world/interest.c with this index in the place of grid.c's. */
void ref_pass(world *w, fjpool *pool, uint32_t now);
void ref_pass_step(world *w, fjpool *pool, uint32_t now, uint32_t period_ms);

/* The index, for the positions and scopes w has. */
void ref_grid_build(world *w);
void ref_scopes_build(world *w);
/* The slots in a cell and the scopes that reach into it. */
const uint32_t *ref_cell(uint32_t cell, uint32_t *n);
const uint32_t *ref_cell_scopes(uint32_t cell, uint32_t *n);
uint32_t ref_grid_pop(const world *w, uint32_t slot);
uint32_t ref_grid_eyes(const world *w, uint32_t slot);
size_t ref_grid_each(const world *w, uint32_t lat, uint32_t lon, uint32_t radius_cm,
                     void (*fn)(void *ud, uint32_t slot), void *ud);
void ref_scopes_at(const world *w, uint32_t cell, world_scopes *it);

#endif
