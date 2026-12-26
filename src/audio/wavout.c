/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "audio/wavout.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/thread.h"

#define RATE 48000u
#define HEAD 44u
#define RING (RATE * 2u * 10u)          /* ten seconds */
#define DATA_MAX 0x7ffff000u            /* over 6 hours; the file then stays as it is */

struct wavout {
    mutex_t m;
    cond_t c;                 /* there is more, or it is the end */
    thread_t t;
    int end;                  /* under m */
    size_t have;              /* bytes in the ring; under m */
    size_t in;                /* the caller's */
    size_t at;                /* from here on the writer's thread's */
    FILE *f;
    uint32_t bytes;           /* of samples written */
    uint32_t noted;           /* that the header says */
    int bad;                  /* the disk is full, or the like: no more */
    uint8_t ring[RING];
};

static void wr(uint8_t *p, uint32_t v, size_t n)
{
    for (; n > 0; n--, v >>= 8)
        *p++ = (uint8_t)v;
}

/* Writes the header for what is there so far and goes back to the end, so
 * that the file is good at any time, even when the program is ended. */
static int note_size(wavout *w)
{
    uint8_t h[HEAD];
    memcpy(h, "RIFF", 4);
    wr(h + 4, w->bytes + HEAD - 8, 4);
    memcpy(h + 8, "WAVEfmt ", 8);
    wr(h + 16, 16, 4);
    wr(h + 20, 1, 2);             /* PCM */
    wr(h + 22, 1, 2);             /* mono */
    wr(h + 24, RATE, 4);
    wr(h + 28, RATE * 2, 4);
    wr(h + 32, 2, 2);
    wr(h + 34, 16, 2);
    memcpy(h + 36, "data", 4);
    wr(h + 40, w->bytes, 4);
    w->noted = w->bytes;
    return fseek(w->f, 0, SEEK_SET) == 0 && fwrite(h, 1, HEAD, w->f) == HEAD && fseek(w->f, 0, SEEK_END) == 0 && fflush(w->f) == 0 ? 0 : -1;
}

static void writer(void *arg)
{
    wavout *w = arg;
    mutex_lock(&w->m);
    for (;;) {
        size_t n;
        while (w->have == 0 && !w->end)
            cond_wait(&w->c, &w->m);
        if (w->have == 0)
            break;
        n = w->have < RING - w->at ? w->have : RING - w->at;
        mutex_unlock(&w->m);
        /* nobody touches these bytes until they are given back below */
        if (!w->bad && w->bytes <= DATA_MAX - n) {
            if (fwrite(w->ring + w->at, 1, n, w->f) == n)
                w->bytes += (uint32_t)n;
            else
                w->bad = 1;
            if (w->bytes - w->noted >= RATE * 2u)
                (void)note_size(w);
        }
        w->at = (w->at + n) % RING;
        mutex_lock(&w->m);
        w->have -= n;
    }
    mutex_unlock(&w->m);
}

wavout *wavout_open(const char *path)
{
    wavout *w = malloc(sizeof *w);
    if (w == NULL)
        return NULL;
    memset(w, 0, offsetof(wavout, ring));
    w->f = file_open(path, "wb");
    if (w->f == NULL) {
        free(w);
        return NULL;
    }
    mutex_init(&w->m);
    cond_init(&w->c);
    if (note_size(w) != 0 || thread_start(&w->t, writer, w) != 0) {
        cond_destroy(&w->c);
        mutex_destroy(&w->m);
        fclose(w->f);
        free(w);
        return NULL;
    }
    return w;
}

void wavout_put(wavout *w, const float *pcm, size_t n)
{
    size_t room, i;
    mutex_lock(&w->m);
    room = (RING - w->have) / 2u;
    mutex_unlock(&w->m);
    if (n > room)
        n = room;
    for (i = 0; i < n; i++) {
        float x = pcm[i] >= -1.0f ? (pcm[i] <= 1.0f ? pcm[i] : 1.0f) : -1.0f; /* also what is no number */
        wr(w->ring + w->in, (uint32_t)(int32_t)(x * 32767.0f + (x < 0.0f ? -0.5f : 0.5f)), 2);
        w->in = (w->in + 2u) % RING;
    }
    if (n == 0)
        return;
    mutex_lock(&w->m);
    w->have += 2u * n;
    cond_signal(&w->c);
    mutex_unlock(&w->m);
}

void wavout_close(wavout *w)
{
    if (w == NULL)
        return;
    mutex_lock(&w->m);
    w->end = 1;
    cond_signal(&w->c);
    mutex_unlock(&w->m);
    thread_join(w->t);
    (void)note_size(w);
    fclose(w->f);
    cond_destroy(&w->c);
    mutex_destroy(&w->m);
    free(w);
}
