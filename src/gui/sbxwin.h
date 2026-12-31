/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox window (docs/client.md, "The sweatbox"): one window with three
 * tabs, Control (ui_sbxctl.c), Scenario (ui_sbxair.c) and Airport
 * (ui_sbxapt.c), in a process of its own (sbxwin.c), with a network or without
 * one: then the editors work alone.
 *
 * This is what the window offers its tabs, and what a tab is to the window.
 * The window (ui_sbx.c) draws the tab bar and the status line, has the file
 * dialog and asks questions, opens files by what is in them, keeps the
 * operator's session with the server (client/sweatbox.h) and a few settings.
 * Nothing here knows of GLFW or OpenGL, so tests drive the whole window without
 * a display (tests/gui/sbxui.c).
 *
 * Rules for a tab, so that nothing jumps, flickers or loses a click:
 *   - it draws inside f->area with gw_at and gw_part_begin (widgets.h); the
 *     window has begun a layout space for it;
 *   - what it does with ctx->input itself is right without looking whether a
 *     dialog is open: then there is no input;
 *   - a shortcut is f->chord, only when f->typing is 0 or the shortcut cannot be
 *     typed (GK_*, or with GK_MOD_CMD);
 *   - text fields are sbw_edit, not gw_edit: Nuklear knows a field only by how
 *     many came before it, so the keyboard would move to another field whenever
 *     one appears or goes;
 *   - it does not wait: files are read and written at once (they are small),
 *     everything else is asked for and comes later.
 */
#ifndef OPENFSD_GUI_SBXWIN_H
#define OPENFSD_GUI_SBXWIN_H

#include "client/sweatbox.h"
#include "core/buf.h"
#include "gui/filebox.h"
#include "gui/model.h"
#include "gui/widgets.h"
#include "gui/xpdata.h"
#include "sweatbox/apt.h"
#include "text/gui.h"

typedef struct sbw sbw;

/* ---- a tab ---------------------------------------------------------------------------- */

enum { SBW_CONTROL = 0, SBW_SCENARIO, SBW_AIRPORT, SBW_TABS };

typedef struct {
    sbw *w;
    struct nk_context *ctx;
    struct nk_rect area; /* the tab's part of the window */
    struct nk_rect row;  /* and the row at the top, which is the Control tab's; an editor has its own there (sbw_frame.row.w 0) */
    const gui_fonts *f;
    float scale;         /* pixels per unit */
    double now;          /* seconds, only goes forward */
    uint32_t net_ms;     /* the network's time, by which aircraft are drawn */
    int chord, mods;     /* the shortcut of this frame (gui/input.h), 0: none */
    int typing;          /* a text field had the keyboard in the last frame */
    int live;            /* 0: a dialog is open (there is no input then) */
} sbw_frame;

typedef struct {
    text_ref name;       /* "Edit a scenario" */
    /* The tab's state, made with the window; NULL: no memory. */
    void *(*open)(sbw *w);
    void (*close)(void *t);
    void (*frame)(void *t, const sbw_frame *f);
    /* When it wants to be drawn again without input: a time (f->now), or < 0:
     * not. May be NULL. */
    double (*next)(void *t, double now);
    /* Is there something to lose? 1 with what it is called in name ("EIDW.airport.json"). */
    int (*unsaved)(void *t, char *name, size_t cap);
    /* Save it: 0 saved, -1 not (it said why), 1 a dialog is open for that:
     * sbw_saved later. */
    int (*save)(void *t);
    /* A file of a kind the tab edits was opened or dropped: text is its
     * content, path where it is from ("" when it is from the server: name is
     * its name). 1: taken. The tab asks itself if it has unsaved changes. */
    int (*file)(void *t, const char *path, const char *name, slice text);
    /* Lines of help for F1: key, what it does, ..., NULL. May be NULL. */
    const text_ref *help;
    /* Called for every tab, shown or not, before each frame and whenever the
     * network may have said something: go on with what takes several steps (a
     * file sent, then used). There is no frame here: nothing is drawn, and a
     * tab that is not in front (sbw_tab_shown) neither asks (sbw_ask) nor
     * brings another one up (sbw_go, sbw_open_text): the user is busy there.
     * sbw_say is fine. May be NULL. */
    void (*poll)(void *t);
    /* Something is waiting for the user in it: work that a crash left. A red
     * mark where it is opened, and a line at the start. May be NULL. */
    int (*waits)(void *t);
    /* What is shown in it, for the window's title: a session, a file. 1, or 0: nothing. */
    int (*named)(void *t, char *name, size_t cap);
    /* A file or folder was dropped on the window, whatever is in front: 1: it is for this tab, which goes to the front.
     * 0: it is opened by what is in it. May be NULL. */
    int (*drop)(void *t, const char *path);
    /* 1: it has the window down to its lower edge, without the status line, and shows itself what was said (sbw_said). */
    int bare;
} sbw_tab;

extern const sbw_tab sbx_tab_control, sbx_tab_scenario, sbx_tab_airport;

/* ---- what the window does for a tab ---------------------------------------------------- */

/* A text field (as gw_edit) that is known by its id: 1..250, of its own in the
 * tab. The keyboard stays with it whatever else comes and goes; when it is not
 * drawn any more, nothing has it. */
nk_flags sbw_edit(const sbw_frame *f, int id, char *text, int cap, nk_plugin_filter filter, const char *hint,
                  nk_flags flags);
/* Give a field the keyboard the next time it is drawn (also later in this
 * frame), all of its text selected or the cursor at its end; id 0: no field has it. */
void sbw_focus(sbw *w, int id, int select);
void sbw_focus_at(sbw *w, int id, size_t cursor); /* as sbw_focus, the cursor at this byte of its text */
int sbw_focused(const sbw *w); /* which field has it, 0 none */

/* The status line: errors stay until something else is said or 20 s have gone. */
enum { SBW_NOTE = 0, SBW_GOOD, SBW_WARN, SBW_ERROR };
void sbw_say(sbw *w, int level, const char *text);
/* For a tab without that line: what it would have now, and *level; NULL: nothing. And it was seen. */
const char *sbw_said(sbw *w, int *level);
void sbw_unsay(sbw *w);
uint32_t sbw_say_no(const sbw *w); /* another number with every sbw_say: is it still the one that I said? */
void sbw_help(sbw *w); /* as F1 */

/* The file dialog. One question or dialog at a time: a second one while one is
 * open is answered with "cancelled" at once. */
#define SBW_EXT_AIRPORT ".airport.json .apt"
#define SBW_EXT_SCENARIO ".scenario.json .air"
void sbw_file(sbw *w, const filebox_ask *ask);
/* A question with up to three answers: done gets which one (0..), -1 for Esc.
 * The first is what Enter does; `danger` is drawn as such (-1: none). */
typedef struct {
    const char *title, *text;
    const char *answer[3];
    int danger;
    void (*done)(void *ud, int answer);
    void *ud;
} sbw_question;
void sbw_ask(sbw *w, const sbw_question *q);

/* Read a file (at most SBX_FILE_MAX) or write one, all of it or nothing. 0, or
 * -1 after saying why. Both go into the recent files. */
int sbw_load(sbw *w, const char *path, buf *out);
int sbw_store(sbw *w, const char *path, const char *data, size_t n);
/* It is no airport and no scenario after all: out of the recent files. */
void sbw_forget(sbw *w, const char *path);
/* Open a file in the tab for what is in it (sbx_format_of). */
void sbw_open(sbw *w, const char *path);
void sbw_open_text(sbw *w, int tab, const char *name, slice text); /* one that came from the server */
void sbw_go(sbw *w, int tab);
/* The same for an editor that is opened from the Control tab: that for airports begins with the airport that `at` was called with last,
 * unless something else is open there. */
void sbw_editor(sbw *w, int tab);
void sbw_at(sbw *w, const char *icao); /* one of the session, "" none */
/* The airport editor has just given the session this file of the server: once for the session, whose form for the first aircraft follows.
 * "": none. */
void sbw_gave(sbw *w, const char *name);
void sbw_given(sbw *w, char *name, size_t cap);
/* What is to be known of a tab that is not in front: 0, 1: something in it is not saved, 2: work that a crash left waits there. */
int sbw_marked(const sbw *w, int tab);
/* The state of the network, for the row at the top: a dot that ends at `right`, before it in words what is the matter while it is
 * not up, at most so wide in all; its name comes when the mouse is on it. Returns where it begins. */
float sbw_net_state(const sbw_frame *f, float right, float most);
/* A key as this computer calls it: "Ctrl+K" is "Cmd+K" on a Mac. */
void sbw_key(const char *key, char *out, size_t cap);

/* After save() returned 1: it was saved (1) or not (0), so that closing the
 * window goes on or stops. */
void sbw_saved(sbw *w, int ok);

/* A few settings that last (sweatbox.conf): keys are a-z and '.', values one line. */
const char *sbw_conf(const sbw *w, const char *key); /* "" when not set */
void sbw_conf_set(sbw *w, const char *key, const char *value);
/* The directory of the window's own files, where sweatbox.conf is; "" when
 * nothing is kept (as in the tests): then write nothing. The same from a tab's
 * open() until its close(). */
const char *sbw_dir(const sbw *w);

/* The clipboard is ctx->clip, as for every text field. */

/* ---- airports the tabs share ----------------------------------------------------------- */

/* The primary airport of the session joined, and the one open in the airport editor: the
 * scenario editor shows its places on it. NULL: none.
 * *gen changes with it. The pointer is good for the frame. */
enum { SBW_APT_SESSION = 0, SBW_APT_EDITOR, SBW_APTS };
const sbx_apt *sbw_apt(const sbw *w, int which, uint32_t *gen);
void sbw_apt_set(sbw *w, int which, const sbx_apt *a); /* the owner's: it stays the tab's */
/* The layout of any airport of the session, "" the primary one, NULL: it is not here (yet). *gen: another number for every layout. */
const sbx_apt *sbw_airport(const sbw *w, const char *icao, uint32_t *gen);

/* X-Plane's airports on this computer (xpdata.h), for the airport editor. They are listed at the first call of sbw_xplane_need.
 * use: another file, which is remembered. choose: a dialog asks for it. */
xpd *sbw_xplane(const sbw *w);
void sbw_xplane_need(sbw *w);
void sbw_xplane_use(sbw *w, const char *path);
void sbw_xplane_choose(sbw *w);
int sbw_xplane_none(const sbw *w); /* it was looked for, and there is none */

/* ---- the server ------------------------------------------------------------------------ */

enum { SBW_NO_NET = 0,   /* started without a network */
       SBW_CONNECTING, SBW_ONLINE, SBW_LOST /* trying again */, SBW_FAILED /* it does not try again */ };
int sbw_net(const sbw *w, const char **reason); /* reason: why it failed or was lost, "" */
const char *sbw_net_name(const sbw *w);
int sbw_can_send(const sbw *w);                 /* online, and the sweatbox is ours to use */
const sbxc *sbw_box(const sbw *w);              /* always there; its state says what can be done */
enum { SBW_FIND_GO = 0 /* the list under the airport button */, SBW_FIND_ROUTE /* the form for new aircraft */, SBW_FIND_HERE /* the map */ };
void sbw_find(sbw *w, int who, const char *text); /* the server looks for airports: sbxc_find, sbxc_found */
void sbw_want_places(sbw *w);                     /* and sends where all of them are: sbxc_view.places */
/* Send a command line: its number for sbxc_pending and the lines that answer
 * it, or 0 after saying why not. */
uint32_t sbw_send(sbw *w, uint64_t aircraft, const char *line);
uint32_t sbw_upload(sbw *w, int kind, const char *name, const char *data, size_t n);
uint32_t sbw_download(sbw *w, int kind, const char *name);
int sbw_take(sbw *w, uint32_t cmd, char **data, size_t *n);
/* This download is for the tab SBW_*: until it is over, a card there says what is loaded and how much of it is here. */
void sbw_loading(sbw *w, int tab, uint32_t cmd, const char *name);
long long sbw_utc(const sbw *w);                /* seconds since 1970: is something expired? */
uint32_t sbw_cid(const sbw *w);                 /* the account that is signed in, 0 not known */
/* Try to connect again now (SBW_LOST, SBW_FAILED). */
void sbw_retry(sbw *w);

/* ---- the window's own side: sbxwin.c and the tests -------------------------------------- */

typedef struct {
    long long (*clock_ms)(void *ud);           /* for the conversation's times */
    long long (*utc_s)(void *ud);              /* the time of day and date, seconds since 1970 */
    void (*retry)(void *ud);
    void *ud;
    uint32_t cid;                              /* the account, 0 not known */
} sbw_host;

/* What the network does, set by the owner before each frame. */
typedef struct {
    int net;                 /* SBW_NO_NET.. */
    const char *reason, *name, *label;
    v2c *c;                  /* NULL while there is none */
    uint32_t net_ms;         /* the network's time now (v2c_network_ms); without a client the window's own clock goes on */
} sbw_link;

sbw *sbw_new(const sbw_host *h, const char *conf_path); /* conf_path "": nothing is kept */
void sbw_free(sbw *w);
void sbw_link_set(sbw *w, const sbw_link *l);
void sbw_event(sbw *w, v2c *c, const v2c_event *ev);    /* every event of the client core */
void sbw_poll(sbw *w);                                  /* often: transfers and time limits */
/* A frame, w x h units. chord, mods: gui/input.h. Returns nothing: ask below. */
void sbw_draw(sbw *w, struct nk_context *ctx, const gui_fonts *f, float width, float height, float scale, double now,
              int chord, int mods);
double sbw_next(sbw *w, double now);                    /* when to draw again without input, < 0 never */
unsigned long long sbw_changes(const sbw *w);           /* moves when the server said something */
void sbw_drop(sbw *w, const char *path);                /* a file was dropped on the window */
/* The user wants to close it: asks about unsaved work. closed: 1 when it may. */
void sbw_close(sbw *w);
int sbw_closed(const sbw *w);
int sbw_modal(const sbw *w);  /* a question, the file dialog or the help lies over everything */
int sbw_tab_shown(const sbw *w);
/* The window's title: what the tab shows, "Sweatbox", the network. */
void sbw_title(const sbw *w, char *out, size_t cap);
void *sbw_tab_state(const sbw *w, int tab);

#endif
