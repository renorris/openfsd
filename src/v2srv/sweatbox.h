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
#define SB_OWN_SLOTS 200u         /* and behind those the ones for saved sessions with private navigation data in them (plans_cid): */
                                  /* an older server would list them, and give them to everybody */
#define SB_ALL_SLOTS (SB_SLOTS + SB_NAV_SLOTS + SB_OWN_SLOTS)
#define SB_FMS_MS 5000            /* so often a flight plan in use is looked at, when nothing says it changed */
#define SB_LINE_FT 600.0          /* its line is sent again when it is so far from the one sent before */
#define SB_CMDS_PER_S 30.0        /* an account's commands, */
#define SB_CMDS_BURST 120.0
#define SB_STORE_PER_S (64.0 * 1024.0) /* and the bytes it may write to the store in the long run, */
#define SB_STORE_BURST (8.0 * 1024.0 * 1024.0)
#define SB_CHUNK 8000u            /* bytes of a config value: a replicated one has room for 8191 */
#define SB_UPLOAD_MS 30000        /* an upload of which nothing more comes is forgotten */
#define SB_UPLOADS_BYTES (32u * 1024u * 1024u) /* of all uploads that are not in the store yet */
#define SB_PIECES_PER_S 40.0      /* SWEATBOX_FILE of an upload (docs/protocol-v2.md) */
#define SB_STREAM_FILL 49152u     /* reliable bytes under way to a client up to which the view and files go on */
#define SB_KIND_RUN 0             /* sb_lib_*: a running session put away at a stop, no file of the library */

typedef struct v2s_sweatbox sbox;
typedef struct sb_sess sb_sess;
typedef struct sb_client sb_client;

/* Bytes on their way to one or more clients. */
typedef struct {
    unsigned refs;
    size_t n;
    char *p;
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
    int cid;                 /* a file's owner; */
    uint8_t closed;          /* 1: nobody but them and administrators knew of it */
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
    char airport[V2_SBX_FILENAME_MAX + 1]; /* its name in the library, "" */
    sb_blob *live;           /* the airport's file, NULL: none */
    uint32_t live_gen;
    sb_navset *nav;          /* its navigation data, NULL: none */
    char navdata[V2_SBX_FILENAME_MAX + 1]; /* the name of that in the library, "" */
    int nav_cid;             /* and whose file it is: they get it, */
    uint8_t nav_shared;      /* the others only while it is in the library and shared (sb_nav_open) */
    uint32_t nav_gen;
    uint8_t nav_wait;        /* it had some before a stop: a worker reads that */
    uint8_t nav_gone;        /* what it had is not there any more, or not for who resumed it: sb_nav_called says what */
    int plans_cid;           /* whose private navigation data it flew by before: its aircraft may have plans from that. 0: */
                             /* nobody's, SB_SEVERAL (sb_sess_plans says it with what it flies by now) */
    sbx_pt centre;           /* of the airport */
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
    double say_tokens;
    long long say_t;
    unsigned unsaid;
    sb_kind like[SB_KINDS]; /* notices of the last seconds */
    uint64_t seq;            /* of its aircraft */
    sb_tombs gone;
    v2_sbx_session rec;      /* as told last, for the first operator */
    uint64_t chg;            /* sbox.seq when rec changed */
    int was[16];             /* accounts that were in it, newest last */
    uint8_t saving;          /* nobody is here any more: it is on its way to the library, then it closes */
    uint8_t save_tries;      /* so often it did not get there: not before save_at again */
    uint8_t save_tell;       /* the first who is back hears that */
    uint32_t save_at;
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
    uint8_t own;             /* on the frequency: this answer is for who asked, not for all who listen */
} sb_ask;

typedef struct sb_line sb_line;
struct sb_line {             /* a command line waiting, or half done */
    sb_ask ask;
    char *text;
    const char *at;          /* what is left of it */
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
    int cid;                 /* DATA of navigation data: whose that is, and which one: it may stop being shared on the way */
    char digest[17];
    size_t off;
    uint8_t begun;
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
    uint32_t wait_skip;      /* the session that goes forward in time, 0 */
    /* the view (v2 clients that sent `watch`) */
    uint8_t watch, full, was_may;
    uint64_t seen, ac_seen;
    uint32_t cur_told;
    uint32_t live_told;      /* live_gen of the airport sent, 0 */
    uint8_t nav_files;       /* it knows navigation data: it hears of those files */
    uint8_t nav_live;        /* and gets that of its session */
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
    char icao[8];
    char owner[33];
    int cid;
    uint32_t size, aircraft, chunks;
    long long changed;       /* Unix s */
    char digest[17];         /* hex, of the bytes */
    char cycle[8], from[12], to[12]; /* navigation data: "2601", "2026-01-22", "" not known */
    uint8_t shared;          /* navigation data: everybody may have it, not only its owner */
    char source[48];         /* where that is from */
    int plans_cid;           /* a saved session: only this account may have its bytes, because the plans of its aircraft are from */
                             /* its private navigation data. 0: everybody, SB_SEVERAL: nobody */
    uint64_t chg;
} sb_file;

struct v2s_sweatbox {
    v2srv *v;
    uint8_t ready;           /* the store was read */
    uint8_t on, stored_on;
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
    uint32_t next_second, next_index;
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
       SB_N_MESSAGE };       /* who wrote text to callsign */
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
void sb_join(sbox *b, sb_client *c, sb_sess *ss);          /* NULL: leaves */
void sb_sess_airport(sb_sess *ss, const char *name, sb_blob *live);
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
void sb_on_file(sbox *b, sb_client *c, const v2_sweatbox_file *f);
int sb_piece_take(sbox *b, sb_client *c); /* 0: more pieces than an upload may have in this time */
void sb_send_file(sbox *b, sb_client *c, uint32_t id, const sb_file *f, sb_blob *blob);
void sb_send_check(sbox *b, sb_client *c); /* navigation data on its way that is not shared any more ends here */
void sb_upload_drop(sbox *b, sb_client *c);
void sb_uploads_expire(sbox *b);

/* sweatbox_lib.c */
void sb_lib_index(sbox *b);                                /* read what is in the store (again) */
/* By its name, in upper or lower case; account cid's own before another's. Navigation data belongs to accounts, and each has
 * its own names: for cid that is its own, or else a shared one. What is another's and not shared is not there for it. */
sb_file *sb_lib_find(sbox *b, int kind, const char *name, int cid);
sb_file *sb_lib_find_of(sbox *b, const char *name, int owner);     /* navigation data of this account */
sb_file *sb_lib_find_other(sbox *b, const char *name);             /* of any, for administrators, who may delete it */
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
/* The airport for the scenario of j, which is read already; takes j over. */
int sb_lib_read_airport(sbox *b, struct sb_job *j, const char *name, char *err, size_t cap);
/* The navigation data for the session that j is about to change: f, from a session that has it already (then it is in j now: 0)
 * or by a worker, and sb_load_done comes again (1; j is taken over). */
int sb_lib_read_nav(sbox *b, struct sb_job *j, const sb_file *f);
/* The newest navigation data for an airport that account cid may use, NULL: none. */
const sb_file *sb_lib_nav_for(const sbox *b, const char *icao, int cid);
int sb_lib_nav_ok(const sbox *b, const sb_file *was, int cid);     /* it is there as it was, and account cid may have it */
/* Share it, or not any more. An answer comes (the client's job). 0, or -1 and why not. */
int sb_lib_share(sbox *b, sb_client *c, const sb_file *f, int shared, char *err, size_t cap);
int sb_lib_nav_shared(const sbox *b, const sb_sess *ss);   /* the file it uses is in the library as it was, and shared */
/* What the simulation keeps as the name of its navigation data, also in a saved session: "EIDW 2601@1000001", the
 * file and its owner. With a '?' behind it the session does without, because who resumed it may not have that. */
void sb_nav_ref(const char *name, int cid, int without, char out[64]);
const sb_file *sb_nav_ref_file(sbox *b, const char *ref);
int sb_nav_ref_cid(const char *ref);                       /* the account in it, 0: none */
void sb_nav_called(const char *ref, char out[V2_SBX_FILENAME_MAX + 1]);
#define SB_SEVERAL (-1)                                    /* private data of more than one account */
int sb_sess_plans(const sb_sess *ss);                      /* whose private data may be in its aircraft's plans: see plans_cid */
int sb_nav_open(const sb_sess *ss, int cid);               /* may this account have the file of the session's? */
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
/* Into its owner's library because nobody is here any more; sb_autosaved when
 * it is there. -1: err has why not. */
int sb_lib_autosave(sbox *b, sb_sess *ss, char *err, size_t cap);
void sb_autosaved(sbox *b, uint32_t id, int ok, const char *err);
void sb_lib_forget(sbox *b, sb_sess *ss); /* somebody closed it: its row goes too */
size_t sb_lib_count(const sbox *b, size_t *bytes);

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
    char apt_name[V2_SBX_FILENAME_MAX + 1]; /* of the airport, "" the scenario's own */
    char *apt_text;          /* its file */
    size_t apt_n;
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
        sb_sess *made;
        char *apt;
        size_t apt_n;
        int slot;            /* its row, -1: none yet */
        int rc;
        char name[33];
        char err[SB_WHY_MAX]; /* for the log */
    } *put;
    size_t nput;
    const a32 *quit;         /* sbox.quit */
    unsigned slot;           /* the row that is to go; of a file, the place to clean up */
    unsigned max_sessions;
    uint32_t on_n;
    int rc;
    char err[SB_WHY_MAX];
};
void sb_job_free(sb_job *j);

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
