/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's screens, in Nuklear (docs/client.md). The client runs
 * as two kinds of process, each with one window:
 *
 *   - the launcher (ui_launcher.c): the saved networks and their accounts,
 *     what to start on each (the user's pilot and controller clients, a map
 *     window), joining a network from a link, the settings for voice
 *     (ui_voice.c), updates and adapters;
 *   - a map window (ui_map.c): one session on one network: the traffic
 *     map, the traffic list, the selected aircraft and its flight plan,
 *     chat and the log.
 *
 * The screens read their state and set a `request` for launcher.c or
 * mapwin.c to act on; they have no platform, GL or socket code
 * (backend_glfw.c draws what they build). The look is widgets.h's.
 */
#ifndef OPENFSD_GUI_UI_H
#define OPENFSD_GUI_UI_H

#include <stddef.h>
#include <stdint.h>

#include "core/text.h"
#include "gui/adapters.h"
#include "gui/clistat.h"
#include "gui/geo.h"
#include "gui/mapstat.h"
#include "gui/model.h"
#include "gui/nk.h"
#include "gui/session.h"
#include "gui/settings.h"
#include "gui/voiceset.h"
#include "gui/widgets.h"
#include "text/gui.h"

/* ==== the map window ==================================================================== */

enum { GUI_MREQ_NONE = 0, GUI_MREQ_RETRY, GUI_MREQ_CLOSE };
#define GUI_BLOCKED 6

typedef struct {
    gm_model *m;
    gs *s;             /* NULL while not connected */
    gm_view v;
    double want_range; /* > 0: set this range once the map's size is known */
    gg_map geo;        /* coastlines and borders (empty if the data did not load) */
    gui_fonts f;
    char net_title[49]; /* the network's name, for the top bar */
    int p2p;            /* V2_P2P_*, as the top bar's switch shows it */
    char group[V2_P2P_GROUP_MAX + 1];
    int request;        /* GUI_MREQ_*, for mapwin.c */
    /* widgets */
    char find[V2_LABEL_MAX + 1]; /* the top bar: filters the list; Enter searches the network */
    char chat[GM_TEXT_LEN];
    char tune[12];
    int show_log;      /* the bottom panel shows the log, not a chat channel */
    int slow;          /* this computer draws the map too slowly: it says so instead */
    int panel_closed;  /* the bottom panel is folded away */
    int follow;        /* keep the map centred on the selection */
    int drag;          /* a drag on the map is in progress */
    float drag_moved;
    unsigned chat_seen, log_seen; /* line counts at the last scroll to the end */
    int chat_shown;    /* the channel shown when chat_seen was taken */
    nk_uint chat_x, chat_y, log_x, log_y;
    struct nk_rect blocked[GUI_BLOCKED]; /* overlays on the map: no map input there */
    int nblocked;
    /* labels on the map */
    gm_label *lab;
    uint64_t *lab_session;
    size_t lab_cap, nlab;
} gui_map;

void gui_map_init(gui_map *g, gm_model *m);
void gui_map_free(gui_map *g);
/* Build one frame for a window of w x h logical units. */
void gui_map_draw(gui_map *g, struct nk_context *ctx, float w, float h);
/* Select an aircraft (and ask for its flight plan). */
void gui_map_select(gui_map *g, uint64_t session);

/* ==== the launcher ====================================================================== */

typedef struct {
    char title[49];     /* the launcher's name for the network */
    char link[512];
    char cid[16];
    char label[V2_LABEL_MAX + 1];
    char name[65];
    char password[128]; /* wiped once it is handed on */
    char group[V2_P2P_GROUP_MAX + 1];
    int p2p;            /* V2_P2P_* */
    int remember;       /* keep the password in the OS key store */
    int device_ready;   /* the device key is registered for this link and CID */
} gui_form;

enum {
    GUI_LREQ_NONE = 0,
    GUI_LREQ_SELECT,    /* req_index */
    GUI_LREQ_ADD,
    GUI_LREQ_REMOVE,    /* the selected network */
    GUI_LREQ_FORGET,    /* its saved password */
    GUI_LREQ_OPEN,      /* open window req_index (GUI_WIN_*) on it */
    GUI_LREQ_SHOW,      /* bring that window to the front */
    GUI_LREQ_CLOSE,     /* close it */
    GUI_LREQ_SIGNIN,    /* check the account */
    GUI_LREQ_CLIENT,    /* start client req_index (adapters.h) on it */
    GUI_LREQ_DIR,       /* client req_index is in dir_text ("" to look for it again) */
    GUI_LREQ_JOIN,      /* the join page: yes */
    GUI_LREQ_JOIN_NO,
    GUI_LREQ_LANGUAGE   /* req_index: a text_lang, -1 automatic */
};
/* One of a network's windows (GUI_WIN_*), as its status file says (mapstat.h). */
enum { GUI_MAP_NONE = 0, GUI_MAP_STARTING, GUI_MAP_CONNECTING, GUI_MAP_ONLINE, GUI_MAP_RECONNECTING,
       GUI_MAP_FAILED };
/* Whether the selected network's account works. */
enum { GUI_SIGN_NONE = 0, GUI_SIGN_CHECKING, GUI_SIGN_OK, GUI_SIGN_FAILED };
enum { GUI_PAGE_NET = 0, GUI_PAGE_VOICE, GUI_PAGE_PROGRAMS, GUI_PAGE_JOIN, GUI_PAGE_LANGUAGE };
/* What a clicked join link asks (request.h). */
enum { GUI_JOIN_NEW = 0, GUI_JOIN_MOVED, GUI_JOIN_BAD, GUI_JOIN_FULL };
#define GUI_NETS 16
/* One of the user's clients (clients.h). */
typedef struct {
    int found;
    char version[32];
    char dir[GAD_DIR_MAX];
    gcs_out st;
} gui_client;
typedef struct {
    char title[GUI_NETS][49];
    char where[GUI_NETS][GSET_WHERE_MAX]; /* its address, when another has the same title */
    int win[GUI_WINS][GUI_NETS]; /* GUI_MAP_* of each network's windows */
    int nnet, sel;
    int page;          /* GUI_PAGE_* */
    int language;      /* the one the user chose (text_lang), -1 automatic */
    int store;         /* the OS key store: PLAT_STORE_* (platform.h) */
    int saved;         /* a password is saved for the selected network's account */
    char win_text[GUI_WINS][400]; /* the selected network's windows, in words */
    int sign;          /* GUI_SIGN_* */
    char sign_text[400]; /* FAILED: why */
    gui_client cl[GAD_COUNT];
    int show_all;      /* also the clients that are not here */
    int dir_for;       /* the client whose folder is being typed, + 1; 0 none */
    char dir_text[GAD_DIR_MAX];
    int join_kind;     /* GUI_JOIN_* */
    char join_was[200]; /* MOVED: the address so far */
    char join_name[49]; /* ... and the network's name here */
    char join_key[24];  /* the start of the network's key, for comparing */
    int request;       /* GUI_LREQ_* */
    int req_index;
} gui_launcher;

/* The update banner: launcher.c fills it from the updater (updater.h) and
 * acts on `request`. */
enum { GUI_UPD_NONE = 0, GUI_UPD_DOWNLOADING, GUI_UPD_READY, GUI_UPD_FAILED };
enum { GUI_UREQ_NONE = 0, GUI_UREQ_RESTART, GUI_UREQ_ON_QUIT, GUI_UREQ_SKIP, GUI_UREQ_PAGE, GUI_UREQ_DISMISS };
typedef struct {
    int state;       /* GUI_UPD_* */
    char version[64];
    int percent;     /* downloading: 0..100, -1 unknown */
    char why[400];   /* failed */
    int request;     /* GUI_UREQ_* */
} gui_update;

/* The updates and adapters page: this client's version and updates, and
 * the adapters installed here. */
enum { GUI_AD_NONE = 0, GUI_AD_INSTALLED, GUI_AD_WORKING, GUI_AD_FAILED };
enum { GUI_PREQ_NONE = 0, GUI_PREQ_CHECK, GUI_PREQ_REMOVE };
#define GUI_ADAPTERS GAD_COUNT
typedef struct {
    char id[16];
    char title[48];
    char about[400];
    char installed[64]; /* "" when it is not */
    int state;          /* GUI_AD_* */
    int percent;        /* GUI_AD_WORKING: 0..100, -1 unknown */
    char why[160];
} gui_adapter;
typedef struct {
    char version[64]; /* this client's */
    int release;      /* a release build: it updates itself */
    char note[400];   /* the last update check */
    gui_adapter ad[GUI_ADAPTERS];
    int nad;
    int request;      /* GUI_PREQ_* */
    char req_id[16];
} gui_programs;

/* The voice page: the settings, and how a test goes (voiceset.h). */
enum {
    GUI_VREQ_NONE = 0,
    GUI_VREQ_SET,       /* `set` is what the user wants now */
    GUI_VREQ_TEST,      /* req_test: GVO_TEST_*, NONE to stop */
    GUI_VREQ_LEARN,     /* wait for a key to add */
    GUI_VREQ_LEARN_NO
};
typedef struct {
    const gvo_view *v;  /* NULL: no page (out of memory) */
    int os;             /* GVO_WINDOWS.. */
    voice_conf set;
    int request;        /* GUI_VREQ_* */
    int req_test;
} gui_voice;

typedef struct {
    gui_fonts f;
    gui_form form;
    gui_form join;   /* the join page's: the link, and the account to add with it */
    gui_launcher launch;
    gui_update upd;
    gui_programs prog;
    gui_voice voice;
    char form_error[400];
    int settings_open; /* the network's connection settings are unfolded */
    int account_open;  /* ... and its account */
    int settings_for;  /* ... for this network (they fold when another is chosen) */
    int focus;         /* put the cursor in the first empty field of the account */
    int p2p_there;     /* the shown network offers peer to peer: 1, -1 no, 0 not known yet */
    int sbx_there;     /* ... has a sweatbox */
    int tab;           /* the account field Tab goes to next frame: 1 CID, 2 password, 3 name */
} gui_lwin;

#define GUI_P2P_NONE T(gui_common_p2p_none)
/* The map's callsign when the user gives none: from the CID, so that two
 * users do not meet on the same one. */
void gui_map_label(const char *cid, char out[V2_LABEL_MAX + 1u]);
void gui_launcher_init(gui_lwin *g);
void gui_launcher_free(gui_lwin *g);
void gui_launcher_draw(gui_lwin *g, struct nk_context *ctx, float w, float h);

/* What the launcher's pages share. */
#define GUI_LABEL_W 0.26f /* the part of a row for its label */
/* A field's label on the left of a two-column row; the caller adds the field. */
void gui_field_row(gui_lwin *g, struct nk_context *ctx, const char *label);
/* A note under a field, in the field's column. */
void gui_field_note(gui_lwin *g, struct nk_context *ctx, const char *z, struct nk_color c);
void gui_separator(struct nk_context *ctx);
void gui_section(gui_lwin *g, struct nk_context *ctx, const char *title);
void gui_voice_draw(gui_lwin *g, struct nk_context *ctx); /* ui_voice.c */

#endif
