/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A stand-in for the part of swift that native/sw_voice.c touches: a voice client with two radios, their buffers, a
 * sound card and a microphone, behind functions with swift's exported names. It behaves as described in the comments
 * of standin.c, in code of our own. Its "thread" is the test's: what is posted to it runs in si_run. */
#ifndef SW_STANDIN_H
#define SW_STANDIN_H

#include "sw_glue.h"

#define SI_OUT (48000 * 30)

typedef struct {
    int in_use, last;
    char name[40];
    float *buf;                  /* its buffered provider: `buffer` of v_add */
    int n, cap;
} si_input;

typedef struct {
    uint32_t hz;
    int mute;
    si_input in[4];
    int in_use_before;
    float *out;                  /* what the sound card got from this radio */
    int nout;
} si_receiver;

typedef struct {
    int started, transmit, loopback, blocked, effects_off;
    double khz[2];               /* of the own aircraft */
    int rx[2], tx[2];
    si_receiver r[2];
    uint32_t mic_seq;
    /* what its user interface was told */
    int signals_status, connected; /* the last signal */
    char lamp[2][80];
    int signals_names;
    /* what must not happen */
    int own_connects, other_packets, too_long, tones, own_sent;
} si_client;

extern int si_strings, si_sets, si_jobs; /* alive, waiting */
extern int si_fault_in_buffer;
extern int si_codec[32][2], si_ncodec, si_rate;

void si_install(void);                   /* fills sw, places the hooks */
void si_refuse(void);                    /* the adapter is off: the gate leads to its refusal */
si_client *si_new(void);
void si_delete(si_client *c);
void si_run(void);                       /* everything posted */
void si_card(si_client *c, int samples); /* the sound card wants more */
void si_mic(si_client *c, const void *packet, int n);
void si_tuned(si_client *c);             /* the own aircraft has changed, or 20 s are over */
void si_press(si_client *c, int down);
void si_audio(si_client *c, int on);
void si_effects(si_client *c, int off);  /* the user's switch */
void si_forget(si_client *c);             /* its inputs are empty and free */
void si_login(si_client *c);             /* swift tries its own voice server */
int si_connected(const si_client *c);    /* as swift asks everywhere */
int si_alive(const si_client *c);
int si_flag(int flag);                   /* swift asks its settings, outside of any frame: all are set */

/* its main window: the two pages with the switches for tones, among others */
extern void *si_window;
int si_shown(const char *page, const char *name); /* 1, 0, or -1: no such widget */

/* the test's fault: as if the code of the adapter or the library had crashed here */
void host_fault(void);

#endif
