/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What must be true of every aircraft of a sweatbox after every step. */
#ifndef OPENFSD_TEST_SBX_CHECK_H
#define OPENFSD_TEST_SBX_CHECK_H

#include "sweatbox/internal.h"

typedef struct {
    uint32_t id, jumps;
    sbx_ac was;
    double tas;          /* through the air */
    int blown;           /* it felt a wind */
    double s;            /* along its way */
    const way *way;
    double still_s;      /* seconds without moving although nothing stops it */
    double idle_s;       /* seconds without moving while nobody says that it waits */
    double round, round_s; /* degrees it has turned the same way on the ground, and the feet since it last did */
    sbx_pt round_at;       /* where that began */
    double air_s;        /* it takes too long to get into the pattern: said already */
} sbx_seen;

typedef struct {
    sbx_seen v[SBX_SIM_MAX_AIRCRAFT];
    size_t n;
    unsigned bad;        /* violations so far */
    unsigned circles;    /* turns on the ground that led back to where they began: only for a way that asks for one */
    char first[900];     /* the first one */
    double most_turn, most_decel, most_vs;
} sbx_check;

void sbx_check_init(sbx_check *k);
void sbx_check_step(sbx_check *k, sbx_sim *s); /* after each sbx_sim_step */
/* What is said about an aircraft: also true right after a command, before any step. */
void sbx_check_text(sbx_check *k, const sbx_sim *s, uint32_t id);

#endif
