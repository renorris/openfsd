/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The nas engine's insides, shared by its files:
 *   engine.c     lifecycle, the v2 session and what it sees (open positions,
 *                flight plans, tracks, text), the UDP side channel
 *   endpoints.c  the HTTP documents, sign-in and the hub upgrade
 *   hubcalls.c   the hub methods the client invokes, and the topic table
 *   stars.c      the STARS display: tracks, consolidation, commands
 *   eram.c       the ERAM display: targets, tracks, data blocks, messages
 *   tower.c      the tower displays: ASDE-X and Saab SAID, tower cab, ground
 *                targets
 *   strips.c     flight strips: printers and bays
 *   tdls.c       departure clearances, TDLS dumps, hold annotations, FRDs
 *   frec.c       shared facility records (v2 FACILITY_DATA): the state the
 *                tower displays, strips and clearances share with every
 *                controller of the facility
 *   positions.c  open positions: this session's record (primary and
 *                secondary positions), everyone's, the controller list,
 *                who owns what on which position, the facility leader
 *   plans.c      flight plans: every plan of the network the client is
 *                shown (the ARTCC's, and those of aircraft in view)
 *
 * Display modules (STARS, ERAM, tower) plug in at three places: a row in
 * the hub method table (hubcalls.c), a row in the topic table (what a
 * subscription pushes first), and the view hooks (nas_view_*) that tell
 * them about targets, tracks and plans. Their actions go out through the
 * nas_send_* helpers below, as the v2 ATC messages every controller uses.
 */
#ifndef OPENFSD_NAS_INTERNAL_H
#define OPENFSD_NAS_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "http/http.h"
#include "link/alias.h"
#include "nas/acdata.h"
#include "nas/dto.h"
#include "nas/eram.h"
#include "nas/facility.h"
#include "nas/hub.h"
#include "nas/nas.h"
#include "nas/nasrec.h"
#include "nas/navdata.h"
#include "nas/posrec.h"
#include "nas/stars.h"
#include "nas/strips.h"
#include "nas/tower.h"
#include "nas/surface.h"
#include "net/udp.h"

#define NAS_MAX_TOKENS 4
#define NAS_MAX_NEG 8
#define NAS_MAX_CONNS 8
#define NAS_MAX_SUBS 64
#define NAS_MAX_WAIT 16
#define NAS_SECRET_MAX 256
#define NAS_INFO_MAX 1024

enum { NAS_S_NONE, NAS_S_LOGIN, NAS_S_ONLINE };

/* Signed-in credentials (POST /api/fsd-jwt) and the local token for them. */
typedef struct {
    char token[44];          /* "" unused */
    uint32_t cid;
    char secret[NAS_SECRET_MAX];
    long long expires_ms;
} nas_cred;

/* A negotiated hub connection waiting for its WebSocket. */
typedef struct {
    char id[24];             /* "" unused */
    uint32_t cid;
    char secret[NAS_SECRET_MAX];
    long long expires_ms;
} nas_neg;

typedef struct nas_conn nas_conn;
struct nas_conn {
    nas *e;
    nas_hub *h;
    char conn_id[24];
    uint32_t cid;
    char secret[NAS_SECRET_MAX];
    int configured;          /* GetServerConfiguration answered: calls may go out */
    nas_topic subs[NAS_MAX_SUBS];
    size_t nsubs;
    int udp_ok;
    udp_addr udp;
};

/* The shared track of a target (v2 TRACK): the source of truth for owner,
 * handoff, point-outs and the data controllers set. */
typedef struct {
    uint32_t revision;
    uint64_t writer, owner, handoff_to;
    uint64_t beacon_by;            /* who set the code (0 unknown) */
    char owner_label[17];
    uint32_t temp_alt, final_alt;  /* feet, 0 none */
    uint16_t beacon;               /* octal value, V2_CODE_NONE */
    char voice[9];
    char scratchpad[65], scratchpad2[65];
    char global_data[257];
    uint8_t npo;
    v2_track_po po[V2_MAX_POINTOUTS];
} nas_track;

/* What the STARS display keeps per target (its shared state is in
 * records: STARS_TCP, NAS_TRACK). */
typedef struct {
    uint32_t gen;                  /* the client has the track from this StarsTracks generation */
    uint8_t nhist;
    nas_stars_hist hist[NAS_STARS_HIST]; /* newest first, one per scan */
} nas_stars_ac;

#define NAS_ERAM_HIST 5             /* history entries kept per target */

/* What the ERAM display keeps per target. */
typedef struct {
    uint8_t init;                  /* the fields below that start at -1 are set */
    uint32_t gen[3];               /* the client has the target, track, block from this generation */
    char sent[LNK_NAME_MAX + 1];   /* the aircraft id the client knows them by */
    uint8_t fmt;                   /* the data block format sent, +1 (0: none) */
    uint8_t reached;               /* reached the assigned altitude */
    uint32_t reached_for;          /* the assigned altitude (feet) the latch is for */
    uint8_t recent_shown;          /* the track was sent with a recent handoff peer */
    /* A display that may not change its sector's data blocks (an observer,
     * an inactive session) keeps its own changes here. */
    uint8_t ovl;                   /* the fields below apply */
    uint8_t o_dwell, o_hsf_off;
    int8_t o_leader, o_length;     /* -1: the defaults */
    uint64_t o_fdb;                /* the FDB is forced while this session owns the track */
    uint32_t hist_seq;             /* the last history entry's number */
    uint8_t nhist;                 /* entries the client has, newest first */
    uint32_t hist[NAS_ERAM_HIST];
    uint8_t have_last;             /* the previous sweep's sample, for the next entry */
    double last_lat, last_lon;
    int last_alt, last_beacon, last_symbol; /* -1: none */
} nas_eram_ac;

#define NAS_TWR_SLOTS 8             /* facilities with tower topics (a bit each) */

/* What the tower displays keep per target (their shared state is in
 * facility records, frec.c). */
typedef struct {
    uint8_t has[6];                /* per kind: the facility slots whose topic has it */
    char sent[LNK_NAME_MAX + 1];   /* the aircraft id the client knows targets by */
    uint8_t nhist;                 /* positions, newest first, one per sweep */
    nas_point hist[NAS_ASDEX_HIST];
    uint8_t have_last;
    nas_point last;
    uint8_t was_air;               /* seen airborne: */
    uint32_t air_ms;               /*   when last (network ms) */
} nas_tower_ac;

/* What the shared state module keeps per target. */
typedef struct {
    uint8_t seen, airborne;        /* for departures: on the ground when first seen, then airborne */
} nas_shared_ac;

/* Someone in view (v2c_aircraft.user). */
typedef struct {
    char name[LNK_NAME_MAX + 1];   /* the callsign the client knows */
    char id[17];                   /* open position id */
    uint64_t session;
    int have_atc;
    uint8_t facility, nfreq;
    uint32_t freq_khz[V2_MAX_FREQS];
    uint8_t *fp;                   /* the newest FLIGHT_PLAN, encoded */
    size_t fp_len;
    long long fp_at;               /* unix seconds it arrived */
    char ecid[4];                  /* computer id */
    char status[12];               /* what the client was last told */
    int have_track;
    nas_track trk;
    nas_shared_ac sh;
    nas_stars_ac stars;
    nas_eram_ac eram;
    nas_tower_ac tower;
} nas_ac;

/* Requests waiting for the network's answer. */
typedef struct {
    int kind;                      /* 0 free, W_* */
    int act;                       /* W_LOOKUP, W_REPLY: what for (L_*) */
    uint64_t session;              /* W_REPLY: who answers (VERSION: who it is about) */
    uint32_t id;                   /* req_id, query id */
    nas_conn *conn;
    char inv[32];                  /* the hub invocation to complete ("" none) */
    char method[40];
    http_req *r;                   /* W_METAR */
    char stations[8][8];           /* W_METAR */
    char callsign[V2_LABEL_MAX + 1]; /* W_LOOKUP, W_REPLY: who was asked for */
    unsigned nst, got;
    buf text;
    char *msg;                     /* W_TEXT: the text to send once found */
    long long deadline_ms;
} nas_wait;
enum { W_CODE = 1, W_METAR, W_LOOKUP, W_REPLY };
/* What a lookup by callsign is for. */
enum { L_TEXT = 1, L_REALNAME, L_ATIS, L_KILL, L_INFO, L_VERSION };

#define NAS_STARS_CA_MAX 64
#define NAS_STARS_LOST_MAX 32

typedef struct {
    char key[36];                  /* the STARS_CA record's key */
    char fac[NAS_ID_MAX + 1];
    uint8_t clear;                 /* passes in a row without the conflict */
} nas_stars_ca_count;

typedef struct {
    char id[17];                   /* the track id the client has */
    uint64_t until;                /* endpoint clock: then it goes */
} nas_stars_lost;

/* The STARS display's engine-wide state. */
typedef struct {
    uint32_t gen;                  /* bumped by every StarsTracks subscription (never 0 once used) */
    uint64_t next_scan;            /* endpoint clock, us */
    uint32_t consol_sig;           /* the consolidation the client was last given */
    int consol_sent;
    uint32_t coord_sig;            /* the coordination lists the client was last given */
    int coord_sent;
    uint64_t next_coord;           /* endpoint clock, us: timed coordination states */
    uint32_t unsup_seq;            /* unsupported blocks made here */
    /* automation (starsauto.c) */
    uint64_t next_auto;            /* endpoint clock: the next pass */
    uint64_t next_metar;           /* endpoint clock: the system altimeter's next METAR */
    char metar_station[8];         /* the station asked */
    int altim;                     /* the system altimeter, hundredths of an inch (-1 unknown) */
    nas_stars_ca_count ca[NAS_STARS_CA_MAX]; /* the leader's clear passes per conflict */
    size_t nca;
    nas_stars_lost lost[NAS_STARS_LOST_MAX]; /* tracks whose target was lost, waiting for a coast record */
    size_t nlost;
} nas_stars_state;

#define NAS_ERAM_SHOWN 64           /* route lines, CRR groups, conflicts, record tracks the client has */
#define NAS_ERAM_LOCAL_LINES 8      /* an observer's own route lines */
#define NAS_ERAM_LOST 32

/* What the client was sent of a list of keyed entities. */
typedef struct {
    size_t n;
    char id[NAS_ERAM_SHOWN][65];   /* a record key (NAS_FREC_KEY_MAX) */
    uint32_t sig[NAS_ERAM_SHOWN];  /* of what was sent */
} nas_eram_shown;

/* The ERAM display's engine-wide state. */
typedef struct {
    uint32_t gen[3];               /* targets, tracks, blocks: bumped by each subscription */
    uint64_t next_sweep;           /* endpoint clock, us */
    int have_local;                /* an observer's or inactive display's own configuration: */
    int vector_minutes, crr_color; /*   (not the sector's) */
    uint64_t next_auto;            /* endpoint clock: the next automation pass */
    uint64_t next_ca;              /* endpoint clock: the next conflict alert pass (leader) */
    nas_eram_shown lines, crr, conflicts, vtracks;
    int have_ql;                   /* an observer's or inactive display's own quick look */
    nas_eqlrec ql;
    nas_erouterec *local_line[NAS_ERAM_LOCAL_LINES]; /* an observer's own route lines (key: callsign) */
    struct {
        char aid[LNK_NAME_MAX + 1];
        uint64_t until;            /* endpoint clock */
    } lost[NAS_ERAM_LOST];         /* tracks whose target left, waiting for a coast record */
    size_t nlost;
    uint32_t nexrad_sig;           /* the NEXRAD picture sent (0 none yet) */
    int nexrad_sent;
} nas_eram_state;

/* A facility with tower topics: an ATCT, or the ARTCC (ground targets). */
typedef struct {
    char id[NAS_ID_MAX + 1];       /* "" unused */
    int have_field;
    int32_t field_cm;              /* the field's elevation, from aircraft on the ground */
} nas_tower_slot;

#define NAS_FREC_FAC_MAX 32         /* shared facility records (frec.c) */
#define NAS_FREC_KEY_MAX 64
#define NAS_FREC_MAX 4096

/* A surface track the client has whose target went away: it waits a
 * little for the facility leader's coast record before it is deleted. */
#define NAS_TWR_LOST 32
typedef struct {
    char id[17];                   /* "" unused */
    int slot, sys;
    uint64_t until;                /* endpoint clock */
} nas_tower_lost;

/* A facility's surface geometry (safety logic), loaded when first needed. */
#define NAS_TWR_GEO 8
typedef struct {
    char fac[NAS_ID_MAX + 1];      /* "" unused */
    int tried;
    nas_sl_airport *ap;            /* NULL: none (no runways known) */
} nas_tower_geoent;

/* What the facility leader remembers between passes (towerauto.c). */
typedef struct {
    char fac[NAS_ID_MAX + 1];
    int sys;
    uint64_t session;
    char id[17];                   /* the track id */
    uint8_t seen;                  /* in this pass */
    uint8_t departed;              /* climbed out of coverage */
    nas_sl_coast snap;             /* the data block as last seen */
} nas_tower_tracked;

typedef struct {
    char fac[NAS_ID_MAX + 1];
    char key[NAS_FREC_KEY_MAX + 1];
    int clear;                     /* passes without it */
} nas_tower_alert_count;

/* The tower displays' engine-wide state. */
typedef struct {
    nas_tower_slot slot[NAS_TWR_SLOTS];
    uint64_t next_sweep;           /* endpoint clock, us */
    nas_tower_lost lost[NAS_TWR_LOST];
    nas_tower_geoent geo[NAS_TWR_GEO];
    nas_tower_tracked *trk;        /* the leader's */
    size_t ntrk, captrk;
    nas_tower_alert_count *ac;
    size_t nac, capac;
} nas_tower_state;

/* Shared facility records (frec.c): a copy of each record of the
 * facilities subscribed to, as the server orders them. */
typedef struct {
    char fac[NAS_FREC_FAC_MAX + 1];
    uint8_t kind;                  /* NAS_FK_* */
    char key[NAS_FREC_KEY_MAX + 1];
    uint64_t subject, writer;
    uint32_t rev;
    uint8_t *val;
    size_t len;
    uint8_t stale;                 /* not seen from the server since a resync began */
} nas_frec;

/* Record kinds. */
enum {
    NAS_FK_ASDEX_ANNOT = 1,        /* a surface track's shared state (key: the target) */
    NAS_FK_ASDEX_TEMP = 2,         /* temporary data (key: its id) */
    NAS_FK_ASDEX_SET = 3,          /* a temporary data set (key: its number) */
    NAS_FK_ASDEX_SAFETY = 4,       /* the safety logic configuration (key: "") */
    NAS_FK_SAID_ANNOT = 5,         /* the same for Saab SAID */
    NAS_FK_SAID_TEMP = 6,
    NAS_FK_SAID_SET = 7,
    NAS_FK_ASDEX_HOLD = 8,         /* the active hold bars (key: ""; the leader's) */
    NAS_FK_ASDEX_ALERT = 9,        /* a safety logic alert (key: its id; the leader's) */
    NAS_FK_STRIP = 10,             /* a flight strip item (key: its id) */
    NAS_FK_ASDEX_COAST = 11,       /* a coasted or dropped track (key: its track id; the leader's) */
    NAS_FK_CLEARANCE = 12,         /* a departure clearance and TDLS dump (ARTCC; key: the target) */
    NAS_FK_HOLD = 13,              /* hold annotations (ARTCC; key: the target) */
    NAS_FK_SAID_COAST = 14,        /* the same for Saab SAID */
    NAS_FK_POSITION = 20,          /* a session's open positions (ARTCC; key: the session) */
    NAS_FK_NAS_TRACK = 22,         /* a target's shared NAS data (ARTCC; key: its callsign) */
    NAS_FK_STARS_TCP = 23,         /* a TCP's state on a track (STARS facility; key: TCP "/" track) */
    NAS_FK_STARS_CONSOL = 24,      /* a TCP consolidated by hand (STARS facility; key: the TCP) */
    NAS_FK_AUTOTRACK = 25,         /* a position's auto-track airports (ARTCC; key: the position) */
    NAS_FK_ERAM_SECTOR = 26,       /* an ERAM sector's configuration (ARTCC; key: the sector) */
    NAS_FK_ERAM_BLOCK = 27,        /* a sector's state on a data block (ARTCC; key: sector "/" callsign) */
    NAS_FK_CID = 28,               /* computer ids (ARTCC; key: "CID" and their first digit) */
    NAS_FK_STARS_UNSUP = 29,       /* an unsupported data block (STARS facility; key: its track id) */
    NAS_FK_STARS_COORD = 30,       /* a coordination list entry (STARS facility; key: list "/" aircraft id) */
    NAS_FK_STARS_LINE = 31,        /* a line number (STARS facility; key: aircraft id) */
    NAS_FK_STARS_COAST = 32,       /* a coasting track (STARS facility; key: its track id) */
    NAS_FK_STARS_CA = 33,          /* a conflict alert pair (STARS facility; key: "a/b") */
    NAS_FK_STARS_ATPA = 34,        /* a trailing track's ATPA state (STARS facility; key: its track id) */
    NAS_FK_ERAM_ROUTE = 35,        /* a route display line (ARTCC; key: sector "/" callsign) */
    NAS_FK_ERAM_QL = 36,           /* a sector's quick look (ARTCC; key: the sector) */
    NAS_FK_ERAM_CRR = 37,          /* a CRR group (ARTCC; key: sector "/" label) */
    NAS_FK_ERAM_CA = 38,           /* a conflict alert pair (ARTCC; key: "a/b" callsigns) */
    NAS_FK_ERAM_TRK = 39,          /* a track apart from its target (ARTCC; key: callsign) */
    NAS_FK_NEXRAD = 40             /* the weather picture (ARTCC; written by the server) */
};

/* A secondary position of this session. */
#define NAS_SEC_MAX 8
typedef struct {
    const nas_pos *pos;            /* NULL: unused */
    int active;
    uint8_t ntrk;
    uint64_t trk[NAS_PR_MAX_TRK];  /* targets owned on it */
} nas_secondary;

/* Everyone's POSITION records, read. */
typedef struct {
    uint64_t session;
    char artcc[NAS_FREC_FAC_MAX + 1];
    nas_posrec r;
} nas_pr_ent;

/* An open position the client has, by id, and what it was sent. */
typedef struct {
    char id[NAS_ID_MAX + 20];
    uint32_t sig;
} nas_sent_pos;

typedef struct {
    nas_pr_ent *e;
    size_t n, cap;
    nas_sent_pos *sent;
    size_t nsent, capsent;
    uint32_t written_sig;          /* our record's content as last written (0: not written) */
    int no_write;                  /* an observer on a server that keeps observers' records from it */
    uint64_t next_write;           /* endpoint clock: written again (liveness) */
    uint64_t next_check;           /* endpoint clock: look for records gone quiet */
} nas_pos_state;

/* Every flight plan the engine knows (plans.c). */
typedef struct {
    uint64_t subject;
    char label[V2_LABEL_MAX + 1];
    uint8_t *msg;                  /* the newest FLIGHT_PLAN, encoded */
    size_t len;
    long long at;                  /* unix seconds it arrived */
    uint64_t from;                 /* who wrote it last */
    char dep[9], dest[9];
    int vfr;                       /* rules V */
    char ecid[4];                  /* computer id ("" none yet), from the CID records */
    char shown[LNK_NAME_MAX + 1];  /* the aircraft id the client has it under ("" none) */
    uint64_t cid_wait;             /* endpoint clock: shown without a computer id since (0: not) */
    uint8_t active;                /* shown as active */
} nas_plan;

typedef struct {
    nas_plan *p;
    size_t n, cap;
    uint64_t leaving;              /* an aircraft leaving the view (not in it any more) */
} nas_plan_state;

typedef struct {
    nas_frec *r;
    size_t n, cap;
    char sub[V2_MAX_FACILITIES][NAS_FREC_FAC_MAX + 1]; /* the facilities subscribed to */
    uint8_t nsub;
    int sub_sent;                  /* the server has this set */
    uint64_t resync_until;         /* a resync ends (stale records go): 0 none */
    uint64_t refused_at;           /* the last refused write */
    int resync_pending;            /* a resync starts once the refusals stop */
} nas_frec_state;

struct nas {
    nas_config cfg;
    loop *l;
    http_server *http;
    int port;
    char host[64];
    udp_sock udp;
    int udp_on, udp_port;
    char *data_dir;
    nas_artcc *artcc;
    size_t nartcc;
    nas_navdata nav;               /* NavData.dat, as served */
    nas_acdata ac;                 /* aircraft types: wake classes */
    int ac_builtin;                /* the built-in table (the data has no documents) */
    buf nav_bytes;
    long long nav_serial;          /* what the configuration says (the file's age) */
    nas_cred tok[NAS_MAX_TOKENS];
    nas_neg neg[NAS_MAX_NEG];
    nas_conn *conn[NAS_MAX_CONNS];
    size_t nconn;
    /* the session */
    nas_conn *owner;
    v2c *c, *dying;
    uint64_t dying_at, now, next_own;
    int state, active;
    char start_inv[32];
    int artcc_i, fac_i;
    const nas_pos *pos;
    char role[16];
    int rating;
    char callsign[LNK_NAME_MAX + 1];
    char real_name[65];
    char client_name[40];          /* as the client says it is (client info answers) */
    uint32_t login_cid;
    char info[NAS_INFO_MAX + 1];
    char session_id[17];
    uint32_t tx[NAS_MAX_FREQS], rx[NAS_MAX_FREQS];
    size_t ntx, nrx;
    v2_atc_config atc_sent;
    int have_atc_sent;
    lnk_aliases al;
    uint32_t next_req;
    nas_wait w[NAS_MAX_WAIT];
    long long last_tick_ms;
    nas_stats st;
    nas_stars_state stars;
    nas_eram_state eram;
    nas_tower_state tower;
    nas_frec_state fr;
    uint64_t self;                 /* our v2 session (0 before the login) */
    uint32_t strip_seq;            /* strip item ids made here */
    nas_secondary sec[NAS_SEC_MAX];
    uint32_t old_freq_hz;          /* the position left by a change: still received */
    nas_pos_state ps;
    nas_plan_state pl;
    uint64_t sh_next_cid;          /* endpoint clock: the next computer id pass */
    int unbind_why;                /* the reason of the unbind being handled (V2_UNBIND_*) */
    int link_down;                 /* the network link is down (the client was told) */
    int dedup_k;                   /* the callsign alternative being checked (-1: done) */
    uint32_t dedup_q;              /* its label search */
    uint64_t dedup_until;          /* endpoint clock: give up waiting */
    char dedup_cs[LNK_NAME_MAX + 1];
    char base_callsign[LNK_NAME_MAX + 1];
};

/* Display modules see the session and its view through these hooks (any
 * may be NULL). */
typedef struct {
    void (*bind)(nas *e, v2c_aircraft *a);
    void (*unbind)(nas *e, v2c_aircraft *a);
    void (*state)(nas *e, v2c_aircraft *a);
    void (*track)(nas *e, v2c_aircraft *a, const nas_track *before);
    void (*plan)(nas *e, v2c_aircraft *a);
    void (*message)(nas *e, const v2_msg *m);
    void (*session)(nas *e);                   /* online, position or activation changed */
    uint64_t (*poll)(nas *e, uint64_t now);    /* timers: when to call again */
} nas_view_hooks;

/* ---- engine.c ------------------------------------------------------------------- */

/* A whole file appended to out (the engine's size limit): 0, or -1. */
int nas_read_file(const char *path, buf *out);
long long nas_wall_ms(nas *e);
long long nas_unix_s(nas *e);
uint64_t nas_now(nas *e);
uint32_t nas_net_ms(nas *e);

/* The session: start (the StartSession invocation waits for the login),
 * end (log off), activation. */
int nas_session_start(nas *e, nas_conn *c, const nas_start_dto *d, slice inv, char *err, size_t cap);
void nas_session_end(nas *e, const char *why);
void nas_session_activate(nas *e, int on);
void nas_session_frequencies(nas *e);
void nas_session_position(nas *e, const nas_pos *p);
/* The displays show a track again (its owner's position changed, not the
 * track), or every track a session owns, is offered or points out. */
void nas_track_refresh(nas *e, v2c_aircraft *a);
void nas_owner_changed(nas *e, uint64_t session);

/* Calls to the client (nothing before GetServerConfiguration). */
buf *nas_call(nas_conn *c, const char *target, uint32_t nargs);
void nas_call_send(nas_conn *c);
void nas_server_message(nas *e, const char *text);
void nas_server_error(nas *e, const char *text);
/* Complete an invocation with an error the client shows as text. */
void nas_fail(nas_conn *c, slice inv, const char *method, const char *text);

/* Topics: push the whole current state of a subscription (open positions,
 * flight plans), and changes to every subscription of a category. */
void nas_push_open_positions(nas *e, nas_conn *c, const nas_topic *t);
void nas_push_flight_plans(nas *e, nas_conn *c, const nas_topic *t);

/* Lookups by the client's callsign. */
v2c_aircraft *nas_find_name(nas *e, const char *callsign);

/* Out to the network: 0, or -1 (offline, or refused by the encoder). */
int nas_send(nas *e, v2_msg *m);
int nas_send_atc_data(nas *e, uint8_t op, uint64_t target, const char *arg);
/* The same to one controller (to 0: every controller near). */
int nas_send_atc_data_to(nas *e, uint8_t op, uint64_t to, uint64_t target, const char *arg);
int nas_send_handoff(nas *e, uint8_t op, uint64_t to, uint64_t target);
int nas_send_pointout(nas *e, uint64_t to, uint64_t target);
int nas_send_text(nas *e, const v2_dest *to, const char *text);
/* Private text to a callsign: in view, or found by a label search. */
int nas_send_private(nas *e, const char *callsign, const char *text);
/* Something for a callsign in view or anywhere on the network (found by
 * a label search): text, a real name (the invocation inv on c completes
 * with it), controller info, a kill (text: the reason), client info or
 * version (the answers come as server messages). 0, or -1. */
int nas_lookup(nas *e, nas_conn *c, slice inv, const char *method, const char *callsign, int act, const char *text);
/* A code bank as CODE_REQUEST ranges (discrete: no code ending in 00). */
void nas_bank_ranges(v2_code_request *q, uint16_t first, uint16_t last, int discrete);
/* A code for target from the banks for its flight and the position
 * (terminal banks, else the ARTCC's internal or external ones); inv: the
 * invocation to complete when the answer comes. */
int nas_code_request(nas *e, nas_conn *c, uint64_t target, slice inv, const char *method);
/* A flight plan create or amend. */
int nas_amend_plan(nas *e, const nas_fp_edit *ed, char *err, size_t cap);
/* Change some fields of the plan for a callsign (in view, or kept by
 * label); NULL fields keep theirs. With create, a callsign with no plan
 * gets a new VFR one. 0, or -1. */
typedef struct {
    const char *alt, *aircraft, *rules, *dep, *dest, *route, *tas, *remarks;
    int create;
} nas_plan_fields;
int nas_plan_patch(nas *e, const char *label, const nas_plan_fields *pp);
/* Amend only the altitude of a target's plan (it must have one). */
int nas_amend_altitude(nas *e, v2c_aircraft *a, const char *alt);

/* A request waiting for an answer: a free slot, or NULL. */
nas_wait *nas_wait_new(nas *e, int kind);
void nas_wait_free(nas_wait *w);

/* ---- endpoints.c ------------------------------------------------------------------ */

void nas_http_handler(void *ctx, http_req *r);
/* METAR answers over v2 (station, text; text NULL: none). */
void nas_metar_answer(nas *e, slice station, const char *text, size_t n);
void nas_metar_expire(nas *e, long long now_ms);

/* Can calls go to the client on c (configured, hub open)? */
int nas_can_call(const nas_conn *c);
/* Lookups by the track id the client knows (the session in hex). */
v2c_aircraft *nas_find_id(nas *e, const char *id);

/* ---- stars.c ------------------------------------------------------------------------ */

/* Positions and owners (shared with the ERAM display). */
typedef struct {
    nas_track_owner o;
    char cs[V2_LABEL_MAX + 1];
    char fac[NAS_ID_MAX + 1], sec[16];
} nas_owner_buf;

/* The facility position a session works, and its callsign. hint: the
 * callsign when the session is out of view (a track's owner label). */
const nas_pos *nas_pos_of(nas *e, uint64_t s, const char *hint, const char **label);
/* The same for the position target is owned on (a session on several). */
const nas_pos *nas_pos_of_t(nas *e, uint64_t s, uint64_t target, const char *hint, const char **label);
/* A track's owner or handoff peer as the client knows it: a STARS TCP, an
 * ERAM sector, or another controller by callsign. */
void nas_owner_of(nas *e, uint64_t s, const char *hint, nas_owner_buf *b);
/* The owner of target (the position of s it is owned on). */
void nas_owner_of_t(nas *e, uint64_t s, uint64_t target, const char *hint, nas_owner_buf *b);
/* An active controller in view, by its first frequency in Hz (0: none). */
uint32_t nas_atc_freq(const v2c_aircraft *a);
/* A controller in view by callsign (not ourselves): its session, or 0. */
uint64_t nas_atc_named(nas *e, const char *cs);
int nas_voice_of(const nas_ac *x);
/* Who works TCP ti (staffs it or has it consolidated): 0 nobody. */
uint64_t nas_stars_tcp_session(nas *e, int ti);

extern const nas_view_hooks nas_stars_view;
/* Topics: everything after a subscription. */
void nas_stars_push_tracks(nas *e, nas_conn *c, const nas_topic *t);
void nas_stars_push_consolidation(nas *e, nas_conn *c, const nas_topic *t);
void nas_stars_push_coordination(nas *e, nas_conn *c, const nas_topic *t);
void nas_stars_push_configuration(nas *e, nas_conn *c, const nas_topic *t);
void nas_stars_push_lines(nas *e, nas_conn *c, const nas_topic *t);
void nas_stars_push_conflicts(nas *e, nas_conn *c, const nas_topic *t);
/* Forget the automation's state (a session ends). */
void nas_stars_reset(nas *e);
/* A METAR came: the system altimeter's? */
void nas_stars_metar(nas *e, slice station, const char *text);
/* Hub methods (r at the first argument; every invocation is completed). */
void nas_stars_command(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r);
void nas_stars_shared_state(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r);
/* A shared record changed (STARS_TCP, STARS_CONSOL). */
void nas_stars_frec(nas *e, const nas_frec *r, int del);

/* ---- eram.c ------------------------------------------------------------------------- */

/* A sector as the client knows it: an ERAM sector, a STARS TCP, or (for a
 * controller on neither) its callsign (kept in cs). */
#define CS_BUF (V2_LABEL_MAX + 1 > 17 ? V2_LABEL_MAX + 1 : 17)
void nas_sector_spec_of(nas *e, uint64_t s, nas_sector_spec *o, char cs[CS_BUF]);

extern const nas_view_hooks nas_eram_view;
/* Topics: everything after a subscription. */
void nas_eram_push_targets(nas *e, nas_conn *c, const nas_topic *t);
void nas_eram_push_tracks(nas *e, nas_conn *c, const nas_topic *t);
void nas_eram_push_blocks(nas *e, nas_conn *c, const nas_topic *t);
void nas_eram_push_histories(nas *e, nas_conn *c, const nas_topic *t);
void nas_eram_push_config(nas *e, nas_conn *c, const nas_topic *t);
void nas_eram_push_lines(nas *e, nas_conn *c, const nas_topic *t);
void nas_eram_push_crr(nas *e, nas_conn *c, const nas_topic *t);
void nas_eram_push_conflicts(nas *e, nas_conn *c, const nas_topic *t);
/* NexradData (ERAM and STARS): the facility's weather picture, or none. */
void nas_push_nexrad(nas *e, nas_conn *c, const nas_topic *t);
/* A NEXRAD record changed: the picture again, once it is whole. */
void nas_nexrad_changed(nas *e);
/* Hub methods (r at the first argument; every invocation is completed). */
void nas_eram_message(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r);
void nas_eram_dwell(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r);
void nas_eram_clear_pointout(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r);
void nas_eram_set_config(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r);
/* ClearOrDeleteEramCrrGroup, SetEramCrrGroupColor. */
void nas_eram_crr_call(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r);
/* Is a callsign's track kept apart from its target (its plan stays in
 * scope)? */
int nas_eram_has_record_track(nas *e, const char *label);
/* Forget what the client was given (the session ended). */
void nas_eram_reset(nas *e);
/* A shared record changed (ERAM_BLOCK, ERAM_SECTOR). */
void nas_eram_frec(nas *e, const nas_frec *r, int del);

/* ---- tower.c ------------------------------------------------------------------------ */

extern const nas_view_hooks nas_tower_view;
/* Topics: everything after a subscription (the tower categories; others
 * get nothing). */
void nas_tower_push(nas *e, nas_conn *c, const nas_topic *t);
/* Hub methods (r at the first argument; every invocation is completed). */
void nas_tower_call(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r);
/* Forget what the client was given (the session ended); free everything. */
void nas_tower_reset(nas *e);
void nas_tower_free(nas *e);
/* A shared record changed (del: it is gone; r stays valid for the call). */
void nas_tower_frec(nas *e, const nas_frec *r, int del);

#define NAS_ASDEX_COAST_MS 45000u      /* coasted and dropped tracks stay this long */
#define NAS_ASDEX_SUSPEND_MS 3600000u  /* suspended tracks */
#define NAS_ASDEX_INHIBIT_MS 180000u   /* a position's arrival alerts stay inhibited */
uint32_t nas_tower_coast_ms(const nas *e);
uint32_t nas_tower_suspend_ms(const nas *e);
uint32_t nas_tower_inhibit_ms(const nas *e);
/* The slot of a facility with tower state (add: take a free one); -1. */
int nas_tower_slot_of(nas *e, const char *fac, int add);
/* A facility's surface geometry (loaded once; NULL: none). */
const nas_sl_airport *nas_tower_geometry(nas *e, const char *fac);
/* The facilities whose ASDE-X or SAID the client shows (its POSITION
 * record says so: their leaders are picked among those engines too). */
size_t nas_tower_shows(nas *e, char out[][NAS_ID_MAX + 1], size_t max);
/* What the leader needs of a target in view at slot: its track as a coast
 * record would keep it (1: it has one, dropped set when its destination is
 * the facility's airport; 0: none). silent: no track, and none to coast
 * (it climbed out of the coverage, or is still seen without a track). */
int nas_tower_snap(nas *e, v2c_aircraft *a, int sys, int slot, nas_sl_coast *out, int *silent);
/* A target as the safety logic sees it at an ASDE-X slot (label: line 2
 * of an alert); 0, or -1 (not in coverage). */
int nas_tower_sl_target(nas *e, v2c_aircraft *a, int slot, nas_sl_target *t, char label[16]);
/* The facility's safety logic rules (positions, configuration). */
void nas_tower_rules(nas *e, const char *fac, const nas_sl_state *st, nas_sl_rules *out);
/* Read a facility's ASDEX_SAFETY record (initial state when none). */
void nas_tower_state_of(nas *e, const char *fac, nas_sl_state *out);

/* ---- towerauto.c --------------------------------------------------------------------- */

/* The leader of a facility's surface automation: the lowest live
 * controlling session whose POSITION record works it or shows its surface
 * displays (the same at every engine). */
uint64_t nas_tower_leader(nas *e, const char *fac);
/* The leader's pass (each sweep): coasted, dropped and suspended tracks,
 * arrival alert inhibits, alerts, hold bars. */
void nas_tower_auto(nas *e);
void nas_tower_auto_free(nas *e);

/* ---- strips.c ----------------------------------------------------------------------- */

extern const nas_view_hooks nas_strips_view;
void nas_strips_push(nas *e, nas_conn *c, const nas_topic *t);
void nas_strips_call(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r);
void nas_strips_frec(nas *e, const nas_frec *r, int del);
/* An ATC_DATA STRIP from another controller: target's strip into our printer. */
void nas_strips_pushed(nas *e, uint64_t target);

/* ---- tdls.c ------------------------------------------------------------------------- */

void nas_tdls_call(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r);
void nas_tdls_frec(nas *e, const nas_frec *r, int del);
/* A plan's clearance and hold fields (nas_fp) from the records of target
 * (pointing into them: use before any record changes). */
void nas_tdls_plan(nas *e, uint64_t target, nas_fp *f);
/* Re-send one target's flight plan to the FlightPlans subscriptions. */
void nas_push_plan(nas *e, v2c_aircraft *a);

/* ---- frec.c --------------------------------------------------------------------------- */

const nas_frec *nas_frec_get(nas *e, const char *fac, uint8_t kind, const char *key);
size_t nas_frec_count(const nas *e);
const nas_frec *nas_frec_at(const nas *e, size_t i);
/* Write a record: kept here at once (the modules hear of it as of any
 * change) and sent to the server, which orders it among everyone's.
 * 0, or -1 (too big, too many). */
int nas_frec_put(nas *e, const char *fac, uint8_t kind, const char *key, uint64_t subject, const void *val, size_t n);
void nas_frec_del(nas *e, const char *fac, uint8_t kind, const char *key);
/* A record from the server. */
void nas_frec_on_msg(nas *e, const v2_facility_data *d);
/* Subscribe to the facilities the client's topics need (force: send the
 * set again, after a login or resume). */
void nas_frec_sync(nas *e, int force);
/* The server refused a write of ours: once the refusals stop, get every
 * record again as the server has it (the ones it does not send go when
 * the resync ends). */
void nas_frec_refused(nas *e);
/* Ends a resync; the next time to call, or UINT64_MAX. */
uint64_t nas_frec_poll(nas *e, uint64_t now);
void nas_frec_reset(nas *e);

/* ---- shared.c ---------------------------------------------------------------------- */

/* What tracks and plans share beyond the v2 track: NAS_TRACK records (one
 * copy per ARTCC, the newest wins), the ERAM computer ids (CID records,
 * allocated by the ARTCC's leader), plan activation, auto-tracking. */
extern const nas_view_hooks nas_shared_view;
/* A shared record changed: the displays it concerns are shown again. */
void nas_shared_frec(nas *e, const nas_frec *r, int del);
/* An aircraft in view by its network callsign. */
v2c_aircraft *nas_find_label(nas *e, const char *label);
/* A target's NAS_TRACK: the newest copy among the ARTCCs subscribed to,
 * with the local interim altitude from this ARTCC's own copy. 1 if there is
 * one, else 0 (r: the defaults). */
int nas_trk_get(nas *e, const char *label, nas_trackrec *r);
/* Write it (this ARTCC's copy) if its content changed. 0, or -1. */
int nas_trk_put(nas *e, const char *label, uint64_t subject, nas_trackrec *r);
/* Scratchpad 1 set (or cleared, which is remembered) by this session's
 * STARS or ASDE-X: the shared scratchpad is theirs again, not the ERAM
 * fourth line's. 0, or -1. */
int nas_sp1_write(nas *e, v2c_aircraft *a, const char *text);
/* The ERAM computer id of a callsign in this ARTCC ("" none). */
const char *nas_cid_of(nas *e, const char *label);
/* Is a plan active: activated (DM, auto-track, departure) for its
 * departure airport, or the aircraft airborne? */
int nas_plan_activated(nas *e, v2c_aircraft *a, const char *label, const char *dep);
/* Activate a plan (for the flight from dep). 0, or -1. */
int nas_plan_activate(nas *e, const char *label, uint64_t subject, const char *dep);
/* Do two airport ids name one airport (FAA and ICAO ids alike)? */
int nas_same_airport(nas *e, const char *a, const char *b);
/* A record value of ours (fac, kind, key) put if it differs from what is
 * kept. 0, or -1. */
int nas_rec_put(nas *e, const char *fac, uint8_t kind, const char *key, uint64_t subject, const buf *v);
/* UpdateAutoTrackAirports (r at the first argument; the invocation is
 * completed). */
void nas_autotrack_call(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r);

/* ---- positions.c ------------------------------------------------------------------- */

const char *nas_pos_type(const nas_artcc *a, const nas_pos *p);
/* This session's record: written when it changes, and every
 * NAS_PR_ALIVE_MS (force: now). */
void nas_pos_publish(nas *e, int force);
/* The session ends: its record goes. */
void nas_pos_withdraw(nas *e);
/* A POSITION record changed (frec.c). */
void nas_pos_frec(nas *e, const nas_frec *r, int del);
/* Something the controller list shows changed: send the client the
 * difference. */
void nas_pos_changed(nas *e);
uint64_t nas_pos_poll(nas *e, uint64_t now);
void nas_pos_reset(nas *e);
/* A session's record (NULL: none). */
const nas_posrec *nas_pr_of(nas *e, uint64_t session);
/* The position of session s that owns target: its record's, else (for
 * this session) the secondary target is on or the primary. NULL: no
 * record. */
const nas_pr_pos *nas_pr_owner_pos(nas *e, uint64_t s, uint64_t target);
/* Does this session work position id (its primary or an active
 * secondary)? */
int nas_works(nas *e, const char *position);
/* Is s this session, or a controller on the position of s that has
 * target (so its tracks are ours too)? */
int nas_mine(nas *e, uint64_t s, uint64_t target);
/* The session a handoff id typed on a STARS display names (0 none):
 * radar_fac and subset are the display's STARS facility and subset; a
 * point-out names only TCPs of that facility. */
uint64_t nas_stars_handoff_target(nas *e, const char *radar_fac, int subset, const char *id, int pointout);
/* The session a sector typed on an ERAM display names (0 none): an ERAM
 * sector with its ARTCC's NAS id ("C37", another ARTCC's "Z12"), this
 * ARTCC's bare ("37"), a NAS id alone when its ARTCC has one open sector;
 * for handoffs also a neighbouring STARS TCP with its facility's id
 * ("B1A", "BOA1A") and a controller by callsign. kind: NAS_HT_*. */
enum { NAS_HT_NONE, NAS_HT_ERAM, NAS_HT_STARS, NAS_HT_OTHER };
uint64_t nas_eram_handoff_target(nas *e, const char *id, int pointout, int *kind);
/* The position of this session target is owned on. */
const nas_pos *nas_own_pos_for(nas *e, uint64_t target);
/* The secondary named by a display's facility and TCP or sector (NULL:
 * none of ours, the primary). */
nas_secondary *nas_sec_by_sector(nas *e, const char *facility, int has_subset, int subset, const char *sector);
/* target is owned on sec now (NULL: on the primary). */
void nas_sec_took(nas *e, nas_secondary *sec, uint64_t target);
/* Secondary positions: 0, or -1 with a reason. */
int nas_sec_open(nas *e, const char *facility, const char *position, char *err, size_t cap);
int nas_sec_close(nas *e, const char *facility, const char *position, char *err, size_t cap);
int nas_sec_activate(nas *e, const char *facility, const char *position, int on, char *err, size_t cap);
/* The primary position moves to p (same facility). */
int nas_pos_change(nas *e, const nas_pos *p, char *err, size_t cap);
/* The session that runs a facility's automation (0: nobody). */
uint64_t nas_leader_of(nas *e, const char *facility);
/* The leader of this session's ARTCC: of the sessions whose records are in
 * its channel, the lowest live one that controls, else any live one. */
uint64_t nas_artcc_leader(nas *e);
/* Does this engine write what a change made by writer implies (records a
 * track change calls for)? The writer's own engine does; for a writer that
 * is no engine (a plaintext or plain v2 controller, the server), the
 * ARTCC's leader. */
int nas_acts_for(nas *e, uint64_t writer);
/* How text from a session is signed: its radio name (radio) or facility
 * and position name; else its callsign (NULL: not a session with a
 * record). */
const char *nas_sender_name(nas *e, uint64_t s, int radio, char *out, size_t cap);

/* ---- plans.c -------------------------------------------------------------------------- */

/* A FLIGHT_PLAN: kept, and shown if it is in scope; the aircraft in view
 * it belongs to (its plan copied to it), or NULL. */
v2c_aircraft *nas_plan_on_msg(nas *e, const v2_msg *m);
/* An aircraft came into view or left it. */
void nas_plan_bind(nas *e, v2c_aircraft *a);
void nas_plan_unbind(nas *e, v2c_aircraft *a);
/* A plan's status or code may have changed. */
void nas_plan_refresh(nas *e, v2c_aircraft *a);
const nas_plan *nas_plan_by_label(nas *e, const char *label);
/* The plans of a callsign are shown again if their status changed. */
void nas_plan_refresh_label(nas *e, const char *label);
/* Is a plan the client's (its ARTCC's, or in view)? */
int nas_plan_in_scope(nas *e, const nas_plan *p);
/* The displays show an aircraft's plan again (engine.c). */
void nas_plan_views(nas *e, v2c_aircraft *a);
/* A plan's computer id changed: kept, and the plan shown again. */
void nas_plan_set_cid(nas *e, nas_plan *p, const char *cid);
/* A pilot's own VFR plan (never shown: only its remarks are asked for). */
int nas_plan_network_vfr(const nas_plan *p);
void nas_plan_reset(nas *e);

/* ---- hubcalls.c ------------------------------------------------------------------- */

void nas_hub_invoke(void *ud, nas_hub *h, const sr_msg *m);

#endif
