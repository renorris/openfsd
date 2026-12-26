/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The stations of the voice window (voice.h): which frequencies there are,
 * what each one's voice does, and who is talking. Pure: no I/O, no clock, no
 * Windows; one thread at a time.
 *
 * A station comes from the client's own list, or was added in the window. For
 * one from the client's list, voice follows what the user switches there: each
 * change of RX or TX in the client switches voice the same way. The window
 * switches voice alone; the client's list, and with it its text, is never
 * changed. A station keeps its place in the array, which is its radio's index
 * (oa_radio), for as long as it is there: nothing said on one is cut because
 * another one changed. */
#ifndef OPENFSD_ADAPTERS_NATIVE_VOICELIST_H
#define OPENFSD_ADAPTERS_NATIVE_VOICELIST_H

#include <stddef.h>
#include <stdint.h>

#include "adapter/adapter.h"

#define VL_MAX OA_RADIOS
#define VL_FREQS 8u               /* oa_controller.freq_khz */
#define VL_GUARD_KHZ 121500u      /* a controller may always transmit there */
#define VL_VOLUME_MAX 200         /* per cent */
#define VL_PREFS 64
#define VL_TALKS 16

/* A row of the client's list as it is now. */
typedef struct {
    int row;                      /* the client's number for it, given back in vl_station.row */
    uint32_t khz;                 /* 0: the row is empty */
    int rx, tx;
    char name[40];                /* UTF-8, "" none */
} vl_row;

typedef struct {
    int used;
    uint32_t khz;                 /* as tuned */
    int listed;                   /* in the client's list */
    int added;                    /* by hand */
    int row;                      /* -1: not in the client's list */
    char name[40];
    int client_rx, client_tx;     /* the client's list */
    int rx, tx, xc;               /* voice; xc: cross-coupled with the others that have it */
    int speaker;                  /* 1: speaker, 0: headset */
    int volume;                   /* per cent */
    char last[16];                /* who talked last here, "" nobody */
} vl_station;

typedef struct {
    int used, index;
    uint32_t transmission;
    char callsign[16];            /* "": not known yet */
} vl_talk;

typedef struct {
    vl_station s[VL_MAX];
    vl_talk talk[VL_TALKS];       /* oldest first */
    struct {
        uint32_t khz;
        int speaker, volume;
    } pref[VL_PREFS];             /* by frequency, the last changed first */
    uint32_t primary;             /* the client's primary frequency; 0: none */
    uint32_t loop_khz;            /* a recording runs on it; 0: none */
    int anywhere;                 /* an observer or supervisor: transmits without a primary frequency */
    int told[VL_MAX];             /* vl_news: the row on which someone was heard, + 1 */
} vlist;

enum { VL_RADIOS = 1, VL_LOOKS = 2 };                       /* what changed: the radios; something to see */
enum { VL_RX = 1, VL_TX, VL_XC, VL_SPEAKER, VL_VOLUME };    /* vl_set */
enum { VL_FULL = -1, VL_TOO_MANY = -2, VL_NONE = -3 };      /* refused */

void vl_init(vlist *l);
/* One channel has several names (118.020 and 118.025): the one for all of them. */
uint32_t vl_channel(uint32_t khz);
/* "121.8", "121,800" or "121800" to kHz: 0 when voice has no such frequency (118 to 137 MHz, 2 to 30 MHz). */
uint32_t vl_parse(const char *text);
void vl_khz_text(uint32_t khz, char out[16]);               /* "121.800" */

/* The client's whole list, whenever it may have changed. primary: 0 none. Returns VL_ bits. */
int vl_rows(vlist *l, const vl_row *r, size_t n, uint32_t primary);
/* The user's switches: VL_ bits, or a refusal. on: 0, 1, or per cent. TX needs RX and XC both, so one brings the
 * others with it, or takes them along. */
int vl_set(vlist *l, int index, int what, int on);
/* A frequency by hand, listening: its index, or a refusal. One that is there already is switched to RX. */
int vl_add(vlist *l, uint32_t khz);
int vl_remove(vlist *l, int index);                         /* only one added by hand */
/* A recording runs on khz from now on, 0: none any more. VL_ bits, or VL_TOO_MANY. */
int vl_loop(vlist *l, uint32_t khz);
/* Voice is other than the client's list says. */
int vl_apart(const vl_station *s);
int vl_find(const vlist *l, uint32_t khz);                  /* index, or VL_NONE */
/* In the order to show: the client's rows, then the others by frequency. */
size_t vl_order(const vlist *l, int out[VL_MAX]);

/* The frequencies to announce for oa_set_controller: a controller transmits
 * only on those, and the first is the primary one for everybody else. So the
 * others follow it, and without a primary there are none. */
uint32_t vl_freqs(const vlist *l, uint32_t primary, uint32_t out[VL_FREQS]);
/* A station with TX, but nobody would hear it: there is no primary frequency. */
int vl_unheard(const vlist *l);
/* It has TX and the network lets it transmit: it is announced, or needs not be. The library is told TX for no other. */
int vl_airs(const vlist *l, int index);
int vl_waits(const vlist *l);                               /* the first station with TX that is one too many, or VL_NONE */
int vl_coupled(const vlist *l);                             /* how many have XC */
void vl_radios(const vlist *l, oa_radios *out);

/* OA_EV_TALK. code: 1 begins, 2 the name came, 0 ended. Returns the station's index, or VL_NONE. */
int vl_talks(vlist *l, int index, uint32_t transmission, int code, const char *callsign);
void vl_quiet(vlist *l);                                    /* nobody talks any more: the session or voice ended */
/* Who talks on it now: "EIN123, BAW12", "..." for one without a name yet; "" nobody. Returns how many. */
int vl_talkers(const vlist *l, int index, char *out, size_t cap);
/* All who talk now and have a name, each once: "EIN123:BAW12", in full names only. Returns how many. */
int vl_callsigns(const vlist *l, char *out, size_t cap);
/* What the client has to be told: 1 and a row of its list on which someone is heard now, or no more; 0 when there is
 * nothing (more) to tell. */
int vl_news(vlist *l, int *row, int *on);

#endif
