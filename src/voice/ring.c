/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "voice/ring.h"

#include <stdlib.h>
#include <string.h>

#define RING_MAX (1u << 20)

/* Each side reads its own end without ceremony and the other's with
 * acquire; the release in a32_store hands over what is between them. */

static int ends_init(voice_ends *e, uint32_t slots)
{
    memset(e, 0, sizeof *e);
    if (slots == 0 || slots > RING_MAX || (slots & (slots - 1u)) != 0)
        return -1;
    e->mask = slots - 1u;
    return 0;
}

static uint32_t filled(const voice_ends *e)
{
    /* tail first: head may move on meanwhile, tail (seen by the writer) too,
     * and neither makes the difference larger than the ring. */
    uint32_t tail = a32_load(&e->tail);
    return a32_load(&e->head) - tail;
}

int voice_ring_init(voice_ring *r, size_t record, uint32_t slots)
{
    memset(r, 0, sizeof *r);
    if (record == 0 || record > 65536u || ends_init(&r->at, slots) != 0)
        return -1;
    r->size = (record + 15u) & ~(size_t)15u;
    r->mem = calloc(slots, r->size);
    return r->mem != NULL ? 0 : -1;
}

void voice_ring_free(voice_ring *r)
{
    free(r->mem);
    memset(r, 0, sizeof *r);
}

void *voice_ring_reserve(voice_ring *r)
{
    if (filled(&r->at) > r->at.mask)
        return NULL;
    return r->mem + (size_t)(a32_load(&r->at.head) & r->at.mask) * r->size;
}

void voice_ring_commit(voice_ring *r)
{
    a32_store(&r->at.head, a32_load(&r->at.head) + 1u);
}

const void *voice_ring_front(const voice_ring *r)
{
    if (filled(&r->at) == 0)
        return NULL;
    return r->mem + (size_t)(a32_load(&r->at.tail) & r->at.mask) * r->size;
}

void voice_ring_drop(voice_ring *r)
{
    a32_store(&r->at.tail, a32_load(&r->at.tail) + 1u);
}

int voice_pcm_init(voice_pcm *r, uint32_t samples)
{
    memset(r, 0, sizeof *r);
    if (ends_init(&r->at, samples) != 0)
        return -1;
    r->mem = calloc(samples, sizeof *r->mem);
    return r->mem != NULL ? 0 : -1;
}

void voice_pcm_free(voice_pcm *r)
{
    free(r->mem);
    memset(r, 0, sizeof *r);
}

size_t voice_pcm_write(voice_pcm *r, const float *x, size_t n)
{
    uint32_t head = a32_load(&r->at.head), at = head & r->at.mask;
    size_t room = (size_t)r->at.mask + 1u - filled(&r->at), first;
    if (n > room)
        n = room;
    first = (size_t)r->at.mask + 1u - at;
    if (first > n)
        first = n;
    if (first > 0)
        memcpy(r->mem + at, x, first * sizeof *x);
    if (n > first)
        memcpy(r->mem, x + first, (n - first) * sizeof *x);
    a32_store(&r->at.head, head + (uint32_t)n);
    return n;
}

size_t voice_pcm_read(voice_pcm *r, float *x, size_t n)
{
    uint32_t tail = a32_load(&r->at.tail), at = tail & r->at.mask;
    size_t ready = filled(&r->at), first;
    if (n > ready)
        n = ready;
    if (x != NULL) {
        first = (size_t)r->at.mask + 1u - at;
        if (first > n)
            first = n;
        if (first > 0)
            memcpy(x, r->mem + at, first * sizeof *x);
        if (n > first)
            memcpy(x + first, r->mem, (n - first) * sizeof *x);
    }
    a32_store(&r->at.tail, tail + (uint32_t)n);
    return n;
}

size_t voice_pcm_ready(const voice_pcm *r)
{
    return filled(&r->at);
}
