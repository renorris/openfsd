/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the user does between two frames, in order. The screens see the state
 * of a frame, not its events: a button pressed and released within one frame
 * was never down, and text after a Tab would go to the field before it. A
 * window the processor draws has long frames, so this happens to people with
 * quick fingers. The queue gives each frame only what it can tell apart and
 * keeps the rest for the next one. Pure. */
#ifndef OPENFSD_GUI_INPUT_H
#define OPENFSD_GUI_INPUT_H

typedef enum {
    GIN_MOVE,   /* the pointer is at x, y */
    GIN_BUTTON, /* button `code` (0..31) went down or up at x, y */
    GIN_KEY,    /* key `code` went down or up */
    GIN_REPEAT, /* key `code` is held: a press again, left out when others wait */
    GIN_MOD,    /* Shift, Control: a key that changes what others mean */
    GIN_TEXT,   /* the character `code` */
    GIN_CHORD   /* a shortcut: `code` is GK_*, a capital letter or a digit, `down` the GK_MOD_* held */
} gin_kind;

/* Shortcuts: keys that never write anything. A letter or a digit is one only
 * with Control (Command on a Mac) held; what the widgets know themselves
 * (arrows, Enter, Tab, copy and paste) is a GIN_KEY. */
enum { GK_ESC = 0x100, GK_PAUSE, GK_INSERT, GK_F1, GK_F12 = GK_F1 + 11 };
enum { GK_MOD_CMD = 1, GK_MOD_SHIFT = 2, GK_MOD_ALT = 4 };

typedef struct {
    gin_kind kind;
    int code;
    int down;
    int x, y;
} gin_event;

#define GIN_MAX 256u      /* events that wait */
#define GIN_TEXT_BYTES 15 /* UTF-8 text one frame takes (Nuklear's limit) */

typedef struct {
    gin_event q[GIN_MAX];
    unsigned head, n;
    /* this frame's */
    unsigned buttons; /* those that changed, a bit each */
    int pressed, keys, text;
    int chord, mods; /* the shortcut, 0: none */
} gin;

/* What a key means with Control held: a capital letter, a digit or a sign, 0
 * for nothing. key is GLFW's (where it is, as on a US keyboard), name what the
 * layout writes on it (NULL: not known). A Latin layout, AZERTY or Dvorak, goes
 * by the name. One that writes other letters (Cyrillic, Greek, Hebrew, Arabic)
 * goes by the place, as everywhere on such a computer. Which of the two it is
 * all its letter keys say together: Hebrew has a / where Q is. */
int gin_latin(const char *const name[26]); /* of the keys A to Z */
int gin_key_char(int key, const char *name, int latin);

/* Add an event. When too many wait, presses, moves and text are dropped. */
void gin_put(gin *g, const gin_event *e);
/* The next event this frame can take into e: 1, or 0 when it has all it can. */
int gin_next(gin *g, gin_event *e);
/* The frame was drawn; the next one begins. */
void gin_frame(gin *g);

#endif
