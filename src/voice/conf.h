/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The user's settings for voice: voice.conf in the GUI client's settings
 * directory. The launcher's page "Voice" writes it, and only the launcher;
 * whoever has voice (an adapter, by --voice FILE) reads it, and again when
 * the file has changed. Pure: text in and out, no files.
 *
 * One setting a line, its name and its value; blank lines and lines that begin
 * with '#' say nothing:
 *
 *     input ID NAME              the microphone: audio_devinfo's id, and its name
 *     headset ID NAME            for the user while it is unplugged; without an ID
 *     speaker ID NAME            the system's
 *     microphone-auto on|off     automatic gain (on)
 *     microphone-volume 0..400   per cent (100)
 *     headset-volume 0..200      per cent (100)
 *     speaker-volume 0..200      per cent (100)
 *     side-tone 0..100           per cent of the own voice heard while talking (0)
 *     latency normal|low|safe    audio_latency (normal)
 *     radio-effects on|off       voices sound as over a radio (on)
 *     hf-squelch on|off          HF is silent between transmissions (on)
 *     mute-unfocused on|off      nothing is heard while the client's window is
 *                                not the one in front (off)
 *     push-to-talk LIST          ptt_format_list's text (nothing: no key)
 *
 * A setting that is not there has its default, given in brackets. A value that
 * cannot be read leaves the default too, and a number outside its range the
 * nearest end of it; both are noted. Lines with other names, from a later
 * release, and comments are kept and written again after the known ones. */
#ifndef OPENFSD_VOICE_CONF_H
#define OPENFSD_VOICE_CONF_H

#include <stddef.h>
#include <stdint.h>

#include "audio/audio.h"
#include "audio/ptt.h"
#include "voice/engine.h"

#define VOICE_CONF_FILE "voice.conf"
#define VOICE_CONF_MAX 16384u         /* bytes of the file */
#define VOICE_CONF_KEEP_MAX 8192u     /* of lines nobody here knows */
#define VOICE_CONF_NOTE_MAX 512u

#define VOICE_CONF_MIC_MAX 400u       /* per cent */
#define VOICE_CONF_VOLUME_MAX 200u
#define VOICE_CONF_SIDETONE_MAX 100u

typedef struct {
    char id[AUDIO_ID_MAX];            /* for audio_select; "": the system's */
    char name[AUDIO_NAME_MAX];        /* what it was called when it was chosen; "" with no id */
} voice_conf_device;

typedef struct {
    voice_conf_device dev[AUDIO_STREAMS]; /* by audio_stream */
    uint8_t mic_auto;
    uint16_t mic_volume;              /* per cent, see voice_conf_gain */
    uint16_t headset_volume, speaker_volume;
    uint16_t sidetone;                /* 0: off */
    uint8_t latency;                  /* audio_latency */
    uint8_t effects;
    uint8_t hf_squelch;
    uint8_t mute_unfocused;
    size_t nptt;
    ptt_binding ptt[PTT_BINDINGS_MAX];
    char keep[VOICE_CONF_KEEP_MAX];   /* lines nobody here knows, each with its '\n' */
} voice_conf;

void voice_conf_defaults(voice_conf *c);
/* The whole file into *c, over defaults: what an earlier file said is gone.
 * Never fails: how many lines had something wrong, and in note (may be NULL)
 * the first of them, as a sentence for the log, or "". */
size_t voice_conf_parse(voice_conf *c, const char *text, size_t n, char *note, size_t cap);
/* The file's text: its length, NUL-terminated, or 0 when it does not fit in
 * cap (VOICE_CONF_MAX is enough) or a binding is not valid. */
size_t voice_conf_format(const voice_conf *c, char *out, size_t cap);

/* Per cent as a factor for samples: 100 is 1, 200 is 4 (12 dB), 50 is 1/4. */
float voice_conf_gain(unsigned percent);
/* What the engine is told: its defaults, with the gains and switches of c. */
void voice_conf_settings(const voice_conf *c, voice_settings *s);
/* voice_radio.fx for a radio on this frequency. */
voice_fx_mode voice_conf_fx(const voice_conf *c, uint32_t freq_khz);
/* Headset and speaker are the same device: open one, and add both. */
int voice_conf_one_output(const voice_conf *c);

#endif
