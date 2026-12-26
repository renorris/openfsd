/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* WAV files in place of devices, at the speed of real ones: for tests, and
 * for trying voice on a computer without a microphone. "file:PATH", with %XX
 * for characters an id may not have (a blank is %20). Runs on the device
 * thread only: opening one may take a while, but while sound runs nothing
 * here waits for the disk (wavout.h). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio/backend.h"
#include "audio/paced.h"
#include "audio/wavout.h"
#include "core/thread.h"

#define FILE_MAX (64u * 1024u * 1024u)  /* of a microphone file: 5 minutes at 48 kHz, stereo, 32 bits */
#define HEAD 44u

typedef struct {
    audio_stream stream;
    audio_port *port;
    paced pace;
    float *in;                /* the microphone's file, mono */
    size_t n, at;
    wavout *out;
} file_dev;

static uint32_t rd(const uint8_t *p, size_t n)
{
    uint32_t v = 0;
    while (n-- > 0)
        v = v << 8 | p[n];
    return v;
}

static int hex(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* The path in "file:PATH"; -1 when that is none. */
static int path_of(const char *id, char *out, size_t cap)
{
    size_t n = 0;
    if (strncmp(id, "file:", 5) != 0 || id[5] == '\0')
        return -1;
    for (id += 5; *id != '\0'; id++) {
        int c = (unsigned char)*id;
        if (c == '%') {
            int hi = hex(id[1]), lo = hi < 0 ? -1 : hex(id[2]);
            if (lo < 0 || hi * 16 + lo == 0)
                return -1;
            c = hi * 16 + lo;
            id += 2;
        }
        if (n + 1 >= cap)
            return -1;
        out[n++] = (char)(unsigned char)c;
    }
    out[n] = '\0';
    return 0;
}

static float sample(const uint8_t *p, unsigned bits, int is_float)
{
    uint32_t u = rd(p, bits / 8u);
    if (is_float) {
        float f;
        memcpy(&f, &u, sizeof f);
        return f >= -1.0f && f <= 1.0f ? f : 0.0f;
    }
    u <<= 32u - bits;
    /* two's complement without a signed overflow */
    return (float)((double)(u ^ 0x80000000u) / 2147483648.0 - 1.0);
}

/* The samples of a WAV file, mono. NULL with a reason. */
static float *wav_read(const uint8_t *b, size_t len, size_t *count, const char **bad)
{
    size_t at = 12, frames, i;
    unsigned kind = 0, ch = 0, bits = 0, frame = 0;
    uint32_t rate = 0;
    float *out;
    *bad = "it is not a WAV file";
    if (len < HEAD || memcmp(b, "RIFF", 4) != 0 || memcmp(b + 8, "WAVE", 4) != 0)
        return NULL;
    for (;;) {
        size_t size;
        if (len - at < 8)
            return NULL;
        size = rd(b + at + 4, 4);
        if (memcmp(b + at, "data", 4) == 0) {
            at += 8;
            if (size > len - at)
                size = len - at; /* cut off, or still being written */
            len = size;
            break;
        }
        if (size > len - at - 8)
            return NULL;
        if (memcmp(b + at, "fmt ", 4) == 0 && size >= 16) {
            const uint8_t *f = b + at + 8;
            kind = rd(f, 2);
            ch = rd(f + 2, 2);
            rate = rd(f + 4, 4);
            frame = rd(f + 12, 2);
            bits = rd(f + 14, 2);
            if (kind == 0xfffe && size >= 26)
                kind = rd(f + 24, 2);
        }
        at += 8 + size;
        if ((size & 1) != 0 && at < len)
            at++;
    }
    *bad = "the file must be 48 kHz with 16, 24 or 32 bits";
    if (rate != AUDIO_RATE || ch == 0 || ch > 32 || frame != ch * bits / 8 ||
        !((kind == 1 && (bits == 16 || bits == 24 || bits == 32)) || (kind == 3 && bits == 32)))
        return NULL;
    *bad = "the file has no sound in it";
    frames = len / frame;
    if (frames == 0)
        return NULL;
    *bad = "out of memory";
    out = malloc(frames * sizeof *out);
    if (out == NULL)
        return NULL;
    for (i = 0; i < frames; i++) {
        float sum = 0.0f;
        unsigned c;
        for (c = 0; c < ch; c++)
            sum += sample(b + at + i * frame + c * bits / 8, bits, kind == 3);
        out[i] = sum / (float)ch;
    }
    *count = frames;
    return out;
}

static float *load(const char *path, size_t *count, const char **bad)
{
    FILE *f = file_open(path, "rb");
    uint8_t *b = NULL;
    float *pcm = NULL;
    long size;
    *bad = "the file cannot be read";
    if (f == NULL)
        return NULL;
    if (fseek(f, 0, SEEK_END) == 0 && (size = ftell(f)) > 0 && fseek(f, 0, SEEK_SET) == 0) {
        if ((unsigned long)size > FILE_MAX)
            *bad = "the file is too long";
        else if ((b = malloc((size_t)size)) != NULL && fread(b, 1, (size_t)size, f) == (size_t)size)
            pcm = wav_read(b, (size_t)size, count, bad);
    }
    free(b);
    fclose(f);
    return pcm;
}

static void dev_close(void *dev)
{
    file_dev *d = dev;
    wavout_close(d->out);
    free(d->in);
    free(d);
}

static audio_err dev_open(void *ctx, const audio_want *w, void **dev, audio_opened *out)
{
    char path[AUDIO_ID_MAX];
    const char *bad = "the file cannot be written", *base, *p;
    file_dev *d;
    (void)ctx;
    if (path_of(w->id, path, sizeof path) != 0)
        return AUDIO_ERR_GONE;
    d = calloc(1, sizeof *d);
    if (d == NULL)
        return AUDIO_ERR_OTHER;
    d->stream = w->stream;
    d->port = w->port;
    if (w->stream == AUDIO_INPUT)
        d->in = load(path, &d->n, &bad);
    else
        d->out = wavout_open(path);
    if (d->in == NULL && d->out == NULL) {
        free(d);
        audio_copy_name(out->detail, sizeof out->detail, bad, strlen(bad));
        return AUDIO_ERR_OTHER;
    }
    for (base = p = path; *p != '\0'; p++)
        if (*p == '/' || *p == '\\')
            base = p + 1;
    audio_copy_name(out->name, sizeof out->name, base, strlen(base));
    paced_start(&d->pace, w->block, w->now_us);
    out->latency_us = paced_latency_us(&d->pace);
    *dev = d;
    return AUDIO_OK;
}

static uint64_t dev_pump(void *dev, uint64_t now_us)
{
    file_dev *d = dev;
    float pcm[AUDIO_BLOCK_MAX];
    size_t n, i;
    while ((n = paced_due(&d->pace, now_us)) > 0) {
        if (d->in != NULL) {
            for (i = 0; i < n; i++) {
                pcm[i] = d->in[d->at];
                d->at = d->at + 1 < d->n ? d->at + 1 : 0;
            }
            audio_port_capture(d->port, pcm, n);
        } else {
            audio_port_play(d->port, pcm, n);
            wavout_put(d->out, pcm, n);
        }
    }
    return paced_next_us(&d->pace);
}

const audio_backend audio_backend_file = {"file", NULL, NULL, NULL, dev_open, dev_close, NULL, dev_pump};
