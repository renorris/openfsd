/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* One transmission being heard: jitter buffer, decoder and the samples that
 * were decoded and not yet asked for. */
#ifndef OPENFSD_VOICE_STREAM_H
#define OPENFSD_VOICE_STREAM_H

#include "voice/codec.h"
#include "voice/dsp.h"
#include "voice/jitter.h"

typedef struct {
    voice_decoder *dec;
    voice_jitter jb;
    uint32_t tx;
    uint64_t key;                    /* who transmits, as voice_fx is told; 0: not chosen yet */
    uint8_t live;
    uint8_t sounding;                /* its first frame is being played, or was */
    uint8_t settle;                  /* frames until a decoder that joined in the middle is right */
    uint8_t flags, nheard;           /* of the frame played last */
    voice_heard heard[VOICE_HEARD_MAX];
    int64_t heard_at;                /* when that arrived */
    uint32_t on;                     /* radios on which its beginning was told */
    uint8_t nadded;                  /* radios it was heard on in the last block */
    voice_heard added[VOICE_HEARD_MAX];
    float vol, loud;
    voice_guard guard;
    int32_t dry_us;                  /* since there was sound in a packet */
    uint32_t concealed_ms;
    uint32_t have, at;               /* samples in pcm, and used of them */
    float pcm[VOICE_FRAME + VOICE_CUT];
} voice_stream;

int voice_stream_init(voice_stream *s);  /* 0, or -1: no memory */
void voice_stream_free(voice_stream *s);
/* For transmission tx; middle: it is known to have begun before. */
void voice_stream_start(voice_stream *s, uint32_t tx, int middle);
/* The next n samples, the first to be heard at `play`. 1, or 0 when it is over
 * (the rest is silence then). At most n / 480 + 1 packets are decoded. */
int voice_stream_pull(voice_stream *s, voice_counts *c, int32_t target, int64_t play, float *out, size_t n);

#endif
