/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the voice window (voicewin.h) shows and where: a list of items made
 * from the stations and the state of voice, for any width and any scaling.
 * Pure: how wide text is comes from a function, so that the layout and every
 * sentence are tested without Windows. */
#ifndef OPENFSD_ADAPTERS_NATIVE_VOICEVIEW_H
#define OPENFSD_ADAPTERS_NATIVE_VOICEVIEW_H

#include <stddef.h>
#include <stdint.h>

#include "voicelist.h"

#define VV_ITEMS 460

typedef struct {
    /* oa_voice_status */
    int state, problems, offered;
    uint32_t seconds, transmitting, keyed, receiving;
    float mic;
    char text[256];               /* the library's own sentence, "" none */
    /* the rest */
    int broken;                   /* our own part had a fault: voice is off */
    const char *client;           /* "Example Radar" */
    const char *list_says;        /* what the client's own list does for voice, a sentence */
    const char *no_primary;       /* what to do when there is no primary frequency, a sentence */
    char key[200];                /* the user's keys to talk, for the user; "" none */
    int holding;                  /* the window's own button is held */
    int top;                      /* stays above other windows */
    char notice[400];             /* the answer to the last thing the user did, "" none */
    char atis_file[64];           /* "" none chosen */
    uint32_t atis_seconds, atis_khz;
    int atis_on;
    int hint;                     /* VV_ id whose explanation is wanted; 0 none */
} vv_state;

enum { VV_LABEL = 1, VV_BUTTON, VV_METER, VV_EDIT, VV_RULE };   /* vv_item.kind */
enum { VV_NORMAL = 0, VV_BOLD, VV_SMALL, VV_FONTS };
enum { VV_TEXT = 0, VV_DIM, VV_GOOD, VV_WARN };                 /* colours; never the only sign of something */
enum { VV_PLAIN = 0, VV_ON, VV_HEARD, VV_SENDS };               /* buttons: off, on, someone is heard, talking */
/* Commands. For a station's, index is the station's. */
enum {
    VV_NONE = 0, VV_RX, VV_TX, VV_XC, VV_SPEAKER, VV_SOFTER, VV_LOUDER, VV_REMOVE, VV_TALK, VV_TOP, VV_ADD_KHZ, VV_ADD,
    VV_ATIS_FILE, VV_ATIS_KHZ, VV_ATIS_RUN
};

typedef struct {
    int kind, id, index;
    int x, y, w, h;
    int font, colour, look, centred, disabled;
    int value;                    /* METER: 0..1000 */
    char text[208];
} vv_item;

typedef struct {
    int dpi;                      /* 96: 100 % */
    int height[VV_FONTS];         /* of a line of text, in pixels */
    int (*width)(void *ud, int font, const char *text);
    void *ud;
} vv_metrics;

int vv_min_width(const vv_metrics *m);
/* Fills items and returns how many; *height is what they need. */
size_t vv_build(const vv_state *v, const vlist *l, const vv_metrics *m, int width, vv_item *out, size_t cap, int *height);

/* How voice stands, one or two sentences. Returns a colour. */
int vv_sentence(const vv_state *v, const vlist *l, char *out, size_t cap);
const char *vv_hint(int id);                       /* what a button does, "" */
int vv_level(float peak);                          /* a peak as a meter shows it, 0..1000 for -60..0 dB */

/* The keyboard: the item after (or before) the one with the focus that takes
 * it, round at the ends; and the one beside, above or below it. An index into
 * items, or -1. */
int vv_at(const vv_item *it, size_t n, int id, int index);
int vv_next(const vv_item *it, size_t n, int now, int back);
int vv_beside(const vv_item *it, size_t n, int now, int dx, int dy);
int vv_hit(const vv_item *it, size_t n, int x, int y);

/* Whether the window is shown without the user asking for it: only on a
 * network with voice, and once there it stays. */
int vv_wanted(const vv_state *v, int shown);

/* ---- what is remembered -------------------------------------------------- */

typedef struct {
    int known;                    /* there is a place */
    int x, y, w;                  /* pixels of the desktop; w at 96 dpi */
    int small;                    /* minimised */
    int top;
    char atis_path[520];          /* UTF-8 */
    uint32_t atis_khz;
} vv_place;

/* The window's file in the state directory: its place, each frequency's
 * volume and output, and what was added by hand. TX and XC are not kept:
 * nobody transmits because of what was switched on last week. */
size_t vv_save(const vv_place *p, const vlist *l, char *out, size_t cap);   /* its length, 0: it does not fit */
void vv_load(vv_place *p, vlist *l, const char *text, size_t n);            /* skips what it cannot read */
#define VV_FILE_MAX 16384u

#endif
