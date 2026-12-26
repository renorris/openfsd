/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Adapting a client's own windows, for the glue (client.h): text that is fit
 * to show, the network's name in window titles, and changes to Win32 and MFC
 * dialogs given as data. Nothing here can stop the client: a change that does
 * not fit what is found is logged ("ui: ...") and skipped, and once the
 * adapter is off no further change is made. The one exception is a dialog that
 * takes an account or connects: see `gate` below.
 *
 * Controls are hidden, never destroyed: the client goes on reading them. */
#ifndef OPENFSD_ADAPTERS_NATIVE_UI_H
#define OPENFSD_ADAPTERS_NATIVE_UI_H

#include <stddef.h>
#include <stdint.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- text ---------------------------------------------------------------- */

/* All text that comes from the network goes through one of these before it is
 * shown: valid UTF-8 only, no control characters and none that change how
 * other text is shown, runs of blanks one space, trimmed, at most max_chars
 * characters. oan_settings.network and real_name are clean already. */
void oan_clean_text(const char *in, char *out, size_t cap, size_t max_chars);
void oan_clean_wide(const char *in, wchar_t *out, size_t cap, size_t max_chars); /* cap in wchar_t */

/* ---- window titles ------------------------------------------------------- */

/* Add " - TEXT" to the title of every top-level window of the home thread
 * whose class is cls and whose title begins with begins (NULL: any), from the
 * moment it is shown, and keep it there when the client changes the title.
 * text is cleaned. From on_loaded on; at most 8 of them. 0, or -1. */
int oan_title_add(const char *cls, const char *begins, const char *text);

/* ---- dialogs ------------------------------------------------------------- */

/* A control of a dialog, and what it must be to be the right one. */
typedef struct {
    int id;                 /* its control id */
    const char *cls;        /* window class, any case: "Button"; NULL: not checked */
    const char *text;       /* its text begins with this, '&' left out on both sides; NULL: not checked */
} oan_ctl;

typedef enum {
    OAN_UI_HIDE = 1,        /* hide and disable it, and keep it hidden */
    OAN_UI_DISABLE,
    OAN_UI_TEXT,            /* set its text */
    OAN_UI_MOVE,            /* by x, y and make it larger by w, h (dialog units, may be negative) */
    OAN_UI_LABEL_INSTEAD,   /* a new line of text in the place of ctl (which is hidden), up to the right margin */
    OAN_UI_LABEL_ABOVE,     /* a new line of text above ctl: it and all below it move down */
    OAN_UI_TAB_AFTER,       /* ctl comes after the control `other` in the tab order */
    OAN_UI_FOCUS,           /* ctl has the focus when the dialog opens */
    OAN_UI_DEFAULT          /* ctl is the button that Enter presses */
} oan_ui_op;

/* One change. Text is UTF-8, shown as it is ('&' too in labels); the glue
 * cleans what comes from the network. */
typedef struct {
    int op;
    oan_ctl ctl;
    const char *text;       /* TEXT, LABEL_* */
    const char *hint;       /* LABEL_*: shown when the mouse rests on it; NULL: none */
    int x, y, w, h;         /* MOVE. LABEL_*: w > 0 is its width */
    int other;              /* TAB_AFTER: a control id */
} oan_ui_edit;

typedef struct {
    const char *name;       /* for the log */
    const char *title;      /* the dialog's title begins with this; NULL: not checked */
    const oan_ctl *has;     /* the controls that tell it from every other dialog: all are there and as described */
    size_t nhas;
    const oan_ui_edit *edits;
    size_t nedits;
    int keep_gaps;          /* 0: rows that became empty are closed and the dialog gets smaller */
    /* The dialog is about to be shown, before the edits are made: fill in what
     * their texts point to. May be NULL. */
    void (*prepare)(HWND dialog);
    /* The edits are made, the client has set the dialog up, and it is not
     * visible yet: fill in fields. May be NULL. */
    void (*opened)(HWND dialog);
    /* 1: the user connects or types an account here ("Gates and passes" in
     * client.h), so once the adapter is off the client's own form of it must not
     * be seen: the user could type a real password into it. One that opens then
     * is cancelled before it is visible, one that is open when the adapter is
     * turned off is hidden and then cancelled, and oan_refused() says why. The
     * client gets IDCANCEL, as from its Cancel button. Where one function of the
     * client opens the window, make that a gate as well: then nothing opens at
     * all. */
    int gate;
} oan_ui_dialog;

/* Adapt these dialogs each time one opens, on any thread. Call it in
 * on_loaded; the array must stay valid. 0, or -1 (logged). */
int oan_dialogs_adapt(const oan_ui_dialog *d, size_t n);

/* The same check for the glue's own use: the control, or NULL (logged). */
HWND oan_ui_control(HWND dialog, const oan_ctl *c);

#ifdef __cplusplus
}
#endif

#endif
