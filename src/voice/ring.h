/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Rings between two threads: one writes, one reads, neither ever waits.
 * voice_ring carries records of one size (packets, events), voice_pcm carries
 * samples. Memory is taken once, in init.
 *
 * "Writer" and "reader" below are roles: which thread has one may change only
 * if the program itself orders the change (join, mutex). */
#ifndef OPENFSD_VOICE_RING_H
#define OPENFSD_VOICE_RING_H

#include <stddef.h>
#include <stdint.h>

#include "core/atomic.h"

/* head and tail count up and wrap; each on a cache line of its own. */
typedef struct {
    a32 head;                    /* written by the writer */
    unsigned char apart1[60];
    a32 tail;                    /* written by the reader */
    unsigned char apart2[60];
    uint32_t mask;
} voice_ends;

typedef struct {
    voice_ends at;
    size_t size;
    unsigned char *mem;
} voice_ring;

/* slots: a power of two up to 2^20. 0, or -1 (arguments, memory). */
int voice_ring_init(voice_ring *r, size_t record, uint32_t slots);
void voice_ring_free(voice_ring *r);

/* Writer: the next record to fill, aligned for any type; NULL: full. It
 * belongs to the reader after voice_ring_commit, and is reused as it is. */
void *voice_ring_reserve(voice_ring *r);
void voice_ring_commit(voice_ring *r);
/* Reader: the oldest record; NULL: empty. Gone after voice_ring_drop. */
const void *voice_ring_front(const voice_ring *r);
void voice_ring_drop(voice_ring *r);

typedef struct {
    voice_ends at;
    float *mem;
} voice_pcm;

/* samples: a power of two up to 2^20. */
int voice_pcm_init(voice_pcm *r, uint32_t samples);
void voice_pcm_free(voice_pcm *r);
/* Writer: takes what fits, says how much. */
size_t voice_pcm_write(voice_pcm *r, const float *x, size_t n);
/* Reader: gives what is there, at most n; x NULL throws it away. */
size_t voice_pcm_read(voice_pcm *r, float *x, size_t n);
size_t voice_pcm_ready(const voice_pcm *r);

#endif
