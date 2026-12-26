/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Listening aid for src/voice/radiofx.c: a WAV file in, the same as a radio
 * gives it out.
 *
 *   fxdemo [options] IN.wav OUT.wav        "-" is stdin or stdout
 *     -m off|vhf|hf|hfsq  mode (vhf)
 *     -s DB[:DB]          signal-to-noise ratio, or from the first to the second
 *     -q Q[:Q]            the same as the byte of the wire, 26..255 (255)
 *     -2 FILE             a second station, with its -S DB (40) and -D MS (0), when it starts
 *     -k KEY, -K KEY      the first and the second station's key (0: none)
 *     -l MS               before the transmission (300)
 *     -t MS               after it (700)
 *     -r SEED             another noise (1)
 *
 * WAV: 48 kHz, mono, 16 bits. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "voice/radiofx.h"

#define WAV_MAX (64u * 1024u * 1024u)

typedef struct {
    float *x;
    size_t n;
} sound;

static unsigned long le(const unsigned char *p, int bytes)
{
    unsigned long v = 0;
    while (bytes-- > 0)
        v = v << 8 | p[bytes];
    return v;
}

static int parse(const unsigned char *b, size_t n, sound *out)
{
    size_t at = 12, i;
    int format = 0;
    if (n < 12 || memcmp(b, "RIFF", 4) != 0 || memcmp(b + 8, "WAVE", 4) != 0)
        return -1;
    while (n - at >= 8) {
        const unsigned char *p = b + at + 8;
        size_t size = le(b + at + 4, 4), left = n - at - 8;
        if (memcmp(b + at, "fmt ", 4) == 0 && size >= 16 && left >= 16)
            format = le(p + 2, 2) == 1 && le(p + 4, 4) == VOICE_FX_RATE && le(p + 14, 2) == 16;
        if (memcmp(b + at, "data", 4) == 0) {
            if (!format)
                return -1;
            out->n = (size < left ? size : left) / 2; /* a pipe's size may be a guess */
            out->x = malloc((out->n + 1) * sizeof *out->x);
            if (out->x == NULL)
                return -1;
            for (i = 0; i < out->n; i++) {
                long v = (long)le(p + 2 * i, 2);
                out->x[i] = (float)(v > 32767 ? v - 65536 : v) / 32768.0f;
            }
            return 0;
        }
        if (size + (size & 1) > left)
            return -1;
        at += 8 + size + (size & 1);
    }
    return -1;
}

static int load(const char *path, sound *out)
{
    FILE *f = strcmp(path, "-") == 0 ? stdin : fopen(path, "rb");
    unsigned char *b = malloc(WAV_MAX);
    size_t n;
    int rc = -1;
    if (f != NULL && b != NULL) {
        n = fread(b, 1, WAV_MAX, f);
        rc = parse(b, n, out);
    }
    if (rc != 0)
        fprintf(stderr, "fxdemo: %s: no WAV file with 48 kHz, mono, 16 bits\n", path);
    if (f != NULL && f != stdin)
        fclose(f);
    free(b);
    return rc;
}

static void put(unsigned char *p, unsigned long v, int bytes)
{
    for (; bytes > 0; bytes--, v >>= 8)
        *p++ = (unsigned char)(v & 0xff);
}

static int save(const char *path, const float *x, size_t n)
{
    FILE *f = strcmp(path, "-") == 0 ? stdout : fopen(path, "wb");
    unsigned char h[44], s[2];
    size_t i;
    int bad;
    if (f == NULL) {
        fprintf(stderr, "fxdemo: cannot write %s\n", path);
        return -1;
    }
    memcpy(h, "RIFF....WAVEfmt ", 16);
    put(h + 4, (unsigned long)(36 + 2 * n), 4);
    put(h + 16, 16, 4);
    put(h + 20, 1, 2);
    put(h + 22, 1, 2);
    put(h + 24, VOICE_FX_RATE, 4);
    put(h + 28, VOICE_FX_RATE * 2, 4);
    put(h + 32, 2, 2);
    put(h + 34, 16, 2);
    memcpy(h + 36, "data", 4);
    put(h + 40, (unsigned long)(2 * n), 4);
    fwrite(h, 1, sizeof h, f);
    for (i = 0; i < n; i++) {
        long v = lroundf(x[i] * 32767.0f);
        put(s, (unsigned long)(v < 0 ? v + 65536 : v), 2);
        fwrite(s, 1, 2, f);
    }
    bad = ferror(f);
    if (f != stdout ? fclose(f) != 0 : fflush(f) != 0)
        bad = 1;
    return bad ? -1 : 0;
}

static float quality_of(float db)
{
    return (float)VOICE_FX_Q_EDGE + (db - VOICE_FX_SNR_EDGE) * (float)(255u - VOICE_FX_Q_EDGE) /
           (VOICE_FX_SNR_CLEAN - VOICE_FX_SNR_EDGE);
}

static uint8_t byte_of(float q)
{
    return q <= 26.0f ? 26 : q >= 255.0f ? 255 : (uint8_t)(q + 0.5f);
}

static void range(const char *arg, float *from, float *to)
{
    char *end;
    *from = *to = (float)strtod(arg, &end);
    if (*end == ':')
        *to = (float)strtod(end + 1, NULL);
}

static size_t samples(const char *ms)
{
    long v = strtol(ms, NULL, 10);
    return v < 0 || v > 600000 ? 0 : (size_t)v * (VOICE_FX_RATE / 1000u);
}

/* A block of one station's sound; 0 when it does not transmit. The last
 * block is filled up with silence. */
static int block(const sound *s, size_t start, size_t at, float *pcm)
{
    size_t i;
    if (at + VOICE_FX_BLOCK_MAX <= start || at >= start + s->n)
        return 0;
    for (i = 0; i < VOICE_FX_BLOCK_MAX; i++)
        pcm[i] = at + i >= start && at + i < start + s->n ? s->x[at + i - start] : 0.0f;
    return 1;
}

int main(int argc, char **argv)
{
    static voice_fx fx;
    voice_fx_mode mode = VOICE_FX_VHF;
    float q0 = 255.0f, q1 = 255.0f, second_q = 255.0f, pcm[VOICE_FX_BLOCK_MAX], *out;
    size_t lead = samples("300"), trail = samples("700"), delay = 0, end, total, at;
    unsigned long seed = 1, key = 0, second_key = 0;
    const char *second = NULL;
    sound a = {NULL, 0}, b = {NULL, 0};
    int i = 1, rc;

    for (; i + 1 < argc && argv[i][0] == '-' && argv[i][1] != '\0' && argv[i][2] == '\0'; i += 2) {
        const char *v = argv[i + 1];
        switch (argv[i][1]) {
        case 'm':
            mode = strcmp(v, "off") == 0 ? VOICE_FX_OFF : strcmp(v, "hf") == 0 ? VOICE_FX_HF
                 : strcmp(v, "hfsq") == 0 ? VOICE_FX_HF_SQUELCH : VOICE_FX_VHF;
            break;
        case 's':
            range(v, &q0, &q1);
            q0 = quality_of(q0);
            q1 = quality_of(q1);
            break;
        case 'q': range(v, &q0, &q1); break;
        case '2': second = v; break;
        case 'S': second_q = quality_of((float)strtod(v, NULL)); break;
        case 'D': delay = samples(v); break;
        case 'k': key = strtoul(v, NULL, 10); break;
        case 'K': second_key = strtoul(v, NULL, 10); break;
        case 'l': lead = samples(v); break;
        case 't': trail = samples(v); break;
        case 'r': seed = strtoul(v, NULL, 10); break;
        default: i = argc; break;
        }
    }
    if (argc - i != 2) {
        fprintf(stderr, "usage: fxdemo [-m off|vhf|hf|hfsq] [-s DB[:DB] | -q Q[:Q]] [-2 FILE [-S DB] [-D MS]]\n"
                        "              [-k KEY] [-K KEY] [-l MS] [-t MS] [-r SEED] IN.wav OUT.wav\n");
        return 2;
    }
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (load(argv[i], &a) != 0 || (second != NULL && load(second, &b) != 0))
        return 1;
    end = lead + a.n;
    if (lead + delay + b.n > end)
        end = lead + delay + b.n;
    total = (end + trail + VOICE_FX_BLOCK_MAX - 1) / VOICE_FX_BLOCK_MAX * VOICE_FX_BLOCK_MAX;
    out = malloc((total + 1) * sizeof *out);
    if (out == NULL)
        return 1;
    voice_fx_init(&fx, mode, (uint32_t)seed);
    for (at = 0; at < total; at += VOICE_FX_BLOCK_MAX) {
        voice_fx_begin(&fx, VOICE_FX_BLOCK_MAX);
        if (block(&a, lead, at, pcm)) {
            float part = at > lead ? (float)(at - lead) / (float)a.n : 0.0f;
            voice_fx_add_from(&fx, pcm, byte_of(q0 + (q1 - q0) * part), 1.0f, key);
        }
        if (block(&b, lead + delay, at, pcm))
            voice_fx_add_from(&fx, pcm, byte_of(second_q), 1.0f, second_key);
        voice_fx_end(&fx, out + at);
    }
    rc = save(argv[i + 1], out, total);
    free(a.x);
    free(b.x);
    free(out);
    return rc == 0 ? 0 : 1;
}
