/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Voice (docs/protocol-v2-voice.md, docs/v2-server.md): who may transmit,
 * limits, recordings, and passing frames on. Who hears whom is radio/router.h's
 * business; what a datagram looks like is v2/voice.h's. The Opus bytes are
 * checked for their framing and never decoded or changed.
 *
 *   on_voice ──▶ v2s_voice_frame: rights, limits, sequence ──▶ items
 *   recordings ─▶ play ────────────────────────────────────────▶ items
 *   round hook, step ──▶ flush: items x listeners ──▶ the socket, at once
 *
 *   other edges ─▶ v2srv_voice_in ─────────────────────────────▶ items
 *
 * An item is one frame of one transmission, with its bytes. A flush sends all
 * items to all their listeners, and nothing of voice waits longer than to the
 * end of the receive round that brought it. What sessions here say goes to
 * other edges in the same flush (hooks.voice, src/ctl/voice.c), what came from
 * another edge never.
 *
 * Loop thread, except fan(): for a large flush it runs as fork-join tasks,
 * each with listeners of its own (AGENTS.md has the rule).
 *
 * The router calls on_change in the middle of its work, so that only notes
 * what to say (VOICE_TALK) in a queue; talk_drain sends it. */
#include <stdlib.h>
#include <string.h>

#include "net/fs.h"
#include "radio/path.h"
#include "radio/router.h"
#include "radio/terrain.h"
#include "text/server.h"
#include "v2/opus.h"
#include "v2/voice.h"
#include "v2srv/internal.h"
#include "v2srv/terrain_note.h"

#if defined(__GNUC__) || defined(__clang__)
#define PREFETCH(p) __builtin_prefetch((p))
#else
#define PREFETCH(p) ((void)(p))
#endif

#define FT_CM 30.48
#define FRAME_US (V2_VOICE_FRAME_MS * 1000u)
#define GUARD_KHZ 121500u        /* every controller may use it */
#define RATE_US (1000000u / 60u) /* datagrams of a session: 60 a second */
#define RATE_BURST 25u           /* what half a second held back, here or on the way; after that a transmission is over */
#define SILENCE_US 500000u       /* a transmission without END is over */
#define LATE_US 2000000u         /* after an END, frames from before it are late for so long */
#define PILOT_MAX_S 60u
#define ATC_MAX_S 180u
#define LOOP_PAUSE_US 2500000u   /* between two rounds of a recording */
#define LOOP_RETRY_US 1000000u   /* a recording that cannot go on the air now */
#define LOOP_BEHIND_US 100000u   /* a stalled loop thread: skip, never burst */
#define BEAT_US 10000u           /* the step's period while something is on the air */
#define IDLE_US 100000u
#define SWEEP_US 1000000u        /* every session's loss and places are looked at this often */
#define ENV_US 300000000u        /* the sun moves on (HF) */
#define LOOK_US 30000000u        /* between two looks at the terrain file */
#define ASKED_US 60000000u       /* the system may have dropped the terrain around somebody again: ask anew */
#define FORGET 16u               /* bytes of `asked`, a row of tiles: not everybody's tile in the same second */
#define WARM_US 100000u          /* what was asked for has been read by then */
#define ASKS_MAX 16u             /* asked for and not yet warm: no more at a time, as asking takes 0.1 ms each */
#define TAKE_US 2000000u         /* a new terrain: what is around everybody is asked for before paths go over it */
#define EDGES_US 1000000u        /* other edges are told where the antennas of a transmission are */
/* The lists of listeners are kept fresh in slices of cfg.voice_slice_us, so
 * many paths as the last ones took time for, at most half of the loop
 * thread's time. The sockets are read between two slices and voice goes out
 * first: a list may be late, a frame may not. */
#define PATHS_MIN 200u
#define PATHS_MAX 32000u
#define PATH_NS 1000.0           /* one path, until it is measured: three times that of a fast machine */
/* Never thought cheaper than this, whatever was measured: a slice of cheap
 * ones says nothing about the next. */
#define PATH_NS_TERRAIN 300.0
#define PATH_NS_SMOOTH 60.0
/* Keying and tuning cost many paths at once (router.h), so each has an
 * allowance. A key pressed too often is heard when there is some again;
 * radios and places set too often count a little later, the last ones. */
#define KEY_US 400000u
#define KEY_BURST 8u
#define TUNE_US 200000u
#define TUNE_BURST 20u
#define JUMP (1u << 20)          /* binary angle, about 10 km: not flown between two positions */
/* VOICE_TALK messages in 20 ms. Each costs about as much as a frame to one
 * listener or two, so while frames wait there are few: names may be late. */
#define TALK_FRAME 500u
#define TALK_BEHIND 50u
#define TALK_TURN 4u             /* of these to one listener, then it is the next one's turn */
/* Transmissions a listener is told of at the same time: as many as clients
 * remember. One beyond that is told when there is room (names_again). */
#define NAMES_MAX 64u
#define NAMES_US 1000000u
#define ITEMS_MAX 16384u         /* frames waiting in one round */
#define MUTES_MAX 4096u
#define PLACES (1u + WORLD_MAX_VIS)
#define ANTENNA_CM 300           /* above the wheels */
#define SERVE_US 5000u           /* v2s_voice_serve: not more often */
#define TO_CHUNK 64u
#define REMOTE_MAX 8192u         /* transmissions of other edges */
#define COUPLERS_MAX 4096u       /* coupling stations of other edges; src/ctl/voice.c takes 256 of each */
/* Datagrams in 20 ms: at most this many for each thread that may be there to
 * send them, and no more than two thirds of the loop thread's time are enough
 * for, by what a datagram took lately. The system calls are most of that, and
 * differ by ten times between machines. */
#define BUDGET_PER_THREAD 6000u
#define BUDGET_MIN 500u
#define BUDGET_US (FRAME_US * 2u / 3u)
#define BUDGET_BURST 1.5         /* of the budget may go at once: frames do not come evenly */
/* A frame that waited longer than this in the server says that the rest of
 * its work takes more than the last third. The share of voice then shrinks
 * step by step, down to a fifth, and grows again when frames go out in half
 * of the time: some listeners less instead of everybody late. */
#define WAIT_US 20000u
#define SHARE_MIN 0.2
/* A frame that was in our hands for longer than this is not sent any more:
 * the listeners have gone on without it. */
#define OLD_US 60000u
#define OLD_FRAMES (OLD_US / FRAME_US)
/* While there is more to send than the budget, who hears what is worked out
 * for all transmissions together, this often; sooner when one is new. */
#define PLAN_US FRAME_US
#define PLAN_SOON_US 5000u
#define TURN_US 1000000u         /* among equal signals others have their turn: whole words, not every other frame */
#define SEND_NS 2000.0           /* one datagram, until it is measured */
#define SEND_MIN 64u             /* fewer say little about it */
/* So much work, by what a datagram costs one thread, is worth waking the
 * pool for, and so much of it one task: helpers begin 30 to 90 us after they
 * are called. 200 us of work then take 130, and 800 us a quarter. */
#define PAR_US 200u
#define PART_US 50u
/* Many small flushes take the loop's time without being worth that: when
 * voice takes more than GATHER_LOW of it, frames wait for others to go with,
 * the longer the more it takes, up to GATHER_US at GATHER_HIGH. No longer
 * than until each thread has GATHER_PART_US of work. */
#define GATHER_US 2000u
#define GATHER_LOW 0.10
#define GATHER_HIGH 0.25
#define GATHER_PART_US 150u

/* A router station that is not a session: a recording, or a talker or a
 * coupling station on another edge. */
#define SOURCE_MAGIC 0x4f465643u
typedef struct {
    uint32_t magic; /* the first member, as in v2s_sess */
    uint32_t sta;
    uint8_t have_pos;
    radio_pos pos;
} vsource;

/* Whom of a list a frame goes to: all with a better signal than q, and keep
 * of the `at` that have just that, from the skip-th on. at 0: to everybody. */
typedef struct {
    uint8_t q;
    uint32_t at, keep, skip;
    uint32_t goes;       /* how many that is */
} vcut;

typedef struct vtx vtx;
struct vtx {
    uint32_t num;        /* the router's, and the one on the wire */
    uint32_t asked;      /* the client's radio mask: another one is another transmission */
    uint32_t mask;       /* of those, the radios that may transmit */
    uint32_t freq_khz;   /* of the first */
    uint64_t session;    /* whose it is */
    v2s_sess *s;         /* the talker, if it is a session here */
    vtx **owner;         /* where it is known, cleared at its end */
    uint64_t began_us, last_us, end_us, told_us;
    uint16_t end_seq;
    uint8_t ending;      /* END was said: ends copies are left, the next at end_us */
    uint8_t ends;
    uint8_t out;         /* told to other edges (hooks.voice) */
    uint8_t untold;      /* a listener had no room for its name: names_again, at names_us */
    uint8_t clocked;
    uint16_t clock_seq;  /* this frame came at clock_us, the earliest of all by its number: how late are others? */
    uint64_t clock_us, names_us;
    uint32_t plan;       /* cut and fair are of this plan */
    uint32_t fair;       /* listeners it keeps in any case */
    vcut cut;
    v2_voice_run run;
    vtx *prev, *next;
};

/* A radio as the router has it, to see what changes. */
typedef struct {
    uint64_t sites;
    uint32_t freq_khz;
    uint8_t flags, group;
} vradio;

typedef struct vloop vloop;
struct vloop {
    vsource src;
    vtx *tx;
    struct v2s_vsess *vs;
    vloop *prev, *next;  /* of those with a recording */
    uint8_t *rec;        /* the whole recording, checked */
    size_t len, pos;
    uint32_t freq_khz;
    uint8_t nsites, site[V2_MAX_SITES];
    uint8_t nplaces;     /* the router has it at so many */
    uint16_t seq;
    uint64_t next_us;
    /* the one that is coming in */
    uint8_t *in;
    size_t total, got;
    uint32_t in_freq;
    uint8_t in_nsites, in_site[V2_MAX_SITES];
};

/* A transmission as a listener knows it, and as it is: VOICE_TALK is for the
 * difference. */
typedef struct {
    uint64_t session;
    uint32_t khz;        /* it hears it there now; 0: no longer */
    uint32_t told;       /* what its client was told; 0: nothing, or that it is over */
    uint16_t num;
} vname;

/* What voice knows of a session. */
struct v2s_vsess {
    v2s_sess *s;
    uint32_t sta;        /* router station, 0: none yet */
    uint8_t *rset;       /* the RADIO_SET as it came */
    size_t rset_len;
    uint8_t gen;
    vradio radio[ROUTER_RADIOS];
    v2_site *site;       /* SITE_SET */
    uint8_t nsite;
    /* A controller's or observer's own places, for radios without sites. */
    uint8_t nplace;
    radio_pos place[PLACES];
    vtx *tx;
    vloop *loop[V2_MAX_LOOPS];
    uint64_t rate_us, key_us, tune_us; /* when each allowance is full again */
    struct v2s_vsess *later; /* its radios or places wait for an allowance */
    uint8_t waits;
    uint64_t jump_us;    /* the last time the router was told of a jump */
    uint32_t lat, lon;   /* a pilot's last position */
    uint64_t mute_us;    /* muted until then; 0: not */
    uint64_t cut_us;     /* the last frame of a transmission that was cut; 0: none */
    uint64_t over_us;    /* the last END, for frames that come after it */
    uint16_t over_seq;
    uint8_t told;        /* the last VOICE_STATE + 1 */
    uint8_t grouped;     /* a radio is in a coupling group */
    uint8_t coupled;     /* other edges were told what it couples */
    /* loss on the way to it, over the last few seconds */
    uint64_t acked, lost;
    uint32_t wacked, wlost;
    uint64_t over_budget, over_path, closed; /* its connection's counts of voice that it did not send */
    vname *name;
    uint8_t nname, capname, ndiffer; /* of them, those with khz != told */
    uint8_t queued;
    struct v2s_vsess *qprev, *qnext; /* those with some to be told */
    struct v2s_vsess *prev, *next;
};

typedef struct {
    vsource src;
    vtx *tx;
    uint64_t session;
    uint32_t id;         /* the talking edge's number */
    size_t at;           /* its place in rem */
    uint8_t recording;
    uint8_t nradios;     /* as the router has them */
    vradio radio[ROUTER_RADIOS];
} vremote;

/* A session of another edge that couples radios. It is a station here too, so
 * that this router finds who hears through it. It never transmits itself:
 * what its session says comes as a vremote. */
typedef struct {
    vsource src;
    uint64_t session;
    size_t at;           /* its place in coup */
    uint8_t n;
    uint32_t deaf;       /* radios (of the array) its session talks on now: half duplex, as at home */
    router_radio radio[ROUTER_RADIOS];
} vcoupler;

typedef struct {
    vtx *t;
    uint32_t one, two;   /* tails in the arena */
    uint16_t none, ntwo; /* their lengths, 0: there is none */
    uint8_t one_frames;
    uint16_t seq;        /* of its newest frame */
    const router_listener *l; /* set by the flush */
    size_t n;
    vcut cut;
} vitem;

/* One list in share_out. */
typedef struct {
    const router_listener *l;
    size_t n;
    uint32_t fair;
    uint8_t q;           /* the fair ones: those above q, and keep of the `at` at it */
    uint32_t at, keep;
    vcut *cut;
} vshare;

typedef struct {
    int cid;
    uint64_t until_us;
} vmute;

/* Packets of one task on a simulated network (cfg.external). */
typedef struct {
    size_t len;
    tp_addr to;
    uint8_t p[V2_MAX_PACKET];
} vpacket;

/* What one task sends with. */
typedef struct {
    tp_voice_tx *tx;     /* the real thing */
    tp_voice_batch *b;   /* cfg.external */
    vpacket *pk;
    size_t npk, cappk;
    size_t asked;        /* datagrams given to the transport in this flush */
    size_t left;         /* listeners left out (the first part counts for all) */
    uint64_t us;         /* what it took */
} vport;

struct v2s_voice {
    v2srv *v;
    radio_router *r;
    terrain *t;
    const void *map;
    size_t map_len;
    fs_id file_had, file_seen, file_used; /* terrain_job */
    unsigned terrain_checks;              /* how many of them read all of the file */
    uint64_t look_us;    /* the next look at the terrain file; UINT64_MAX: none, or one is under way */
    uint8_t asked[TERRAIN_TILES_MAX / 8u]; /* terrain_ask: a bit per tile */
    uint8_t warm[TERRAIN_TILES_MAX / 8u];  /* the same, WARM_US later: is_warm */
    struct {
        uint32_t tile;
        uint64_t us;
    } cold[ASKS_MAX];    /* those between the two, a ring */
    size_t cold_first, ncold;
    /* the terrain that paths go over until use_us, while x->t is new; UINT64_MAX: x->t is in use */
    terrain *was;
    const void *was_map;
    size_t was_len;
    uint64_t use_us;
    size_t forget; /* the next of them to forget, FORGET at a time, and when */
    uint64_t forget_us;
    uint64_t now_us;
    vtx **by_num;        /* 65536 */
    vtx *txs;            /* all of them */
    size_t ntx;
    vtx *beginning;      /* router_tx_begin runs for it: its number is not known yet */
    struct v2s_vsess *all, *sweep, *later;
    vloop *loops;
    size_t nsess, nloops, ncut, loop_bytes;
    vremote **rem;
    size_t nrem, caprem;
    v2s_idmap rem_by;    /* id + 2 -> vremote */
    vcoupler *coup[COUPLERS_MAX];
    size_t ncoup;
    v2s_idmap coup_by;   /* session -> vcoupler */
    tp_voice_tx *links;  /* v2srv_voice_link */
    /* frames of this round */
    vitem *item;
    size_t nitem, capitem;
    uint64_t first_us;   /* the first came then, */
    uint64_t from_us;    /* and was in the socket since then at worst */
    size_t pending;      /* listeners of all */
    uint8_t *arena;
    size_t arena_len, arena_cap;
    /* sessions that are to be told who talks, and how many messages that is */
    struct v2s_vsess *talk_first, *talk_last;
    size_t ntalk;
    uint64_t talk_us;    /* the next may go then */
    vmute mute[MUTES_MAX];
    size_t nmute;
    uint64_t unmute_us;  /* a session's mute runs out then; UINT64_MAX: none */
    vport port[FJ_MAX_HELPERS + 1u];
    /* overload */
    unsigned threads;    /* that may send at once now, */
    unsigned threads_max;/* and when all are there */
    uint32_t budget;     /* datagrams in 20 ms */
    double send_ns;      /* one datagram, measured: the loop's time */
    double work_ns;      /* the same, the time of all threads that sent */
    uint64_t cost_us, cost_loop, cost_work; /* counted since then: both times, and */
    size_t cost_n;       /* the datagrams */
    double load;         /* the share of the loop's time that sending took lately */
    uint64_t load_us, busy_us; /* counted since then, so much */
    double share;        /* of BUDGET_US, 1: all */
    uint64_t share_us;   /* looked at then */
    uint64_t share_wait; /* the longest wait since */
    double tokens;
    uint64_t tokens_us;
    vshare *sh;          /* scratch */
    size_t capsh;
    uint64_t plan_us;    /* the last plan */
    uint32_t plan;       /* its number; plan_over: there was too much for all */
    uint8_t plan_over, plan_soon;
    uint32_t plan_fair, plan_turn;
    /* where that plan drew the line: part of part_of at plan_q go */
    uint8_t plan_q;
    size_t plan_part, plan_of;
    uint64_t beat_us, last_beat_us, env_us, sweep_due;
    uint64_t served_us;
    /* the next slice of router_tick */
    uint64_t radio_at;
    uint64_t tick_us;    /* router_tick is called by then, if only with a budget of 0 */
    size_t paths;
    double path_ns;      /* one path of the budget, measured */
    unsigned long long radio_us;
    double slice_ms_max;
    /* When the sockets were read last, and when the loop began to wait for
     * them: how long a frame can have waited (v2s_voice_round). */
    uint64_t read_us, idle_us;
    uint64_t round_at;   /* the last round */
    uint8_t behind;      /* the last read may have left some: read_us is from before it */
    double wait_ms_max;
    uint64_t wait_us_tick; /* the longest since the last tick began (v2s_voice_wait_take) */
    int serving;
    v2_msg msg;          /* scratch: a RADIO_SET is large */
    v2srv_voice_place spot[ROUTER_RADIOS * ROUTER_SITES]; /* scratch: tell_edges, tell_coupling */
    unsigned long long frames_in, frames_out, rounds, round_us, transmissions;
    unsigned long long drop[V2SRV_VDROP_N];
    double round_ms_max;
};

int v2s_voice_on(const v2srv *v) { return v->voice != NULL; }
int v2srv_has_voice(const v2srv *v) { return v->voice != NULL; }
int v2s_voice_active(const v2srv *v) { return v->voice != NULL && (v->voice->ntx > 0 || v->voice->nloops > 0); }

int v2s_voice_busy(const v2srv *v)
{
    const struct v2s_voice *x = v->voice;
    return x != NULL && (x->ntx > 0 || x->nloops > 0 || x->nitem > 0 || x->ntalk > 0 || x->nrem > 0);
}

static uint32_t ms_of(uint64_t us) { return (uint32_t)(us / 1000u); }
static int muted(const struct v2s_vsess *vs, uint64_t now) { return vs->mute_us > now; }

/* The driver's rounds, the server's steps and single frames each have a time
 * of their own: here it never goes back, as differences are unsigned. */
static void at_time(struct v2s_voice *x, uint64_t now)
{
    if (now > x->now_us)
        x->now_us = now;
}

/* One more of something that is allowed every `each`, `burst` of them at once?
 * *full: when the allowance is full again. */
static int allowed(struct v2s_voice *x, uint64_t *full, uint64_t each, unsigned burst)
{
    if (*full < x->now_us)
        *full = x->now_us;
    if (*full - x->now_us > (burst - 1u) * each)
        return 0;
    *full += each;
    return 1;
}

/* The transmission took too long: silent until the key is up. at: the last
 * frame that came, 0: released. */
static void cut_set(struct v2s_voice *x, struct v2s_vsess *vs, uint64_t at)
{
    if (at != 0 && vs->cut_us == 0)
        x->ncut++;
    else if (at == 0 && vs->cut_us != 0)
        x->ncut--;
    vs->cut_us = at;
}

/* ---- places --------------------------------------------------------------------- */

static int32_t clamp_cm(double cm) { return cm > 2e9 ? 2000000000 : cm < -2e9 ? -2000000000 : (int32_t)cm; }

/* The terrain is a mapped file, read when it is touched. The loop thread
 * should not wait for the disk, so what is around a place with a radio is
 * asked for before: once for all who are in the same tile, and again every
 * ASKED_US. Heights there are read, and radios there tuned, when it is warm.
 * When too much is asked for already it is left for the next time. */
static void warm_up(struct v2s_voice *x)
{
    while (x->ncold > 0 && x->now_us >= x->cold[x->cold_first].us) {
        uint32_t tile = x->cold[x->cold_first].tile;
        x->warm[tile >> 3] = (uint8_t)(x->warm[tile >> 3] | 1u << (tile & 7u));
        x->cold_first = (x->cold_first + 1u) % ASKS_MAX;
        x->ncold--;
    }
}

static void terrain_ask(struct v2s_voice *x, uint32_t lat, uint32_t lon)
{
    terrain_range a[TERRAIN_AROUND];
    uint32_t tile;
    size_t n, i;
    if (x->t == NULL)
        return;
    tile = terrain_tile(x->t, lat, lon);
    if ((unsigned)x->asked[tile >> 3] >> (tile & 7u) & 1u)
        return;
    warm_up(x);
    if (x->ncold == ASKS_MAX)
        return;
    x->asked[tile >> 3] = (uint8_t)(x->asked[tile >> 3] | 1u << (tile & 7u));
    i = (x->cold_first + x->ncold++) % ASKS_MAX;
    x->cold[i].tile = tile;
    x->cold[i].us = x->now_us + WARM_US;
    n = terrain_around(x->t, lat, lon, a);
    for (i = 0; i < n; i++)
        fs_will_need(x->map, x->map_len, a[i].off, a[i].len);
}

/* What is around a place was asked for some time ago; if not, it is now. */
static int is_warm(struct v2s_voice *x, uint32_t lat, uint32_t lon)
{
    uint32_t tile;
    if (x->t == NULL)
        return 1;
    terrain_ask(x, lat, lon);
    tile = terrain_tile(x->t, lat, lon);
    return x->warm[tile >> 3] >> (tile & 7u) & 1;
}

/* The ground at a place, or the sea when it is not warm: an antenna is never
 * taken to be under the ground around it (radio/path.c), so that will do until then. */
static int32_t ground_cm(struct v2s_voice *x, uint32_t lat, uint32_t lon)
{
    return x->t != NULL && is_warm(x, lat, lon) ? terrain_height(x->t, lat, lon) * 100 : 0;
}

/* The antenna of a radio without sites, feet above the ground. */
static double mast_ft(const v2s_sess *s)
{
    if (s->role != V2_ROLE_ATC)
        return 100.0;
    switch (s->facility) {
    case 1: return 1500.0;  /* FSS */
    case 2:                 /* DEL */
    case 3: return 50.0;    /* GND */
    case 5: return 300.0;   /* APP */
    case 6: return 1200.0;  /* CTR */
    default: return 100.0;  /* TWR */
    }
}

static int same_place(const radio_pos *a, const radio_pos *b)
{
    return a->lat == b->lat && a->lon == b->lon && a->alt_cm == b->alt_cm;
}

/* Where a controller or an observer is: its position and its visibility
 * centres. 1 if that changed. */
static int find_places(struct v2s_voice *x, struct v2s_vsess *vs)
{
    v2s_sess *s = vs->s;
    radio_pos p[PLACES];
    uint8_t n = 0, i, k;
    const v2_motion *m;
    const world_ent *e;
    int32_t up = clamp_cm(mast_ft(s) * FT_CM);
    if (s->role == V2_ROLE_PILOT || s->slot == WORLD_NONE)
        return 0;
    memset(p, 0, sizeof p);
    m = world_latest(x->v->wd, s->slot);
    if (m != NULL) {
        p[n].lat = m->lat;
        p[n++].lon = m->lon;
    }
    e = world_get(x->v->wd, s->slot);
    for (i = 0; e != NULL && i < e->nvis; i++) {
        if (e->vis_lat[i] == 0 && e->vis_lon[i] == 0)
            continue; /* a number that was left out */
        p[n].lat = e->vis_lat[i];
        p[n].lon = e->vis_lon[i];
        for (k = 0; k < n && !(p[k].lat == p[n].lat && p[k].lon == p[n].lon); k++) {
        }
        if (k == n)
            n++;
    }
    for (i = 0; i < n; i++) {
        p[i].alt_cm = ground_cm(x, p[i].lat, p[i].lon) + up;
        p[i].ground = 1;
        for (k = 0; k < vs->nplace && !is_warm(x, p[i].lat, p[i].lon); k++) /* as before, then, if it was there */
            if (vs->place[k].lat == p[i].lat && vs->place[k].lon == p[i].lon)
                p[i].alt_cm = vs->place[k].alt_cm;
    }
    if (n == vs->nplace) {
        for (i = 0; i < n && same_place(&p[i], &vs->place[i]); i++) {
        }
        if (i == n)
            return 0;
    }
    memcpy(vs->place, p, sizeof p);
    vs->nplace = n;
    return 1;
}

/* router_pos_fn: where the station's antenna is now. */
static int pos_of(void *ctx, void *user, radio_pos *out)
{
    struct v2s_voice *x = ctx;
    const v2s_sess *s = user;
    const v2_motion *m;
    const world_ent *e;
    v2_pose p;
    if (s->magic != V2S_SESS_MAGIC) {
        const vsource *src = user;
        if (!src->have_pos)
            return -1;
        *out = src->pos;
        return 0;
    }
    if (s->slot == WORLD_NONE || s->voice == NULL)
        return -1;
    if (s->role != V2_ROLE_PILOT) {
        if (s->voice->nplace == 0)
            return -1;
        *out = s->voice->place[0];
        return 0;
    }
    m = world_latest(x->v->wd, s->slot);
    if (m == NULL)
        return -1;
    v2_model(m, x->v->now_ms, &p);
    out->lat = p.lat;
    out->lon = p.lon;
    out->alt_cm = clamp_cm((double)p.alt);
    out->ground = 0;
    if (m->flags & V2_MF_ON_GROUND) {
        /* The altitude is that of the wheels, more or less. */
        out->alt_cm += ANTENNA_CM;
        e = world_get(x->v->wd, s->slot);
        if (e != NULL && e->slow.ground_known) {
            int32_t g = clamp_cm(e->slow.ground_ft * FT_CM) + ANTENNA_CM;
            out->alt_cm = out->alt_cm > g ? out->alt_cm : g;
        }
    }
    return 0;
}

static uint32_t site_lat(const v2_site *a) { return (uint32_t)(((int64_t)a->lat_e7 + 900000000) * 4294967296LL / 3600000000LL); }
static uint32_t site_lon(const v2_site *a) { return (uint32_t)(int32_t)((int64_t)a->lon_e7 * 4294967296LL / 3600000000LL); }

/* The places of SITE_SET ids: how many of them are known. */
static size_t sites_of(struct v2s_voice *x, const struct v2s_vsess *vs, const uint8_t *id, size_t n, radio_pos *out)
{
    size_t i, k, m = 0;
    for (i = 0; i < n; i++)
        for (k = 0; k < vs->nsite; k++)
            if (vs->site[k].id == id[i]) {
                const v2_site *a = &vs->site[k];
                double cm = a->height_ft * FT_CM;
                memset(&out[m], 0, sizeof out[m]);
                out[m].lat = site_lat(a);
                out[m].lon = site_lon(a);
                if (a->ref == V2_SITE_AGL)
                    cm += ground_cm(x, out[m].lat, out[m].lon);
                out[m].alt_cm = clamp_cm(cm);
                out[m].ground = 1;
                m++;
                break;
            }
    return m;
}

/* For a session with radios or recordings, wherever they are: some ns when it
 * is known. 1 when all of it is warm. */
static int ask_around(struct v2s_voice *x, const struct v2s_vsess *vs)
{
    const v2s_sess *s = vs->s;
    unsigned i;
    int warm = 1;
    if (x->t == NULL)
        return 1;
    if (s->role == V2_ROLE_PILOT) {
        const v2_motion *m = vs->rset != NULL && s->slot != WORLD_NONE ? world_latest(x->v->wd, s->slot) : NULL;
        return m == NULL || is_warm(x, m->lat, m->lon);
    }
    for (i = 0; i < vs->nplace; i++)
        warm &= is_warm(x, vs->place[i].lat, vs->place[i].lon);
    for (i = 0; i < vs->nsite; i++)
        warm &= is_warm(x, site_lat(&vs->site[i]), site_lon(&vs->site[i]));
    return warm;
}

/* ---- telling ---------------------------------------------------------------------- */

static uint32_t limit_s(const v2s_sess *s) { return s->role == V2_ROLE_ATC ? ATC_MAX_S : PILOT_MAX_S; }

/* The server knows where at least one of its radios could be. */
static int placed(const struct v2s_vsess *vs)
{
    const v2s_sess *s = vs->s;
    if (s->role == V2_ROLE_PILOT)
        return s->slot != WORLD_NONE && world_latest(s->srv->wd, s->slot) != NULL;
    return vs->nplace > 0 || vs->nsite > 0;
}

/* VOICE_STATE, if it is another one than the last (or again). */
static void tell_state(struct v2s_voice *x, struct v2s_vsess *vs, int again)
{
    v2_msg m;
    uint8_t st = V2_VOICE_READY;
    uint32_t sec = limit_s(vs->s);
    if (muted(vs, x->now_us)) {
        st = V2_VOICE_MUTED;
        sec = (uint32_t)((vs->mute_us - x->now_us + 999999u) / 1000000u);
    } else if (vs->cut_us != 0) {
        st = V2_VOICE_CUT;
    } else if (!placed(vs)) {
        st = V2_VOICE_RECEIVE_ONLY;
    }
    if (vs->told == st + 1u && !again)
        return;
    v2_msg_init(&m, V2_MSG_VOICE_STATE);
    m.u.voice_state.state = st;
    m.u.voice_state.max_radios = ROUTER_RADIOS;
    m.u.voice_state.max_sites = ROUTER_SITES;
    m.u.voice_state.seconds = sec;
    if (v2s_send(vs->s, &m) == 0)
        vs->told = (uint8_t)(st + 1u);
}

/* ---- who is talking ----
 *
 * What a listener's client was told, and what it hears now. Somebody who
 * keys and stops before it was said leaves nothing to say, so what waits is
 * never more than NAMES_MAX for each listener, and once it is through the
 * client knows what is true. */

static void talk_queue(struct v2s_voice *x, struct v2s_vsess *vs)
{
    if (vs->queued)
        return;
    vs->queued = 1;
    vs->qnext = NULL;
    vs->qprev = x->talk_last;
    if (x->talk_last)
        x->talk_last->qnext = vs;
    else
        x->talk_first = vs;
    x->talk_last = vs;
}

static void talk_unqueue(struct v2s_voice *x, struct v2s_vsess *vs)
{
    if (!vs->queued)
        return;
    vs->queued = 0;
    if (vs->qprev)
        vs->qprev->qnext = vs->qnext;
    else
        x->talk_first = vs->qnext;
    if (vs->qnext)
        vs->qnext->qprev = vs->qprev;
    else
        x->talk_last = vs->qprev;
}

/* name i is so now; one that is neither heard nor told is forgotten. */
static void name_is(struct v2s_voice *x, struct v2s_vsess *vs, unsigned i, uint32_t khz, uint32_t told)
{
    vname *k = &vs->name[i];
    int was = k->khz != k->told, is = khz != told;
    k->khz = khz;
    k->told = told;
    vs->ndiffer = (uint8_t)(vs->ndiffer + is - was);
    x->ntalk = x->ntalk + (size_t)is - (size_t)was;
    if (khz == 0 && told == 0) {
        vs->nname--;
        memmove(k, k + 1, (vs->nname - i) * sizeof *k); /* the oldest stay first */
    }
    if (vs->ndiffer > 0)
        talk_queue(x, vs);
    else
        talk_unqueue(x, vs);
}

static unsigned name_of(const struct v2s_vsess *vs, uint32_t num, uint64_t session)
{
    unsigned i;
    for (i = 0; i < vs->nname && !(vs->name[i].num == num && vs->name[i].session == session); i++) {
    }
    return i;
}

/* The listener hears t from now on. */
static void name_on(struct v2s_voice *x, struct v2s_vsess *vs, vtx *t, uint32_t num, const router_listener *l)
{
    unsigned i = name_of(vs, num, t->session);
    uint32_t khz = l->n ? vs->radio[l->heard[0].radio & 31u].freq_khz : 0;
    khz = khz ? khz : t->freq_khz; /* the radio is tuned elsewhere by now */
    if (i < vs->nname) { /* its end was not told yet: nothing happened, unless it is another radio now */
        name_is(x, vs, i, khz, vs->name[i].told);
        return;
    }
    if (vs->nname == vs->capname && vs->nname < NAMES_MAX) {
        unsigned cap = vs->capname ? vs->capname * 2u : 4u;
        vname *n = realloc(vs->name, cap * sizeof *n);
        if (n != NULL) {
            vs->name = n;
            vs->capname = (uint8_t)cap;
        }
    }
    if (vs->nname == vs->capname) { /* no room */
        if (!t->untold)
            t->names_us = x->now_us + NAMES_US;
        t->untold = 1;
        return;
    }
    vs->nname++;
    memset(&vs->name[i], 0, sizeof *vs->name);
    vs->name[i].session = t->session;
    vs->name[i].num = (uint16_t)num;
    name_is(x, vs, i, khz, 0);
}

static void names_free(struct v2s_voice *x, struct v2s_vsess *vs)
{
    talk_unqueue(x, vs);
    x->ntalk -= vs->ndiffer;
    free(vs->name);
    vs->name = NULL;
    vs->nname = vs->capname = vs->ndiffer = 0;
}

/* What s said itself, back from another edge: it has just moved from there to
 * here, or from here to there. Every other echo the router knows. */
static int own_words(const vtx *t, const v2s_sess *s) { return t->s == NULL && t->session == s->id; }

/* router_change_fn. */
static void on_change(void *ctx, uint32_t num, const router_listener *l, int on)
{
    struct v2s_voice *x = ctx;
    const v2s_sess *s = l->user;
    vtx *t = x->by_num[num & 0xffffu];
    unsigned i;
    if (t == NULL)
        t = x->beginning;
    if (t == NULL || s->magic != V2S_SESS_MAGIC || s->voice == NULL || own_words(t, s))
        return;
    if (on)
        name_on(x, s->voice, t, num & 0xffffu, l);
    else if ((i = name_of(s->voice, num & 0xffffu, t->session)) < s->voice->nname)
        name_is(x, s->voice, i, 0, s->voice->name[i].told);
}

/* t goes on, and some of its listeners had no room for its name. */
static void names_again(struct v2s_voice *x, vtx *t)
{
    const router_listener *l;
    size_t n, i;
    t->untold = 0;
    l = router_tx_listeners(x->r, t->num, &n);
    for (i = 0; i < n; i++) {
        const v2s_sess *s = l[i].user;
        if (s->magic != V2S_SESS_MAGIC || s->voice == NULL || own_words(t, s))
            continue;
        if (s->voice->nname < NAMES_MAX && name_of(s->voice, t->num, t->session) == s->voice->nname)
            name_on(x, s->voice, t, t->num, &l[i]);
        else if (s->voice->nname == NAMES_MAX)
            t->untold = 1; /* perhaps it has the name: looking costs more than asking again */
    }
    t->names_us = x->now_us + NAMES_US;
}

/* Reliable messages to thousands of listeners take their time: the audio
 * does not wait for them, and the rest goes on at the next call. */
static void talk_drain(struct v2s_voice *x)
{
    unsigned most = TALK_BEHIND;
    struct v2s_vsess *vs;
    if (x->ntalk == 0 || x->now_us < x->talk_us)
        return;
    if (!x->behind)
        most += (unsigned)((double)(TALK_FRAME - TALK_BEHIND) * x->share * x->share);
    x->talk_us = x->now_us + FRAME_US / 4u;
    most = most / 4u + 1u;
    while (most > 0 && (vs = x->talk_first) != NULL) {
        unsigned i = 0, turn = TALK_TURN;
        while (most > 0 && turn > 0 && vs->ndiffer > 0) {
            vname k;
            v2_msg m;
            for (; vs->name[i].khz == vs->name[i].told; i++) {
            }
            k = vs->name[i];
            name_is(x, vs, i, k.khz, k.khz);
            v2_msg_init(&m, V2_MSG_VOICE_TALK);
            m.u.voice_talk.tx = k.num;
            m.u.voice_talk.session = k.session;
            m.u.voice_talk.freq_khz = k.khz ? k.khz : k.told;
            m.u.voice_talk.on = k.khz != 0;
            if (v2s_online(vs->s))
                (void)v2s_send(vs->s, &m); /* one that cannot be sent closes the session */
            most--;
            turn--;
        }
        if (vs->ndiffer > 0) {
            talk_unqueue(x, vs);
            talk_queue(x, vs);
        }
    }
}

/* ---- frames out ------------------------------------------------------------------------ */

static uint8_t *arena_room(struct v2s_voice *x, size_t n)
{
    if (x->arena_len + n > x->arena_cap) {
        size_t cap = x->arena_cap ? x->arena_cap * 2u : 16384u;
        uint8_t *a;
        while (cap < x->arena_len + n)
            cap *= 2u;
        a = realloc(x->arena, cap);
        if (a == NULL)
            return NULL;
        x->arena = a;
        x->arena_cap = cap;
    }
    return x->arena + x->arena_len;
}

static uint64_t held(const struct v2s_voice *x);

/* One frame (or END) of t for the next flush; the bytes are copied. */
static void item_put(struct v2s_voice *x, vtx *t, uint16_t seq, slice one, unsigned one_frames, slice two)
{
    vitem *it;
    uint8_t *a;
    size_t hears;
    if (x->nitem == x->capitem) {
        size_t cap = x->capitem ? x->capitem * 2u : 64u;
        vitem *n = x->capitem >= ITEMS_MAX ? NULL : realloc(x->item, cap * sizeof *n);
        if (n == NULL) {
            x->drop[V2SRV_VDROP_OVERLOAD]++;
            return;
        }
        x->item = n;
        x->capitem = cap;
    }
    a = arena_room(x, one.n + two.n);
    if (a == NULL) {
        x->drop[V2SRV_VDROP_OVERLOAD]++;
        return;
    }
    if (x->nitem == 0) {
        x->first_us = x->now_us;
        x->from_us = x->now_us - held(x);
        x->pending = 0;
    }
    (void)router_tx_listeners(x->r, t->num, &hears);
    x->pending += hears;
    it = &x->item[x->nitem++];
    memset(it, 0, sizeof *it);
    it->t = t;
    it->seq = seq;
    it->one_frames = (uint8_t)one_frames;
    it->one = (uint32_t)x->arena_len;
    it->none = (uint16_t)one.n;
    if (one.n)
        memcpy(a, one.p, one.n);
    it->two = (uint32_t)(x->arena_len + one.n);
    it->ntwo = (uint16_t)two.n;
    if (two.n)
        memcpy(a + one.n, two.p, two.n);
    x->arena_len += one.n + two.n;
}

static void put_end(struct v2s_voice *x, vtx *t)
{
    uint8_t p[2];
    v2_voice_audio a;
    memset(&a, 0, sizeof a);
    a.seq = t->end_seq;
    item_put(x, t, a.seq, slice_make((const char *)p, v2_voice_put_tail(p, sizeof p, &a)), 0, slice_make(NULL, 0));
}

typedef struct {
    struct v2s_voice *x;
    uint64_t now;
    unsigned parts;
} vfan;

static void port_flush(struct v2s_voice *x, vport *o)
{
    const tp_voice_packet *p;
    size_t i, n;
    if (o->tx != NULL) {
        tp_voice_tx_flush(o->tx);
        return;
    }
    tp_voice_seal(o->b);
    n = tp_voice_packets(o->b, &p);
    (void)x;
    for (i = 0; i < n && o->npk < o->cappk; i++) {
        vpacket *k = &o->pk[o->npk++];
        k->len = p[i].len < sizeof k->p ? p[i].len : 0;
        k->to = p[i].to;
        memcpy(k->p, p[i].data, k->len);
    }
    tp_voice_clear(o->b);
}

static void port_send(const vfan *f, vport *o, const tp_voice_to *to, size_t n, uint32_t at, size_t len)
{
    const uint8_t *tail = f->x->arena + at;
    if (n == 0)
        return;
    o->asked += n;
    if (o->tx != NULL) {
        tp_voice_tx_fan(o->tx, f->now, V2_DGRAM_VOICE, to, n, tail, len);
        return;
    }
    while (n > 0) {
        size_t k = tp_voice_add(o->b, f->now, V2_DGRAM_VOICE, to, n, tail, len);
        to += k;
        n -= k;
        if (n > 0)
            port_flush(f->x, o);
    }
}

/* All items to the listeners of one part. A listener is in the same part for
 * every item, so its connection belongs to one task and gets its packets in
 * the order of the items. */
static void fan(const vfan *f, unsigned part)
{
    struct v2s_voice *x = f->x;
    vport *o = &x->port[part];
    size_t i, j;
    for (i = 0; i < x->nitem; i++) {
        const vitem *it = &x->item[i];
        const vcut *c = &it->cut;
        tp_voice_to one[TO_CHUNK], two[TO_CHUNK];
        size_t n1 = 0, n2 = 0;
        uint32_t at_cut = 0;
        for (j = 0; j < it->n; j++) {
            const router_listener *l = &it->l[j];
            const v2s_sess *s;
            tp_voice_to *to;
            v2_voice_heard h[V2_VOICE_HEARD_MAX];
            unsigned k, copies;
            if (c->at != 0 && l->quality <= c->q &&
                (l->quality < c->q || (at_cut++ + c->at - c->skip) % c->at >= c->keep)) {
                o->left++;
                continue;
            }
            if (f->parts > 1 && ((uint64_t)(l->station * 2654435769u) * f->parts) >> 32 != part)
                continue;
            if (it->n - j > 8u)
                PREFETCH(it->l[j + 8u].user);
            s = l->user;
            if (s->magic != V2S_SESS_MAGIC || s->conn == NULL || own_words(it->t, s))
                continue;
            copies = it->ntwo != 0 && (s->voice_copies || it->none == 0);
            to = copies ? &two[n2] : &one[n1];
            for (k = 0; k < l->n && k < V2_VOICE_HEARD_MAX; k++) {
                h[k].radio = l->heard[k].radio;
                h[k].quality = l->heard[k].quality;
            }
            to->conn = s->conn;
            to->head_len = (uint8_t)v2_voice_put_head(to->head, sizeof to->head, (uint16_t)it->t->num,
                                                      copies ? 2u : it->one_frames, l->coupled, h, k);
            if (to->head_len == 0)
                continue;
            if (copies)
                n2++;
            else
                n1++;
            if (n1 == TO_CHUNK) {
                port_send(f, o, one, n1, it->one, it->none);
                n1 = 0;
            }
            if (n2 == TO_CHUNK) {
                port_send(f, o, two, n2, it->two, it->ntwo);
                n2 = 0;
            }
        }
        port_send(f, o, one, n1, it->one, it->none);
        port_send(f, o, two, n2, it->two, it->ntwo);
    }
    port_flush(x, o);
}

static void fan_task(void *ctx, size_t a, size_t b, unsigned worker)
{
    const vfan *f = ctx;
    (void)worker;
    for (; a < b; a++) {
        long long t0 = loop_now_us(), us;
        fan(f, (unsigned)a);
        us = loop_now_us() - t0;
        f->x->port[a].us = us > 0 ? (uint64_t)us : 0;
    }
}

/* 0 if the part can send. room: packets it may have to keep (external). */
static int port_ready(struct v2s_voice *x, unsigned part, size_t room)
{
    vport *o = &x->port[part];
    o->asked = o->left = 0;
    o->us = 0;
    if (x->v->drv != NULL) {
        if (o->tx == NULL)
            o->tx = tp_voice_tx_new(x->v->drv, part);
        return o->tx != NULL ? 0 : -1;
    }
    if (o->b == NULL && (o->b = tp_voice_batch_new(x->v->ep)) == NULL)
        return -1;
    if (o->cappk < room) {
        vpacket *n = realloc(o->pk, room * sizeof *n);
        if (n == NULL)
            return -1;
        o->pk = n;
        o->cappk = room;
    }
    o->npk = 0;
    return 0;
}

static void port_done(struct v2s_voice *x, vport *o)
{
    size_t i;
    if (o->tx != NULL) {
        tp_voice_tx_done(o->tx);
        return;
    }
    tp_voice_settle(x->v->ep, o->b);
    for (i = 0; i < o->npk; i++)
        if (x->v->cfg.emit != NULL && o->pk[i].len > 0)
            x->v->cfg.emit(x->v->cfg.emit_ud, &o->pk[i].to, o->pk[i].p, o->pk[i].len);
    x->frames_out += o->npk;
    o->npk = 0;
}

static void port_free(vport *o)
{
    tp_voice_tx_free(o->tx);
    tp_voice_batch_free(o->b);
    free(o->pk);
    memset(o, 0, sizeof *o);
}

/* ---- too much to send ----
 *
 * The weakest signals stay out, over everything that is on the air and not
 * only what is in this flush: whose frame comes first would get everything
 * then. So all transmissions with audio are put together every PLAN_US, each
 * with the listeners it has, and as many get it as the budget is for. A
 * quarter of that is shared equally among the transmissions, for the best
 * signals of each, so that none falls silent. */

/* The best `want` of a list: all above *q, and *keep of those at it. */
static void level(const size_t of[256], size_t want, unsigned *q, size_t *keep)
{
    size_t above = 0;
    unsigned k = 255;
    while (k > 0 && above + of[k] <= want)
        above += of[k--];
    *q = k;
    *keep = want - above;
}

/* Where among equals to begin: somewhere else every TURN_US, and nearly the
 * same place when there is one more or less of them. */
static uint32_t turn_at(const struct v2s_voice *x, uint32_t at)
{
    uint32_t h = (x->plan_turn + 1u) * 2654435769u;
    h ^= h >> 15;
    h *= 2246822519u;
    h ^= h >> 13;
    return (uint32_t)(((uint64_t)h * at) >> 32);
}

/* The best s->fair of the list go in any case. of: the list by quality. */
static void fair_part(vshare *s, size_t of[256])
{
    size_t i, keep;
    unsigned q;
    memset(of, 0, 256u * sizeof *of);
    for (i = 0; i < s->n; i++)
        of[s->l[i].quality]++;
    level(of, s->fair < s->n ? s->fair : s->n, &q, &keep);
    s->q = (uint8_t)q;
    s->at = (uint32_t)of[q];
    s->keep = (uint32_t)keep;
}

/* Beside them, all above plan_q go, and part of the others at it. */
static void cut_at(const struct v2s_voice *x, const vshare *s, size_t above, size_t at, size_t part)
{
    vcut *c = s->cut;
    if (s->q < x->plan_q) {
        c->q = s->q;
        c->at = s->at;
        c->keep = s->keep;
        c->goes = s->fair < s->n ? s->fair : (uint32_t)s->n;
    } else {
        c->q = x->plan_q;
        c->at = (uint32_t)at;
        c->keep = (uint32_t)((s->q == x->plan_q ? s->keep : 0u) + part);
        c->goes = (uint32_t)above + c->keep;
    }
    if (c->at == 0) { /* nobody has just that signal */
        c->at = 1;
        c->keep = 0;
    }
    c->skip = turn_at(x, c->at);
}

/* Who gets what of the lists in sh, when `room` datagrams may go. */
static void share_out(struct v2s_voice *x, size_t n, size_t room)
{
    size_t all[256], of[256], i, j, sum = 0, keep, done = 0;
    unsigned q;
    memset(all, 0, sizeof all);
    for (i = 0; i < n; i++) {
        vshare *s = &x->sh[i];
        fair_part(s, of);
        for (q = 0; q <= s->q; q++)
            all[q] += of[q];
        all[s->q] -= s->keep;
        sum += s->fair < s->n ? s->fair : s->n;
    }
    level(all, room > sum ? room - sum : 0, &q, &keep);
    x->plan_q = (uint8_t)q;
    x->plan_part = keep;
    x->plan_of = all[q] ? all[q] : 1u;
    for (i = 0; i < n; i++) {
        const vshare *s = &x->sh[i];
        size_t above = 0, at = 0, rest;
        if (s->q >= q)
            for (j = 0; j < s->n; j++) {
                above += s->l[j].quality > q;
                at += s->l[j].quality == q;
            }
        rest = s->q == q ? at - s->keep : s->q > q ? at : 0;
        /* rounded so that the parts of all add up to keep */
        cut_at(x, s, above, at,
               (size_t)((uint64_t)(done + rest) * keep / x->plan_of - (uint64_t)done * keep / x->plan_of));
        done += rest;
    }
}

static vshare *share_room(struct v2s_voice *x, size_t n)
{
    if (n > x->capsh) {
        size_t cap = x->capsh ? x->capsh : 64u;
        vshare *s;
        while (cap < n)
            cap *= 2u;
        s = realloc(x->sh, cap * sizeof *s);
        if (s == NULL)
            return NULL;
        x->sh = s;
        x->capsh = cap;
    }
    return x->sh;
}

/* The listeners t keeps in any case. With more transmissions than half the
 * budget they take turns. */
static uint32_t fair_of(const struct v2s_voice *x, const vtx *t, size_t ntx)
{
    uint32_t h = (t->num + x->plan_turn * 40503u) * 2654435769u;
    if (ntx <= x->budget / 2u)
        return x->plan_fair;
    return ((uint64_t)h * ntx) >> 32 < x->budget / 2u;
}

static int on_air(const struct v2s_voice *x, const vtx *t)
{
    return !t->ending && x->now_us - t->last_us < 3u * FRAME_US;
}

/* Everything on the air, and whether it fits. */
static void plan(struct v2s_voice *x)
{
    size_t n = 0, ntx = 0, want = 0, k;
    /* a little less than there is, for frames that come early */
    size_t room = x->budget - x->budget / 16u;
    vtx *t;
    x->plan_us = x->now_us;
    x->plan_soon = 0;
    x->plan++;
    x->plan_turn = (uint32_t)(x->now_us / TURN_US);
    for (t = x->txs; t != NULL; t = t->next)
        if (on_air(x, t)) {
            (void)router_tx_listeners(x->r, t->num, &k);
            want += k;
            ntx++;
        }
    x->plan_fair = ntx ? (uint32_t)(room / 4u / ntx) : 1u;
    x->plan_fair = x->plan_fair ? x->plan_fair : 1u;
    x->plan_over = want > room && share_room(x, ntx) != NULL;
    if (!x->plan_over)
        return;
    for (t = x->txs; t != NULL; t = t->next)
        if (on_air(x, t)) {
            vshare *s = &x->sh[n++];
            s->l = router_tx_listeners(x->r, t->num, &s->n);
            s->fair = t->fair = fair_of(x, t, ntx);
            s->cut = &t->cut;
            t->plan = x->plan;
        }
    share_out(x, n, room);
}

/* t is new since the plan: it gets what the plan would have given it. */
static void plan_one(struct v2s_voice *x, vtx *t)
{
    size_t of[256], above = 0, at, part;
    vshare s;
    unsigned q;
    memset(&s, 0, sizeof s);
    s.l = router_tx_listeners(x->r, t->num, &s.n);
    s.fair = t->fair = x->plan_fair;
    s.cut = &t->cut;
    fair_part(&s, of);
    for (q = 255; q > x->plan_q; q--)
        above += of[q];
    at = of[x->plan_q];
    part = s.q == x->plan_q ? at - s.keep : s.q > x->plan_q ? at : 0;
    cut_at(x, &s, above, at, part * x->plan_part / x->plan_of);
    t->plan = x->plan;
    x->plan_soon = 1;
}

/* The flush by the plan. Returns the audio datagrams it is about. */
static size_t cut_items(struct v2s_voice *x)
{
    size_t i, n = 0, want = 0, goes = 0;
    double room;
    if (x->now_us >= x->plan_us + PLAN_US || (x->plan_soon && x->now_us >= x->plan_us + PLAN_SOON_US))
        plan(x);
    for (i = 0; i < x->nitem; i++) {
        vitem *it = &x->item[i];
        if (it->one_frames == 0)
            continue; /* ENDs are few, and always go */
        want += it->n;
        if (x->plan_over) {
            if (it->t->plan != x->plan)
                plan_one(x, it->t);
            it->cut = it->t->cut;
            goes += it->cut.goes < it->n ? it->cut.goes : it->n;
        } else {
            goes += it->n;
        }
        n++;
    }
    room = x->tokens > 0 ? x->tokens : 0;
    if ((double)goes <= room || share_room(x, n) == NULL)
        return want;
    /* More at once than planned: many frames of the same time together, after
     * something held them up. The same rule for this flush alone. */
    n = 0;
    for (i = 0; i < x->nitem; i++) {
        vitem *it = &x->item[i];
        vshare *s = &x->sh[n];
        if (it->one_frames == 0)
            continue;
        s->l = it->l;
        s->n = it->n;
        s->fair = x->plan_over ? it->t->fair : x->plan_fair;
        s->cut = &it->cut;
        n++;
    }
    {
        uint8_t q = x->plan_q;
        size_t part = x->plan_part, of = x->plan_of;
        share_out(x, n, (size_t)room);
        x->plan_q = q; /* the plan stays */
        x->plan_part = part;
        x->plan_of = of;
    }
    return want;
}

static void set_budget(struct v2s_voice *x)
{
    double n = (double)BUDGET_US * 1000.0 / x->send_ns, most = (double)BUDGET_PER_THREAD * (double)x->threads_max;
    n = (n > most ? most : n) * x->share;
    if (!x->v->cfg.external && x->v->cfg.voice_budget == 0)
        x->budget = (uint32_t)(n < (double)BUDGET_MIN ? (double)BUDGET_MIN : n);
}

static double cost_of(double was, uint64_t us, size_t n)
{
    double ns = (double)us * 1000.0 / (double)n;
    ns = ns > 4.0 * was ? 4.0 * was : ns; /* the threads did not run for a while */
    was += (ns - was) / 4.0;
    return was < 10.0 ? 10.0 : was;
}

/* What a datagram costs, after a flush of n that took the loop so long and
 * all threads together so much: by all of 20 ms, as in a small flush each
 * costs more than in a large one. */
static void budget_cost(struct v2s_voice *x, size_t n, uint64_t loop_us, uint64_t work_us)
{
    x->cost_n += n;
    x->cost_loop += loop_us;
    x->cost_work += work_us;
    if (x->now_us < x->cost_us + FRAME_US || x->cost_n < SEND_MIN)
        return;
    x->send_ns = cost_of(x->send_ns, x->cost_loop, x->cost_n);
    x->work_ns = cost_of(x->work_ns, x->cost_work, x->cost_n);
    x->cost_us = x->now_us;
    x->cost_loop = x->cost_work = 0;
    x->cost_n = 0;
    set_budget(x);
}

/* How long frames may wait for others to go with, when sending takes this
 * share of the loop's time. Larger rounds make that share smaller, so it
 * comes to rest where the wait is worth it. */
unsigned v2s_voice_gather(double load)
{
    double f = (load - GATHER_LOW) / (GATHER_HIGH - GATHER_LOW);
    return f <= 0 ? 0u : f >= 1.0 ? GATHER_US : (unsigned)(f * (double)GATHER_US);
}

/* The load by the last 20 ms or more, smoothed over some 200 ms. */
static void load_look(struct v2s_voice *x)
{
    uint64_t t = x->now_us - x->load_us;
    double now, k;
    if (t < FRAME_US)
        return;
    now = (double)x->busy_us / (double)t;
    k = (double)t / (double)(10u * FRAME_US);
    x->load += ((now > 1.0 ? 1.0 : now) - x->load) * (k > 1.0 ? 1.0 : k);
    x->load_us = x->now_us;
    x->busy_us = 0;
}

static unsigned gather_us(const struct v2s_voice *x)
{
    if (x->v->cfg.voice_gather_us != 0)
        return x->v->cfg.voice_gather_us;
    /* Without a pool a large round costs what small ones do. Whoever calls
     * v2srv_poll for a network of their own says when by that. */
    if (x->v->drv == NULL || x->threads < 2)
        return 0;
    /* More to send than may go: small rounds would make that less still. */
    return x->plan_over ? GATHER_US : v2s_voice_gather(x->load);
}

/* What is there goes out then. */
static uint64_t due_us(const struct v2s_voice *x)
{
    if ((double)x->pending * x->work_ns >= (double)(GATHER_PART_US * 1000u) * (double)x->threads)
        return x->first_us;
    return x->first_us + gather_us(x);
}

/* The share of the time that voice may take, after 20 ms in which a frame
 * waited for `wait` at worst. Over WAIT_US it shrinks, the more the longer
 * that was; below it grows, the faster the more there is to spare. So it
 * comes to rest just below the limit, and one long wait now and then, which
 * voice may have nothing to do with, costs little. */
double v2s_voice_share(double share, uint64_t wait)
{
    double f = (double)WAIT_US / (double)(wait ? wait : 1u), spare = 1.0 - (double)wait / (double)WAIT_US;
    if (wait > WAIT_US)
        share *= f < 0.8 ? 0.8 : f;
    else
        share += 0.05 * spare * spare + 0.0005;
    return share < SHARE_MIN ? SHARE_MIN : share > 1.0 ? 1.0 : share;
}

/* After a round in which a frame can have waited so long. */
static void budget_wait(struct v2s_voice *x, uint64_t wait)
{
    if (wait > x->share_wait)
        x->share_wait = wait;
    if (x->now_us < x->share_us + FRAME_US)
        return;
    x->share = v2s_voice_share(x->share, x->share_wait);
    x->share_us = x->now_us;
    x->share_wait = 0;
    set_budget(x);
}

/* The longest that something which was read from the sockets just now can
 * have waited there: since they were last seen empty. While the loop waits for
 * them it is woken at once. */
static uint64_t held(const struct v2s_voice *x)
{
    uint64_t to = x->behind || x->idle_us <= x->read_us ? x->now_us : x->idle_us;
    return to > x->read_us ? to - x->read_us : 0;
}

/* Frames that have newer ones of the same transmission behind them in this
 * flush, and that long, are of the past. */
static void drop_old(struct v2s_voice *x)
{
    size_t i, k = 0;
    if (x->nitem <= OLD_FRAMES || x->now_us - x->from_us <= OLD_US)
        return;
    for (i = 0; i < x->nitem; i++) {
        const vitem *it = &x->item[i];
        uint16_t behind = (uint16_t)(it->t->run.top - it->seq);
        if (it->one_frames != 0 && behind >= OLD_FRAMES && behind < 0x8000u)
            x->drop[V2SRV_VDROP_OLD]++;
        else
            x->item[k++] = *it;
    }
    x->nitem = k;
}

static void flush(struct v2s_voice *x)
{
    v2srv *v = x->v;
    uint64_t now = x->now_us;
    vfan f;
    size_t i, total = 0, audio, asked = 0;
    uint64_t work = 0;
    unsigned p;
    int told = 0, alone = 0;
    long long t0;
    load_look(x);
    drop_old(x);
    if (x->nitem == 0) {
        x->arena_len = 0;
        return;
    }
    t0 = loop_now_us();
    memset(&f, 0, sizeof f);
    f.x = x;
    f.now = now;
    f.parts = 1;
    for (i = 0; i < x->nitem && v->cfg.hooks.voice != NULL; i++) {
        const vitem *it = &x->item[i];
        if (it->t->out) {
            v2srv_voice_tx o;
            memset(&o, 0, sizeof o);
            o.tx = it->t->num;
            o.session = it->t->session;
            told = 1;
            if (it->none != 0 && it->ntwo != 0) {
                o.two = x->arena + it->two;
                o.ntwo = it->ntwo;
            }
            if (it->none != 0)
                v->cfg.hooks.voice(v->cfg.hooks.ud, V2SRV_VOICE_FRAME, &o, it->one_frames, x->arena + it->one, it->none);
            else
                v->cfg.hooks.voice(v->cfg.hooks.ud, V2SRV_VOICE_FRAME, &o, 2, x->arena + it->two, it->ntwo);
        }
    }
    if (told)
        v->cfg.hooks.voice(v->cfg.hooks.ud, V2SRV_VOICE_FLUSH, NULL, 0, NULL, 0);
    /* From here to the end of the fan-out nothing may change the router: the
     * lists are its own. */
    for (i = 0; i < x->nitem; i++) {
        vitem *it = &x->item[i];
        it->l = router_tx_listeners(x->r, it->t->num, &it->n);
        total += it->n;
    }
    x->tokens += (double)(now - x->tokens_us) * (double)x->budget / (double)FRAME_US;
    x->tokens_us = now;
    if (x->tokens > BUDGET_BURST * (double)x->budget)
        x->tokens = BUDGET_BURST * (double)x->budget;
    audio = cut_items(x);
    if (total > 0) {
        size_t goes = total - audio;
        for (i = 0; i < x->nitem; i++) {
            const vitem *it = &x->item[i];
            if (it->one_frames != 0)
                goes += it->cut.at != 0 && it->cut.goes < it->n ? it->cut.goes : it->n;
        }
        if ((double)goes * x->work_ns >= PAR_US * 1000.0) {
            double want = (double)goes * x->work_ns / (PART_US * 1000.0);
            f.parts = want > (double)x->threads ? x->threads : (unsigned)want;
            alone = want > (double)x->threads && x->threads < x->threads_max;
        }
        for (p = 0; p < f.parts; p++)
            if (port_ready(x, p, total) != 0) {
                f.parts = p;
                break;
            }
        if (f.parts > 1)
            fj_run(v->pool, fan_task, &f, f.parts, 1);
        else if (f.parts == 1)
            fan_task(&f, 0, 1, 0);
        for (p = 0; p < f.parts; p++) {
            port_done(x, &x->port[p]);
            asked += x->port[p].asked;
            work += x->port[p].us;
        }
        x->drop[V2SRV_VDROP_OVERLOAD] += f.parts ? x->port[0].left : 0;
    }
    x->nitem = 0;
    x->arena_len = 0;
    {
        long long us = loop_now_us() - t0;
        double cost;
        if (alone && us > 0)
            fj_alone(v->pool, (unsigned long long)us);
        x->rounds++;
        x->round_us += (unsigned long long)(us > 0 ? us : 0);
        x->busy_us += (uint64_t)(us > 0 ? us : 0);
        if ((double)us / 1000.0 > x->round_ms_max)
            x->round_ms_max = (double)us / 1000.0;
        /* The budget is one of time: what took longer than was thought
         * counts for more, and what took less for less. */
        cost = (double)asked;
        if (!v->cfg.external && v->cfg.voice_budget == 0 && us > 0)
            cost = (double)us * 1000.0 / x->send_ns;
        x->tokens -= cost;
        if (x->tokens < -(double)x->budget)
            x->tokens = -(double)x->budget;
        if (v->drv != NULL)
            budget_cost(x, asked, (uint64_t)(us > 0 ? us : 0), work);
    }
    if (v->drv != NULL) {
        /* At worst a frame came right after the last look at the sockets that
         * found them empty, and was the last one out now. While the loop waits
         * for them, it is woken at once. */
        uint64_t end = v2s_clock_us(v), wait = end > x->from_us ? end - x->from_us : 0;
        if ((double)wait / 1000.0 > x->wait_ms_max)
            x->wait_ms_max = (double)wait / 1000.0;
        if (wait > x->wait_us_tick)
            x->wait_us_tick = wait;
        budget_wait(x, wait);
    }
}

/* Sends what is there if it is time. Between the phases of a snapshot tick,
 * and before one, nothing waits: the next look can be far off. */
static void flush_due(struct v2s_voice *x)
{
    if (x->nitem == 0 || x->serving || x->now_us >= due_us(x) || x->now_us >= x->v->next_tick_us)
        flush(x);
}

/* ---- transmissions ------------------------------------------------------------------------ */

static size_t places_of(struct v2s_voice *x, const struct v2s_vsess *vs, const vradio *a, radio_pos *out);

/* Where a recording is sent from. */
static size_t loop_at(struct v2s_voice *x, const struct v2s_vsess *vs, const vloop *lp, radio_pos *out)
{
    if (lp->nsites)
        return sites_of(x, vs, lp->site, lp->nsites, out);
    memcpy(out, vs->place, vs->nplace * sizeof *out);
    return vs->nplace;
}

/* Tells other edges of a transmission that begins here, and once a second
 * where its antennas are. */
static void tell_edges(struct v2s_voice *x, vtx *t, int event)
{
    v2srv *v = x->v;
    v2srv_voice_tx o;
    v2srv_voice_radio radio[ROUTER_RADIOS];
    const vloop *lp = NULL;
    const struct v2s_vsess *vs;
    size_t used = 0;
    unsigned i, k;
    if (v->cfg.hooks.voice == NULL || t->s == NULL || (vs = t->s->voice) == NULL)
        return;
    memset(&o, 0, sizeof o);
    memset(radio, 0, sizeof radio);
    o.tx = t->num;
    o.session = t->session;
    for (i = 0; i < V2_MAX_LOOPS; i++)
        if (vs->loop[i] != NULL && vs->loop[i]->tx == t)
            lp = vs->loop[i];
    o.recording = lp != NULL;
    o.kind = t->s->role;
    o.label = t->s->label;
    if (event == V2SRV_VOICE_BEGIN)
        t->out = 1;
    if (event == V2SRV_VOICE_BEGIN || event == V2SRV_VOICE_PLACE) {
        t->told_us = x->now_us;
        for (i = 0; i < ROUTER_RADIOS && o.nradios < ROUTER_RADIOS; i++) {
            v2srv_voice_radio *a = &radio[o.nradios];
            radio_pos at[ROUTER_SITES];
            size_t n;
            if (!(t->mask >> i & 1u))
                continue;
            a->ground = t->s->role != V2_ROLE_PILOT;
            if (lp != NULL) {
                a->freq_khz = lp->freq_khz;
                n = loop_at(x, vs, lp, at);
            } else {
                a->freq_khz = vs->radio[i].freq_khz;
                n = places_of(x, vs, &vs->radio[i], at);
            }
            a->place = &x->spot[used];
            a->nplaces = (uint8_t)n;
            for (k = 0; k < n; k++, used++) {
                x->spot[used].lat = at[k].lat;
                x->spot[used].lon = at[k].lon;
                x->spot[used].alt_cm = at[k].alt_cm;
            }
            o.nradios++;
        }
        o.radio = radio;
    }
    v->cfg.hooks.voice(v->cfg.hooks.ud, event, &o, 0, NULL, 0);
}

static vtx *tx_begin(struct v2s_voice *x, uint32_t sta, uint32_t asked, uint32_t mask, uint64_t session, v2s_sess *s,
                     uint32_t freq_khz, vtx **owner)
{
    vtx *t = calloc(1, sizeof *t);
    if (t == NULL)
        return NULL;
    t->session = session;
    t->s = s;
    t->asked = asked;
    t->mask = mask;
    t->freq_khz = freq_khz;
    t->began_us = t->last_us = x->now_us;
    t->owner = owner;
    v2_voice_run_init(&t->run);
    x->beginning = t;
    t->num = router_tx_begin(x->r, sta, mask, ms_of(x->now_us));
    x->beginning = NULL;
    if (t->num == 0) {
        free(t);
        return NULL;
    }
    x->by_num[t->num] = t;
    t->next = x->txs;
    if (x->txs)
        x->txs->prev = t;
    x->txs = t;
    x->ntx++;
    x->transmissions++;
    *owner = t;
    if (s != NULL)
        tell_edges(x, t, V2SRV_VOICE_BEGIN);
    return t;
}

/* Nothing more of it comes: END, the first of three. The listeners keep it
 * until the last one is sent. */
static void tx_over(struct v2s_voice *x, vtx *t, uint16_t seq)
{
    if (t->ending)
        return;
    t->ending = 1;
    t->end_seq = seq;
    t->ends = V2_VOICE_END_COPIES - 1u;
    t->end_us = x->now_us + FRAME_US;
    put_end(x, t);
    if (t->s != NULL && t->s->voice != NULL && *t->owner == t && t->owner == &t->s->voice->tx) {
        t->s->voice->over_seq = seq;
        t->s->voice->over_us = x->now_us;
    }
}

static uint16_t next_seq(const vtx *t) { return (uint16_t)(t->run.top + 1u); }

static void coupler_talks(struct v2s_voice *x, uint64_t session);

/* Over and gone at once: what is left of the ENDs goes out together, because
 * the station's radios change, or the station goes. */
static void tx_finish(struct v2s_voice *x, vtx *t)
{
    tx_over(x, t, next_seq(t));
    for (; t->ends > 0; t->ends--)
        put_end(x, t);
    flush(x);
    if (t->out)
        tell_edges(x, t, V2SRV_VOICE_END);
    router_tx_end(x->r, t->num); /* on_change: VOICE_TALK to those who heard it */
    x->by_num[t->num] = NULL;
    *t->owner = NULL;
    if (t->s == NULL)
        coupler_talks(x, t->session);
    if (t->prev)
        t->prev->next = t->next;
    else
        x->txs = t->next;
    if (t->next)
        t->next->prev = t->prev;
    x->ntx--;
    free(t);
}

/* How much later than others of t the frame seq came, by its number. */
static uint64_t late_by(struct v2s_voice *x, vtx *t, uint16_t seq)
{
    int64_t newer = (int16_t)(uint16_t)(seq - t->clock_seq);
    int64_t late = (int64_t)(x->now_us - t->clock_us) - newer * (int64_t)FRAME_US;
    if (!t->clocked || late <= 0) {
        t->clocked = 1;
        t->clock_seq = seq;
        t->clock_us = x->now_us;
        return 0;
    }
    t->clock_us += (uint64_t)late / 256u; /* clocks differ, and a talker may leave out some time */
    return (uint64_t)late;
}

/* Audio of t: what is new in it goes to the listeners. 0: nothing is. */
static int tx_audio(struct v2s_voice *x, vtx *t, const v2_voice_audio *a, slice tail)
{
    v2_voice_tails out;
    uint16_t seq = (uint16_t)(a->seq + a->n - 1u);
    uint64_t late = late_by(x, t, seq);
    t->last_us = x->now_us;
    /* Late on its way to us is the listeners' to judge. Late because it lay
     * here is what both say. */
    if (late > OLD_US && held(x) > OLD_US) {
        x->drop[V2SRV_VDROP_OLD]++;
        return 1;
    }
    if (!v2_voice_forward(&t->run, a, tail, &out))
        return 0;
    item_put(x, t, seq, out.one, out.one_frames, out.two);
    return 1;
}

/* ---- radios ------------------------------------------------------------------------------------ */

static int may_transmit(const v2s_sess *s, uint32_t freq_khz)
{
    uint32_t ch = router_channel(freq_khz);
    unsigned i;
    if (s->role != V2_ROLE_ATC || s->rating >= FSD_RATING_SUPERVISOR || ch == router_channel(GUARD_KHZ))
        return 1;
    for (i = 0; i < s->nfreq && i < V2_MAX_FREQS; i++)
        if (router_channel(s->freq_khz[i]) == ch)
            return 1;
    return 0;
}

static int same_radio(const vradio *a, const vradio *b)
{
    return router_channel(a->freq_khz) == router_channel(b->freq_khz) && a->flags == b->flags && a->group == b->group &&
           a->sites == b->sites;
}

/* Where a radio of the session is, as the router has it: at most ROUTER_SITES
 * places. */
static size_t places_of(struct v2s_voice *x, const struct v2s_vsess *vs, const vradio *a, radio_pos *out)
{
    size_t n = 0;
    unsigned k;
    if (a->sites == 0)
        return pos_of(x, vs->s, out) == 0 ? 1u : 0u;
    for (k = 0; k < ROUTER_SITES; k++) {
        if (!(a->sites >> k & 1u))
            continue;
        if (k >= vs->nsite)
            out[n++] = vs->place[(k - vs->nsite) % PLACES];
        else
            n += sites_of(x, vs, &vs->site[k].id, 1, &out[n]);
    }
    return n;
}

static void receivers_of(struct v2s_voice *x, const struct v2s_vsess *vs, v2srv_voice_rx_fn fn, void *ctx)
{
    unsigned i;
    for (i = 0; i < ROUTER_RADIOS; i++) {
        const vradio *a = &vs->radio[i];
        radio_pos p[ROUTER_SITES];
        size_t n, k;
        if (!(a->flags & ROUTER_RX) || a->freq_khz == 0)
            continue;
        n = places_of(x, vs, a, p);
        for (k = 0; k < n; k++) {
            v2srv_voice_place q;
            q.lat = p[k].lat;
            q.lon = p[k].lon;
            q.alt_cm = p[k].alt_cm;
            fn(ctx, router_channel(a->freq_khz), &q);
        }
    }
}

/* What the session couples: radios of one group on different channels, one of
 * which receives and another transmits. */
static void tell_coupling(struct v2s_voice *x, struct v2s_vsess *vs)
{
    const v2srv_hooks *h = &x->v->cfg.hooks;
    v2srv_voice_radio r[ROUTER_RADIOS];
    size_t n = 0, used = 0, k, m;
    unsigned i, j;
    if (h->voice_couple == NULL || (!vs->grouped && !vs->coupled))
        return;
    memset(r, 0, sizeof r);
    for (i = 0; i < ROUTER_RADIOS; i++) {
        const vradio *a = &vs->radio[i];
        radio_pos p[ROUTER_SITES];
        if (a->group == 0 || a->freq_khz == 0 || a->flags == 0)
            continue;
        for (j = 0; j < ROUTER_RADIOS; j++) {
            const vradio *b = &vs->radio[j];
            if (b->group == a->group && b->freq_khz != 0 && (a->flags | b->flags) == (ROUTER_RX | ROUTER_TX) &&
                router_channel(b->freq_khz) != router_channel(a->freq_khz))
                break;
        }
        if (j == ROUTER_RADIOS)
            continue;
        m = places_of(x, vs, a, p);
        r[n].freq_khz = a->freq_khz;
        r[n].flags = (uint8_t)((a->flags & ROUTER_RX ? V2SRV_VOICE_RX : 0u) | (a->flags & ROUTER_TX ? V2SRV_VOICE_TX : 0u));
        r[n].group = a->group;
        r[n].ground = m == 0 || p[0].ground;
        r[n].nplaces = (uint8_t)m;
        r[n].place = &x->spot[used];
        for (k = 0; k < m; k++, used++) {
            x->spot[used].lat = p[k].lat;
            x->spot[used].lon = p[k].lon;
            x->spot[used].alt_cm = p[k].alt_cm;
        }
        n++;
    }
    if (n > 0 || vs->coupled)
        h->voice_couple(h->ud, vs->s->id, r, n);
    vs->coupled = n > 0;
}

/* Tells other edges what this session receives, and what it couples. */
static void tell_radios(struct v2s_voice *x, struct v2s_vsess *vs)
{
    const v2srv_hooks *h = &x->v->cfg.hooks;
    if (vs->sta == 0)
        return;
    if (h->voice_receiver != NULL)
        receivers_of(x, vs, h->voice_receiver, h->ud);
    tell_coupling(x, vs);
}

/* The session's radios as the router should have them, from its RADIO_SET,
 * its sites, its places and its rights. Ends its transmission if that
 * changes a radio that transmits. */
static void apply(struct v2s_voice *x, struct v2s_vsess *vs)
{
    v2s_sess *s = vs->s;
    router_radio rr[ROUTER_RADIOS];
    vradio now[ROUTER_RADIOS];
    radio_pos at[ROUTER_SITES];
    const v2_radio_set *set = &x->msg.u.radio_set;
    size_t nat = 0, base, i, k, n;
    int quiet = muted(vs, x->now_us); /* no radio of it transmits, and so none repeats what another hears */
    if (vs->rset == NULL ||
        v2_msg_decode(slice_make((const char *)vs->rset, vs->rset_len), &x->msg) != V2_MSG_OK)
        return;
    vs->gen = set->gen;
    if (vs->sta == 0) {
        vs->sta = router_station(x->r, s);
        if (vs->sta == ROUTER_NONE) {
            vs->sta = 0;
            log_error(TE(server_v2_log_voice_no_memory), s->label);
            return;
        }
    }
    for (i = 0; i < vs->nsite; i++)
        nat += sites_of(x, vs, &vs->site[i].id, 1, &at[nat]);
    base = nat;
    for (i = 0; vs->nplace > 1 && i < vs->nplace && nat < ROUTER_SITES; i++)
        at[nat++] = vs->place[i];
    memset(rr, 0, sizeof rr);
    memset(now, 0, sizeof now);
    n = set->count < ROUTER_RADIOS ? set->count : ROUTER_RADIOS;
    for (i = 0; i < n; i++) {
        const v2_radio *a = &set->r[i];
        router_radio *b = &rr[i];
        vradio *w = &now[a->index & 31u];
        b->index = a->index;
        b->freq_khz = a->freq_khz;
        b->group = quiet ? 0 : a->group;
        b->flags = (uint8_t)((a->flags & V2_RADIO_RX ? ROUTER_RX : 0u) |
                             ((a->flags & V2_RADIO_TX) && !quiet && may_transmit(s, a->freq_khz) ? ROUTER_TX : 0u));
        if (a->sites.n == 0) {
            for (k = base; k < nat; k++)
                b->site[b->nsites++] = (uint8_t)k;
        } else {
            for (k = 0; k < a->sites.n && b->nsites < ROUTER_SITES; k++) {
                size_t j;
                for (j = 0; j < vs->nsite && vs->site[j].id != (uint8_t)a->sites.p[k]; j++) {
                }
                if (j < vs->nsite)
                    b->site[b->nsites++] = (uint8_t)j;
            }
            if (b->nsites == 0)
                b->flags = 0; /* none of its sites is known */
        }
        w->freq_khz = b->freq_khz;
        w->flags = b->flags;
        w->group = b->group;
        for (k = 0; k < b->nsites; k++)
            w->sites |= (uint64_t)1 << b->site[k];
    }
    if (vs->tx != NULL)
        for (i = 0; i < ROUTER_RADIOS; i++)
            if ((vs->tx->mask >> i & 1u) && !same_radio(&vs->radio[i], &now[i])) {
                tx_finish(x, vs->tx);
                break;
            }
    memcpy(vs->radio, now, sizeof now);
    vs->grouped = 0;
    for (i = 0; i < ROUTER_RADIOS; i++)
        vs->grouped = vs->grouped || now[i].group != 0;
    if (router_set_sites(x->r, vs->sta, at, nat) != 0 || router_set_radios(x->r, vs->sta, rr, n) != 0)
        log_error(TE(server_v2_log_voice_no_memory), s->label);
    tell_radios(x, vs);
}

/* The antennas of a recording. */
static void loop_places(struct v2s_voice *x, const struct v2s_vsess *vs, vloop *lp)
{
    router_radio a;
    radio_pos at[ROUTER_SITES];
    size_t n, i;
    if (lp->rec == NULL)
        return;
    n = loop_at(x, vs, lp, at);
    memset(&a, 0, sizeof a);
    a.freq_khz = lp->freq_khz;
    a.flags = ROUTER_TX;
    a.nsites = (uint8_t)n; /* none: the source has no position either, so nobody hears it */
    for (i = 0; i < n; i++)
        a.site[i] = (uint8_t)i;
    if (lp->tx != NULL && lp->nplaces != n) { /* a changed radio leaves its transmission: begin another */
        tx_finish(x, lp->tx);
        lp->next_us = x->now_us;
    }
    lp->nplaces = (uint8_t)n;
    if (router_set_sites(x->r, lp->src.sta, at, n) != 0 || router_set_radios(x->r, lp->src.sta, &a, 1) != 0)
        log_error(TE(server_v2_log_voice_no_memory_recording), vs->s->label);
}

static void places_changed(struct v2s_voice *x, struct v2s_vsess *vs)
{
    unsigned i;
    apply(x, vs);
    for (i = 0; i < V2_MAX_LOOPS; i++)
        if (vs->loop[i] != NULL)
            loop_places(x, vs, vs->loop[i]);
}

static void tune_later(struct v2s_voice *x, struct v2s_vsess *vs)
{
    if (vs->waits)
        return;
    vs->waits = 1;
    vs->later = x->later;
    x->later = vs;
}

/* The session's radios or places are other ones: now, or when it has an
 * allowance again and the terrain around it has been read. Until then frames
 * for the new radios are stale (gen). */
static void retune(struct v2s_voice *x, struct v2s_vsess *vs)
{
    if (vs->waits)
        return;
    if (ask_around(x, vs) && allowed(x, &vs->tune_us, TUNE_US, TUNE_BURST))
        places_changed(x, vs);
    else
        tune_later(x, vs);
}

static void retune_later(struct v2s_voice *x)
{
    struct v2s_vsess **at = &x->later, *vs;
    while ((vs = *at) != NULL) {
        if (!ask_around(x, vs) || !allowed(x, &vs->tune_us, TUNE_US, TUNE_BURST)) {
            at = &vs->later;
            continue;
        }
        *at = vs->later;
        vs->later = NULL;
        vs->waits = 0;
        (void)find_places(x, vs); /* the ground may be known now */
        places_changed(x, vs);
        tell_state(x, vs, 0);
    }
}

/* ---- recordings ---------------------------------------------------------------------------------- */

static void loop_in_drop(struct v2s_voice *x, vloop *lp)
{
    if (lp->in == NULL)
        return;
    x->loop_bytes -= lp->total;
    free(lp->in);
    lp->in = NULL;
    lp->total = lp->got = 0;
}

static void loop_rec_drop(struct v2s_voice *x, vloop *lp)
{
    if (lp->tx != NULL)
        tx_finish(x, lp->tx);
    if (lp->rec == NULL)
        return;
    x->loop_bytes -= lp->len;
    x->nloops--;
    if (lp->prev)
        lp->prev->next = lp->next;
    else
        x->loops = lp->next;
    if (lp->next)
        lp->next->prev = lp->prev;
    lp->prev = lp->next = NULL;
    free(lp->rec);
    lp->rec = NULL;
    lp->len = lp->pos = 0;
}

static void loop_free_one(struct v2s_voice *x, struct v2s_vsess *vs, unsigned i)
{
    vloop *lp = vs->loop[i];
    if (lp == NULL)
        return;
    loop_in_drop(x, lp);
    loop_rec_drop(x, lp);
    if (lp->src.sta != 0)
        router_drop(x->r, lp->src.sta);
    free(lp);
    vs->loop[i] = NULL;
}

/* A recording may be anything but the frames themselves must be what a radio
 * sends. */
static int rec_ok(const uint8_t *p, size_t n)
{
    slice rec = slice_make((const char *)p, n), f;
    size_t pos = 0;
    int r;
    while ((r = v2_voice_rec_next(rec, &pos, &f)) == 1)
        if (v2_opus_check(f, FRAME_US, V2_VOICE_FRAME_MAX) != 0)
            return 0;
    return r == 0;
}

static uint8_t loop_put(struct v2s_voice *x, struct v2s_vsess *vs, const v2_loop_put *m, const char **why)
{
    v2s_sess *s = vs->s;
    vloop *lp;
    if (s->role != V2_ROLE_ATC) {
        *why = TL(s->lang, server_v2_voice_recordings_controllers);
        return V2_EC_NOT_AUTHORIZED;
    }
    if (router_channel(m->freq_khz) == router_channel(GUARD_KHZ)) {
        *why = TL(s->lang, server_v2_voice_recordings_guard);
        return V2_EC_NOT_AUTHORIZED;
    }
    lp = vs->loop[m->loop];
    if (lp == NULL) {
        lp = calloc(1, sizeof *lp);
        if (lp == NULL) {
            *why = TL(s->lang, server_v2_voice_no_room);
            return V2_EC_SERVER_FULL;
        }
        lp->vs = vs;
        lp->src.magic = SOURCE_MAGIC;
        lp->src.sta = router_station(x->r, &lp->src);
        if (lp->src.sta == ROUTER_NONE) {
            free(lp);
            *why = TL(s->lang, server_v2_voice_no_room);
            return V2_EC_SERVER_FULL;
        }
        vs->loop[m->loop] = lp;
    }
    if (m->offset == 0) {
        loop_in_drop(x, lp);
        if (x->loop_bytes + m->total > x->v->cfg.voice_loop_bytes) {
            *why = TL(s->lang, server_v2_voice_recordings_full);
            return V2_EC_SERVER_FULL;
        }
        lp->in = malloc(m->total);
        if (lp->in == NULL) {
            *why = TL(s->lang, server_v2_voice_no_room);
            return V2_EC_SERVER_FULL;
        }
        lp->total = m->total;
        x->loop_bytes += lp->total;
        lp->in_freq = m->freq_khz;
        lp->in_nsites = (uint8_t)m->sites.n;
        if (m->sites.n)
            memcpy(lp->in_site, m->sites.p, m->sites.n);
    } else if (lp->in == NULL || m->offset != lp->got || m->total != lp->total || m->freq_khz != lp->in_freq ||
               m->sites.n != lp->in_nsites || (m->sites.n && memcmp(m->sites.p, lp->in_site, m->sites.n) != 0)) {
        loop_in_drop(x, lp);
        *why = TL(s->lang, server_v2_voice_recording_order);
        return V2_EC_SYNTAX;
    }
    memcpy(lp->in + lp->got, m->data.p, m->data.n);
    lp->got += m->data.n;
    if (lp->got < lp->total)
        return V2_EC_OK;
    if (!rec_ok(lp->in, lp->total)) {
        loop_in_drop(x, lp);
        *why = TL(s->lang, server_v2_voice_recording_kind);
        return V2_EC_SYNTAX;
    }
    loop_rec_drop(x, lp);
    lp->rec = lp->in; /* its bytes stay counted */
    lp->len = lp->total;
    lp->in = NULL;
    lp->total = lp->got = 0;
    lp->freq_khz = lp->in_freq;
    lp->nsites = lp->in_nsites;
    memcpy(lp->site, lp->in_site, sizeof lp->site);
    lp->next_us = x->now_us;
    x->nloops++;
    lp->next = x->loops;
    if (x->loops)
        x->loops->prev = lp;
    x->loops = lp;
    loop_places(x, vs, lp);
    log_info(TE(server_v2_log_voice_recording), s->label, (unsigned long long)s->id,
             (unsigned long)lp->len, (unsigned long)(lp->freq_khz / 1000u), (unsigned long)(lp->freq_khz % 1000u));
    return V2_EC_OK;
}

static void loop_play(struct v2s_voice *x, vloop *lp)
{
    const struct v2s_vsess *vs = lp->vs;
    while (lp->rec != NULL && lp->next_us <= x->now_us) {
        slice f;
        v2_voice_audio a;
        uint8_t tail[2u + V2_VOICE_FRAME_MAX];
        if (lp->tx == NULL) {
            lp->pos = 0;
            if (muted(vs, x->now_us) || !v2s_online(vs->s) ||
                tx_begin(x, lp->src.sta, 1u, 1u, vs->s->id, vs->s, lp->freq_khz, &lp->tx) == NULL) {
                lp->next_us = x->now_us + LOOP_RETRY_US;
                return;
            }
        }
        if (muted(vs, x->now_us) || v2_voice_rec_next(slice_make((const char *)lp->rec, lp->len), &lp->pos, &f) != 1) {
            tx_over(x, lp->tx, lp->seq);
            lp->next_us = x->now_us + LOOP_PAUSE_US;
            return;
        }
        a.seq = lp->seq++;
        a.n = 1;
        a.frame[0] = f;
        a.frame[1] = slice_make(NULL, 0);
        (void)tx_audio(x, lp->tx, &a, slice_make((const char *)tail, v2_voice_put_tail(tail, sizeof tail, &a)));
        lp->next_us += FRAME_US;
        if (x->now_us > lp->next_us + LOOP_BEHIND_US)
            lp->next_us = x->now_us;
    }
}

/* ---- frames in --------------------------------------------------------------------------------------- */

static void on_end(struct v2s_voice *x, struct v2s_vsess *vs, uint16_t seq)
{
    if (vs->cut_us != 0) {
        cut_set(x, vs, 0); /* released */
        tell_state(x, vs, 0);
        return;
    }
    /* A copy of the last transmission's END is not newer than this one's
     * first frame. */
    if (vs->tx != NULL && !vs->tx->ending && v2_voice_newer(seq, vs->tx->run.top))
        tx_over(x, vs->tx, seq);
}

void v2s_voice_frame(void *ud, const tp_voice_rx *rx)
{
    v2srv *v = ud;
    struct v2s_voice *x = v->voice;
    v2s_sess *s = rx->user;
    struct v2s_vsess *vs;
    v2_voice_up up;
    uint16_t newest;
    unsigned i;
    vtx *t;
    if (x == NULL || s == NULL)
        return;
    if (s->magic != V2S_SESS_MAGIC) {
        if (s->magic == V2SRV_FOREIGN_MAGIC && v->cfg.hooks.voice_rx != NULL)
            v->cfg.hooks.voice_rx(v->cfg.hooks.ud, rx);
        return;
    }
    x->frames_in++;
    vs = s->voice;
    if (vs == NULL || !v2s_online(s)) {
        x->drop[V2SRV_VDROP_STALE]++;
        return;
    }
    at_time(x, v2s_clock_us(v));
    if (!allowed(x, &vs->rate_us, RATE_US, RATE_BURST)) {
        x->drop[V2SRV_VDROP_RATE]++;
        return;
    }
    if (rx->type != V2_DGRAM_VOICE || v2_voice_up_decode(rx->data, rx->len, &up) != 0) {
        x->drop[V2SRV_VDROP_MALFORMED]++;
        return;
    }
    for (i = 0; i < up.audio.n; i++)
        if (v2_opus_check(up.audio.frame[i], FRAME_US, V2_VOICE_FRAME_MAX) != 0) {
            x->drop[V2SRV_VDROP_MALFORMED]++;
            return;
        }
    if (up.audio.n == 0) {
        on_end(x, vs, up.audio.seq);
        return;
    }
    if (muted(vs, x->now_us)) {
        x->drop[V2SRV_VDROP_MUTED]++;
        return;
    }
    if (vs->cut_us != 0) {
        cut_set(x, vs, x->now_us);
        x->drop[V2SRV_VDROP_CUT]++;
        return;
    }
    if (vs->rset == NULL || up.gen != vs->gen) {
        x->drop[V2SRV_VDROP_STALE]++;
        return;
    }
    newest = (uint16_t)(up.audio.seq + up.audio.n - 1u);
    t = vs->tx;
    if (t != NULL && t->ending && !v2_voice_newer(t->end_seq, newest)) {
        tx_finish(x, t); /* the key is down again already */
        t = NULL;
    }
    if (t != NULL && up.radios != t->asked) {
        if (!v2_voice_newer(newest, t->run.top)) {
            x->drop[V2SRV_VDROP_LATE]++;
            return;
        }
        tx_finish(x, t);
        t = NULL;
    }
    if (t == NULL) {
        uint32_t mask = 0;
        if (vs->over_us != 0 && x->now_us - vs->over_us < LATE_US && v2_voice_newer(vs->over_seq, newest)) {
            x->drop[V2SRV_VDROP_LATE]++;
            return;
        }
        for (i = 0; i < ROUTER_RADIOS; i++)
            if ((up.radios >> i & 1u) && (vs->radio[i].flags & ROUTER_TX))
                mask |= 1u << i;
        for (i = 0; i < ROUTER_RADIOS && !(mask >> i & 1u); i++) {
        }
        if (mask != 0 && placed(vs) && !allowed(x, &vs->key_us, KEY_US, KEY_BURST)) {
            x->drop[V2SRV_VDROP_RATE]++;
            return;
        }
        if (mask != 0 && placed(vs))
            t = tx_begin(x, vs->sta, up.radios, mask, s->id, s, vs->radio[i].freq_khz, &vs->tx);
        if (t == NULL) {
            x->drop[V2SRV_VDROP_REFUSED]++;
            return;
        }
    }
    if (!t->ending && x->now_us - t->began_us > (uint64_t)limit_s(s) * 1000000u) {
        tx_over(x, t, next_seq(t));
        cut_set(x, vs, x->now_us);
        tell_state(x, vs, 0);
        x->drop[V2SRV_VDROP_CUT]++;
        return;
    }
    if (!tx_audio(x, t, &up.audio, up.tail))
        x->drop[V2SRV_VDROP_LATE]++;
}

/* ---- mutes ------------------------------------------------------------------------------------------- */

static uint64_t mute_of(struct v2s_voice *x, int cid)
{
    size_t i;
    for (i = 0; i < x->nmute; i++)
        if (x->mute[i].cid == cid)
            return x->mute[i].until_us;
    return 0;
}

static void mute_put(struct v2s_voice *x, int cid, uint64_t until)
{
    size_t i, k = 0, first = 0;
    for (i = 0; i < x->nmute; i++) /* without this account, and those that are over */
        if (x->mute[i].cid != cid && x->mute[i].until_us > x->now_us)
            x->mute[k++] = x->mute[i];
    x->nmute = k;
    if (until <= x->now_us)
        return;
    if (k == MUTES_MAX) {
        for (i = 1; i < k; i++)
            if (x->mute[i].until_us < x->mute[first].until_us)
                first = i;
        x->mute[first].cid = cid;
        x->mute[first].until_us = until;
        return;
    }
    x->mute[k].cid = cid;
    x->mute[k].until_us = until;
    x->nmute = k + 1u;
}

/* From now on nothing goes out for the session until then, or, with 0, all of
 * it again: its voice, what its radios repeat, and its recordings. */
static void mute_set(struct v2s_voice *x, struct v2s_vsess *vs, uint64_t until)
{
    unsigned i;
    if (until == 0 && vs->mute_us == 0)
        return;
    vs->mute_us = until;
    if (until != 0 && until < x->unmute_us)
        x->unmute_us = until;
    cut_set(x, vs, 0);
    if (until != 0 && vs->tx != NULL)
        tx_finish(x, vs->tx);
    for (i = 0; i < V2_MAX_LOOPS; i++) {
        vloop *lp = vs->loop[i];
        if (lp == NULL)
            continue;
        if (until != 0 && lp->tx != NULL)
            tx_finish(x, lp->tx);
        lp->next_us = x->now_us;
    }
    apply(x, vs); /* at once, whatever its allowance for tuning says */
}

/* Mutes that have run out. */
static void unmute(struct v2s_voice *x)
{
    struct v2s_vsess *vs;
    x->unmute_us = UINT64_MAX;
    for (vs = x->all; vs != NULL; vs = vs->next) {
        if (vs->mute_us == 0)
            continue;
        if (muted(vs, x->now_us)) {
            x->unmute_us = vs->mute_us < x->unmute_us ? vs->mute_us : x->unmute_us;
            continue;
        }
        mute_set(x, vs, 0);
        tell_state(x, vs, 0);
    }
}

void v2s_voice_mute(v2srv *v, v2s_sess *target, uint32_t minutes, slice reason)
{
    struct v2s_voice *x = v->voice;
    v2s_sess *s;
    uint64_t until;
    if (x == NULL)
        return;
    at_time(x, v2s_clock_us(v));
    until = minutes ? x->now_us + (uint64_t)minutes * 60000000u : 0;
    mute_put(x, target->cid, until);
    for (s = v->all; s; s = s->all_next) {
        struct v2s_vsess *vs = s->voice;
        if (vs == NULL || s->cid != target->cid || !v2s_online(s))
            continue;
        mute_set(x, vs, until);
        tell_state(x, vs, until != 0);
        if (until != 0 && reason.n > 0) {
            v2_msg m;
            v2_msg_init(&m, V2_MSG_SERVER_NOTICE);
            m.u.notice.kind = V2_NOTICE_WARNING;
            m.u.notice.text = reason;
            (void)v2s_send(s, &m);
        }
    }
    if (v->cfg.hooks.voice_mute != NULL)
        v->cfg.hooks.voice_mute(v->cfg.hooks.ud, target->cid, minutes * 60000u);
}

/* Other edges' mutes. One that is known already and ends when it did costs its
 * session nothing. */
void v2srv_voice_mutes_in(v2srv *v, const v2srv_voice_muted *m, size_t n)
{
    struct v2s_voice *x = v->voice;
    struct v2s_vsess *vs, *next;
    uint64_t some = 0; /* accounts, by their last bits */
    size_t i;
    if (x == NULL)
        return;
    at_time(x, v2s_clock_us(v));
    for (i = 0; i < n; i++) {
        uint64_t until = m[i].left_ms ? x->now_us + (uint64_t)m[i].left_ms * 1000u : 0, was = mute_of(x, m[i].cid);
        if (until == was || (until == 0 && was <= x->now_us))
            continue;
        mute_put(x, m[i].cid, until);
        some |= (uint64_t)1u << ((unsigned)m[i].cid & 63u);
    }
    for (vs = some != 0 ? x->all : NULL; vs != NULL; vs = next) {
        uint64_t until, was = vs->mute_us;
        next = vs->next;
        if (!(some >> ((unsigned)vs->s->cid & 63u) & 1u) || !v2s_online(vs->s))
            continue;
        for (i = 0; i < n && m[i].cid != vs->s->cid; i++) {
        }
        if (i == n)
            continue;
        until = mute_of(x, vs->s->cid);
        if ((until != 0) != (was != 0)) {
            mute_set(x, vs, until);
            tell_state(x, vs, until != 0);
        } else if (until != was) { /* muted before and after */
            vs->mute_us = until;
            x->unmute_us = until < x->unmute_us ? until : x->unmute_us;
            if (until > was + 2000000u || was > until + 2000000u)
                tell_state(x, vs, 1);
        }
    }
}

/* What the session's connection did not send: it counts that for itself, and
 * here it is added up once a second. */
static void unsent(struct v2s_voice *x, struct v2s_vsess *vs, const tp_conn_stats *cs)
{
    if (cs->voice_dropped_budget >= vs->over_budget && cs->voice_dropped_path >= vs->over_path &&
        cs->voice_refused >= vs->closed) { /* else it is another connection already */
        x->drop[V2SRV_VDROP_BUDGET] += cs->voice_dropped_budget - vs->over_budget;
        x->drop[V2SRV_VDROP_PATH] += cs->voice_dropped_path - vs->over_path;
        x->drop[V2SRV_VDROP_CLOSED] += cs->voice_refused - vs->closed;
    }
    vs->over_budget = cs->voice_dropped_budget;
    vs->over_path = cs->voice_dropped_path;
    vs->closed = cs->voice_refused;
}

/* ---- sessions ------------------------------------------------------------------------------------------- */

static struct v2s_vsess *vsess_new(struct v2s_voice *x, v2s_sess *s)
{
    struct v2s_vsess *vs = calloc(1, sizeof *vs);
    if (vs == NULL)
        return NULL;
    vs->s = s;
    vs->mute_us = mute_of(x, s->cid);
    if (vs->mute_us != 0 && vs->mute_us < x->unmute_us)
        x->unmute_us = vs->mute_us;
    vs->next = x->all;
    if (x->all)
        x->all->prev = vs;
    x->all = vs;
    x->nsess++;
    s->voice = vs;
    s->voice_copies = 0;
    return vs;
}

void v2s_voice_online(v2s_sess *s)
{
    struct v2s_voice *x = s->srv->voice;
    struct v2s_vsess *vs;
    if (x == NULL)
        return;
    v2s_voice_drop(s); /* a new connection of a session that stays: its client sends everything again */
    if (!(s->client_caps & V2_CAP_VOICE))
        return;
    at_time(x, v2s_clock_us(s->srv));
    if (x->ncoup > 0)
        (void)v2srv_voice_couple_in(s->srv, s->id, NULL, 0); /* it was on another edge: from now on it is itself here */
    vs = vsess_new(x, s);
    if (vs == NULL)
        return;
    (void)find_places(x, vs);
    tell_state(x, vs, 1);
}

void v2s_voice_drop(v2s_sess *s)
{
    struct v2s_voice *x = s->srv->voice;
    struct v2s_vsess *vs = s->voice;
    unsigned n;
    if (vs == NULL || x == NULL)
        return;
    at_time(x, v2s_clock_us(s->srv));
    if (s->conn != NULL) {
        tp_conn_stats cs;
        tp_conn_get_stats(s->conn, &cs);
        unsent(x, vs, &cs);
    }
    if (vs->tx != NULL)
        tx_finish(x, vs->tx);
    for (n = 0; n < V2_MAX_LOOPS; n++)
        loop_free_one(x, vs, n);
    cut_set(x, vs, 0);
    if (vs->coupled)
        x->v->cfg.hooks.voice_couple(x->v->cfg.hooks.ud, s->id, NULL, 0);
    if (vs->sta != 0)
        router_drop(x->r, vs->sta);
    names_free(x, vs); /* it was for the connection that is gone */
    if (vs->waits) {
        struct v2s_vsess **p = &x->later;
        while (*p != vs)
            p = &(*p)->later;
        *p = vs->later;
    }
    if (vs->prev)
        vs->prev->next = vs->next;
    else
        x->all = vs->next;
    if (vs->next)
        vs->next->prev = vs->prev;
    if (x->sweep == vs)
        x->sweep = vs->next;
    x->nsess--;
    s->voice = NULL;
    s->voice_copies = 0;
    free(vs->rset);
    free(vs->site);
    free(vs);
}

void v2s_voice_changed(v2s_sess *s)
{
    struct v2s_voice *x = s->srv->voice;
    if (x == NULL || s->voice == NULL)
        return;
    at_time(x, v2s_clock_us(s->srv));
    (void)find_places(x, s->voice);
    retune(x, s->voice);
    tell_state(x, s->voice, 0);
}

void v2s_voice_position(v2s_sess *s)
{
    struct v2s_voice *x = s->srv->voice;
    struct v2s_vsess *vs = s->voice;
    const v2_motion *m;
    int first, jump;
    if (x == NULL || vs == NULL)
        return;
    first = vs->told == V2_VOICE_RECEIVE_ONLY + 1u;
    if (s->role != V2_ROLE_PILOT) {
        if (first)
            v2s_voice_changed(s);
        return;
    }
    m = world_latest(s->srv->wd, s->slot);
    if (m == NULL)
        return;
    jump = m->lat - vs->lat + JUMP > 2u * JUMP || m->lon - vs->lon + JUMP > 2u * JUMP;
    vs->lat = m->lat;
    vs->lon = m->lon;
    if (!first && !jump)
        return;
    at_time(x, v2s_clock_us(s->srv));
    (void)ask_around(x, vs);
    if (vs->sta != 0 && x->now_us - vs->jump_us >= 1000000u) { /* else the router asks soon by itself */
        vs->jump_us = x->now_us;
        router_moved(x->r, vs->sta);
        tell_radios(x, vs);
    }
    tell_state(x, vs, 0);
}

uint8_t v2s_voice_message(v2s_sess *s, const v2_msg *m, const uint8_t *p, size_t n, const char **why)
{
    struct v2s_voice *x = s->srv->voice;
    struct v2s_vsess *vs = s->voice;
    at_time(x, v2s_clock_us(s->srv));
    switch (m->type) {
    case V2_MSG_RADIO_SET: {
        uint8_t *copy = malloc(n);
        if (copy == NULL) {
            *why = TL(s->lang, server_v2_voice_no_room);
            return V2_EC_SERVER_FULL;
        }
        memcpy(copy, p, n);
        free(vs->rset);
        vs->rset = copy;
        vs->rset_len = n;
        (void)find_places(x, vs);
        retune(x, vs);
        tell_state(x, vs, 0);
        return V2_EC_OK;
    }
    case V2_MSG_SITE_SET: {
        v2_site *copy = NULL;
        size_t k = m->u.site_set.count;
        if (s->role == V2_ROLE_PILOT) {
            *why = TL(s->lang, server_v2_voice_sites_controllers);
            return V2_EC_NOT_AUTHORIZED;
        }
        if (k > 0) {
            copy = malloc(k * sizeof *copy);
            if (copy == NULL) {
                *why = TL(s->lang, server_v2_voice_no_room);
                return V2_EC_SERVER_FULL;
            }
            memcpy(copy, m->u.site_set.s, k * sizeof *copy);
        }
        free(vs->site);
        vs->site = copy;
        vs->nsite = (uint8_t)k;
        retune(x, vs);
        tell_state(x, vs, 0);
        return V2_EC_OK;
    }
    case V2_MSG_LOOP_PUT:
        if (!ask_around(x, vs)) /* again when the ground is known */
            tune_later(x, vs);
        return loop_put(x, vs, &m->u.loop_put, why);
    case V2_MSG_LOOP_DROP: loop_free_one(x, vs, m->u.loop_drop.loop); return V2_EC_OK;
    default: *why = TL(s->lang, server_v2_error_unsupported); return V2_EC_UNKNOWN_MESSAGE;
    }
}

/* ---- other edges -------------------------------------------------------------------------------------------- */

static void remote_free(struct v2s_voice *x, vremote *r)
{
    if (r->tx != NULL)
        tx_finish(x, r->tx);
    router_drop(x->r, r->src.sta);
    v2s_idmap_del(&x->rem_by, (uint64_t)r->id + 2u, r);
    x->rem[r->at] = x->rem[--x->nrem];
    x->rem[r->at]->at = r->at;
    free(r);
}

static vremote *remote_new(struct v2s_voice *x, const v2srv_voice_tx *o)
{
    vremote *r;
    if (x->nrem == x->caprem) {
        size_t cap = x->caprem ? x->caprem * 2u : 16u;
        vremote **g = x->caprem >= REMOTE_MAX ? NULL : realloc(x->rem, cap * sizeof *g);
        if (g == NULL)
            return NULL;
        x->rem = g;
        x->caprem = cap;
    }
    r = calloc(1, sizeof *r);
    if (r == NULL)
        return NULL;
    r->src.magic = SOURCE_MAGIC;
    r->session = o->session;
    r->id = o->tx;
    r->src.sta = router_station(x->r, &r->src);
    if (r->src.sta == ROUTER_NONE || v2s_idmap_add(&x->rem_by, (uint64_t)r->id + 2u, r) != 0) {
        if (r->src.sta != ROUTER_NONE)
            router_drop(x->r, r->src.sta);
        free(r);
        return NULL;
    }
    r->at = x->nrem;
    x->rem[x->nrem++] = r;
    return r;
}

/* Where the talker is, as its edge said. */
static int remote_place(struct v2s_voice *x, vremote *r, const v2srv_voice_tx *o, uint32_t *mask)
{
    router_radio a[ROUTER_RADIOS];
    vradio now[ROUTER_RADIOS];
    radio_pos at[ROUTER_SITES];
    size_t n = 0, i, k;
    memset(a, 0, sizeof a);
    memset(now, 0, sizeof now);
    *mask = 0;
    for (i = 0; i < o->nradios && i < ROUTER_RADIOS; i++) {
        const v2srv_voice_radio *b = &o->radio[i];
        a[i].index = (uint8_t)i;
        a[i].freq_khz = b->freq_khz;
        a[i].flags = ROUTER_TX;
        now[i].freq_khz = b->freq_khz;
        *mask |= 1u << i;
        if (!b->ground && b->nplaces > 0) {
            r->src.pos.lat = b->place[0].lat;
            r->src.pos.lon = b->place[0].lon;
            r->src.pos.alt_cm = b->place[0].alt_cm;
            r->src.pos.ground = 0;
            r->src.have_pos = 1;
            terrain_ask(x, r->src.pos.lat, r->src.pos.lon);
            continue;
        }
        for (k = 0; k < b->nplaces; k++) {
            radio_pos p;
            size_t j;
            memset(&p, 0, sizeof p);
            p.lat = b->place[k].lat;
            p.lon = b->place[k].lon;
            p.alt_cm = b->place[k].alt_cm;
            p.ground = 1;
            terrain_ask(x, p.lat, p.lon);
            for (j = 0; j < n && !same_place(&at[j], &p); j++) {
            }
            if (j == ROUTER_SITES)
                continue;
            if (j == n)
                at[n++] = p;
            if (a[i].nsites < ROUTER_SITES)
                a[i].site[a[i].nsites++] = (uint8_t)j;
            now[i].sites |= (uint64_t)1 << j;
        }
    }
    if (r->tx != NULL && (r->nradios != i || memcmp(r->radio, now, sizeof now) != 0))
        tx_finish(x, r->tx); /* a changed radio leaves its transmission: begin another */
    r->nradios = (uint8_t)i;
    memcpy(r->radio, now, sizeof now);
    return router_set_sites(x->r, r->src.sta, at, n) != 0 || router_set_radios(x->r, r->src.sta, a, i) != 0 ? -1 : 0;
}

int v2srv_voice_in(v2srv *v, int event, const v2srv_voice_tx *o, unsigned frames, const uint8_t *tail, size_t n)
{
    struct v2s_voice *x = v->voice;
    vremote *r;
    uint32_t mask = 0;
    size_t i;
    if (x == NULL)
        return -1;
    at_time(x, v2s_clock_us(v));
    r = v2s_idmap_get(&x->rem_by, (uint64_t)o->tx + 2u);
    if (r != NULL && r->session != o->session) { /* the number is somebody else's by now */
        if (event != V2SRV_VOICE_BEGIN && event != V2SRV_VOICE_PLACE)
            return -1;
        remote_free(x, r);
        r = NULL;
    }
    switch (event) {
    case V2SRV_VOICE_BEGIN:
    case V2SRV_VOICE_PLACE:
        if (o->nradios == 0 || (r == NULL && (r = remote_new(x, o)) == NULL))
            return -1;
        r->recording = o->recording != 0;
        if (remote_place(x, r, o, &mask) != 0 ||
            (r->tx == NULL && tx_begin(x, r->src.sta, mask, mask, r->session, NULL, o->radio[0].freq_khz, &r->tx) == NULL)) {
            remote_free(x, r);
            return -1;
        }
        r->tx->last_us = x->now_us;
        coupler_talks(x, r->session);
        return 0;
    case V2SRV_VOICE_FRAME: {
        v2_voice_down d;
        uint8_t body[V2_VOICE_DOWN_MAX];
        v2_voice_heard h = {0, V2_VOICE_QUALITY_MIN};
        size_t head;
        if (r == NULL || r->tx == NULL)
            return -1;
        if (n > V2_VOICE_TAIL_MAX || (head = v2_voice_put_head(body, sizeof body, 1, frames, 0, &h, 1)) == 0)
            return -2;
        /* The reader of a server's datagram is the reader of its tail. */
        memcpy(body + head, tail, n);
        if (v2_voice_down_decode(body, head + n, &d) != 0)
            return -2;
        for (i = 0; i < d.audio.n; i++)
            if (v2_opus_check(d.audio.frame[i], FRAME_US, V2_VOICE_FRAME_MAX) != 0)
                return -2;
        if (d.audio.n == 0) {
            tx_over(x, r->tx, d.audio.seq);
            return 0;
        }
        if (r->tx->ending && !v2_voice_newer(r->tx->end_seq, (uint16_t)(d.audio.seq + d.audio.n - 1u))) {
            tx_finish(x, r->tx); /* it fell silent and goes on: another transmission */
            return -1;
        }
        (void)tx_audio(x, r->tx, &d.audio, slice_make((const char *)body + head, n));
        return 0;
    }
    case V2SRV_VOICE_END:
        if (r == NULL)
            return -1;
        if (r->tx != NULL)
            tx_over(x, r->tx, next_seq(r->tx));
        return 0;
    default: return -1;
    }
}

/* The coupling station of a session that begins or stops talking on its own
 * edge: a radio that transmits does not hear. */
static void coupler_talks(struct v2s_voice *x, uint64_t session)
{
    vcoupler *c = x->ncoup > 0 ? v2s_idmap_get(&x->coup_by, session) : NULL;
    router_radio a[ROUTER_RADIOS];
    uint32_t deaf = 0;
    size_t i, k, j;
    if (c == NULL)
        return;
    for (i = 0; i < x->nrem; i++) {
        const vremote *r = x->rem[i];
        if (r->session != session || r->recording || r->tx == NULL)
            continue;
        for (k = 0; k < r->nradios; k++)
            for (j = 0; j < c->n; j++)
                if (router_channel(c->radio[j].freq_khz) == router_channel(r->radio[k].freq_khz))
                    deaf |= 1u << j;
    }
    if (deaf == c->deaf)
        return;
    c->deaf = deaf;
    memcpy(a, c->radio, sizeof a);
    for (j = 0; j < c->n; j++)
        if (deaf >> j & 1u)
            a[j].flags = (uint8_t)(a[j].flags & ~ROUTER_RX);
    (void)router_set_radios(x->r, c->src.sta, a, c->n);
}

static void coupler_free(struct v2s_voice *x, vcoupler *c)
{
    router_drop(x->r, c->src.sta);
    v2s_idmap_del(&x->coup_by, c->session, c);
    x->coup[c->at] = x->coup[--x->ncoup];
    x->coup[c->at]->at = c->at;
    free(c);
}

int v2srv_voice_couple_in(v2srv *v, uint64_t session, const v2srv_voice_radio *b, size_t n)
{
    struct v2s_voice *x = v->voice;
    vcoupler *c;
    radio_pos at[ROUTER_SITES];
    size_t nat = 0, i, k, j;
    const v2s_sess *s;
    if (x == NULL || n > ROUTER_RADIOS)
        return -1;
    at_time(x, v2s_clock_us(v));
    c = v2s_idmap_get(&x->coup_by, session);
    s = v2s_find(v, session);
    if (n == 0 || (s != NULL && s->voice != NULL)) { /* a session that is here couples by itself */
        if (c != NULL)
            coupler_free(x, c);
        return 0;
    }
    if (c == NULL) {
        if (x->ncoup == COUPLERS_MAX || (c = calloc(1, sizeof *c)) == NULL)
            return -1;
        c->src.magic = SOURCE_MAGIC;
        c->session = session;
        c->src.sta = router_station(x->r, &c->src);
        if (c->src.sta == ROUTER_NONE || v2s_idmap_add(&x->coup_by, session, c) != 0) {
            if (c->src.sta != ROUTER_NONE)
                router_drop(x->r, c->src.sta);
            free(c);
            return -1;
        }
        c->at = x->ncoup;
        x->coup[x->ncoup++] = c;
    }
    memset(c->radio, 0, sizeof c->radio);
    c->src.have_pos = 0;
    for (i = 0; i < n; i++) {
        router_radio *a = &c->radio[i];
        a->index = (uint8_t)i;
        a->freq_khz = b[i].freq_khz;
        a->group = b[i].group;
        a->flags = (uint8_t)((b[i].flags & V2SRV_VOICE_RX ? ROUTER_RX : 0u) | (b[i].flags & V2SRV_VOICE_TX ? ROUTER_TX : 0u));
        for (k = 0; k < b[i].nplaces; k++) {
            radio_pos p;
            memset(&p, 0, sizeof p);
            p.lat = b[i].place[k].lat;
            p.lon = b[i].place[k].lon;
            p.alt_cm = b[i].place[k].alt_cm;
            p.ground = b[i].ground != 0;
            terrain_ask(x, p.lat, p.lon);
            if (!p.ground) { /* an aircraft: all its radios are there */
                c->src.pos = p;
                c->src.have_pos = 1;
                break;
            }
            for (j = 0; j < nat && !same_place(&at[j], &p); j++) {
            }
            if (j == ROUTER_SITES)
                continue;
            if (j == nat)
                at[nat++] = p;
            if (a->nsites < ROUTER_SITES)
                a->site[a->nsites++] = (uint8_t)j;
        }
    }
    c->n = (uint8_t)n;
    c->deaf = 0;
    if (router_set_sites(x->r, c->src.sta, at, nat) != 0 || router_set_radios(x->r, c->src.sta, c->radio, n) != 0) {
        coupler_free(x, c);
        return -1;
    }
    coupler_talks(x, session);
    return 0;
}

void v2srv_voice_receivers(v2srv *v, v2srv_voice_rx_fn fn, void *ctx)
{
    const struct v2s_vsess *vs;
    for (vs = v->voice != NULL ? v->voice->all : NULL; vs != NULL; vs = vs->next)
        receivers_of(v->voice, vs, fn, ctx);
}

void v2srv_voice_link(v2srv *v, const v2srv_voice_out *o, size_t n)
{
    struct v2s_voice *x = v->voice;
    size_t i;
    if (x == NULL || n == 0)
        return;
    if (v->drv == NULL) {
        for (i = 0; i < n; i++) {
            uint8_t p[V2_MAX_PACKET];
            tp_addr to;
            size_t len = tp_conn_voice(o[i].conn, x->now_us, o[i].type, o[i].body, o[i].len, p, sizeof p, &to);
            x->frames_out += len > 0;
            if (len > 0 && v->cfg.emit != NULL)
                v->cfg.emit(v->cfg.emit_ud, &to, p, len);
        }
        return;
    }
    if (x->links == NULL && (x->links = tp_voice_tx_new(v->drv, 0)) == NULL)
        return;
    for (i = 0; i < n; i++) {
        tp_voice_to to;
        to.conn = o[i].conn;
        to.head_len = 0;
        tp_voice_tx_fan(x->links, x->now_us, o[i].type, &to, 1, o[i].body, o[i].len);
    }
    tp_voice_tx_flush(x->links);
    tp_voice_tx_done(x->links);
}

/* ---- time ------------------------------------------------------------------------------------------------------- */

/* Copies of the frame before go to a listener that loses packets: from more
 * than 1 % on, until less than 0.5 %, of what was sent in the last few
 * seconds. */
static void look_at_loss(struct v2s_voice *x, struct v2s_vsess *vs)
{
    tp_conn_stats cs;
    uint64_t acked, lost;
    if (vs->s->conn == NULL)
        return;
    tp_conn_get_stats(vs->s->conn, &cs);
    unsent(x, vs, &cs);
    acked = cs.voice_acked - vs->acked;
    lost = cs.voice_lost - vs->lost;
    if (acked + lost == 0)
        return; /* nothing heard: what was known still holds */
    vs->acked = cs.voice_acked;
    vs->lost = cs.voice_lost;
    vs->wacked = vs->wacked - vs->wacked / 4u + (uint32_t)(acked < 100000u ? acked : 100000u);
    vs->wlost = vs->wlost - (vs->wlost + 3u) / 4u + (uint32_t)(lost < 100000u ? lost : 100000u);
    if ((uint64_t)vs->wacked + vs->wlost < 50u)
        return; /* one second of speech, before that chance decides */
    if (!vs->s->voice_copies && (uint64_t)vs->wlost * 100u > (uint64_t)vs->wacked + vs->wlost)
        vs->s->voice_copies = 1;
    else if (vs->s->voice_copies && (uint64_t)vs->wlost * 200u < (uint64_t)vs->wacked + vs->wlost)
        vs->s->voice_copies = 0;
}

/* A share of the sessions, so that everyone's turn comes once a second. */
static void sweep(struct v2s_voice *x, uint64_t dt)
{
    size_t n;
    x->sweep_due += (uint64_t)x->nsess * (dt < SWEEP_US ? dt : SWEEP_US);
    n = (size_t)(x->sweep_due / SWEEP_US);
    x->sweep_due %= SWEEP_US;
    for (; n > 0 && x->all != NULL; n--) {
        struct v2s_vsess *vs = x->sweep ? x->sweep : x->all;
        x->sweep = vs->next;
        if (!v2s_online(vs->s))
            continue;
        look_at_loss(x, vs);
        (void)ask_around(x, vs);
        if (find_places(x, vs))
            retune(x, vs);
        tell_radios(x, vs);
        tell_state(x, vs, 0);
    }
}

static void set_env(struct v2s_voice *x)
{
    radio_env e;
    e.unix_s = v2s_unix_ms(x->v) / 1000;
    e.ssn = (float)x->v->cfg.voice_sunspots;
    router_set_env(x->r, &e);
    x->env_us = x->now_us + ENV_US;
}

static size_t slice_paths(const struct v2s_voice *x)
{
    double least = x->t != NULL ? PATH_NS_TERRAIN : PATH_NS_SMOOTH;
    double n = (double)x->v->cfg.voice_slice_us * 1000.0 / (x->path_ns > least ? x->path_ns : least);
    return n < (double)PATHS_MIN ? PATHS_MIN : n > (double)PATHS_MAX ? PATHS_MAX : (size_t)n;
}

/* One slice of keeping the lists of listeners fresh. */
static void refresh(struct v2s_voice *x)
{
    long long t0 = loop_now_us(), us;
    uint32_t ms = ms_of(x->now_us);
    int left;
    x->paths = x->v->cfg.external ? x->paths : slice_paths(x); /* the terrain may have come or gone */
    (void)router_tick(x->r, ms, x->paths);
    x->tick_us = x->now_us + BEAT_US;
    left = router_next(x->r, ms) == 0;
    us = loop_now_us() - t0;
    us = us > 0 ? us : 0;
    x->radio_us += (unsigned long long)us;
    if ((double)us / 1000.0 > x->slice_ms_max)
        x->slice_ms_max = (double)us / 1000.0;
    if (!x->v->cfg.external && (left || us > (long long)x->v->cfg.voice_slice_us)) {
        /* The budget was used up. Dearer counts at once, cheaper slowly. */
        double ns = (double)us * 1000.0 / (double)x->paths;
        x->path_ns += (ns - x->path_ns) / (ns > x->path_ns ? 2.0 : 8.0);
        x->path_ns = x->path_ns < PATH_NS_SMOOTH ? PATH_NS_SMOOTH : x->path_ns;
    }
    if (left) /* after as much time for everything else */
        x->radio_at = v2s_clock_us(x->v) + x->v->cfg.voice_slice_us;
    else
        x->radio_at = x->now_us + (v2s_voice_active(x->v) ? BEAT_US : IDLE_US);
}

static int terrain_look(struct v2s_voice *x, int first);
static void terrain_use(struct v2s_voice *x);
static void terrain_lost(struct v2s_voice *x);

static void beat(struct v2s_voice *x)
{
    v2srv *v = x->v;
    vtx *t, *next;
    struct v2s_vsess *vs;
    vloop *lp;
    size_t i;
    if (x->now_us >= x->env_us)
        set_env(x);
    if (x->map != NULL && fs_map_broken(x->map)) {
        log_error(TE(server_v2_log_terrain_cut_short), x->v->cfg.terrain);
        terrain_lost(x);
    }
    warm_up(x);
    if (x->now_us >= x->use_us)
        terrain_use(x);
    if (x->now_us >= x->look_us)
        (void)terrain_look(x, 0);
    if (x->now_us >= x->forget_us) { /* the sweep asks again within a second */
        memset(&x->asked[x->forget], 0, FORGET);
        x->forget = (x->forget + FORGET) % sizeof x->asked;
        x->forget_us = x->now_us + ASKED_US * FORGET / sizeof x->asked;
    }
    if (x->now_us >= x->unmute_us)
        unmute(x);
    retune_later(x);
    for (t = x->txs; t != NULL; t = next) {
        next = t->next;
        if (t->s != NULL && !v2s_online(t->s)) {
            tx_finish(x, t); /* frees this one alone: next stays */
        } else if (t->ending) {
            if (x->now_us < t->end_us)
                continue;
            if (t->ends == 0) {
                tx_finish(x, t);
                continue;
            }
            put_end(x, t);
            t->ends--;
            t->end_us = x->now_us + FRAME_US;
        } else if (x->now_us - t->last_us >= SILENCE_US) {
            tx_over(x, t, next_seq(t));
        } else {
            if (t->out && x->now_us - t->told_us >= EDGES_US)
                tell_edges(x, t, V2SRV_VOICE_PLACE);
            if (t->untold && x->now_us >= t->names_us)
                names_again(x, t);
        }
    }
    for (i = x->nrem; i-- > 0;)
        if (x->rem[i]->tx == NULL)
            remote_free(x, x->rem[i]);
    for (lp = x->loops; lp != NULL; lp = lp->next)
        loop_play(x, lp);
    for (vs = x->ncut ? x->all : NULL; vs != NULL; vs = vs->next)
        if (vs->cut_us != 0 && x->now_us - vs->cut_us >= SILENCE_US) {
            cut_set(x, vs, 0);
            tell_state(x, vs, 0);
        }
    sweep(x, x->last_beat_us ? x->now_us - x->last_beat_us : 0);
    x->last_beat_us = x->now_us;
    x->beat_us = x->now_us + (v2s_voice_active(v) ? BEAT_US : IDLE_US);
}

/* Nobody talks and nothing is due: the loop woke for something else. */
static int step_idle(const struct v2s_voice *x)
{
    return x->nitem == 0 && x->ntalk == 0 && !v2s_voice_active(x->v) && x->now_us < x->beat_us &&
           x->now_us < x->radio_at && x->now_us < x->tick_us;
}

void v2s_voice_step(v2srv *v, uint64_t now)
{
    struct v2s_voice *x = v->voice;
    unsigned was;
    if (x == NULL)
        return;
    at_time(x, now);
    if (step_idle(x)) {
        if (v->drv == NULL || (x->round_at < x->idle_us && x->read_us < x->idle_us)) {
            x->read_us = now;
            x->behind = 0;
        }
        return;
    }
    was = loop_part(v->l, LOOP_T_VOICE);
    if (v->drv == NULL)
        flush_due(x); /* the owner of the network gave us what there was; the next look is his next call */
    if (v->drv == NULL || (x->round_at < x->idle_us && x->read_us < x->idle_us)) {
        x->read_us = now; /* the loop just looked, and nothing was there */
        x->behind = 0;
    }
    if (x->now_us >= x->beat_us || (v2s_voice_active(v) && x->beat_us > x->now_us + BEAT_US))
        beat(x);
    load_look(x);
    flush_due(x);
    talk_drain(x);
    if (!x->serving && (x->now_us >= x->radio_at || (v2s_voice_active(v) && x->radio_at > x->now_us + BEAT_US)))
        refresh(x);
    if (x->now_us >= x->tick_us) {
        /* No slice was due, or this is between the phases of a snapshot tick:
         * the router still renews what beginning and tuning may take. */
        long long t0 = loop_now_us(), us;
        (void)router_tick(x->r, ms_of(x->now_us), 0);
        x->tick_us = x->now_us + BEAT_US;
        us = loop_now_us() - t0;
        x->radio_us += (unsigned long long)(us > 0 ? us : 0);
    }
    (void)loop_part(v->l, was);
}

uint64_t v2s_voice_next(const v2srv *v)
{
    const struct v2s_voice *x = v->voice;
    uint64_t next;
    if (x == NULL)
        return UINT64_MAX;
    next = x->beat_us < x->radio_at ? x->beat_us : x->radio_at;
    if (x->nitem > 0) {
        uint64_t due = due_us(x);
        if (due < next)
            next = due > x->now_us ? due : x->now_us;
    }
    if (x->ntalk > 0 && x->talk_us < next)
        next = x->talk_us > x->now_us ? x->talk_us : x->now_us;
    if (v2s_voice_active(v) && next > x->now_us + BEAT_US)
        return x->now_us + BEAT_US;
    return next;
}

void v2s_voice_idle(const v2srv *v, uint64_t now)
{
    if (v->voice != NULL)
        v->voice->idle_us = now;
}

/* tp_round_fn: what the round brought goes out before anything else does,
 * unless it waits for more (due_us). */
void v2s_voice_round(void *ud, tp_driver *d, uint64_t now)
{
    struct v2s_voice *x = ((v2srv *)ud)->voice;
    unsigned was;
    if (x == NULL)
        return;
    was = loop_part(x->v->l, LOOP_T_VOICE);
    at_time(x, now);
    flush_due(x);
    x->behind = tp_driver_rx_more(d) != 0;
    x->round_at = now;
    if (!x->behind)
        x->read_us = now;
    talk_drain(x);
    (void)loop_part(x->v->l, was);
}

void v2s_voice_serve(v2srv *v)
{
    struct v2s_voice *x = v->voice;
    uint64_t now;
    unsigned was;
    if (x == NULL || v->drv == NULL || v->l == NULL || x->serving || x->ntx == 0)
        return;
    now = v2s_clock_us(v);
    if (now < x->served_us + SERVE_US)
        return;
    was = loop_part(v->l, LOOP_T_VOICE);
    x->serving = 1;
    x->idle_us = now;
    (void)loop_run_once(v->l, 0); /* the driver reads its sockets, then calls v2s_voice_round */
    tp_driver_receive(v->drv);    /* a group of them now */
    now = v2s_clock_us(v);
    v2s_voice_step(v, now);
    x->serving = 0;
    x->served_us = now;
    (void)loop_part(v->l, was);
}

void v2s_voice_served(v2srv *v)
{
    if (v->voice != NULL)
        v->voice->served_us = v2s_clock_us(v);
}

/* ---- terrain ---------------------------------------------------------------------------------------------------
 *
 * The file can come, change and go while the server runs (openfsdctl fetches it after the start): it is looked at
 * every LOOK_US, and a new one is read when it was the same at two looks, so not while somebody still writes it.
 *
 * It stays on disk: what is touched of it is read then, and the system drops it again when it needs the memory. Only
 * the check reads all of it, through a mapping of its own; and there is none when an earlier start has left a note that
 * this very file was checked (terrain_note.h).
 *
 * So the file must stay as it was checked: a new one comes under its name by a rename. Whoever writes to the file
 * itself changes the terrain in use. That does no harm but to the signal (terrain.h, fs_map), and only until it is seen:
 * at once when the file became shorter, else at the next look. Then there is none until the new one was checked. */

typedef struct {
    v2s_job j;
    char path[1024];
    fs_id had, seen, now; /* as it was when it was read last, at the look before, and at this one */
    fs_id used;           /* and the one that is in use */
    int written;          /* that is still the file, but not as it was */
    int first;            /* the server starts: read what is there */
    char note[1024];      /* the configuration's terrain_note, "" for none */
    int64_t unix_ms;      /* when this look was asked for */
    int checked;          /* all of the file was read for it */
    int tried;
    const void *map;
    size_t len;
    terrain *t;
    char err[160];
} terrain_job;

static int same_file(const fs_id *a, const fs_id *b)
{
    return a->size == b->size && a->mtime == b->mtime && a->ino == b->ino;
}

/* Worker thread: checking the file reads all of it. What that touched is gone from our memory with the first
 * mapping; the second has the same file, or it is left for the next look. With a note there is one mapping, of which
 * the header and the directory are read. */
static void terrain_run(v2s_job *j)
{
    terrain_job *k = (terrain_job *)j;
    terrain_note n;
    uint8_t *id = n.id;
    fs_id again;
    int good;
    if (fs_identify(k->path, &k->now) != 0)
        return;
    k->written = k->used.ino != 0 && k->now.ino == k->used.ino && !same_file(&k->now, &k->used);
    if (same_file(&k->now, &k->had) || (!k->first && !same_file(&k->now, &k->seen)))
        return;
    k->tried = 1;
    v2s_strcpy(k->err, sizeof k->err, TE(server_v2_terrain_log_unreadable));
    k->map = fs_map(k->path, &k->len);
    if (k->map == NULL)
        return;
    good = k->note[0] && terrain_note_read(k->note, &k->now, k->unix_ms, id) == 0 &&
           (k->t = terrain_reopen(k->map, k->len, id, k->err, sizeof k->err)) != NULL;
    if (!good) {
        k->checked = 1;
        good = terrain_check(k->map, k->len, id, k->err, sizeof k->err) == 0;
        fs_unmap(k->map, k->len);
        k->map = good ? fs_map(k->path, &k->len) : NULL;
    }
    if (fs_identify(k->path, &again) != 0 || !same_file(&again, &k->now)) {
        k->now = again;
        k->tried = 0;
        good = 0;
        terrain_close(k->t);
        k->t = NULL;
    } else if (good && k->map == NULL) {
        v2s_strcpy(k->err, sizeof k->err, TE(server_v2_terrain_log_unreadable));
    }
    if (good && k->map != NULL && k->t == NULL)
        k->t = terrain_reopen(k->map, k->len, id, k->err, sizeof k->err);
    if (k->t == NULL && k->map != NULL) {
        fs_unmap(k->map, k->len);
        k->map = NULL;
    }
    if (k->t != NULL && k->checked && k->note[0]) {
        n.file = k->now;
        n.at_ms = k->unix_ms;
        (void)terrain_note_write(k->note, &n); /* without it the next start checks again */
    }
}

/* From now on paths go over x->t, and the terrain from before is not needed any more. */
static void terrain_use(struct v2s_voice *x)
{
    struct v2s_vsess *vs;
    x->use_us = UINT64_MAX;
    router_set_terrain(x->r, x->t);
    terrain_close(x->was);
    if (x->was_map != NULL)
        fs_unmap(x->was_map, x->was_len);
    x->was = NULL;
    x->was_map = NULL;
    for (vs = x->all; vs != NULL; vs = vs->next) { /* heights above the ground */
        int warm = ask_around(x, vs);
        if (!find_places(x, vs) && vs->nsite == 0 && warm)
            continue;
        if (warm)
            places_changed(x, vs);
        else
            tune_later(x, vs);
    }
}

/* t with its bytes in place of the terrain there was; NULL: a smooth earth. */
static void terrain_take(struct v2s_voice *x, terrain *t, const void *map, size_t len)
{
    struct v2s_vsess *vs;
    if (x->use_us == UINT64_MAX) {
        x->was = x->t;
        x->was_map = x->map;
        x->was_len = x->map_len;
    } else { /* no path ever went over it */
        terrain_close(x->t);
        if (x->map != NULL)
            fs_unmap(x->map, x->map_len);
    }
    x->t = t;
    x->map = map;
    x->map_len = len;
    memset(x->asked, 0, sizeof x->asked);
    memset(x->warm, 0, sizeof x->warm);
    x->ncold = 0;
    at_time(x, v2s_clock_us(x->v));
    if (t == NULL || x->all == NULL) {
        terrain_use(x);
        return;
    }
    x->use_us = x->now_us + TAKE_US;
    for (vs = x->all; vs != NULL; vs = vs->next)
        (void)ask_around(x, vs);
}

/* The file is not the one any more that was checked. */
static void terrain_lost(struct v2s_voice *x)
{
    memset(&x->file_had, 0, sizeof x->file_had); /* so whatever is there is tried */
    memset(&x->file_used, 0, sizeof x->file_used);
    terrain_take(x, NULL, NULL, 0);
}

static void terrain_done(v2s_job *j)
{
    static const fs_id none;
    terrain_job *k = (terrain_job *)j;
    struct v2s_voice *x = k->j.v->voice;
    if (x == NULL) {
        terrain_close(k->t);
        if (k->map != NULL)
            fs_unmap(k->map, k->len);
        free(k);
        return;
    }
    x->file_seen = k->now;
    x->terrain_checks += (unsigned)k->checked;
    x->look_us = v2s_clock_us(x->v) + LOOK_US;
    if (k->written && x->t != NULL && same_file(&x->file_used, &k->used)) {
        log_error(TE(server_v2_log_terrain_written), x->v->cfg.terrain);
        terrain_lost(x);
    }
    if (k->t != NULL) {
        x->file_had = x->file_used = k->now;
        terrain_take(x, k->t, k->map, k->len);
        log_info(k->checked ? TE(server_v2_log_terrain) : TE(server_v2_log_terrain_noted), k->path, 1u << terrain_bits(x->t),
                 1u << (terrain_bits(x->t) - 1u));
    } else if (k->tried) {
        x->file_had = k->now; /* not again until it changes */
        if (x->t != NULL)
            log_error(TE(server_v2_log_terrain_bad_new), k->path, k->err);
        else
            log_error(TE(server_v2_log_terrain_bad), k->path, k->err);
    } else if (same_file(&k->now, &none) && (k->first || !same_file(&k->had, &none))) {
        x->file_had = x->file_used = none;
        terrain_take(x, NULL, NULL, 0);
        log_info(TE(server_v2_log_terrain_none), k->path);
    }
    free(k);
}

static int terrain_look(struct v2s_voice *x, int first)
{
    terrain_job *k = calloc(1, sizeof *k);
    x->look_us = UINT64_MAX; /* one look at a time */
    if (k == NULL)
        return -1;
    v2s_strcpy(k->path, sizeof k->path, x->v->cfg.terrain);
    k->had = x->file_had;
    k->seen = x->file_seen;
    k->used = x->file_used;
    k->first = first;
    v2s_strcpy(k->note, sizeof k->note, x->v->cfg.terrain_note != NULL ? x->v->cfg.terrain_note : "");
    k->unix_ms = v2s_unix_ms(x->v);
    k->j.run = terrain_run;
    k->j.done = terrain_done;
    v2s_submit(x->v, &k->j);
    return 0;
}

/* ---- start and stop ------------------------------------------------------------------------------------------------ */

/* Of so many threads, those that can send at the same time. */
static unsigned senders(const v2srv *v, unsigned threads)
{
    if (v->drv == NULL)
        return threads;
    if (udp_xdp_fd(tp_driver_socket(v->drv)) != SOCK_INVALID)
        return 1;
    /* On Linux threads that share a socket lose a few percent. Elsewhere they
     * wait for its lock, and one alone is faster (macOS: twice as fast). */
    if (!udp_reuseport_balances() && threads > v->rx_sockets)
        return v->rx_sockets ? v->rx_sockets : 1u;
    return threads;
}

void v2s_voice_threads(v2srv *v)
{
    struct v2s_voice *x = v->voice;
    unsigned p;
    if (x == NULL)
        return;
    x->threads = senders(v, fj_helpers(v->pool) + 1u);
    for (p = x->threads; p <= FJ_MAX_HELPERS; p++)
        port_free(&x->port[p]);
}

int v2s_voice_start(v2srv *v)
{
    struct v2s_voice *x = v->voice;
    if (x == NULL)
        return 0;
    at_time(x, v2s_clock_us(v));
    x->tokens_us = x->now_us;
    x->beat_us = x->now_us;
    x->radio_at = x->now_us;
    x->unmute_us = UINT64_MAX;
    x->read_us = x->idle_us = x->now_us;
    x->path_ns = PATH_NS;
    x->paths = slice_paths(x);
    x->threads_max = senders(v, fj_max(v->pool) + 1u);
    v2s_voice_threads(v);
    x->send_ns = x->work_ns = SEND_NS;
    x->load_us = x->now_us;
    x->share = 1.0;
    x->budget = v->cfg.voice_budget ? v->cfg.voice_budget : BUDGET_PER_THREAD * x->threads_max;
    x->tokens = (double)x->budget;
    set_env(x);
    if (v->drv != NULL && tp_driver_on_round(v->drv, v2s_voice_round, v) != 0)
        return -1;
    if (v->cfg.terrain != NULL && v->cfg.terrain[0]) {
        if (terrain_look(x, 1) != 0)
            return -1;
    } else {
        x->look_us = UINT64_MAX;
        log_info(TE(server_v2_log_terrain_off));
    }
    return 0;
}

int v2s_voice_init(v2srv *v)
{
    struct v2s_voice *x;
    if (!v->cfg.voice)
        return 0;
    x = calloc(1, sizeof *x);
    if (x == NULL)
        return -1;
    x->v = v;
    x->by_num = calloc(65536u, sizeof *x->by_num);
    x->r = router_new(NULL, pos_of, x);
    if (x->by_num == NULL || x->r == NULL) {
        free(x->by_num);
        router_free(x->r);
        free(x);
        return -1;
    }
    router_on_change(x->r, on_change, x);
    x->use_us = UINT64_MAX;
    v->voice = x;
    return 0;
}

/* Before the driver and the endpoint go: the ports belong to them. */
void v2s_voice_free(v2srv *v)
{
    struct v2s_voice *x = v->voice;
    unsigned p;
    if (x == NULL)
        return;
    while (x->all != NULL)
        v2s_voice_drop(x->all->s);
    while (x->nrem > 0)
        remote_free(x, x->rem[x->nrem - 1u]);
    while (x->ncoup > 0)
        coupler_free(x, x->coup[x->ncoup - 1u]);
    v2s_idmap_free(&x->rem_by);
    v2s_idmap_free(&x->coup_by);
    tp_voice_tx_free(x->links);
    if (v->drv != NULL)
        (void)tp_driver_on_round(v->drv, NULL, NULL);
    for (p = 0; p <= FJ_MAX_HELPERS; p++)
        port_free(&x->port[p]);
    v->voice = NULL;
    router_free(x->r);
    terrain_close(x->t);
    if (x->map != NULL)
        fs_unmap(x->map, x->map_len);
    terrain_close(x->was);
    if (x->was_map != NULL)
        fs_unmap(x->was_map, x->was_len);
    free(x->by_num);
    free(x->rem);
    free(x->item);
    free(x->arena);
    free(x->sh);
    free(x);
}

void v2s_voice_scraped(v2srv *v)
{
    if (v->voice != NULL)
        v->voice->slice_ms_max = v->voice->wait_ms_max = v->voice->round_ms_max = 0;
}

uint32_t v2s_voice_wait_take(v2srv *v)
{
    uint64_t us;
    if (v->voice == NULL)
        return 0;
    us = v->voice->wait_us_tick;
    v->voice->wait_us_tick = 0;
    return us > UINT32_MAX ? UINT32_MAX : (uint32_t)us;
}

void v2s_voice_stats(v2srv *v, v2srv_stats *out)
{
    struct v2s_voice *x = v->voice;
    router_stats rs;
    unsigned i;
    if (x == NULL)
        return;
    router_get_stats(x->r, &rs);
    out->voice = 1;
    out->voice_terrain = x->t != NULL;
    out->voice_terrain_checks = x->terrain_checks;
    out->voice_sessions = x->nsess;
    out->voice_transmitting = x->ntx;
    out->voice_listeners = rs.listeners;
    out->voice_recordings = x->nloops;
    out->voice_recording_bytes = x->loop_bytes;
    out->voice_transmissions = x->transmissions;
    out->voice_frames_in = x->frames_in;
    out->voice_frames_out = x->frames_out;
    out->voice_paths = rs.paths;
    out->voice_overdue = rs.overdue;
    out->voice_radio_s = (double)x->radio_us / 1e6;
    out->voice_slice_paths = x->paths;
    out->voice_budget_now = x->budget;
    out->voice_gather_us = gather_us(x);
    out->voice_talk_waiting = x->ntalk;
    out->voice_slice_ms_max = x->slice_ms_max;
    out->voice_wait_ms_max = x->wait_ms_max;
    out->voice_rounds = x->rounds;
    out->voice_round_s = (double)x->round_us / 1e6;
    out->voice_round_ms_max = x->round_ms_max;
    for (i = 0; i < V2SRV_VDROP_N; i++)
        out->voice_dropped[i] = x->drop[i];
    if (v->drv != NULL) {
        tp_driver_stats ds;
        tp_driver_get_stats(v->drv, &ds);
        out->voice_dropped[V2SRV_VDROP_SOCKET] = ds.voice_refused;
        out->voice_frames_out = ds.voice_datagrams;
        out->voice_batches = ds.voice_batches;
    }
}

const char *v2srv_voice_drop_name(unsigned reason)
{
    static const char *const name[V2SRV_VDROP_N] = {"malformed", "rate",     "stale",  "refused", "muted", "cut", "late",
                                                    "old",       "overload", "budget", "path",    "closed", "socket"};
    return reason < V2SRV_VDROP_N ? name[reason] : "";
}
