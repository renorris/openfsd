/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* miniaudio (third_party/miniaudio) as openfsd uses it: include this, never
 * miniaudio.h, so every file sees the same configuration (its structs change
 * with it). The implementation is compiled once, in ma_impl.c, with the
 * vendored libraries' flags.
 *
 *   - devices, sample conversion and ring buffers only: no files, decoders,
 *     generators, mixing engine or resource manager;
 *   - WASAPI on Windows, Core Audio on macOS, PulseAudio (PipeWire answers
 *     for it) and ALSA on Linux, and the null device everywhere, for tests;
 *   - the system's sound libraries are opened at run time, when a context is
 *     made: a computer without them still starts the program.
 */
#ifndef OPENFSD_AUDIO_MA_H
#define OPENFSD_AUDIO_MA_H

#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MA_ENABLE_ONLY_SPECIFIC_BACKENDS
#define MA_ENABLE_WASAPI
#define MA_ENABLE_COREAUDIO
#define MA_ENABLE_PULSEAUDIO
#define MA_ENABLE_ALSA
#define MA_ENABLE_NULL

#include "miniaudio.h"

#endif
