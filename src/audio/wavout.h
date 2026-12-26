/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What is played, into a WAV file: 48 kHz, 16 bits, mono. For the devices that
 * are files (dev_file.c) and the tests' probe. The disk may stall for longer
 * than sound can wait, so a thread of its own writes. */
#ifndef OPENFSD_AUDIO_WAVOUT_H
#define OPENFSD_AUDIO_WAVOUT_H

#include <stddef.h>

typedef struct wavout wavout;

wavout *wavout_open(const char *path); /* UTF-8. NULL: it cannot be written */
/* From one thread at a time; never waits for the disk. When that is ten
 * seconds behind, what comes is left out; and after six hours. */
void wavout_put(wavout *w, const float *pcm, size_t n);
void wavout_close(wavout *w); /* once all of it is written; NULL is fine */

#endif
