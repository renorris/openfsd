/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox in the server, for its own files (docs/sweatbox.md): simulated
 * aircraft that instructors steer and students control. Loop thread, except
 * for the jobs of sweatbox_lib.c.
 *
 *   sweatbox.c        on and off, who may, sessions and their time, aircraft
 *                     in the world (virtual sessions, internal.h)
 *   sweatbox_cmd.c    command lines from every way in, and the server's own
 *                     commands (SBX_C_DESK of sweatbox/cmd.h)
 *   sweatbox_apt.c    the airports of sessions: where a layout comes from, when
 *                     one is loaded and goes again, and what waits for one
 *   sweatbox_view.c   what operators' clients are told (v2/sweatbox.h), files
 *                     to and from them, text to people
 *   sweatbox_lib.c    airports, scenarios and saved sessions in the store
 *
 * Everything an operator sends is untrusted. Each has a queue of commands
 * and an allowance of time for them; a tick does a limited amount of work for
 * all of them together, and what is left waits for the next one.
 */
#ifndef OPENFSD_V2SRV_SWEATBOX_H
#define OPENFSD_V2SRV_SWEATBOX_H

#include "core/atomic.h"
#include "core/text.h"
#include "sweatbox/aptdat.h"
#include "sweatbox/cmd.h"
#include "sweatbox/native.h"
#include "sweatbox/navdata.h"
#include "sweatbox/sim.h"
#include "sweatbox/wind.h"
#include "v2/sweatbox.h"
#include "v2srv/internal.h"

#define SB_DESK_LABEL FSD_DESK_CALLSIGN
/* Command frequencies: the first session's, and the next ones' below it. Every
 * controller client can tune them, and nobody speaks on them: up to 136.700
 * they are for data links. Further down only when there is no other. */
#define SB_FREQ_KHZ 136975u
#define SB_FREQ_LOW_KHZ 118000u
#define SB_FREQ_STEP_KHZ 25u
#define SB_MAX_CLIENTS 1024u      /* operators and others whose client asked about the sweatbox */
#define SB_MAX_ALLOWED 32u        /* accounts let into a session */
#define SB_MAX_QUEUED 64u         /* command lines of one client waiting */
#define SB_CREATE_PER_TICK 25u    /* new aircraft put on the network */
#define SB_STEP_BUDGET_US 12000   /* of a tick, for all simulations */
#define SB_TICK_BUDGET_US 14000   /* and together with the commands before them, */
#define SB_STEP_LEAST_US 2000     /* but this much is always theirs */
#define SB_CMD_BUDGET_US 8000     /* of a tick, for all commands */
#define SB_CMD_US_PER_S 60000.0   /* time an account's commands may take in the long run */
#define SB_CMD_US_BURST 250000.0
#define SB_IDLE_PAUSE_MS 120000   /* without any of its operators a session is paused */
#define SB_IDLE_CLOSE_MS 3600000  /* and closed */
#define SB_SAVE_AGAIN_MS 600000u /* one that nobody is in and that could not be saved: tried again, */
#define SB_SAVE_DOUBLED 5u       /* and after twice as long each time, so often: 10 minutes to 5 h 20 min */
#define SB_CHAT_LINES 12u         /* of a long answer in a text window */
#define SB_CHAT_WIDTH 180u        /* bytes of such a line */
#define SB_WHY_MAX 600u           /* of a reason, in any language */
#define SB_SLOTS 1000u            /* places for files in the store, taken again after a file was deleted */
#define SB_NAV_SLOTS 200u         /* and behind them those for navigation data: older servers of a group do not look there */
#define SB_OWN_SLOTS 200u         /* and behind those what older servers kept apart: some saved sessions. Nothing new goes there */
#define SB_WORLD_SLOTS 4u         /* and those for the navigation data of the whole world, which older servers cannot read */
#define SB_ALL_SLOTS (SB_SLOTS + SB_NAV_SLOTS + SB_OWN_SLOTS + SB_WORLD_SLOTS)
#define SB_FMS_MS 5000            /* so often a flight plan in use is looked at, when nothing says it changed */
#define SB_LINE_FT 600.0          /* its line is sent again when it is so far from the one sent before */
#define SB_CMDS_PER_S 30.0        /* an account's commands, */
#define SB_CMDS_BURST 120.0
#define SB_STORE_PER_S (64.0 * 1024.0) /* and the bytes it may write to the store in the long run, */
#define SB_STORE_BURST (8.0 * 1024.0 * 1024.0)
#define SB_STORE_WORLD (2u * 1024u * 1024u) /* the navigation data of the world counts as so much of them, whatever its size */
#define SB_CHUNK 8000u            /* bytes of a config value: a replicated one has room for 8191 */
#define SB_UPLOAD_MS 30000        /* an upload of which nothing more comes is forgotten */
#define SB_UPLOADS_BYTES (64u * 1024u * 1024u) /* of all uploads that are not in the store yet */
#define SB_PIECES_PER_S 40.0      /* SWEATBOX_FILE of an upload (docs/protocol-v2.md) */
#define SB_STREAM_FILL 49152u     /* reliable bytes under way to a client up to which the view and files go on */
#define SB_KIND_RUN 0             /* sb_lib_*: a running session put away at a stop, no file of the library */
#define SB_PLACES 32u             /* airports of a session: those it has (SBX_SIM_FIELDS), those on their way, those nobody has */
#define SB_LAYOUT_BYTES (128u * 1024u * 1024u) /* of memory for the layouts of all sessions */

typedef struct v2s_sweatbox sbox;
typedef struct sb_sess sb_sess;
typedef struct sb_client sb_client;

/* Bytes on their way to one or more clients. */
typedef struct {
    unsigned refs;
    size_t n;
    const char *p;
    char *own;               /* NULL: they are an airport's file, */
    sbx_field *of;           /* of this one, which stays as long */
} sb_blob;
sb_blob *sb_blob_take(char *p, size_t n); /* p is the blob's (freed also on failure) */
void sb_blob_drop(sb_blob *b);

/* Navigation data in use: the same for all sessions with that file. Counted on the loop thread only, and so are the
 * references to `nav`: a worker makes a set, but never has one that a session has (navdata.h). */
typedef struct {
    unsigned refs;
    char digest[17];         /* of the file */
    const sbx_nav *nav;
    sb_blob *file;
    sbx_nav_about about;
} sb_navset;
void sb_navset_drop(sb_navset *n); /* NULL is fine */

/* An airport's layout in memory: one for all sessions that have it. Counted on the loop thread only, and so is the simulation's
 * field: a worker makes one, but never has one that a session has. */
typedef struct sb_field sb_field;
struct sb_field {
    sbox *b;
    unsigned refs;
    char digest[17];         /* of its file */
    char entry[8];           /* aptdat_entry.id, when it was made from the server's airport data; "" */
    sbx_field *f;
    sb_blob *file;           /* the file, for the clients */
    size_t bytes;            /* of memory */
    sb_field *next;
};
void sb_field_drop(sb_field *f); /* NULL is fine */

/* An aircraft at the step before: the rates of the next state come from what changed. */
typedef struct {
    uint8_t have;
    double gs_kt, vs_fpm, pitch, bank;
} sb_last;
/* The aircraft at network time t0 as a motion state, for everybody: the network's STATEs and the AIRCRAFT records of its
 * operators have the same one. was: at the step before, NULL: it was somewhere else (jumped), or nothing is known of it. */
void sb_motion(const sbx_ac *ac, const sb_last *was, uint32_t t0, int paused, int jumped, v2_motion *m);

/* A simulated aircraft on the network. */
typedef struct {
    sb_sess *ss;
    uint32_t id;             /* the simulation's */
    v2s_sess *s;             /* NULL: someone ended it, it goes at the next step */
    v2_filter f;
    uint16_t seq;
    uint8_t seen;            /* mark of the sweep in sb_sync */
    uint8_t jump;            /* the next state is somewhere else at once */
    uint32_t jumps, plan_rev;
    sb_last last;
    v2_motion m;             /* at its last step: what the network and its operators are told */
    v2_sbx_aircraft rec;     /* as told last */
    uint64_t chg;            /* sb_sess.seq when rec changed */
    uint32_t told_ms;
    v2_sbx_route *route;     /* where it taxies, for the operators; NULL: it never did */
    uint64_t route_chg;      /* the same for that; 0: it is over */
    uint32_t route_then;     /* the number of the way after that in it, sbx_ac.then */
    uint32_t route_names;    /* sbx_sim_names when that was made: its holds are named after the runway ends in use */
    v2_sbx_fms *fms;         /* its flight plan, for the operators; NULL: it never had one */
    v2_sbx_fms_line *line;   /* and the line it flies by that */
    uint64_t fms_chg, line_chg; /* the same for those; 0: it has none */
    uint32_t fms_ms;         /* when they were looked at */
    uint32_t spoken_khz;     /* where a controller spoke to it last, 0 */
    struct {                 /* what a controller entered about it last, 0: nothing */
        uint32_t squawk, temp_ft, cruise_ft; /* digits as a decimal number; feet */
    } atc;
} sb_plane;

#define SB_TOMBS 128u
typedef struct {
    uint64_t seq;
    uint8_t kind;            /* V2_SBX_K_SESSION_GONE, _FILE_GONE, _GONE */
    uint8_t fkind;
    uint64_t id;
    char name[V2_SBX_FILENAME_MAX + 1];
    int cid;                 /* a file's owner */
} sb_tomb;
typedef struct {
    sb_tomb t[SB_TOMBS];
    size_t n;                /* ever written */
} sb_tombs;

typedef struct {             /* jobs done one after another */
    struct sb_job *first, *last; /* waiting */
    uint8_t busy;
} sb_lane;

/* What the simulation gives notice of may be the same for hundreds of aircraft,
 * such as a first command of a scenario that none of them can do. The first
 * is told at once, the others together. */
#define SB_KINDS 12u              /* more at the same time are only counted */
#define SB_KIND_NAMES 3u
typedef struct {
    char text[400];          /* what they have in common, "": free */
    unsigned more;           /* not told yet */
    char who[SB_KIND_NAMES][V2_LABEL_MAX + 1];
    uint32_t since_ms, last_ms;
} sb_kind;

/* An airport of a session: one that it has, that is on its way, or that nobody has. */
typedef struct {
    uint8_t used;            /* 0: free */
    char icao[8];            /* "": the first one, whose file says no code */
    uint8_t state;           /* V2_SBX_APT_* */
    uint8_t from;            /* V2_SBX_FROM_* */
    uint8_t why;             /* NOBODY: SB_NOT_* */
    uint8_t told;            /* everybody in the session heard that nobody has it */
    char file[V2_SBX_FILENAME_MAX + 1]; /* its name in the library, "" */
    char err[200];           /* with SB_NOT_BECAUSE */
    sb_field *f;             /* HERE */
    sbx_pt centre;
    uint8_t have_centre;
    uint32_t gen;            /* of its layout: no other layout of this server has the same number */
    uint32_t used_ms;        /* something had to do with it last */
    v2_sbx_airport rec;      /* as told last */
    uint64_t chg;            /* sb_sess.apt_seq when that changed */
} sb_place;
/* Why a layout cannot be had. */
enum { SB_NOT_NOBODY = 1,    /* neither the library nor the server's airport data has it */
       SB_NOT_OFF,           /* the library does not, and no administrator has added that data */
       SB_NOT_COMING,        /* the data is being fetched */
       SB_NOT_FAILED,        /* and could not be */
       SB_NOT_NOW,           /* the data cannot be read at the moment, or took too long */
       SB_NOT_DAMAGED,       /* what the data has of it cannot be used */
       SB_NOT_RUNWAY,        /* it has neither a runway nor a taxiway */
       SB_NOT_FULL,          /* no memory for more layouts (SB_LAYOUT_BYTES) */
       SB_NOT_BECAUSE };     /* another reason, in words */

/* A session as the server before had it when it went (held.c). */
typedef struct sb_moved {
    char *head, *text;
    size_t n;
    uint32_t id;
    uint8_t ran;             /* it was not paused */
    uint8_t used;
    uint32_t steps;          /* that it missed since */
    struct {
        int cid;
        char at[8];
    } was[16];
    size_t nwas;
} sb_moved;

/* Where somebody was on that server, by their id on the network, which they keep. */
typedef struct {
    uint64_t id;
    uint32_t cur, khz;
    char at[8];
} sb_trainer;

struct sb_sess {             /* a training session */
    sbox *b;                 /* NULL while a worker reads it */
    uint32_t id;
    char name[33];
    char owner[V2_LABEL_MAX + 1];
    int owner_cid;
    int allowed[SB_MAX_ALLOWED];
    unsigned nallowed;
    uint32_t khz;
    sbx_sim *sim;
    char airport[V2_SBX_FILENAME_MAX + 1]; /* the first airport's name in the library, or its code */
    sb_place apt[SB_PLACES]; /* its airports (sweatbox_apt.c) */
    uint64_t apt_seq;        /* +1 with each record of them that changed */
    uint8_t apt_dirty;       /* their records may be other ones now */
    uint32_t rec_ms;         /* when that was looked at */
    uint32_t apt_ms;         /* when it was looked last which ones it should have */
    char apt_unknown[8];     /* an airport of a flight plan that only the library has: a worker finds out where it is */
    sb_navset *nav;          /* its navigation data, NULL: none */
    char navdata[V2_SBX_FILENAME_MAX + 1]; /* the name of that in the library, "" */
    uint32_t nav_gen;
    uint8_t nav_wait;        /* a worker reads some for it */
    uint8_t nav_gone;        /* what it had is not there any more: sb_nav_called says what */
    uint8_t nav_off;         /* somebody turned it off: it gets none by itself */
    sb_plane **pl;
    size_t npl, cappl;
    uint8_t mark;
    uint8_t more;            /* aircraft wait to be put on the network */
    uint32_t due;            /* network ms of the next step */
    uint32_t skip_steps;     /* steps to do as fast as they go */
    uint8_t skip_unpaused;   /* it was paused before skip: pause again after it */
    uint8_t skipped;
    uint8_t idle_paused;     /* paused because nobody was there */
    uint32_t used_ms;        /* one of its operators was online */
    uint32_t alone_ms;       /* the same, later by as long as nobody at all was on the server since */
    double say_tokens;
    long long say_t;
    unsigned unsaid;
    sb_kind like[SB_KINDS]; /* notices of the last seconds */
    uint64_t seq;            /* of its aircraft */
    sb_tombs gone;
    v2_sbx_session rec;      /* as told last, for the first operator */
    uint64_t chg;            /* sbox.seq when rec changed */
    struct {
        int cid;
        char at[8];          /* sb_client.at_apt: they go on there when they come back */
    } was[16];               /* accounts that were in it, the newest first */
    uint8_t saving;          /* nobody is here any more: it is on its way to the library, then it closes */
    uint8_t save_tries;      /* so often it did not get there: not before save_at again */
    uint8_t save_tell;       /* the first who is back hears that */
    uint32_t save_at;
    uint8_t ran;             /* before the server began to stop */
    uint32_t want_id;        /* the id it had on the server before, 0 */
    int kept;                /* 1 + the row it has in the database since a stop, 0: none */
    struct sb_wx {
        char icao[5];
        uint32_t at_ms;      /* its weather report was asked for */
    } wx[32];                /* "": free */
    uint32_t wx_wait;        /* the number of the request under way, 0: none */
    sb_sess *next;
};

/* Where a command came from, and where its answer goes. */
enum { SB_WAY_V2 = 1,        /* SWEATBOX_COMMAND number id */
       SB_WAY_DESK,          /* a private message to the desk */
       SB_WAY_PLANE,         /* a private message to an aircraft */
       SB_WAY_RADIO };       /* text on the command frequency khz */
typedef struct {
    uint8_t way;
    uint32_t id;
    uint64_t plane;          /* the network session it is for, 0 */
    uint32_t khz;
} sb_ask;

typedef struct sb_line sb_line;
struct sb_line {             /* a command line waiting, or half done */
    sb_ask ask;
    char *text;
    const char *at;          /* what is left of it */
    const char *redo;        /* the command it is at, which is done again when the airport is there that it waits for, */
    uint8_t redone;          /* so many times */
    uint32_t ac, ss;         /* the aircraft named last: the simulation's number, in session ss */
    uint8_t begun;
    /* for the answer in a chat, about the aircraft (or session) told last */
    uint8_t did;             /* SB_DID_*: what was done */
    uint8_t said;            /* and there was a word about it */
    uint32_t did_ac, did_ss;
    int did_alt;             /* the altitude told, 0: none */
    sb_line *next;
};
#define SB_DID 1u
#define SB_DID_XPDR 2u       /* the transponder too */
#define SB_DID_PLAN 4u       /* the flight plan too */
#define SB_DID_AIR 8u        /* where to fly to */

typedef struct sb_out sb_out;
struct sb_out {              /* a file on its way to a client */
    sb_blob *blob;
    uint32_t id;
    uint8_t op, kind;        /* V2_SBX_OP_DATA (then REPLY OK), _LIVE */
    char name[V2_SBX_FILENAME_MAX + 1];
    size_t off;
    uint8_t begun;
    uint32_t gen;            /* LIVE of an airport: which layout (sb_place.gen) */
    sb_out *next;
};
#define SB_MAX_OUT 4u

/* What an account may still do, whichever of its clients asks, and also after
 * one of them came back: kept until all of it is there again. */
typedef struct {
    int cid;
    double cmd_us, cmd_n;    /* time and commands left */
    double store_bytes;      /* bytes it may still write to the store */
    long long t;             /* when they were counted */
} sb_account;

struct sb_client {           /* someone's client: v2 or plaintext */
    uint64_t id;             /* its session on the network */
    uint8_t v2;
    int cid, max_rating;
    text_lang lang;          /* of what is said to them */
    sb_account *acct;
    char label[V2_LABEL_MAX + 1];
    uint32_t cur;            /* the training session it is in, 0 */
    uint32_t radio_khz;      /* it gave a command on this frequency: it hears it */
    /* commands */
    sb_line *q, *qlast;
    unsigned nq;
    uint8_t job;             /* the first one waits for a worker, or for: */
    uint32_t wait_skip;      /* the session that goes forward in time, 0, */
    char wait_apt[8];        /* or this airport of session wait_ss, "", */
    struct sb_job *held;     /* or the layouts that this needs, before sb_load_done goes on with it */
    uint32_t wait_ss, wait_ms, wait_told; /* since then; and when it was said last that it is on its way */
    char at_apt[8];          /* the airport of the session where they work and look, "": the first */
    /* the view (v2 clients that sent `watch`) */
    uint8_t watch, full, was_may;
    uint64_t seen, ac_seen;
    uint32_t cur_told;
    char at_told[8];         /* at_apt, as they know it */
    uint32_t live_told;      /* the layout sent (sb_place.gen), 0: a client that knows one airport */
    uint8_t airports;        /* it knows several: AIRPORT, SOURCE, FOUND, and a layout for each */
    struct sb_told {
        char icao[8];
        uint64_t chg;        /* sb_place.chg of the record it has, 0: it never had one */
        uint32_t gen;        /* and of the layout, 0 */
    } apt[SB_PLACES];
    size_t napt;
    uint32_t source_told;    /* sbox.source_n */
    uint8_t finding;         /* searches under way */
    uint32_t places_id;      /* it asked for the list of all airports with this number, which is not made yet; 0: no */
    double find_tokens;
    long long find_t;
    uint8_t nav_files;       /* it knows navigation data: it hears of those files */
    uint8_t nav_live;        /* and gets that of its session, */
    uint8_t nav_world;       /* also when it is larger than V2_SBX_NAVDATA_SMALL */
    uint32_t nav_told;       /* nav_gen of what was sent, 0 */
    /* files */
    sb_out *out;
    unsigned nout;
    unsigned gets;           /* downloads being read from the store */
    struct {
        uint32_t id;
        uint8_t kind;
        char name[V2_SBX_FILENAME_MAX + 1];
        char *p;             /* NULL: no upload is under way */
        size_t n, total;
        uint32_t t;
    } up;
    uint32_t up_dead;        /* the last upload refused or finished: its late pieces are nobody's */
    uint8_t storing;         /* an upload is being checked or stored */
    double piece_tokens;
    uint8_t piece_paid;      /* this piece took its token already */
    long long piece_t;
};

typedef struct {             /* a file of the library */
    uint8_t used;            /* 1: there; 2: being written, or cleaned up */
    uint16_t slot;
    uint8_t kind;            /* V2_SBX_F_* */
    char name[V2_SBX_FILENAME_MAX + 1];
    char icao[8];            /* what it is for. Navigation data with "" has the whole world, and there is one of that */
    char owner[33];
    int cid;
    uint32_t size, aircraft, chunks;
    long long changed;       /* Unix s */
    char digest[17];         /* hex, of the bytes */
    char cycle[8], from[12], to[12]; /* navigation data: "2601", "2026-01-22", "" not known */
    char source[48];         /* where that is from */
    uint64_t chg;
} sb_file;

struct sb_fetch;

struct v2s_sweatbox {
    v2srv *v;
    /* sweatbox_apt.c */
    sb_field *fields;        /* the layouts in memory */
    size_t field_bytes, field_max; /* of memory; SB_LAYOUT_BYTES */
    struct sb_fetch *fetches; /* layouts that are looked for */
    uint32_t fetch_n, apt_gen;
    v2_sbx_source source;    /* the server's airport data, as told last, */
    uint32_t source_n;       /* and +1 when that changed */
    uint32_t source_ms;      /* when it was asked last */
    struct sb_index *index;  /* its airports with name and place, while a session is open */
    uint32_t index_ms;       /* used last */
    struct sb_where {
        char digest[17];     /* of an airport's file in the library: */
        sbx_pt at;           /* where that is */
    } where[64];
    size_t nwhere;           /* ever written */
    uint8_t ready;           /* the store was read */
    uint8_t on, stored_on;
    sb_moved *moved;         /* sessions of the server before that are to come back */
    size_t nmoved;
    sb_trainer *trainers;    /* and who was where */
    size_t ntrainers;
    uint8_t coming;          /* 1 they are awaited, 2 here, and their aircraft are put on the network */
    uint32_t coming_ms;      /* since when */
    uint32_t on_n;           /* how often it was switched on: what is read for the time before is dropped */
    uint8_t stopping;
    int min_rating;
    v2s_sess *desk;
    uint8_t desk_away;       /* somebody ended it: not before desk_again, whoever calls */
    uint32_t desk_again;
    uint32_t desk_until;     /* while off: called up by an administrator until then */
    uint8_t desk_called;
    sb_sess *ss;             /* by id */
    size_t nss, planes;
    uint32_t next_id;
    uint32_t wx_n;           /* weather reports asked for */
    sb_account **acc;
    size_t nacc, capacc;
    sb_client **cl;
    size_t ncl, capcl, turn;
    uint32_t step_turn;      /* the session whose waiting commands come first */
    uint64_t seq;            /* of sessions and files */
    sb_tombs gone;
    uint32_t next_second;
    uint64_t next_index_us; /* v2s_clock_us; months may pass without one */
    uint32_t empty_ms;       /* v2srv.empty: since then, or counted until then (not_alone) */
    uint8_t index_job, index_again, restored;
    uint32_t wrote;          /* +1 with each job that changed the library in the store */
    sb_file *files;          /* SB_ALL_SLOTS of them, or NULL */
    sbx_fms fms;             /* room to work in: too large for a stack */
    v2_sbx_fms fms_rec;
    v2_sbx_fms_line line_rec;
    size_t up_bytes;         /* of uploads on their way, being checked or stored */
    sb_lane writes;          /* what changes the store */
    a32 quit;                /* the server stops: workers give up a file that they are writing */
    sb_lane reads;           /* what works out an airport: seconds of a worker's time for a made-up one */
    uint64_t hush;           /* sb_tell leaves out this client: it hears it another way */
    buf body;                /* records for one client */
    buf lines;               /* what a command says */
    v2srv_sweatbox_stats st;
    uint32_t said_khz;       /* the last thing a pilot said by a command went out here */
};

/* A little text, cut to fit. */
typedef struct {
    char s[V2_SBX_LINE_MAX + 1];
    size_t n;
} sb_text;
void sbt_init(sb_text *t);
void sbt_put(sb_text *t, const char *fmt, ...) TEXT_PRINTF(2, 3); /* a text of locale/, behind what is there */
void sbt_vput(sb_text *t, const char *fmt, va_list ap) TEXT_PRINTF(2, 0);
void sbt_cat(sb_text *t, ...);              /* const char * ..., NULL: values, no words */
void sbt_num(sb_text *t, long long v);
/* s into dst, cut at a whole character. */
void sb_cut(char *dst, size_t cap, slice s);
void sbt_khz(sb_text *t, uint32_t khz);     /* 136.975 */
int sb_same(const char *a, const char *b);  /* in any case */
int sb_same_n(const char *a, const char *b, size_t n);

/* What is said to everyone in a session, to each in their own language. */
enum { SB_N_SAID = 0,        /* text as it is: the simulation's, in the language of the session's owner */
       SB_N_SAID_OF,         /* the same about callsign, which is not on the network */
       SB_N_FREQUENCY,       /* a pilot has something to say, and nobody said where */
       SB_N_ALIKE,           /* n more like it: text. who: some of them, "" none; some: not all */
       SB_N_LEFT_OUT,        /* n messages were too many */
       SB_N_PAUSED,          /* while nobody was there */
       SB_N_UNSAVED,         /* it was to be saved then, and could not be */
       SB_N_ALONE,           /* it closes: nobody was there for an hour */
       SB_N_CLOSED,          /* who closed it */
       SB_N_OFF,             /* the sweatbox was switched off */
       SB_N_AMENDED,         /* who ("": not known) amended the plan of callsign */
       SB_N_SQUAWK,          /* who assigned callsign the code text */
       SB_N_MESSAGE,         /* who wrote text to callsign */
       SB_N_NO_LAYOUT };     /* nobody has the airport text, which somebody flies to */
typedef struct {
    int what;                /* SB_N_* */
    const char *who, *callsign, *text;
    unsigned n;
    int some;
} sb_notice;
void sb_notice_text(const sb_notice *x, text_lang lang, sb_text *t);

/* sweatbox.c */
#define SB_ADMIN 12
#define SB_SUPERVISOR 11
int sb_may_operate(const sbox *b, const sb_client *c);
int sb_may_steer(const sbox *b, const sb_client *c, const sb_sess *ss);
int sb_may_close(const sb_client *c, const sb_sess *ss);
sb_client *sb_client_find(sbox *b, uint64_t id);
/* The client's record, made if there is none. NULL: not online, or too many. */
sb_client *sb_client_get(sbox *b, uint64_t id);
void sb_accounts_refill(sbox *b);
sb_sess *sb_sess_find(sbox *b, uint32_t id);
sb_plane *sb_plane_find(sbox *b, uint64_t session);        /* by its session on the network */
sb_plane *sb_plane_named(const sb_sess *ss, const char *callsign);
sb_plane *sb_plane_of(const sb_sess *ss, uint32_t id);     /* by the simulation's number */
/* Where its pilot talks when nobody said on which frequency: where a controller
 * spoke to it last, else the only controller's near it. 0: not known. */
uint32_t sb_say_khz(sb_sess *ss, const sb_plane *p);
/* A new session, or one a worker made (ss != NULL: taken over, freed on failure). NULL with why in err. */
sb_sess *sb_sess_open(sbox *b, sb_client *c, const char *name, sb_sess *made, char *err, size_t cap);
sb_sess *sb_sess_make(uint64_t seed, unsigned max_aircraft, text_lang lang); /* not linked yet; a worker may do it */
void sb_sess_free(sb_sess *ss);
void sb_sess_close(sbox *b, sb_sess *ss, const sb_notice *why); /* NULL: nobody needs to hear of it */
void sb_join(sbox *b, sb_client *c, sb_sess *ss);
void sb_works_at(sb_client *c, sb_sess *ss, const char *icao); /* they are in it, and work at this airport of it from now on */          /* NULL: leaves */
void sb_sess_airport(sb_sess *ss, const char *name);       /* the first airport is another one, or has another layout */
/* Its navigation data from now on (a reference that becomes the session's), of the file f; both NULL: none. */
void sb_sess_nav(sb_sess *ss, sb_navset *nav, const sb_file *f);
void sb_sync(sb_sess *ss);                                 /* the network has what the simulation has */
size_t sb_room(const sbox *b);                             /* aircraft that still fit */
int sb_switch(sbox *b, int on);                            /* as stored: the options win */
void sb_set_rating(sbox *b, int rating);
void sb_started(sbox *b);                                  /* the store was read */
void sb_khz_check(sbox *b, sb_sess *ss);   /* another frequency if somebody has its own by now */
uint32_t sb_channel_khz(uint32_t khz);     /* some clients cut the last digit off: 136970 is 136975 */
void sb_sess_changed(sb_sess *ss);                         /* its record may be another one now */
/* Someone who is not of this sweatbox has the callsign. */
int sb_callsign_taken(const sbox *b, const char *callsign);

/* sweatbox_cmd.c */
/* A line of commands from c: waits its turn. 0, or -1 (too many waiting). */
int sb_submit(sbox *b, sb_client *c, const sb_ask *a, slice text);
void sb_commands(sbox *b);                                 /* each tick */
void sb_lines_free(sb_client *c);
/* The command c waits for is done (err NULL) or refused. */
void sb_job_over(sbox *b, uint64_t client, const char *err);
/* A line of the answer to the command c is at. */
void sb_answer(sbox *b, sb_client *c, const char *text);
void sb_load_done(sbox *b, struct sb_job *j);              /* a file for airport, scenario, resume */
void sb_config_done(sbox *b, sb_client *c, const char *key, const char *value); /* it is stored; c may be NULL */
void sb_skipped(sbox *b, const sb_sess *ss);               /* it went forward as far as asked, or ends */

/* sweatbox_view.c */
void sb_reply(sbox *b, sb_client *c, const sb_ask *a, int kind, uint64_t plane, const char *text);
/* To everyone in a session: clients that watch, and who listens on its
 * frequency. kind V2_SBX_R_REPORT, _NOTICE. */
void sb_tell(sb_sess *ss, int kind, sb_plane *p, const sb_notice *x);
void sb_echo(sb_sess *ss, const sb_client *by, const char *line);
/* Text on a frequency from anyone on the network to those who have it tuned in. */
void sb_radio(sbox *b, uint64_t from, uint32_t khz, slice text, uint64_t except);
void sb_private(sbox *b, v2s_sess *from, uint64_t to, const char *text);
void sb_view(sbox *b, sb_client *c);                       /* each tick */
void sb_view_free(sb_client *c);
sb_tomb *sb_gone(sb_tombs *g, uint64_t seq, uint8_t kind, uint64_t id, uint8_t fkind, const char *name);
void sb_session_record(const sbox *b, const sb_sess *ss, v2_sbx_session *r);
/* The wind at this airport of the session, "" its first, in the fields that SESSION and AIRPORT both have. Returns how many of aloft. */
int sb_wind_at(const sbx_sim *sim, const char *icao, int64_t now, sbx_wind_view *v, char wind[24], uint8_t *from, int32_t *report_min,
               v2_sbx_wind aloft[V2_SBX_WINDS]);
void sb_on_file(sbox *b, sb_client *c, const v2_sweatbox_file *f);
int sb_piece_take(sbox *b, sb_client *c); /* 0: more pieces than an upload may have in this time */
void sb_send_file(sbox *b, sb_client *c, uint32_t id, const sb_file *f, sb_blob *blob);
void sb_send_places(sb_client *c, uint32_t id, sb_blob *blob); /* takes the reference; everything else goes before it */
void sb_places_not(sbox *b, sb_client *c, uint32_t id);
void sb_upload_drop(sbox *b, sb_client *c);
void sb_uploads_expire(sbox *b);

/* sweatbox_lib.c */
void sb_lib_index(sbox *b);                                /* read what is in the store (again) */
/* By its name, in upper or lower case; account cid's own before another's. Everybody may use every file. For one airport, each
 * account can have navigation data with the same name. */
sb_file *sb_lib_find(sbox *b, int kind, const char *name, int cid);
sb_file *sb_lib_find_of(sbox *b, const char *name, int owner);     /* navigation data that this account stored */
int sb_lib_mine(const sb_client *c, const sb_file *f);
/* The one of four texts for the kind of a file. */
#define SB_BY_FILE(kind, airport, scenario, saved, navdata) \
    ((kind) == V2_SBX_F_AIRPORT ? (airport) : (kind) == V2_SBX_F_SCENARIO ? (scenario) : (kind) == V2_SBX_F_NAVDATA ? (navdata) : (saved))
int sb_kind_of(const char *word, size_t n);                /* "airport", "airports": 0 none */
/* A name as given, without the extension of a file. 0, or -1: no name for a file. */
int sb_lib_name(slice given, char out[V2_SBX_FILENAME_MAX + 1]);
/* Read a file. why: SB_FOR_*. 0, or -1 with the reason in err. */
enum { SB_FOR_GET = 1, SB_FOR_AIRPORT, SB_FOR_SCENARIO, SB_FOR_RESUME, SB_FOR_NAVDATA, SB_FOR_BACK /* of a session brought back */ };
int sb_lib_read(sbox *b, sb_client *c, int why, uint32_t id, int kind, const char *name, char *err, size_t cap);
/* The session of j again, whose text is there already, with the layouts in j->got; takes j over. */
void sb_lib_read_again(sbox *b, struct sb_job *j);
/* The navigation data for the session that j is about to change: f, from a session that has it already (then it is in j now: 0)
 * or by a worker, and sb_load_done comes again (1; j is taken over). */
int sb_lib_read_nav(sbox *b, struct sb_job *j, const sb_file *f);
/* The navigation data for a session at an airport: that of the latest cycle, the whole world's before one of the airport alone.
 * NULL: none. */
const sb_file *sb_lib_nav_for(const sbox *b, const char *icao);
/* What the simulation keeps as the name of its navigation data, also in a saved session: "AIRAC 2601@1000001", the
 * file and who stored it. (With a '?' behind it: an older server had none for that session.) */
void sb_nav_ref(const char *name, int cid, char out[64]);
/* What such a name means now: that file, or else sb_lib_nav_for. */
const sb_file *sb_nav_ref_file(sbox *b, const char *ref, const char *icao);
void sb_nav_called(const char *ref, char out[V2_SBX_FILENAME_MAX + 1]);
/* A session that was brought back has only the name of its navigation data: get it. */
void sb_lib_nav_back(sbox *b, sb_sess *ss);
int sb_nav_over(const sbox *b, const char *to);            /* the last day of a cycle was before today */
/* Check an upload and store it (takes p over); its answer goes to command id. */
void sb_lib_upload(sbox *b, sb_client *c, uint32_t id, int kind, const char *name, char *p, size_t n);
/* Store a session (takes p over); c's command waits. 0 or -1. */
int sb_lib_save(sbox *b, sb_client *c, const char *name, const sb_sess *ss, char *p, size_t n, char *err, size_t cap);
int sb_lib_remove(sbox *b, sb_client *c, sb_file *f, char *err, size_t cap);
void sb_lib_config(sbox *b, sb_client *c, const char *key, const char *value); /* c's command waits */
/* Running sessions at a stop, and back. */
void sb_lib_put_away(sbox *b);
void sb_lib_bring_back(sbox *b);
void sb_moved_free(sb_moved *m, size_t n);
/* Into its owner's library because nobody is here any more; sb_autosaved when
 * it is there. -1: err has why not. */
int sb_lib_autosave(sbox *b, sb_sess *ss, char *err, size_t cap);
void sb_autosaved(sbox *b, uint32_t id, int ok, const char *err);
void sb_lib_forget(sbox *b, sb_sess *ss); /* somebody closed it: its row goes too */
size_t sb_lib_count(const sbox *b, size_t *bytes);

/* A layout that a job needs, or brings along. */
typedef struct {
    char icao[8];            /* the code asked for; "": whatever its file says */
    uint8_t from;            /* V2_SBX_FROM_* */
    uint8_t why;             /* it cannot be had: SB_NOT_*, and err */
    uint8_t wanted;          /* it is still to be looked for */
    uint8_t asked;           /* and somebody does */
    sb_file file;            /* FROM_LIBRARY: this one */
    char digest[17], entry[8];
    sbx_field *made;         /* by a worker: nobody else has it yet */
    sb_field *f;             /* a reference, on the loop */
    sbx_pt at;               /* FROM_SERVER: where it has to be, */
    uint8_t have_at;         /* when that is known */
    char err[200];
} sb_got;
/* How a saved session names a layout that the server can find again: "library DIGEST", "source DIGEST ID" (sbx_layout_name_fn).
 * ctx: the sb_sess. The second one is for what a worker reads: that has the library, but not the server's airport data. */
int sb_apt_name(void *ctx, const sbx_field *f, char name[SBX_LAYOUT_NAME_MAX + 1]);
int sb_apt_name_library(void *ctx, const sbx_field *f, char name[SBX_LAYOUT_NAME_MAX + 1]);

typedef struct sb_job sb_job;
struct sb_job {              /* on a worker: it touches nothing else */
    v2s_job j;
    sb_job *next;
    uint8_t what;
    text_lang lang;          /* of what goes into err and issues: the client's */
    uint64_t client;
    uint32_t id;             /* the SWEATBOX_FILE's */
    uint32_t ss;             /* the session it is for */
    uint8_t why;             /* SB_FOR_* */
    uint8_t kind;
    char name[V2_SBX_FILENAME_MAX + 1];
    sb_file f, old;          /* old.used: replaced by f */
    size_t held;             /* counted in sbox.up_bytes until it is over */
    char *text;
    size_t n;
    sbx_apt apt;
    sbx_air air;
    uint8_t have_apt, have_air;
    sb_got *got;             /* the airports it needs or has: ngot of them, at most SBX_SIM_FIELDS */
    size_t ngot;
    uint8_t got_all;         /* all were looked for */
    uint8_t again;           /* a saved session names layouts that only the loop can get: they are in got, to be looked for */
    sb_got *has;             /* the airports of the session it made: nhas, at most SBX_SIM_FIELDS */
    size_t nhas;
    char find[80];           /* an airport by its name: to be searched, "" */
    uint8_t find_step;       /* 1: a worker searches, 2: it did */
    struct sb_index *index;  /* a reference to sbox.index */
    v2_sbx_hit hit[V2_SBX_FOUND_MAX];
    size_t nhit;
    uint32_t wrote;          /* sbox.wrote when it began */
    uint8_t nav_step;        /* 1: it is to read nav_f, 2: that is done, or there is none */
    sb_file nav_f;
    const sbx_nav *nav;      /* what the worker made of it, not in use yet */
    char *nav_text;          /* its bytes */
    size_t nav_n;
    sbx_nav_about about;
    sb_navset *navset;       /* a reference; NULL: none, */
    char nav_err[SB_WHY_MAX]; /* and why, or "" */
    sbx_issues issues;
    sbx_format fmt;
    int named;               /* places of a scenario that got their name */
    sb_sess *made;           /* a saved session, as it was; or with nothing but the airport to load */
    unsigned edge;
    uint64_t seed;           /* of sessions made on the worker */
    unsigned max_aircraft;
    char key[64], value[64];
    int on, min_rating;      /* as stored, -1: not */
    sb_file *files;          /* the index read */
    struct sb_put {          /* sessions put away or brought back */
        char *head, *text;
        size_t n;
        sb_moved *from;      /* of those of the server before (sb_job.moved), or NULL */
        sb_sess *made;
        sb_got *has;         /* its airports */
        size_t nhas;
        int slot;            /* its row, -1: none yet */
        int rc;
        char name[33];
        char err[SB_WHY_MAX]; /* for the log */
    } *put;
    size_t nput;
    sb_moved *moved;         /* the sbox's, for J_BRING_BACK */
    size_t nmoved;
    const a32 *quit;         /* sbox.quit */
    unsigned slot;           /* the row that is to go; of a file, the place to clean up */
    unsigned max_sessions;
    uint32_t on_n;
    int rc;
    char err[SB_WHY_MAX];
};
void sb_job_free(sb_job *j);
/* For the jobs of sweatbox_apt.c. what: J_LAYOUT, J_FIND, J_PLACES; lane NULL: a worker takes it at once. */
enum { J_LAYOUT = 100, J_FIND, J_PLACES };
sb_job *sb_lib_job(const sbox *b, int what, const sb_client *c);
void sb_lib_submit(sbox *b, sb_lane *lane, sb_job *j);
void sb_lib_digest(const char *p, size_t n, char out[17]);
int sb_lib_file_read(store *db, const sb_file *f, char **p, size_t *n, text_lang lang, char *err, size_t cap);

/* ---- sweatbox_apt.c ---- */
/* The library's file for an airport: that of account cid, else the newest. With a code, only an airport of that code; `named` takes
 * a file's name, too. NULL: there is none. */
const sb_file *sb_apt_file(const sbox *b, const char *icao, int cid);
const sb_file *sb_apt_file_named(const sbox *b, const char *what, int cid);
sb_place *sb_apt_at(sb_sess *ss, const char *icao);        /* "": the first. NULL: the session has nothing to do with it */
const sbx_apt *sb_apt_of(const sb_place *p);               /* its layout, NULL: not here, or p is NULL */
/* The session is to have it: V2_SBX_APT_*. asked: by somebody, who will hear why not. *p may be NULL. */
int sb_apt_need(sb_sess *ss, const char *icao, int asked, text_lang lang, sb_place **p);
void sb_apt_why(const sbox *b, const char *icao, int why, const char *err, text_lang lang, sb_text *t);
/* The layout into the session (a count more of it). first: it is the only airport then, which goes while there are no aircraft. */
int sb_apt_put(sb_sess *ss, const sb_got *g, int first, char *err, size_t cap);
void sb_apt_adopt(sb_sess *ss, sb_got *got, size_t n);     /* a session that was loaded with these: one layout in memory for all */
void sb_apt_got_free(sb_got *got, size_t n);
void sb_index_drop(struct sb_index *x);                    /* NULL is fine */
int sb_apt_got_from(sbox *b, sb_got *g, const char *digest); /* a worker made g->made: g->f */
void sb_apt_records(sb_sess *ss);                          /* what its operators are told of them, if it is something else */
void sb_apt_forget(sb_sess *ss);                           /* it ends */
void sb_apt_wait(sbox *b, sb_client *c, const char *icao); /* the command waits for that airport, and is done again then */
void sb_apt_hold(sbox *b, sb_client *c, sb_job *j);        /* j waits for its layouts, then comes to sb_load_done; takes it over */
/* The airport of the server's data with this code, id or FAA code. 1 and *e; 0: ask again; -1: there is none; -2: not now. */
int sb_apt_entry(sbox *b, const char *code, const aptdat_entry **e);
const char *sb_apt_code(const aptdat_entry *e);            /* its code in the sweatbox */
/* What somebody typed, as the code of an airport: of the session, of a file with that code or name, of the server's data. 1, or 0: it is
 * none of these, and does not look like a code. */
int sb_apt_code_for(sbox *b, sb_sess *ss, int cid, const char *word, char code[8]);
int sb_apt_named(sbox *b, sb_client *c, sb_job *j, const char *text); /* a worker looks for the airport of that name, then j comes to sb_load_done */
int sb_apt_find(sbox *b, sb_client *c, uint32_t id, const char *text); /* the command `find`: 0, or -1: too many */
int sb_apt_places(sbox *b, sb_client *c, uint32_t id);      /* it asks where all of them are: 0, or -1: not now, or it has asked already */
size_t sb_apt_find_files(const sbox *b, const char *text, v2_sbx_hit *hit, size_t cap); /* the library's part of an answer */
int sb_apt_where(void *ss, const char *icao, sbx_pt *pos); /* sbx_sim_config.where */
void sb_apt_work(sb_job *j, store *db);                    /* on a worker: J_LAYOUT, J_FIND, J_PLACES */
void sb_apt_work_done(sbox *b, sb_job *j);                 /* on the loop; takes it over */
void sb_apt_step(sbox *b);                                 /* each tick */
void sb_apt_library_changed(sbox *b);                      /* an airport came: who has none may have one now */
void sb_apt_empty(sbox *b);                                /* the last session is over, or nobody is on the server */
void sb_apt_stop(sbox *b);                                 /* everything goes */
/* Milliseconds until there is something to do for airports: a layout that is looked for, a command that waits for one, the next look at
 * which ones a session needs. 0: now; -1: nothing will be, until somebody comes or a worker is done. */
int32_t sb_apt_due_in(const sbox *b, uint32_t now);
void sb_find_reply(sbox *b, sb_client *c, uint32_t id, sb_job *j); /* sweatbox_view.c: FOUND, and the reply that ends it */

/* ---- sweatbox_hint.c ---- */
typedef struct {
    const char *words;       /* that people type, with blanks between them */
    const char *cmd;         /* the command they are led to */
    text_ref text;           /* "For one aircraft: info" */
} sb_hint_row;
extern const char *const sb_group_words[SBX_G_COUNT]; /* that people type for a group of commands: "adding aircraft" */
const sb_hint_row *sb_hint_at(size_t i); /* NULL after the last */
void sb_hint(const char *w, text_lang lang, sb_text *t); /* "For one aircraft: info", "Did you mean taxi?", "See: help" */

#endif
