/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The voice engine of a client: microphone and Opus out, Opus and headset in,
 * for up to 32 radios. It opens no device, has no thread, no clock and no
 * socket: the program calls it from its own, and every call that needs the
 * time gets it, in microseconds of one steady clock, the same for all.
 *
 *   microphone -> capture ==> packet_out -> network
 *   headset, speaker <- play <== packet_in <- network
 *
 * THREADS. Each function below belongs to a role. One role is one thread at a
 * time; two roles may be the same thread. Between them only rings and atomics
 * (==>): no call waits, locks or allocates, apart from new and free.
 *
 *   capture     voice_engine_capture              the microphone's callback
 *               voice_engine_send                 (pass-through instead)
 *   playback    voice_engine_play                 the headset's callback
 *               voice_engine_next                 (pass-through instead)
 *               voice_engine_radios               (radios one by one instead)
 *   speaker     voice_engine_play_speaker         the callback of a second output device
 *   network     voice_engine_packet_in, _packet_out, _due, _set_copies, _set_rtt, _talker
 *   control     voice_engine_event                one thread takes the events
 *   any thread  voice_engine_set_radio, _set_gen, _set, _allow, _ptt, _status
 *               (of two at once for the same radio one wins)
 *
 * voice_engine_new comes before all others, voice_engine_free after all
 * others have returned for good: close the devices first.
 *
 * WORK IN A CALLBACK. capture encodes one frame for every 20 ms given to it,
 * and when a transmission begins up to 5 more (config.past_ms). play decodes
 * at most n / 480 + 1 packets per transmission heard, at most 16 of those.
 *
 * TWO OUTPUT DEVICES. With config.split, play writes only the headset, and
 * the speaker's samples go to voice_engine_play_speaker through a ring that
 * evens out the two devices' clocks. Without it, play gives both and the
 * program puts them on one device as it likes (two channels, or added).
 *
 * PASS-THROUGH (VOICE_MODE_OPUS), for a client that has devices, codec and
 * buffer of its own. Nothing is decoded, delayed or mixed: voice_engine_send
 * takes its Opus frames, voice_engine_next gives those received, in order and
 * without duplicates. A frame whose datagram was lost is taken from the copy
 * in the next one, if the sender or server adds copies, before anything after
 * it is handed on. Only what is still missing then is a gap, and it is known
 * once: voice_frame.lost of the next frame says how many are missing before
 * it, and n rises by as many. A gap is held open for config.hold_ms, for
 * datagrams that overtook each other. With config.stand_ins the first three
 * frames of a gap come as packets of one byte, VOICE_F_STAND_IN set: Opus'
 * way to say "lost", upon which a decoder conceals 20 ms.
 *
 * RADIOS ONE BY ONE (VOICE_MODE_RADIOS), for a client that has devices and a
 * mixer but no good sound of a radio. It sends as in pass-through, and
 * receives finished sound: buffered, decoded, stations over each other, with
 * noise and squelch tail, a stream of 20 ms frames for each radio by itself.
 * Volume, mute, output and half duplex are the client's. */
#ifndef OPENFSD_VOICE_ENGINE_H
#define OPENFSD_VOICE_ENGINE_H

#include <stddef.h>
#include <stdint.h>

#include "voice/packet.h"
#include "voice/radiofx.h"

#define VOICE_STREAMS 16u            /* transmissions heard at once */
#define VOICE_NEVER UINT64_MAX
#define VOICE_PTT_ALL 0xffffffffu    /* every radio switched to transmit */

typedef enum { VOICE_MODE_PCM = 0, VOICE_MODE_OPUS = 1, VOICE_MODE_RADIOS = 2 } voice_mode;

typedef struct {
    uint8_t mode;                    /* voice_mode */
    uint8_t split;                   /* the speaker is a device of its own */
    uint8_t stand_ins;               /* pass-through, see above */
    uint8_t complexity;              /* of the encoder, 0..10 */
    int32_t bitrate;
    uint16_t past_ms;                /* speech from before the key was pressed, 0..100 */
    uint16_t tail_ms;                /* goes on after it was released, 20..200: the device is behind */
    uint16_t hold_ms;                /* pass-through */
    uint16_t limit_s;                /* longest transmission; 0: none */
    uint32_t seed;                   /* of the noise */
} voice_config;

typedef struct voice_engine voice_engine;

void voice_config_defaults(voice_config *cfg);
voice_engine *voice_engine_new(const voice_config *cfg); /* NULL: no memory */
void voice_engine_free(voice_engine *e);

/* ---- any thread --------------------------------------------------------- */

typedef struct {
    uint32_t freq_khz;               /* a change is a retune: nothing from before it is heard any more */
    uint8_t rx, tx;                  /* switched on */
    uint8_t mute;
    uint8_t speaker;                 /* instead of the headset */
    uint8_t fx;                      /* voice_fx_mode */
    float volume;                    /* 0..4, 1: as received */
} voice_radio;

typedef struct {
    float mic_gain;                  /* 0..16, before the automatic gain */
    float headset_volume, speaker_volume;
    float sidetone;                  /* own voice while transmitting; 0: off */
    uint8_t agc;                     /* automatic gain */
    uint8_t half_duplex;             /* a radio is silent while it transmits */
    uint8_t listen;                  /* microphone test: always hear it, at `sidetone` or 1 */
} voice_settings;

void voice_settings_defaults(voice_settings *s);
void voice_engine_set(voice_engine *e, const voice_settings *s);
void voice_engine_set_radio(voice_engine *e, unsigned radio, const voice_radio *r);
/* After the radios of a new RADIO_SET were set: the number it was sent with.
 * What is spoken from now on carries it. */
void voice_engine_set_gen(voice_engine *e, uint8_t gen);
/* The radios keyed, 0: released. Only those switched to transmit count. */
void voice_engine_ptt(voice_engine *e, uint32_t radios);
/* 0: no transmission, whatever is keyed (not connected, muted, cut off). */
void voice_engine_allow(voice_engine *e, int on);

typedef struct {
    uint32_t rx, tx, keyed;          /* radios on which something is received, sent; keyed as asked for */
    float mic_level;                 /* peaks, 0..1, falling slowly; the microphone's after mic_gain */
    float headset_level, speaker_level;
    float agc_gain;
    uint32_t streams;                /* transmissions being heard */
    uint32_t delay_ms;               /* that the buffer adds, of the one heard last */
    uint32_t jitter_ms;
    /* counted since the start */
    uint32_t frames_in;              /* that arrived in time */
    uint32_t copies_in;              /* of those: only thanks to the copy */
    uint32_t lost, late, duplicate, malformed;
    uint32_t dropped_in;             /* no room, or too old when the output asked */
    uint32_t concealed_ms;
    uint32_t frames_out, dropped_out;
} voice_status;
void voice_engine_status(const voice_engine *e, voice_status *st);

/* ---- control ------------------------------------------------------------ */

typedef enum {
    VOICE_EV_RX_BEGIN = 1,           /* radio, tx, quality, flags: heard on this radio from now on */
    VOICE_EV_RX_END,                 /* radio, tx */
    VOICE_EV_TX_BEGIN,               /* radios; again when they change while transmitting */
    VOICE_EV_TX_END                  /* radios; quality 1: the time limit, key released first */
} voice_event_type;

typedef struct {
    voice_event_type type;
    uint64_t at;
    uint32_t tx, radios, freq_khz;
    uint8_t radio, quality, flags;
} voice_event;

/* 1, or 0: none. 128 of each direction wait; more are lost, and then only
 * voice_engine_status tells the truth. */
int voice_engine_event(voice_engine *e, voice_event *ev);

/* ---- network ------------------------------------------------------------ */

/* A datagram from the server; now is when it arrived. 0, or -1: no room,
 * because nobody plays. */
int voice_engine_packet_in(voice_engine *e, const voice_rx *p, uint64_t now);
/* The next datagram for the server: 1, or 0: nothing yet. Call until 0, when
 * capture or send said there is something and at voice_engine_due. The END is
 * repeated from here, and made here when the microphone falls silent. */
int voice_engine_packet_out(voice_engine *e, voice_tx *p, uint64_t now);
uint64_t voice_engine_due(const voice_engine *e);         /* VOICE_NEVER: nothing to wait for */
/* From now on every datagram also carries the frame before it. For when the
 * own voice datagrams get lost: on over 1 %, off again under 0.5 %. */
void voice_engine_set_copies(voice_engine *e, int on);
/* The round trip to the server. What arrives for a radio within that time of
 * a retune was sent for the old frequency. Until it is known: 200 ms. */
void voice_engine_set_rtt(voice_engine *e, uint32_t us);

/* VOICE_TALK said who transmits as tx: a carrier is a little off its frequency,
 * by as much as its transmitter is, and with this everybody hears the same
 * beat when two talk at once. What is known when a transmission is first heard
 * holds until its end; without it the number of the transmission does. */
void voice_engine_talker(voice_engine *e, uint32_t tx, uint64_t session);

/* ---- capture ------------------------------------------------------------ */

/* n samples of the microphone, any n; now: when the last one was taken.
 * How many datagrams are new for packet_out: if any, wake the network. */
int voice_engine_capture(voice_engine *e, const float *pcm, size_t n, uint64_t now);
/* The microphone gives nothing any more, maybe because it was closed: what it
 * heard before must not begin a transmission later. Nothing happens while one
 * is going on. */
void voice_engine_capture_gap(voice_engine *e);
/* Pass-through and radios one by one: 20 ms of Opus for these radios. The key
 * does not matter, the switch for tx and voice_engine_allow do. Padding (an
 * encoder at a constant rate) is taken off. last: the transmission ends with
 * it; n may be 0 then. Over config.limit_s nothing goes until after a last.
 * Returns as above, or -1: it may not be sent, or is no 20 ms of mono Opus. */
int voice_engine_send(voice_engine *e, uint32_t radios, const uint8_t *opus, size_t n, int last, uint64_t now);

/* ---- playback ----------------------------------------------------------- */

/* The next n samples for each output, any n, all written; the first will be
 * heard next. speaker may be NULL. With config.split it is not used. */
void voice_engine_play(voice_engine *e, float *headset, float *speaker, size_t n, uint64_t now);
void voice_engine_play_speaker(voice_engine *e, float *out, size_t n);

#define VOICE_F_STAND_IN 4u          /* voice_frame: in place of a lost frame */

/* One frame of one transmission, for the client's own engine. */
typedef struct {
    uint32_t tx;
    uint32_t n;                      /* its number in the transmission, from 0 */
    uint32_t lost;                   /* frames missing right before it */
    uint8_t flags;                   /* VOICE_F_END: the last, opus is a stand-in then. When a radio
                                        is switched off or retuned the end comes at once */
    uint8_t nheard;                  /* radios it is heard on: only those switched to receive */
    voice_heard heard[VOICE_HEARD_MAX];
    uint16_t len;
    uint8_t opus[VOICE_OPUS_MAX];
} voice_frame;
/* 1, or 0: nothing now. Call until 0 after each datagram in, and at *due
 * (may be NULL): a gap is given up, or a transmission without an END. */
int voice_engine_next(voice_engine *e, voice_frame *f, uint64_t now, uint64_t *due);

#define VOICE_F_BEGIN 8u             /* voice_talker */

typedef struct {
    uint32_t tx;
    uint8_t quality;
    uint8_t flags;                   /* VOICE_F_BEGIN: heard from this frame on. VOICE_F_END: not
                                        beyond this frame. VOICE_F_COUPLED */
} voice_talker;

/* 20 ms of one radio. */
typedef struct {
    uint8_t radio;
    uint8_t first, last;             /* it opens with this frame; it is shut after it */
    uint8_t nstreams;
    voice_talker stream[VOICE_HEARD_MAX]; /* who is heard, in the order they began */
    float pcm[VOICE_FRAME];
} voice_radio_out;

/* Radios one by one: call it every 20 ms. It calls out for every radio that is
 * open, and returns how many are. A radio opens with the first transmission
 * and is shut after the squelch tail (3 frames; 1, silent, without an effect),
 * or at once when it is switched off. Each transmission is listed once with
 * VOICE_F_END; in the tail the last one stays, with that flag. With
 * VOICE_FX_HF a radio hisses all the time: it is open for as long as it is
 * switched on, and nstreams is 0 while nobody was heard yet or for longer
 * than a tail. VOICE_FX_HF_SQUELCH is like VHF. *r is good during the call. */
int voice_engine_radios(voice_engine *e, void (*out)(void *ud, const voice_radio_out *r), void *ud, uint64_t now);

#endif
