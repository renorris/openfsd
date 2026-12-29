/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's view model: everything the window shows, built from the
 * client core's events (src/client), with no window, GL or socket code.
 *
 * Pure like the client core: no I/O, no clock (times are passed in as
 * network milliseconds), no threads. The UI layer (ui.c) only reads it and
 * calls the session layer (session.c) for actions; the session layer feeds
 * it. tests/unit/test_gui_model.c drives it with synthetic events.
 *
 * What it keeps:
 *   - connection status (state, reason, session, round trip and loss,
 *     resumes and failovers, peer to peer);
 *   - the traffic in view: identity from HANDLE_BIND, the shown position
 *     (the client core's blended model at the frame's time), controller
 *     frequencies from ATC_CONFIG;
 *   - the selection, flight plans received (FLIGHT_PLAN), label search
 *     results (LABEL_RESULT);
 *   - text chat in channels (private per session, per frequency, broadcast,
 *     nearby, ATC, server) and a log;
 *   - the map: an orthographic projection centred on the view (the earth
 *     as a globe seen from far away), zoom and pan, picking, label
 *     placement and how often to redraw.
 */
#ifndef OPENFSD_GUI_MODEL_H
#define OPENFSD_GUI_MODEL_H

#include <stddef.h>
#include <stdint.h>

#include "client/client.h"
#include "core/text.h"
#include "v2/motion.h"
#include "v2/msg.h"

/* ---- text into fixed arrays ----------------------------------------------------------
 *
 * Appends never overflow: the text is cut at the array's end and stays
 * NUL-terminated. Numbers are written without printf (no locale). */
typedef struct {
    char *p;
    size_t cap; /* bytes in p, NUL included (>= 1) */
    size_t n;
} gm_str;

void gm_str_init(gm_str *s, char *p, size_t cap);
void gm_str_putn(gm_str *s, const char *p, size_t n);
void gm_str_puts(gm_str *s, const char *z);
void gm_str_putc(gm_str *s, char c);
void gm_str_u64(gm_str *s, uint64_t v);
void gm_str_i64(gm_str *s, int64_t v);
/* v with exactly `decimals` digits after the point (0..6), rounded. */
void gm_str_fixed(gm_str *s, double v, int decimals);
/* v as `digits` lower-case hex digits (1..16), zero-padded. */
void gm_str_hex(gm_str *s, uint64_t v, int digits);
/* v as at least `width` decimal digits, zero-padded. */
void gm_str_zpad(gm_str *s, uint64_t v, int width);
/* Copy a received string: bytes below 0x20 and DEL become '?'. */
void gm_str_text(gm_str *s, const char *p, size_t n);
/* A text with placeholders (core/text.h) and its values, cut between two characters. */
void gm_str_fmt(gm_str *s, const char *fmt, ...) TEXT_PRINTF(2, 3);

/* Frequency in kHz as "122.800"; altitude as the data block shows it
 * ("350" hundreds of feet, "A045" below 10,000 ft... see model.c). */
void gm_fmt_freq(gm_str *s, uint32_t khz);
/* Parse "122.8", "122.800" or "122800" to kHz (118.000..999.999 MHz rules
 * are the caller's). 0, or -1. */
int gm_parse_freq(const char *z, uint32_t *khz);

/* ---- the map ------------------------------------------------------------------------- */

#define GM_PPNM_MIN 0.04  /* pixels per nm at the centre: the globe is 275 pixels across */
#define GM_PPNM_MAX 400.0 /* an apron */

typedef struct {
    double lat0, lon0; /* centre, degrees */
    double ppnm;       /* pixels per nautical mile */
    float x, y, w, h;  /* viewport on the screen, pixels */
} gm_view;

void gm_view_init(gm_view *v, double lat, double lon, double range_nm, float w, float h);
void gm_view_set_rect(gm_view *v, float x, float y, float w, float h);
/* Screen position of a point. 0, or -1 on the far side of the globe (more
 * than 90 degrees from the centre: no position there). Distances from the
 * centre are true at the centre and shrink toward the globe's edge: a point
 * d nm away is sin(d / R) * R nm out on the screen (R the earth's radius in
 * nm). */
int gm_project(const gm_view *v, double lat, double lon, float *x, float *y);
/* The point at a screen position (any; off the globe, the point on its edge
 * in that direction). 0, or -1 when (x, y) is off the globe. */
int gm_unproject(const gm_view *v, float x, float y, double *lat, double *lon);
/* The globe's radius on the screen, pixels. */
double gm_globe_px(const gm_view *v);
/* Drag the map by (dx, dy) pixels: what was under p is now under p + d. */
void gm_view_pan(gm_view *v, float dx, float dy);
/* Zoom by factor (> 1: in) keeping the point under (ax, ay) where it is;
 * about the centre when (ax, ay) is off the globe or would be after. */
void gm_view_zoom(gm_view *v, double factor, float ax, float ay);
/* Great-circle distance from the centre to the farthest corner, nm; the
 * horizon (90 degrees) when a corner is off the globe. */
double gm_view_radius_nm(const gm_view *v);
/* From the centre to the nearer edge (what gm_view_init takes): the
 * great-circle distance while that edge is on the globe; past the globe's
 * edge, the horizon plus the screen distance beyond it, so zoom levels
 * with the whole globe in view still differ. */
double gm_view_range_nm(const gm_view *v);
/* Whether the nearer edge is past the globe's edge (the whole globe's width
 * or height is in view). */
int gm_view_whole(const gm_view *v);
/* Great-circle distance in nm and initial true bearing in degrees. */
double gm_dist_nm(double lat1, double lon1, double lat2, double lon2);
double gm_bearing_deg(double lat1, double lon1, double lat2, double lon2);
/* The point at distance nm on bearing deg from (lat, lon). */
void gm_destination(double lat, double lon, double bearing_deg, double nm, double *lat2, double *lon2);
/* Grid spacing in degrees and range-ring spacing in nm for this zoom. */
double gm_grid_step_deg(const gm_view *v);
double gm_ring_step_nm(const gm_view *v);

/* v2 binary angles to degrees and back (docs/protocol-v2-motion.md). */
double gm_lat_deg(uint32_t lat);
double gm_lon_deg(uint32_t lon);
uint32_t gm_lat_bin(double deg);
uint32_t gm_lon_bin(double deg);

/* ---- label placement ------------------------------------------------------------------
 *
 * Eight slots around a symbol, clockwise from upper right: 0 upper right,
 * 1 right, 2 lower right, 3 below, 4 lower left, 5 left, 6 upper left,
 * 7 above. Labels are placed in the order given (the caller puts the
 * selection first), each in the slot that overlaps placed labels, other
 * symbols and the viewport's edges least; the slot a label had before keeps
 * it unless another is clearly better, so labels do not jump around. */
#define GM_LABEL_SLOTS 8

typedef struct {
    float x, y; /* symbol centre */
    float w, h; /* label size */
    int prev;   /* slot last frame, or -1 */
    int slot;   /* out: chosen slot */
    float lx, ly; /* out: label's top left corner */
} gm_label;

void gm_label_rect(const gm_label *l, int slot, float gap, float *x, float *y);
/* vw, vh: the viewport (labels at 0..vw, 0..vh); gap: symbol to label;
 * sym: half the symbol's size. */
void gm_place_labels(gm_label *ls, size_t n, float vx, float vy, float vw, float vh, float gap, float sym);

/* ---- traffic -------------------------------------------------------------------------- */

typedef struct {
    uint64_t session;
    uint32_t handle;
    uint8_t kind;  /* V2_ROLE_* */
    uint8_t flags; /* V2_BIND_* */
    uint8_t rating;
    uint32_t cid;
    uint32_t sim_type;
    char label[V2_LABEL_MAX + 1];
    char aircraft[17];
    char real_name[65];
    /* shown position (gm_set_pose) */
    int have_pose;
    double lat, lon;      /* degrees */
    double alt_ft;
    double gs_kt, trk_deg; /* ground speed and track */
    double hdg_deg;
    double vs_fpm;
    int on_ground;
    uint16_t squawk;      /* octal digits as an integer: 01200 */
    uint8_t xpdr_mode;    /* V2_XPDR_* */
    uint32_t last_ms;     /* network time of the newest state */
    unsigned long long updates;
    /* controllers (ATC_CONFIG) */
    uint8_t facility;
    uint32_t range_nm;
    uint8_t nfreq;
    uint32_t freq_khz[V2_MAX_FREQS];
    /* layout (ui.c) */
    int label_slot;
    float sx, sy;
    int on_screen;
} gm_traffic;

/* ---- flight plans, search, chat, log --------------------------------------------------- */

enum { GM_PLAN_NONE = 0, GM_PLAN_ASKED, GM_PLAN_HAVE, GM_PLAN_MISSING };

typedef struct {
    uint64_t session;
    int state;            /* GM_PLAN_* */
    uint32_t at_ms;       /* when it arrived or was asked for */
    uint32_t revision;
    char rules[5], aircraft[65], tas[9], dep[9], dep_time[9], act_dep_time[9], alt[17], dest[9];
    char hrs_enroute[5], min_enroute[5], hrs_fuel[5], min_fuel[5], alternate[9];
    char remarks[1025], route[2049];
} gm_plan;
#define GM_PLANS 64

typedef struct {
    uint64_t session;
    uint8_t kind;
    uint32_t distance_dnm; /* tenths of a nm, 0xFFFFFFFF unknown */
    char label[V2_LABEL_MAX + 1];
} gm_candidate;

enum { GM_SEARCH_NONE = 0, GM_SEARCH_PENDING, GM_SEARCH_DONE };

typedef struct {
    int state;
    uint32_t query_id;
    char label[V2_LABEL_MAX + 1];
    size_t count;
    gm_candidate c[V2_MAX_CANDIDATES];
} gm_search;

enum { GM_CH_SERVER = 0, GM_CH_PRIVATE, GM_CH_FREQ, GM_CH_BROADCAST, GM_CH_ATC, GM_CH_NEARBY };

#define GM_CHANNELS 24
#define GM_CHAN_LINES 128
#define GM_TEXT_LEN 512

typedef struct {
    uint32_t t_ms;
    uint64_t from;
    int outgoing;
    char who[24];
    char text[GM_TEXT_LEN];
} gm_line;

typedef struct {
    int used;
    int kind;            /* GM_CH_* */
    uint64_t session;    /* GM_CH_PRIVATE */
    uint32_t freq_khz;   /* GM_CH_FREQ */
    char title[48];
    gm_line lines[GM_CHAN_LINES];
    unsigned head, count; /* ring: the oldest is lines[(head + GM_CHAN_LINES - count) % GM_CHAN_LINES] */
    unsigned unread;
    uint32_t last_ms;
} gm_channel;

#define GM_LOG_LINES 256
#define GM_LOG_LEN 480

typedef struct {
    uint32_t t_ms;
    int level; /* 0 info, 1 warning, 2 error */
    char text[GM_LOG_LEN];
} gm_logline;

/* ---- connection status ---------------------------------------------------------------- */

enum { GM_OFFLINE = 0, GM_CONNECTING, GM_ONLINE, GM_RECONNECTING, GM_FAILED };

typedef struct {
    int state;               /* GM_* */
    char reason[320];        /* why it failed or dropped */
    int refused;             /* GM_FAILED: the server refused the login (not: no server) */
    uint64_t session;
    char label[V2_LABEL_MAX + 1];
    char server[80];         /* host:port of the join link */
    int auth;                /* V2_AUTH_* of the last login */
    int need_password;       /* the device key was refused and no password is known */
    unsigned long long logins, resumes, failovers, drops;
    /* transport (v2c_conn_stats) */
    int have_rtt;
    double rtt_ms, loss_pct;
    unsigned long long bytes_rx, bytes_tx;
    /* peer to peer */
    uint8_t p2p_mode;
    int p2p_offered;         /* whether the network has it: 1, 0, -1 not known yet */
    int sweatbox;            /* the same for a sweatbox, also one that is switched off */
    char network[V2_NETWORK_MAX + 1]; /* what the server calls it, as it came (gset_net_named cleans it) */
    int language_said;       /* 1: which language the user's account has is known: a tag, "" none */
    char language[V2_LANGUAGE_MAX + 1u];
    size_t p2p_peers, p2p_direct;
    int device_registered;
} gm_status;

/* ---- the model ------------------------------------------------------------------------ */

typedef struct {
    gm_status st;
    /* traffic: dense array and a session index */
    gm_traffic *tr;
    size_t ntr, captr;
    uint32_t *idx;   /* open addressing: index + 1, 0 empty */
    size_t idxcap;
    uint64_t selected; /* session, 0 none */
    gm_plan plans[GM_PLANS];
    gm_search search;
    uint32_t next_query;
    gm_channel ch[GM_CHANNELS];
    int active_ch;   /* the channel the chat pane shows */
    gm_logline log[GM_LOG_LINES];
    unsigned log_head, log_count;
    unsigned long long changes; /* bumps on every change the window shows (redraw) */
} gm_model;

/* NULL on out of memory. */
gm_model *gm_new(void);
void gm_free(gm_model *m);
/* Forget the session (traffic, plans, search) but keep chat and log: a new
 * connection. */
void gm_reset_session(gm_model *m);

void gm_log(gm_model *m, uint32_t t_ms, int level, const char *text);
const gm_logline *gm_log_at(const gm_model *m, unsigned i); /* 0 = oldest */

/* A client core event at network time t_ms (only fields of the event and
 * of its aircraft and message are read). */
void gm_on_event(gm_model *m, const v2c_event *ev, uint32_t t_ms);
/* A reliable message (also called by gm_on_event for V2C_EV_MESSAGE). */
void gm_on_message(gm_model *m, const v2_msg *msg, uint32_t t_ms);

/* The connection is being made (before the first event). */
void gm_connecting(gm_model *m, const char *server, const char *label);
/* The title of the map's window: whose map, and of which network ("": not known). */
void gm_map_title(char *out, size_t cap, const char *callsign, const char *network);
/* The user disconnected (logoff). */
void gm_disconnected(gm_model *m, const char *why);

/* Traffic. */
gm_traffic *gm_find(const gm_model *m, uint64_t session);
gm_traffic *gm_bind(gm_model *m, const v2c_aircraft *ac);
void gm_unbind(gm_model *m, uint64_t session);
/* The shown pose of session at a frame (from v2c_pose), its newest state's
 * flags and discrete state. */
void gm_set_pose(gm_model *m, uint64_t session, const v2_pose *p, uint8_t mflags, const v2_discrete *disc,
                 uint32_t last_ms);
/* Name for a session: its label in view, a search result's, or "#" and
 * the low six hex digits. */
void gm_name_of(const gm_model *m, uint64_t session, gm_str *out);

/* Selection and picking. */
void gm_select(gm_model *m, uint64_t session);
/* The traffic nearest to (x, y) on the screen within radius pixels (using
 * the positions of the last layout), or 0. */
uint64_t gm_pick(const gm_model *m, float x, float y, float radius);
/* Traffic whose label contains `filter` (case-insensitive; "" all), in
 * label order: indices into m->tr, at most cap. */
size_t gm_filter(const gm_model *m, const char *filter, size_t *out, size_t cap);

/* Flight plans. */
gm_plan *gm_plan_find(gm_model *m, uint64_t session);
/* Mark a plan asked for (FLIGHT_PLAN_QUERY sent). */
void gm_plan_asked(gm_model *m, uint64_t session, uint32_t t_ms);

/* Label search: the id to send in LABEL_SEARCH. */
uint32_t gm_search_begin(gm_model *m, const char *label);

/* Chat. The channel for a TEXT (find or create; -1 if it has no place). */
int gm_chat_route(gm_model *m, const v2_text *t, uint64_t own, int outgoing);
int gm_chat_channel(gm_model *m, int kind, uint64_t session, uint32_t freq_khz);
void gm_chat_add(gm_model *m, int ch, uint32_t t_ms, uint64_t from, int outgoing, const char *who, const char *text,
                 size_t n);
/* Where text typed into channel ch goes. 0, or -1 (the server channel: no
 * sending). */
int gm_chat_dest(const gm_model *m, int ch, v2_dest *out);
const gm_line *gm_chat_line(const gm_model *m, int ch, unsigned i); /* 0 = oldest */
void gm_chat_open(gm_model *m, int ch); /* show it: unread = 0 */

/* How long until the map should be drawn again for motion alone: half a
 * pixel of movement of the fastest aircraft on the screen, 16..1000 ms;
 * -1 if nothing on the screen moves. */
int gm_anim_interval_ms(const gm_model *m, const gm_view *v);

/* The pace of a window the processor draws, without a graphics driver: half
 * the time at most goes into drawing, the rest is for input and the network. */
typedef struct {
    unsigned n;
    double avg; /* seconds a frame takes, over the last few */
} gm_pace;
void gm_pace_add(gm_pace *p, double took_s);
/* From the start of one frame to the next, frame_s at least. */
double gm_pace_gap(const gm_pace *p, double frame_s);
/* A map this slow helps nobody: known after a few frames. */
int gm_pace_slow(const gm_pace *p);

/* One axis of a window that has to be on the screen as a whole: *at and *size
 * are its content, before and after are its frame's borders on either side,
 * from and len the part of the screen that is free (without the taskbar). It
 * gets smaller only when it does not fit, never below min; then it moves no
 * further than it must. The near edge, where a title bar is, wins. */
void gm_fit(int *at, int *size, int before, int after, int min, int from, int len);

/* Convert a pose: degrees, feet, knots. */
void gm_pose_to(const v2_pose *p, double *lat, double *lon, double *alt_ft, double *gs_kt, double *trk_deg,
                double *hdg_deg, double *vs_fpm);

#endif
