/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Push-to-talk: which keys, mouse buttons and joystick buttons transmit, and
 * whether they are held now. The voice thread calls ptt_poll at least every
 * PTT_POLL_US, so a press is noticed within 5 ms.
 *
 * Where presses come from:
 *   - Windows: ptt_system asks for the bound keys and reads the bound
 *     joysticks, whichever window has the focus. No keyboard hook; no key that
 *     is not bound is ever looked at, except while the user binds one
 *     (ptt_learn). Neither sees anything while a program run as administrator
 *     has the focus, unless this one is too: tell the user.
 *   - macOS and Linux: ptt_system is NULL; the GUI hands over what its focused
 *     window and GLFW see (ptt_feed_*). That works beside a source, too.
 *
 * All calls may come from any thread; none waits for a device. */
#ifndef OPENFSD_AUDIO_PTT_H
#define OPENFSD_AUDIO_PTT_H

#include <stddef.h>
#include <stdint.h>

#include "core/slice.h"

#define PTT_POLL_US 5000u
#define PTT_BINDINGS_MAX 16u
#define PTT_BUTTONS_MAX 256u      /* of a joystick */
#define PTT_JOYS_MAX 16u
#define PTT_ID_MAX 48u            /* a joystick's id, with the NUL */
#define PTT_NAME_MAX 64u
#define PTT_TEXT_MAX 160u         /* enough for ptt_format and ptt_label */
#define PTT_LIST_TEXT_MAX (PTT_BINDINGS_MAX * PTT_TEXT_MAX)
#define PTT_LEARN_US 15000000u    /* "press a key" gives up after this */

typedef enum { PTT_KEY = 1, PTT_MOUSE = 2, PTT_JOY = 3 } ptt_kind;

/* A binding's action: a radio's index 0..31, or all radios selected for
 * transmitting. */
#define PTT_SELECTED 0xffu

/* Keys have GLFW's numbers (GLFW_KEY_*), so the GUI client passes its keys on
 * as they are: printable ones are their character on an American keyboard,
 * the others start at 256. */
#define PTT_KEY_MAX 348u
#define PTT_KEY_ESCAPE 256u
#define PTT_KEY_LEFT_CTRL 341u
#define PTT_KEY_RIGHT_ALT 346u

typedef struct {
    uint8_t kind;             /* ptt_kind */
    uint8_t action;
    /* PTT_KEY: the key. PTT_MOUSE: 3 (the wheel) to 8; the left and right
     * buttons are for clicking. PTT_JOY: 1 is the first button. */
    uint16_t code;
    char joy[PTT_ID_MAX];     /* PTT_JOY: which one: "044f:b10a", the second alike "044f:b10a:2" */
    char name[PTT_NAME_MAX];  /* its name for the user, UTF-8, also when it is unplugged */
} ptt_binding;

typedef struct {
    uint32_t radios;          /* bit n: radio n is to transmit */
    uint8_t selected;         /* the selected radios are to transmit */
    uint8_t learning;
    /* Held longer than the limit: nothing transmits until it is released and
     * pressed again. */
    uint8_t cut;
} ptt_state;

typedef struct {
    char id[PTT_ID_MAX];      /* "": none here */
    char name[PTT_NAME_MAX];
    uint8_t down[PTT_BUTTONS_MAX / 8]; /* bit n: button n + 1 */
} ptt_joy;

/* Where the system's keys and joysticks are read; a fake one in tests. Called
 * under ptt's lock, from the thread that polls (want also from others). */
typedef struct {
    /* NULL: not possible; then only ptt_feed_* brings presses. */
    void *(*open)(void *arg);
    void (*close)(void *ctx);
    /* 1: this key or mouse button is held now. */
    int (*down)(void *ctx, ptt_kind kind, unsigned code);
    /* The joysticks to read from now on, by id; all: every one there is. Must
     * not wait for them: they come when they come. */
    void (*want)(void *ctx, const char ids[][PTT_ID_MAX], size_t n, int all);
    /* Before the joysticks are looked at, once in each poll. */
    void (*read)(void *ctx);
    /* The i-th place for one, taken or not; NULL past the last. */
    const ptt_joy *(*joy)(void *ctx, size_t i);
    /* What this keyboard has printed on a key: 1, or 0 when it is unknown. May
     * be NULL. */
    int (*label)(void *ctx, unsigned key, char *out, size_t cap);
} ptt_source;

/* Windows: the system's. NULL elsewhere. */
extern const ptt_source *const ptt_system;

typedef struct {
    const ptt_source *source; /* NULL: ptt_feed_* only */
    void *source_arg;
    uint64_t limit_us;        /* longest press; 0: none */
    /* A fed key or button changed: vthread_wake, so that it counts at once. */
    void (*wake)(void *ud);
    void *ud;
} ptt_config;

typedef struct ptt ptt;

ptt *ptt_new(const ptt_config *cfg);
void ptt_free(ptt *p);

/* Replaces all bindings; several may have the same action. What is held at
 * this moment counts from its next press on. 0, or -1 (too many, or one that
 * is not valid; nothing changes then). */
int ptt_bind(ptt *p, const ptt_binding *b, size_t n);

/* What is held now. now_us: loop_now_us. A press counts at once, a release
 * after 15 ms without a contact, so that a worn button does not stutter. */
void ptt_poll(ptt *p, uint64_t now_us, ptt_state *out);

/* Lets go of everything, until it is pressed anew: when the session ends, the
 * device is lost, or voice is switched off. */
void ptt_release(ptt *p);

/* "Press a key or button to bind": from on until the next press, Escape, or
 * PTT_LEARN_US, any key or button is looked at and nothing transmits. Start it
 * only when the user asks. Needs ptt_poll to go on. */
void ptt_learn(ptt *p, int on);
/* 1: *out was pressed (action PTT_SELECTED); 0: nothing yet; -1: it is not
 * learning, or it ended without a key. A result is given once. */
int ptt_learned(ptt *p, ptt_binding *out);

/* ---- from the GUI's window (macOS, Linux) ----------------------------------- */

/* A key or mouse button (GLFW's is one less) went down or up in the focused
 * window. Even a press shorter than a poll counts. */
void ptt_feed(ptt *p, ptt_kind kind, unsigned code, int down);
/* The window lost the focus: all of ptt_feed's keys are up. */
void ptt_feed_unfocus(ptt *p);
/* A joystick's buttons as they are now, buttons[i] != 0 for held: every 5 ms
 * or so while one is bound or learned (glfwGetJoystickButtons wants the main
 * thread). NULL: it is gone. */
void ptt_feed_joy(ptt *p, const char *id, const char *name, const unsigned char *buttons, size_t n);
/* The id for GLFW's joystick GUID; nth is 1 for the first with this GUID. */
void ptt_joy_id(const char *guid, unsigned nth, char out[PTT_ID_MAX]);

/* ---- text ------------------------------------------------------------------- */

/* For the settings file: ACTION KIND WHAT, on one line:
 *     tx key LeftCtrl
 *     tx mouse 4
 *     radio2 joy 044f:b10a 5 T.16000M
 * "tx" is PTT_SELECTED, "radio2" the radio with index 1. Several are joined
 * by "; ". Nothing in it but UTF-8 without control characters. */
int ptt_valid(const ptt_binding *b);
/* Return the length, 0 when it does not fit or is not valid; NUL-terminated. */
size_t ptt_format(const ptt_binding *b, char *out, size_t cap);
size_t ptt_format_list(const ptt_binding *b, size_t n, char *out, size_t cap);
int ptt_parse(slice s, ptt_binding *out);      /* 0 or -1 */
/* Bindings that cannot be read are left out. Returns how many were read. */
size_t ptt_parse_list(slice s, ptt_binding *out, size_t max);

/* For the user: "Left Ctrl", "Mouse 4", "T.16000M, button 5". p may be NULL;
 * with it, keys are named as on this keyboard where the system tells. */
size_t ptt_label(ptt *p, const ptt_binding *b, char *out, size_t cap);

#endif
