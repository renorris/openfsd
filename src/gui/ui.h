/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's screens, in Nuklear: the traffic map, the traffic list
 * with label search, the selected aircraft and its flight plan, chat, the
 * log, the status bar and the connect form. It reads the view model and
 * calls the session for actions; it has no platform, GL or socket code
 * (backend_glfw.c draws what it builds) and leaves connecting and
 * disconnecting to main.c through `request`.
 */
#ifndef OPENFSD_GUI_UI_H
#define OPENFSD_GUI_UI_H

#include <stddef.h>
#include <stdint.h>

#include "gui/model.h"
#include "gui/nk.h"
#include "gui/session.h"

typedef struct {
    char title[49];     /* the launcher's name for the network */
    char link[512];
    char cid[16];
    char label[V2_LABEL_MAX + 1];
    char name[65];
    char password[128]; /* wiped once the session has its copy */
    char group[V2_P2P_GROUP_MAX + 1];
    int p2p;            /* V2_P2P_* */
    int remember;       /* keep the password in the OS key store */
    int device_ready;   /* the device key is registered for this link and CID */
} gui_form;

enum { GUI_REQ_NONE = 0, GUI_REQ_CONNECT, GUI_REQ_DISCONNECT };

/* The launcher (shown while not connected): the saved networks, the form
 * for the selected one (gui_form), and what it starts: the map (connect)
 * and the vPilot adapter. main.c fills it and acts on `request`. */
enum {
    GUI_LREQ_NONE = 0,
    GUI_LREQ_SELECT,  /* req_index */
    GUI_LREQ_ADD,
    GUI_LREQ_REMOVE,  /* the selected network */
    GUI_LREQ_FORGET,  /* its saved password */
    GUI_LREQ_VPILOT,  /* start vPilot on it */
    GUI_LREQ_INSTALL  /* install the vPilot adapter */
};
enum { GUI_VP_HIDDEN = 0, GUI_VP_MISSING, GUI_VP_INSTALLING, GUI_VP_READY, GUI_VP_STARTING, GUI_VP_RUNNING,
       GUI_VP_ONLINE, GUI_VP_FAILED };
#define GUI_NETS 16
typedef struct {
    char title[GUI_NETS][49];
    int nnet, sel;
    char store[48];   /* the OS key store's name, "" if there is none */
    int saved;        /* a password is saved for the selected network's account */
    int vp;           /* GUI_VP_*: the vPilot adapter here (HIDDEN: not for this computer) */
    char vp_text[160];
    int request;      /* GUI_LREQ_* */
    int req_index;
} gui_launcher;

/* The update banner: main.c fills it from the updater (updater.h) and acts
 * on `request`. */
enum { GUI_UPD_NONE = 0, GUI_UPD_DOWNLOADING, GUI_UPD_READY, GUI_UPD_FAILED };
enum { GUI_UREQ_NONE = 0, GUI_UREQ_RESTART, GUI_UREQ_ON_QUIT, GUI_UREQ_SKIP, GUI_UREQ_PAGE, GUI_UREQ_DISMISS };
typedef struct {
    int state;       /* GUI_UPD_* */
    char version[64];
    int percent;     /* downloading: 0..100, -1 unknown */
    char why[200];   /* failed */
    int request;     /* GUI_UREQ_* */
} gui_update;

/* The Programs window: this client's version and updates, and the client
 * adapters it installs, updates, removes and starts (updater.h). main.c
 * fills it and acts on `request` for `req_id`. */
enum { GUI_AD_NONE = 0, GUI_AD_INSTALLED, GUI_AD_WORKING, GUI_AD_FAILED };
enum { GUI_PREQ_NONE = 0, GUI_PREQ_CHECK, GUI_PREQ_INSTALL, GUI_PREQ_REMOVE, GUI_PREQ_LAUNCH };
#define GUI_ADAPTERS 4
typedef struct {
    char id[16];
    char title[48];
    char about[120];
    char installed[64]; /* "" when it is not */
    int state;          /* GUI_AD_* */
    int percent;        /* GUI_AD_WORKING: 0..100, -1 unknown */
    char why[160];
} gui_adapter;
typedef struct {
    int open;
    char version[64]; /* this client's */
    int release;      /* a release build: it updates itself and installs adapters */
    char note[160];   /* the last update check */
    gui_adapter ad[GUI_ADAPTERS];
    int nad;
    int request;      /* GUI_PREQ_* */
    char req_id[16];
} gui_programs;

typedef struct {
    gm_model *m;
    gs *s;           /* NULL while not connected */
    gm_view v;
    double want_range; /* > 0: set this range once the map's size is known */
    gui_form form;
    gui_launcher launch;
    int request;     /* GUI_REQ_*, for main.c to act on */
    gui_update upd;
    gui_programs prog;
    char form_error[160];
    /* widgets */
    char filter[V2_LABEL_MAX + 1];
    char search[V2_LABEL_MAX + 1];
    char chat[GM_TEXT_LEN];
    char tune[12];
    int drag;        /* a drag on the map is in progress */
    float drag_moved;
    unsigned chat_seen, log_seen; /* line counts at the last scroll to the end */
    int chat_shown;  /* the channel shown when chat_seen was taken */
    nk_uint chat_x, chat_y, log_x, log_y;
    /* labels on the map */
    gm_label *lab;
    uint64_t *lab_session;
    size_t lab_cap, nlab;
} gui;

void gui_init(gui *g, gm_model *m);
void gui_free(gui *g);
/* Colours and spacing. */
void gui_style(struct nk_context *ctx);
/* Build one frame for a window of w x h logical units. */
void gui_draw(gui *g, struct nk_context *ctx, float w, float h);
/* Select an aircraft (and ask for its flight plan). */
void gui_select(gui *g, uint64_t session);

#endif
