/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The speed of a sound card for devices that have none: how many samples are
 * due by now. Private to dev_null.c and dev_file.c. */
#ifndef OPENFSD_AUDIO_PACED_H
#define OPENFSD_AUDIO_PACED_H

#include <stddef.h>
#include <stdint.h>

#include "audio/audio.h"

typedef struct {
    uint64_t start_us;
    uint64_t done;            /* samples since then */
    uint32_t block;
} paced;

static inline void paced_start(paced *p, uint32_t block, uint64_t now_us)
{
    p->start_us = now_us;
    p->done = 0;
    p->block = block > AUDIO_BLOCK_MAX ? AUDIO_BLOCK_MAX : block;
}

static inline uint32_t paced_latency_us(const paced *p) { return (uint32_t)((uint64_t)p->block * 1000000u / AUDIO_RATE); }

static inline uint64_t paced_next_us(const paced *p)
{
    return p->start_us + ((p->done + p->block) * 1000000u + AUDIO_RATE - 1) / AUDIO_RATE;
}

/* The samples of the next block when its time has come, else 0. Whoever is
 * more than a fifth of a second late has lost what is older, as with a card. */
static inline size_t paced_due(paced *p, uint64_t now_us)
{
    uint64_t next = paced_next_us(p);
    if (now_us < next)
        return 0;
    if (now_us - next > 200000u)
        paced_start(p, p->block, now_us - paced_latency_us(p)); /* one block is due */
    p->done += p->block;
    return p->block;
}

#endif
