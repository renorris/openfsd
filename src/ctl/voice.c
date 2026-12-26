/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* ctl voice: what sessions here say goes to the edges where somebody may hear
 * it, once to each, whoever listens there.
 *
 *   v2 server ── hooks.voice_receiver ─▶ our interest ── PB_VOICE_SUBS ──▶ peers
 *   peers ── PB_VOICE_SUBS ─▶ their interest ┐
 *   v2 server ── hooks.voice ─▶ transmission ─┴▶ mask of peers ── CTD_VOICE ──▶
 *   ── CTD_VOICE ─▶ transmission of a peer ── v2srv_voice_in ─▶ its listeners
 *
 * Interest: an edge says on which channels it has receivers, in which cells of
 * the world (wire.h) and how high. A transmission is matched against that when
 * it begins, once a second, and when interest changes. On VHF a cell further
 * than radio_reach_cm is left out; that bound is never too small, a cell
 * counts as near as its nearest corner, and HF is heard anywhere. Whatever is
 * too much to say exactly is said as "everywhere", and what takes too long to
 * find out counts as heard (WORK_*). So a frame may go to an edge for nothing,
 * but never misses one.
 *
 * A session that couples radios hears on one channel and transmits on another.
 * The edges tell each other of these (PB_VOICE_COUPLE), and each has them as
 * stations in its own router: who hears through one is found at their own place.
 *
 * Muted accounts (PB_VOICE_MUTE) are known to every edge, so that no move and
 * no new login ends a mute.
 *
 * Data: datagrams of the frames of one receive round, sent at once in VOICE
 * frames of the link (transport.h), never kept and never sent again. The peer
 * says how many it got; above 1 % loss each frame brings the one before it
 * along. They take the path of the data plane (plane.c), or the best other one
 * whose link can do voice: a server of an older release cannot, is told nothing
 * and gets nothing.
 *
 * Only what sessions of this server say goes out, never what came from another
 * edge, so nothing goes round. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "ctl/edge.h"
#include "ctl/vwire.h"
#include "radio/path.h"
#include "radio/router.h"

#define HF_BELOW_KHZ 30000u
#define ANY 255u                  /* a cell's lat, lon or height: anywhere */
#define CELLS_MAX 32768u          /* of one edge's interest; more: every channel */
#define CELLS_PER_CHANNEL 1024u   /* more: the channel, anywhere */
#define WIDE_MS 300000u           /* and for so long, before it is tried again */
#define VISIT_MS 10000u           /* a cell without a receiver for so long is gone */
#define REFRESH_MS 60000u
#define FORGET_MS 180000u
#define VISIT_TICKS 256u          /* the ticks in which all cells are visited */
#define SUBS_PER_MSG 2500u
#define BACKLOG_MAX 65536u        /* a peer this far behind is told more later: a link holds 256 KiB, then it closes */
#define SLACK_KM 10.0             /* what moves until it is told, twice */
#define CELL_RADIUS 0.017358      /* rad: half the diagonal of a cell, 1.40625 degrees square */
#define EARTH_KM 6371.0
#define NEED 4096u                /* cache of distances */

#define COUPLERS_EDGE 256u        /* of one edge, this one too */
#define COUPLERS_MAX 4096u
#define COUPLE_WORK 16384u        /* what a tick may give to the router: places of radios */

/* Looking for who may hear something costs time that users and other edges can
 * drive up: 32 radios with 64 places each on this side, as many of a coupling
 * station or 1,024 cells of an edge on the other. It is counted in pairs of
 * places, about 2 ns each, and what is not looked at counts as heard. */
#define WORK_BURST 131072u        /* at once: 0.3 ms. Twice: what begins or moves, and what is matched again */
#define WORK_PER_US 8u            /* over time: 2 % of a core */
#define WORK_MATCH 32768u         /* of one transmission */
#define WORK_REACH 100u           /* a distance not in the cache */
#define WORK_PLACE 20u            /* a place converted */

#define MUTES_MAX 4096u
#define MUTES_PER_MSG 800u
#define MUTES_PER_TICK 64u        /* given to the v2 server */
#define MUTE_S_MAX (65535u * 60u)

#define INFO_FIRST 3u             /* datagrams to a new edge that bring the info */
#define PACK (TP_MAX_VOICE - 3u)  /* room for the relay's prefix */
#define INFO_FITS (PACK - VW_HEAD - VW_REC) /* larger: PB_VOICE_TX */

#define TX_MAX 4096u              /* transmissions of one peer */
#define TX_RATE_US (1000000u / 60u) /* records of one transmission: 60 a second */
#define TX_BURST 30u
#define BEGIN_RATE_US 1000u       /* transmissions begun by one peer: 1,000 a second */
#define BEGIN_BURST 1024u
#define PLACE_MS 250u             /* a transmission's new places, at most so often */
#define PEER_RATE_US 25u          /* datagrams of one peer: 40,000 a second */
#define PEER_BURST 4000u
#define ENDED_MS 2000u            /* what comes after an END is late */
#define IDLE_MS 3000u
#define SILENT_MS 400u            /* v2srv ends it after 500 */
#define REFUSED_MS 500u

/* ---- interest ------------------------------------------------------------------------------ */

typedef struct {
    uint32_t khz;                 /* 0: a free one */
    uint32_t next, prev;          /* in its channel; next also of the free ones */
    uint32_t newer, older;        /* ours: in the order they were told */
    uint32_t rev;                 /* ours: when it changed */
    uint32_t at_ms;               /* told or heard last */
    uint32_t visit_ms;
    uint8_t lat, lon;
    uint8_t height;               /* as told; 0: gone (ours, until everybody knows) */
    uint8_t seen;                 /* ours: the most since the last visit */
} vcell;

typedef struct {
    uint32_t khz, first, n;
    uint32_t wide_ms;             /* taken as "anywhere" until then (| 1), 0: not */
    uint8_t any;                  /* it has the cell that is anywhere */
    uint32_t next;                /* free ones */
} vchan;

/* An edge's interest: ours, or a peer's. Indices are stored + 1. */
typedef struct {
    vcell *cell;
    uint32_t ncell, capcell, freecell, live;
    vchan *chan;
    uint32_t nchan, capchan, freechan;
    ctl_map by_cell, by_chan;
    uint32_t oldest, newest, rev; /* ours */
    uint32_t cursor;
    uint32_t full_ms;             /* every channel until then (| 1), 0: not */
} vset;

/* A place as the search for listeners needs it. */
typedef struct {
    double x, y, z;               /* unit vector */
    uint8_t height;               /* vw_height */
} vspot;

typedef struct {
    uint32_t khz;                 /* channel */
    uint8_t group, ground;
    uint8_t any;                  /* where it is is not known */
    uint64_t at;                  /* bits of spot */
} vrad;

/* A station's radios: equal ones once, with the places of all of them. */
typedef struct {
    unsigned nspot, nrx, ntx;
    vspot spot[VW_PLACES];
    vrad rx[VW_RADIOS], tx[VW_RADIOS];
} vstation;

/* A session that couples, as one edge says. More than one can say it of the
 * same session for a while, when it changes edge and the old one still keeps
 * it: then it is the one here, or else what was said last. */
typedef struct {
    uint64_t session;
    uint16_t owner;               /* the edge that says it, 0: this one */
    uint8_t on;                   /* a peer's: this is the station in the router */
    uint8_t wait;                 /* a peer's: to be put there, once the session is not here */
    uint8_t n;                    /* radios; 0: gone (ours, until everybody knows) */
    uint32_t rev, at_ms;
    uint32_t turn;                /* a peer's: when it was said, in order */
    uint64_t rx;                  /* channel bits of its receivers */
    uint8_t *body;
    size_t len;
    vstation *sta;
} vcoupler;

/* What a supervisor decided about an account. */
typedef struct {
    uint64_t until_ms;            /* muted until then */
    uint64_t keep_ms;             /* known until then: an older decision could still run somewhere */
    int cid;
    uint32_t version;
    uint32_t rev;                 /* ours: when we decided; 0: another edge did, and tells it */
    uint16_t by;
    uint8_t fresh;                /* the v2 server does not have it yet */
} vmuted;

/* ---- transmissions --------------------------------------------------------------------------- */

/* One of ours. */
typedef struct {
    uint64_t session;
    uint64_t want;                /* peers it goes to, by their index */
    uint64_t again;               /* peers where somebody may hear it since a moment ago: to be looked at */
    uint64_t owed;                /* peers that wait for a large info */
    uint64_t chans;               /* channel bits it was matched on, coupled ones too; all: not on everything */
    uint16_t num;                 /* on the wire */
    size_t at;                    /* its place in the list */
    uint8_t left[CTL_MAX_PEERS];  /* datagrams that still bring the info */
    uint8_t *info;
    size_t len;
} vout;

/* One of a peer's. */
typedef struct {
    uint64_t session;
    uint64_t rate_us;
    uint32_t info_ms, frame_ms;   /* the last ones */
    uint32_t refused_ms;          /* not tried again before (| 1) */
    uint32_t placed_ms;
    uint32_t next;                /* free ones, + 1 */
    uint16_t num;
    uint8_t used, begun, dirty, ended;
    uint8_t *info;
    size_t len;
} vin;

struct voice_peer {
    unsigned idx;
    vset set;
    uint64_t more;                /* channel bits of interest that came since the last tick */
    /* sending */
    uint32_t told;                /* revision of our cells it has */
    uint32_t told_couplers;
    uint32_t told_mutes;          /* 0: nothing yet */
    uint16_t number;
    uint8_t queued;               /* in ctl_voice.open */
    uint8_t lossy;
    size_t len;
    uint8_t pkt[TP_MAX_VOICE];
    uint32_t ack_got, ack_lost;   /* as it said last */
    double got, lost;             /* lately */
    /* receiving */
    uint64_t rate_us, begin_us;
    uint8_t rx_any, ack_due;
    uint16_t rx_top;
    uint32_t rx_all, rx_got;
    uint16_t *by_num;             /* 65536: + 1 */
    vin *in;
    uint32_t nin, capin, freein, live;
};

typedef struct {
    uint64_t at_us;
    uint32_t left;
} vwork;

struct ctl_voice {
    ctl_edge *e;
    vset own;
    int peers;                    /* there is another edge */
    uint64_t heard;               /* channel bits on which a station couples since the last tick */
    vcoupler *coup;
    size_t ncoup, capcoup, coup_at;
    uint32_t coup_rev, coup_turn;
    int coup_wait;                /* some may have to go to the router */
    vmuted *mute;
    size_t nmute, capmute;
    ctl_map mute_by;              /* cid: + 1 */
    uint32_t mute_rev;
    int mute_fresh;
    vwork work, work_again;
    int again;                    /* some have to be looked at again */
    size_t again_at;
    int owed;
    size_t owed_at;
    vout **out;                   /* 65536, by the v2 server's number */
    vout **list;
    size_t nlist, caplist;
    uint8_t taken[65536u / 8u];   /* numbers on the wire */
    uint16_t next_num;
    struct voice_peer *open[CTL_MAX_PEERS]; /* with a datagram to send */
    unsigned nopen;
    uint32_t loss_ms, age_ms;
    double sin_[256], cos_[256];  /* of a cell's middle, longitude or latitude from the pole */
    struct {
        uint64_t key;
        float cosine;
    } need[NEED];
    vw_room room;                 /* scratch, like what follows */
    vw_table table;
    vstation sta;
    uint8_t body[VW_INFO_MAX];    /* scratch */
    ctl_voice_stats st;
};

static uint64_t chan_bit(uint32_t khz) { return (uint64_t)1u << ((khz * 2654435761u) >> 26); }
static int before(uint32_t now, uint32_t until) { return until != 0 && (int32_t)(until - now) > 0; }

/* ---- sets of cells --------------------------------------------------------------------------- */

static uint64_t cell_key(uint32_t khz, unsigned lat, unsigned lon) { return (uint64_t)khz << 16 | lat << 8 | lon; }

static vcell *cell_find(const vset *s, uint32_t khz, unsigned lat, unsigned lon)
{
    uint32_t i;
    return ctl_map_get(&s->by_cell, cell_key(khz, lat, lon), &i) ? &s->cell[i - 1u] : NULL;
}

static vchan *chan_find(const vset *s, uint32_t khz)
{
    uint32_t i;
    return ctl_map_get(&s->by_chan, khz, &i) ? &s->chan[i - 1u] : NULL;
}

static vchan *chan_new(vset *s, uint32_t khz)
{
    uint32_t i = s->freechan;
    vchan *c;
    if (i == 0) {
        if (s->nchan == s->capchan) {
            uint32_t cap = s->capchan ? s->capchan * 2u : 64u;
            vchan *g = realloc(s->chan, cap * sizeof *g);
            if (g == NULL)
                return NULL;
            s->chan = g;
            s->capchan = cap;
        }
        i = ++s->nchan;
        s->chan[i - 1u].next = 0;
    }
    c = &s->chan[i - 1u];
    if (ctl_map_put(&s->by_chan, khz, i) != 0) {
        if (s->freechan != i) {
            c->next = s->freechan;
            s->freechan = i;
        }
        return NULL;
    }
    if (s->freechan == i)
        s->freechan = c->next;
    memset(c, 0, sizeof *c);
    c->khz = khz;
    return c;
}

static vcell *cell_new(vset *s, uint32_t khz, unsigned lat, unsigned lon, uint32_t now)
{
    vchan *ch;
    vcell *c;
    uint32_t i;
    if (s->live >= CELLS_MAX + (khz == 0 ? 1u : 0u))
        return NULL;
    if (s->freecell == 0 && s->ncell == s->capcell) {
        uint32_t cap = s->capcell ? s->capcell * 2u : 128u;
        vcell *g = realloc(s->cell, cap * sizeof *g);
        if (g == NULL)
            return NULL;
        s->cell = g;
        s->capcell = cap;
    }
    if ((ch = chan_find(s, khz)) == NULL && (ch = chan_new(s, khz)) == NULL)
        return NULL;
    i = s->freecell ? s->freecell : s->ncell + 1u;
    if (ctl_map_put(&s->by_cell, cell_key(khz, lat, lon), i) != 0)
        return NULL; /* the channel stays, empty: it matches nothing */
    c = &s->cell[i - 1u];
    if (s->freecell)
        s->freecell = c->next;
    else
        s->ncell++;
    memset(c, 0, sizeof *c);
    c->khz = khz + 1u;
    c->lat = (uint8_t)lat;
    c->lon = (uint8_t)lon;
    c->at_ms = c->visit_ms = now;
    c->next = ch->first;
    if (lat == ANY)
        ch->any = 1;
    if (ch->first)
        s->cell[ch->first - 1u].prev = i;
    ch->first = i;
    ch->n++;
    s->live++;
    return c;
}

/* Ours: out of the order of changes, and in again as the newest. */
static void order_out(vset *s, vcell *c)
{
    if (c->rev == 0)
        return;
    if (c->older)
        s->cell[c->older - 1u].newer = c->newer;
    else
        s->oldest = c->newer;
    if (c->newer)
        s->cell[c->newer - 1u].older = c->older;
    else
        s->newest = c->older;
    c->older = c->newer = c->rev = 0;
}

static void touch(vset *s, vcell *c, uint32_t now)
{
    uint32_t i = (uint32_t)(c - s->cell) + 1u;
    order_out(s, c);
    c->older = s->newest;
    if (s->newest)
        s->cell[s->newest - 1u].newer = i;
    else
        s->oldest = i;
    s->newest = i;
    if (++s->rev == 0)
        s->rev = 1;
    c->rev = s->rev;
    c->at_ms = now;
}

static void cell_drop(vset *s, vcell *c)
{
    uint32_t i = (uint32_t)(c - s->cell) + 1u, khz = c->khz - 1u;
    vchan *ch = chan_find(s, khz);
    order_out(s, c);
    ctl_map_del(&s->by_cell, cell_key(khz, c->lat, c->lon));
    if (c->next)
        s->cell[c->next - 1u].prev = c->prev;
    if (c->prev)
        s->cell[c->prev - 1u].next = c->next;
    else if (ch != NULL)
        ch->first = c->next;
    if (ch != NULL && c->lat == ANY)
        ch->any = 0;
    if (ch != NULL && --ch->n == 0) {
        ctl_map_del(&s->by_chan, khz);
        ch->next = s->freechan;
        s->freechan = (uint32_t)(ch - s->chan) + 1u;
    }
    c->khz = 0;
    c->next = s->freecell;
    s->freecell = i;
    s->live--;
}

static void set_free(vset *s)
{
    free(s->cell);
    free(s->chan);
    ctl_map_free(&s->by_cell);
    ctl_map_free(&s->by_chan);
    memset(s, 0, sizeof *s);
}

/* Messages to p wait already. Through a relay they share its link with those
 * to other edges. */
static int behind(ctl_voice *x, const ctl_peer *p)
{
    return p->unacked.len >= BACKLOG_MAX || link_pending(plane_voice_link(x->e, p)) >= BACKLOG_MAX;
}

/* ---- our interest ------------------------------------------------------------------------------ */

static void own_say(vset *s, uint32_t khz, unsigned lat, unsigned lon, unsigned height, uint32_t now)
{
    vcell *c = cell_find(s, khz, lat, lon);
    if (c == NULL && (c = cell_new(s, khz, lat, lon, now)) == NULL) {
        s->full_ms = (now + WIDE_MS) | 1u;
        if (khz != 0)
            own_say(s, 0, ANY, ANY, ANY, now);
        return;
    }
    if (height > c->seen)
        c->seen = (uint8_t)height;
    if (height > c->height) {
        c->height = (uint8_t)height;
        touch(s, c, now);
    }
}

static void h_receiver(void *ud, uint32_t khz, const v2srv_voice_place *at)
{
    ctl *c = ud;
    ctl_voice *x = c->edge->voice;
    uint32_t now = ctl_now_ms(c);
    vchan *ch;
    if (x == NULL || x->e->v == NULL || khz == 0)
        return;
    if (before(now, x->own.full_ms)) {
        own_say(&x->own, 0, ANY, ANY, ANY, now);
        return;
    }
    ch = chan_find(&x->own, khz);
    if (ch != NULL && ch->n > CELLS_PER_CHANNEL && !before(now, ch->wide_ms))
        ch->wide_ms = (now + WIDE_MS) | 1u;
    if (khz < HF_BELOW_KHZ || (ch != NULL && before(now, ch->wide_ms)))
        own_say(&x->own, khz, ANY, ANY, ANY, now);
    else
        own_say(&x->own, khz, at->lat >> 24, at->lon >> 24, vw_height(at->alt_cm), now);
}

/* told: every peer has our changes up to this revision. */
static void own_visit(vset *s, uint32_t told, uint32_t now)
{
    uint32_t n = s->ncell / VISIT_TICKS + 1u;
    if (s->ncell == 0)
        return;
    for (; n > 0; n--) {
        vcell *c;
        s->cursor = (s->cursor + 1u) % s->ncell;
        c = &s->cell[s->cursor];
        if (c->khz == 0 || now - c->visit_ms < VISIT_MS)
            continue;
        c->visit_ms = now;
        if (c->height == 0) {
            if ((int32_t)(told - c->rev) >= 0 || now - c->at_ms > REFRESH_MS)
                cell_drop(s, c);
            continue;
        }
        if (c->seen < c->height || now - c->at_ms > REFRESH_MS) {
            c->height = c->seen;
            touch(s, c, now);
        }
        c->seen = 0;
    }
}

static void tell_cells(ctl_voice *x, ctl_peer *p, struct voice_peer *vp)
{
    vset *s = &x->own;
    uint32_t i = s->newest;
    unsigned msgs = 0;
    if (i == 0 || (int32_t)(s->rev - vp->told) <= 0)
        return;
    while (s->cell[i - 1u].older && (int32_t)(s->cell[s->cell[i - 1u].older - 1u].rev - vp->told) > 0)
        i = s->cell[i - 1u].older;
    while (i != 0 && msgs < 4u && !behind(x, p)) {
        buf b;
        unsigned n = 0;
        size_t at;
        buf_init(&b, CTL_MSG_MAX);
        cw_u8(&b, PB_VOICE_SUBS);
        at = b.len;
        cw_u16(&b, 0);
        for (; i != 0 && n < SUBS_PER_MSG; n++) {
            const vcell *c = &s->cell[i - 1u];
            uint8_t e[VW_CELL];
            vw_cell w;
            w.khz = c->khz - 1u;
            w.lat = c->lat;
            w.lon = c->lon;
            w.height = c->height;
            vw_cell_put(e, &w);
            cw_fix(&b, e, sizeof e);
            vp->told = c->rev;
            i = c->newer;
        }
        if (!b.err) {
            b.p[at] = (char)(n >> 8);
            b.p[at + 1u] = (char)n;
            plane_send(x->e, p, &b);
        }
        buf_free(&b);
        msgs++;
    }
}

/* ---- a peer's interest -------------------------------------------------------------------------- */

/* A peer said more cells of a channel than we keep: it is the channel, anywhere,
 * for a while. Then its cells count again, and "anywhere" is forgotten when
 * all of them were said again. */
static uint64_t widen(vset *s, uint32_t khz, uint32_t now)
{
    vcell *c = cell_find(s, khz, ANY, ANY);
    vchan *ch;
    uint32_t i, next;
    if (c == NULL && (c = cell_new(s, khz, ANY, ANY, now)) == NULL) {
        s->full_ms = (now + FORGET_MS) | 1u;
        return UINT64_MAX;
    }
    c->height = ANY;
    c->at_ms = now;
    ch = chan_find(s, khz);
    ch->wide_ms = (now + WIDE_MS) | 1u;
    for (i = ch->first; i != 0; i = next) {
        next = s->cell[i - 1u].next;
        if (s->cell[i - 1u].lat != ANY)
            cell_drop(s, &s->cell[i - 1u]);
    }
    return khz == 0 ? UINT64_MAX : chan_bit(khz);
}

static void on_subs(ctl_voice *x, struct voice_peer *vp, cr *r)
{
    vset *s = &vp->set;
    unsigned n = cr_u16(r);
    uint32_t now = ctl_now_ms(x->e->c);
    while (n-- > 0) {
        uint8_t raw[VW_CELL];
        vw_cell w;
        vcell *c;
        vchan *ch;
        cr_fix(r, raw, sizeof raw);
        if (r->err)
            return;
        vw_cell_get(raw, &w);
        ch = chan_find(s, w.khz);
        if (ch != NULL && before(now, ch->wide_ms)) { /* no cell of it counts now */
            if (w.height != 0 && (c = cell_find(s, w.khz, ANY, ANY)) != NULL)
                c->at_ms = now;
            continue;
        }
        c = cell_find(s, w.khz, w.lat, w.lon);
        if (w.height == 0) {
            if (c != NULL)
                cell_drop(s, c);
            continue;
        }
        if (c == NULL && ch != NULL && ch->n > CELLS_PER_CHANNEL) {
            vp->more |= widen(s, w.khz, now);
            continue;
        }
        if (c == NULL && (c = cell_new(s, w.khz, w.lat, w.lon, now)) == NULL) {
            s->full_ms = (now + FORGET_MS) | 1u; /* more than we keep: it gets everything */
            vp->more = UINT64_MAX;
            continue;
        }
        if (c->height < w.height)
            vp->more |= w.khz == 0 ? UINT64_MAX : chan_bit(w.khz);
        c->height = w.height;
        c->at_ms = now;
    }
}

static void peer_visit(vset *s, uint32_t now)
{
    uint32_t n = s->ncell / VISIT_TICKS + 1u;
    if (s->ncell == 0)
        return;
    for (; n > 0; n--) {
        vcell *c;
        s->cursor = (s->cursor + 1u) % s->ncell;
        c = &s->cell[s->cursor];
        if (c->khz != 0 && now - c->at_ms > FORGET_MS)
            cell_drop(s, c);
    }
}

/* ---- who may hear it ------------------------------------------------------------------------------ */

typedef struct {
    ctl_voice *x;
    uint64_t todo, hit, chans;    /* peers to look at, those that hear it, channel bits */
    uint32_t now;
    uint32_t left;                /* work */
    int cut;                      /* it did not suffice */
} vmatch;

static uint32_t work_left(vwork *w, uint64_t now)
{
    uint64_t more = now - w->at_us;
    if (more >= WORK_BURST / WORK_PER_US || w->left + more * WORK_PER_US >= WORK_BURST)
        w->left = WORK_BURST;
    else
        w->left += (uint32_t)more * WORK_PER_US;
    w->at_us = now;
    return w->left;
}

static int spend(vmatch *m, size_t n)
{
    if (m->left < n) {
        m->left = 0;
        m->cut = 1;
        return 0;
    }
    m->left -= (uint32_t)n;
    return 1;
}

static void spot_of(const v2srv_voice_place *p, vspot *s)
{
    double la = (double)p->lat * (6.283185307179586 / 4294967296.0), lo = (double)p->lon * (6.283185307179586 / 4294967296.0);
    s->x = sin(la) * cos(lo); /* lat counts from the south pole */
    s->y = sin(la) * sin(lo);
    s->z = -cos(la);
    s->height = vw_height(p->alt_cm);
}

static void rad_add(vrad *to, unsigned *n, const vw_radio *r, unsigned group)
{
    uint32_t khz = router_channel(r->freq_khz);
    unsigned i;
    for (i = 0; i < *n; i++)
        if (to[i].khz == khz && to[i].group == group && to[i].ground == r->ground)
            break;
    if (i == *n) {
        memset(&to[i], 0, sizeof to[i]);
        to[i].khz = khz;
        to[i].group = (uint8_t)group;
        to[i].ground = r->ground;
        ++*n;
    }
    to[i].at |= r->at;
    to[i].any |= r->at == 0;
}

/* couples: a coupling station; else a transmission, all of whose radios transmit. */
static void station_of(const vw_table *t, int couples, vstation *s)
{
    size_t i;
    s->nspot = (unsigned)t->nplaces;
    s->nrx = s->ntx = 0;
    for (i = 0; i < t->nplaces; i++)
        spot_of(&t->place[i], &s->spot[i]);
    for (i = 0; i < t->nradios; i++) {
        const vw_radio *r = &t->radio[i];
        if (!couples || (r->flags & V2SRV_VOICE_TX))
            rad_add(s->tx, &s->ntx, r, couples ? r->group : 0u);
        if (couples && (r->flags & V2SRV_VOICE_RX))
            rad_add(s->rx, &s->nrx, r, r->group);
    }
}

/* The places of a radio, as indices of the station's. */
static unsigned rad_places(const vrad *r, unsigned nspot, uint8_t at[VW_PLACES])
{
    unsigned i, n = 0;
    for (i = 0; i < nspot; i++)
        if (r->at >> i & 1u)
            at[n++] = (uint8_t)i;
    return n;
}

/* The cosine of the angle beyond which nobody up to that height hears it. */
static double reach_cosine(vmatch *m, const vrad *r, const vspot *s, unsigned height, double more)
{
    ctl_voice *x = m->x;
    uint64_t key = (uint64_t)r->khz << 24 | (uint64_t)s->height << 16 | height << 8 | (more > 0 ? 2u : 0u) | r->ground | 4u;
    size_t h = (size_t)((key * 0x9e3779b97f4a7c15ull) >> 52) % NEED;
    if (x->need[h].key != key) {
        radio_pos tx;
        uint32_t a, b;
        double angle;
        (void)spend(m, WORK_REACH);
        memset(&tx, 0, sizeof tx);
        tx.alt_cm = vw_height_cm(s->height);
        tx.ground = r->ground;
        a = radio_reach_cm(&tx, vw_height_cm((uint8_t)height), 0, r->khz * 1000u);
        b = radio_reach_cm(&tx, vw_height_cm((uint8_t)height), 1, r->khz * 1000u);
        a = a > b ? a : b;
        angle = ((double)a * 1e-5 + SLACK_KM) / EARTH_KM + more;
        x->need[h].key = key;
        /* a float's last bit is metres at these angles, the slack is more */
        x->need[h].cosine = a == UINT32_MAX || angle >= 3.14159 ? -2.0f : (float)cos(angle);
    }
    return (double)x->need[h].cosine;
}

static int far_away(vmatch *m, const vrad *r, const vspot *s, const vcell *c)
{
    const ctl_voice *x = m->x;
    double k;
    if (c->lat == ANY || c->height == ANY || s->height == ANY)
        return 0;
    k = x->sin_[c->lat] * (s->x * x->cos_[c->lon] + s->y * x->sin_[c->lon]) - s->z * x->cos_[c->lat];
    return k < reach_cosine(m, r, s, c->height, CELL_RADIUS);
}

/* Whether a set has a receiver that may hear r, from these places of st. */
static int set_hears(vmatch *m, const vset *s, const vstation *st, const vrad *r, const uint8_t *at, unsigned n)
{
    const vchan *ch;
    uint32_t i;
    unsigned k;
    if (before(m->now, s->full_ms) || cell_find(s, 0, ANY, ANY) != NULL)
        return 1;
    ch = chan_find(s, r->khz);
    if (ch == NULL || ch->first == 0)
        return 0;
    if (r->khz < HF_BELOW_KHZ || r->any || ch->any)
        return 1;
    for (i = ch->first; i != 0; i = s->cell[i - 1u].next) {
        if (!spend(m, n + 1u))
            return 1;
        for (k = 0; k < n; k++)
            if (!far_away(m, r, &st->spot[at[k]], &s->cell[i - 1u]))
                return 1;
    }
    return 0;
}

static void match_radio(vmatch *m, const vstation *st, const vrad *r)
{
    ctl_edge *e = m->x->e;
    uint8_t at[VW_PLACES];
    unsigned n = rad_places(r, st->nspot, at);
    size_t i;
    m->chans |= chan_bit(r->khz);
    if (!spend(m, e->npeers))
        return;
    for (i = 0; i < e->npeers && m->todo != 0 && !m->cut; i++)
        if ((m->todo >> i & 1u) && set_hears(m, &e->peers[i]->voice->set, st, r, at, n)) {
            m->todo &= ~((uint64_t)1u << i);
            m->hit |= (uint64_t)1u << i;
        }
}

/* Whether receiver q of a coupling station may hear r. */
static int radio_hears(vmatch *m, const vstation *st, const vrad *r, const vstation *cs, const vrad *q)
{
    uint8_t to[VW_PLACES];
    unsigned i, k, n;
    if (r->khz != q->khz)
        return 0;
    if (r->khz < HF_BELOW_KHZ || r->any || q->any)
        return 1;
    n = rad_places(q, cs->nspot, to);
    for (i = 0; i < st->nspot; i++) {
        const vspot *a = &st->spot[i];
        if (!(r->at >> i & 1u))
            continue;
        if (!spend(m, n))
            return 1;
        for (k = 0; k < n; k++) {
            const vspot *b = &cs->spot[to[k]];
            if (a->height == ANY || b->height == ANY ||
                a->x * b->x + a->y * b->y + a->z * b->z >= reach_cosine(m, r, a, b->height, 0))
                return 1;
        }
    }
    return 0;
}

/* Whom st reaches through a station that couples. */
static void match_coupler(vmatch *m, const vstation *st, const vstation *cs)
{
    uint32_t done = 0; /* its transmitters that repeat it */
    unsigned i, j, q;
    if (!spend(m, cs->nrx * (st->ntx + cs->ntx) / 8u + 1u))
        return;
    for (j = 0; j < cs->nrx; j++) {
        const vrad *a = &cs->rx[j];
        int heard = -1;
        for (q = 0; q < cs->ntx; q++) {
            const vrad *b = &cs->tx[q];
            if (m->todo == 0 || m->cut)
                return;
            if ((done >> q & 1u) || b->group != a->group || b->khz == a->khz)
                continue;
            if (heard < 0)
                for (i = 0, heard = 0; !heard && i < st->ntx; i++)
                    heard = radio_hears(m, st, &st->tx[i], cs, a);
            if (!heard)
                break;
            done |= (uint32_t)1u << q;
            match_radio(m, cs, b);
        }
    }
}

/* The peers of todo where somebody may hear these radios (an info), directly
 * or through a station that couples. (One that repeats does not trigger
 * another.) */
static uint64_t match(ctl_voice *x, uint64_t session, const uint8_t *info, size_t len, uint64_t todo, vwork *w,
                      uint64_t *chans)
{
    vstation *st = &x->sta;
    vmatch m;
    uint64_t own;
    uint32_t have;
    size_t i;
    *chans = UINT64_MAX;
    if (todo == 0)
        return 0;
    if (vw_info_table(info, len, &x->table) != 0)
        return 0;
    memset(&m, 0, sizeof m);
    m.x = x;
    m.todo = todo;
    m.now = ctl_now_ms(x->e->c);
    have = work_left(w, ctl_now_us(x->e->c));
    m.left = have = have < WORK_MATCH ? have : WORK_MATCH;
    if (spend(&m, x->table.nplaces * WORK_PLACE)) {
        station_of(&x->table, 0, st);
        for (i = 0; i < st->ntx && m.todo != 0 && !m.cut; i++)
            match_radio(&m, st, &st->tx[i]);
        own = m.chans;
        if (m.todo != 0 && !m.cut)
            (void)spend(&m, x->ncoup / 8u);
        for (i = 0; i < x->ncoup && m.todo != 0 && !m.cut; i++) {
            const vcoupler *c = &x->coup[i];
            if (c->n != 0 && (c->rx & own) != 0 && c->session != session)
                match_coupler(&m, st, c->sta);
        }
    }
    w->left -= have - m.left;
    x->st.work += have - m.left;
    if (m.cut) {
        x->st.unsure++;
        return m.hit | m.todo;
    }
    if (m.todo != 0)
        *chans = m.chans;
    return m.hit;
}

/* ---- sending ---------------------------------------------------------------------------------------- */

/* An info that is too large for a datagram: now, or as soon as the peer has
 * caught up. */
static void send_info(ctl_voice *x, vout *o, ctl_peer *p)
{
    uint64_t bit = (uint64_t)1u << p->voice->idx;
    buf b;
    if (behind(x, p)) {
        o->owed |= bit;
        x->owed = 1;
        return;
    }
    o->owed &= ~bit;
    buf_init(&b, CTL_MSG_MAX);
    cw_u8(&b, PB_VOICE_TX);
    cw_u16(&b, o->num);
    cw_fix(&b, o->info, o->len);
    plane_send(x->e, p, &b);
    buf_free(&b);
}

static void send_owed(ctl_voice *x)
{
    size_t i, k, n = x->nlist;
    uint64_t left = 0, full = 0;
    for (k = 0; k < x->e->npeers; k++)
        if (x->e->peers[k]->voice != NULL && behind(x, x->e->peers[k]))
            full |= (uint64_t)1u << k;
    for (i = 0; x->owed && i < n; i++) {
        vout *o;
        x->owed_at = (x->owed_at + 1u) % n;
        o = x->list[x->owed_at];
        o->owed &= o->want;
        for (k = 0; k < x->e->npeers && (o->owed & ~full) != 0; k++) {
            if (!((o->owed & ~full) >> k & 1u))
                continue;
            send_info(x, o, x->e->peers[k]);
            if (o->owed >> k & 1u)
                full |= (uint64_t)1u << k;
        }
        left |= o->owed;
    }
    x->owed = left != 0;
}

static uint64_t peers_ready(ctl_voice *x)
{
    ctl_edge *e = x->e;
    uint64_t m = 0;
    size_t i;
    for (i = 0; i < e->npeers; i++)
        if (e->peers[i]->voice != NULL && plane_alive(e->peers[i]) && e->peers[i]->have_inc && e->peers[i]->voice->set.live > 0)
            m |= (uint64_t)1u << i;
    return m;
}

/* Finds out which of the peers in todo get it now. */
static void out_match(ctl_voice *x, vout *o, uint64_t todo, vwork *w)
{
    uint64_t hit = match(x, o->session, o->info, o->len, todo, w, &o->chans), more = hit & ~o->want;
    size_t i;
    for (i = 0; more != 0 && i < x->e->npeers; i++)
        if (more >> i & 1u) {
            o->left[i] = INFO_FIRST;
            if (o->len > INFO_FITS)
                send_info(x, o, x->e->peers[i]);
        }
    o->want = (o->want & ~todo) | hit;
    o->again &= ~todo;
}

static void out_free(ctl_voice *x, vout *o, uint32_t tx)
{
    x->out[tx & 0xffffu] = NULL;
    x->taken[o->num >> 3] = (uint8_t)(x->taken[o->num >> 3] & ~(1u << (o->num & 7u)));
    x->list[o->at] = x->list[--x->nlist];
    x->list[o->at]->at = o->at;
    free(o->info);
    free(o);
}

static vout *out_new(ctl_voice *x, const v2srv_voice_tx *t)
{
    vout *o;
    if (x->nlist == x->caplist) {
        size_t cap = x->caplist ? x->caplist * 2u : 64u;
        vout **g = cap > 65536u ? NULL : realloc(x->list, cap * sizeof *g);
        if (g == NULL)
            return NULL;
        x->list = g;
        x->caplist = cap;
    }
    if (x->nlist >= 65535u || (o = calloc(1, sizeof *o)) == NULL)
        return NULL;
    o->session = t->session;
    do
        x->next_num++;
    while (x->next_num == 0 || ((unsigned)x->taken[x->next_num >> 3] >> (x->next_num & 7u) & 1u));
    o->num = x->next_num;
    x->taken[o->num >> 3] = (uint8_t)(x->taken[o->num >> 3] | 1u << (o->num & 7u));
    o->at = x->nlist;
    x->list[x->nlist++] = o;
    x->out[t->tx & 0xffffu] = o;
    return o;
}

static void on_place(ctl_voice *x, vout *o, const v2srv_voice_tx *t)
{
    size_t n, i;
    uint64_t ready;
    int same;
    if (!x->peers)
        return; /* nobody to tell. An edge that joins gets it with the next place */
    n = vw_info_put(x->body, sizeof x->body, t);
    ready = peers_ready(x);
    same = n == o->len && n > 0 && memcmp(x->body, o->info, n) == 0;
    if (n == 0)
        return;
    if (!same) {
        uint8_t *g = n == o->len ? o->info : realloc(o->info, n);
        if (g == NULL)
            return;
        memcpy(g, x->body, n);
        o->info = g;
        o->len = n;
    }
    for (i = 0; i < x->e->npeers; i++)
        if (o->want >> i & 1u) {
            if (o->left[i] == 0)
                o->left[i] = 1;
            if (o->len > INFO_FITS) /* again too: the edge may have begun anew */
                send_info(x, o, x->e->peers[i]);
        }
    o->want &= ready;
    out_match(x, o, ready, &x->work);
}

/* The datagram of one peer, or of all that have one. */
static void send_open(ctl_voice *x, struct voice_peer *only)
{
    v2srv_voice_out o[CTL_MAX_PEERS];
    unsigned i, n = 0, keep = 0;
    for (i = 0; i < x->nopen; i++) {
        struct voice_peer *vp = x->open[i];
        ctl_peer *p = x->e->peers[vp->idx];
        ctl_link *l;
        if (only != NULL && vp != only) {
            x->open[keep++] = vp;
            continue;
        }
        vp->queued = 0;
        l = plane_voice_link(x->e, p);
        if (l == NULL) {
            x->st.dropped_path++;
            continue;
        }
        vw_head_put(vp->pkt + 3, plane_my_inc(x->e, p), ++vp->number);
        o[n].conn = l->conn;
        if (l->role == LR_RELAY_OUT) {
            vp->pkt[0] = (uint8_t)(p->id >> 8);
            vp->pkt[1] = (uint8_t)p->id;
            vp->pkt[2] = CTD_VOICE;
            o[n].type = CTD_RELAY;
            o[n].body = vp->pkt;
            o[n].len = vp->len;
        } else {
            o[n].type = CTD_VOICE;
            o[n].body = vp->pkt + 3;
            o[n].len = vp->len - 3u;
        }
        x->st.bytes_out += o[n].len;
        x->st.datagrams_out++;
        n++;
    }
    x->nopen = keep;
    v2srv_voice_link(x->e->v, o, n);
}

static void put_rec(ctl_voice *x, struct voice_peer *vp, unsigned kind, uint16_t num, const uint8_t *body, size_t n)
{
    if (vp->queued && vp->len + VW_REC + n > sizeof vp->pkt)
        send_open(x, vp);
    if (!vp->queued) {
        vp->queued = 1;
        vp->len = 3u + VW_HEAD;
        x->open[x->nopen++] = vp;
    }
    vw_rec_put(vp->pkt + vp->len, kind, num, n);
    memcpy(vp->pkt + vp->len + VW_REC, body, n);
    vp->len += VW_REC + n;
}

static void h_voice(void *ud, int event, const v2srv_voice_tx *t, unsigned frames, const uint8_t *tail, size_t n)
{
    ctl *c = ud;
    ctl_voice *x = c->edge->voice;
    vout *o;
    uint64_t m;
    unsigned i;
    if (x == NULL || x->e->v == NULL) /* stopping: the links are gone */
        return;
    if (event == V2SRV_VOICE_FLUSH) {
        send_open(x, NULL);
        return;
    }
    o = x->out[t->tx & 0xffffu];
    if (event == V2SRV_VOICE_BEGIN) {
        if (o != NULL)
            out_free(x, o, t->tx);
        if ((o = out_new(x, t)) != NULL)
            on_place(x, o, t);
        return;
    }
    if (o == NULL || o->session != t->session)
        return;
    if (event == V2SRV_VOICE_PLACE) {
        on_place(x, o, t);
        return;
    }
    if (event == V2SRV_VOICE_END) {
        out_free(x, o, t->tx);
        return;
    }
    if (frames > 2u || n > INFO_FITS || t->ntwo > INFO_FITS)
        return;
    for (i = 0, m = o->want; m != 0; i++, m >>= 1) {
        struct voice_peer *vp;
        if (!(m & 1u))
            continue;
        vp = c->edge->peers[i]->voice;
        if (o->left[i] > 0 && frames > 0) {
            o->left[i]--;
            if (o->len <= INFO_FITS)
                put_rec(x, vp, VW_INFO, o->num, o->info, o->len);
        }
        if (vp->lossy && t->two != NULL)
            put_rec(x, vp, VW_TWO, o->num, t->two, t->ntwo);
        else
            put_rec(x, vp, frames, o->num, tail, n);
        x->st.frames_out++;
    }
}

/* ---- receiving ------------------------------------------------------------------------------------------ */

static int allowed(uint64_t *at, uint64_t now, uint64_t step, unsigned burst)
{
    if (*at + step * burst < now)
        *at = now - step * burst;
    if (*at + step > now)
        return 0;
    *at += step;
    return 1;
}

static uint32_t in_id(const ctl_peer *p, const vin *s) { return (uint32_t)p->id << 16 | s->num; }

static vin *in_find(const struct voice_peer *vp, uint16_t num)
{
    return vp->by_num != NULL && vp->by_num[num] != 0 ? &vp->in[vp->by_num[num] - 1u] : NULL;
}

static vin *in_new(struct voice_peer *vp, uint16_t num)
{
    uint32_t i = vp->freein;
    vin *s;
    if (vp->live >= TX_MAX || (vp->by_num == NULL && (vp->by_num = calloc(65536u, sizeof *vp->by_num)) == NULL))
        return NULL;
    if (i == 0) {
        if (vp->nin == vp->capin) {
            uint32_t cap = vp->capin ? vp->capin * 2u : 32u;
            vin *g = realloc(vp->in, cap * sizeof *g);
            if (g == NULL)
                return NULL;
            vp->in = g;
            vp->capin = cap;
        }
        i = ++vp->nin;
    } else {
        vp->freein = vp->in[i - 1u].next;
    }
    s = &vp->in[i - 1u];
    memset(s, 0, sizeof *s);
    s->used = 1;
    s->num = num;
    vp->by_num[num] = (uint16_t)i;
    vp->live++;
    return s;
}

/* now: say that it is over, instead of leaving it to the silence. */
static void in_free(ctl_voice *x, ctl_peer *p, vin *s, int now)
{
    struct voice_peer *vp = p->voice;
    if (now && s->begun && !s->ended && x->e->v != NULL) {
        v2srv_voice_tx t;
        memset(&t, 0, sizeof t);
        t.session = s->session;
        t.tx = in_id(p, s);
        (void)v2srv_voice_in(x->e->v, V2SRV_VOICE_END, &t, 0, NULL, 0);
    }
    vp->by_num[s->num] = 0;
    free(s->info);
    memset(s, 0, sizeof *s);
    s->next = vp->freein;
    vp->freein = (uint32_t)(s - vp->in) + 1u;
    vp->live--;
}

static void on_info(ctl_voice *x, ctl_peer *p, uint16_t num, const uint8_t *body, size_t n, uint64_t now)
{
    v2srv_voice_tx t;
    vin *s = in_find(p->voice, num);
    uint8_t *g;
    if (s != NULL && s->len == n && memcmp(s->info, body, n) == 0) {
        s->info_ms = (uint32_t)(now / 1000u);
        return;
    }
    if (n > VW_INFO_MAX * 2u || vw_info_get(body, n, &x->room, &t) != 0) {
        x->st.dropped_malformed++;
        return;
    }
    if (s != NULL && s->session != t.session) {
        in_free(x, p, s, 1); /* the number is another one's by now */
        s = NULL;
    }
    if (s == NULL && (!allowed(&p->voice->begin_us, now, BEGIN_RATE_US, BEGIN_BURST) || (s = in_new(p->voice, num)) == NULL)) {
        x->st.dropped_limit++;
        return;
    }
    g = realloc(s->info, n);
    if (g == NULL)
        return;
    memcpy(g, body, n);
    s->info = g;
    s->len = n;
    s->session = t.session;
    s->info_ms = (uint32_t)(now / 1000u);
    s->dirty = 1;
}

/* Puts it on the air here, or tells its new places. */
static int in_begin(ctl_voice *x, ctl_peer *p, vin *s, uint32_t ms)
{
    v2srv_voice_tx t;
    if (vw_info_get(s->info, s->len, &x->room, &t) != 0)
        return -1;
    t.tx = in_id(p, s);
    if (t.label != NULL && !s->begun)
        v2srv_name_in(x->e->v, t.session, t.kind, t.label);
    if (v2srv_voice_in(x->e->v, s->begun ? V2SRV_VOICE_PLACE : V2SRV_VOICE_BEGIN, &t, 0, NULL, 0) != 0) {
        s->begun = 0;
        s->refused_ms = (ms + REFUSED_MS) | 1u;
        return -1;
    }
    s->begun = 1;
    s->dirty = 0;
    s->placed_ms = ms;
    return 0;
}

static void on_tail(ctl_voice *x, ctl_peer *p, const vw_rec *r, uint64_t now)
{
    vin *s = in_find(p->voice, r->tx);
    uint32_t ms = (uint32_t)(now / 1000u);
    v2srv_voice_tx t;
    int rc;
    if (s == NULL) {
        x->st.dropped_unknown++;
        return;
    }
    if (!allowed(&s->rate_us, now, TX_RATE_US, TX_BURST)) {
        x->st.dropped_limit++;
        return;
    }
    memset(&t, 0, sizeof t);
    t.session = s->session;
    t.tx = in_id(p, s);
    if (r->kind == VW_END || s->ended) { /* or a frame from before the END */
        if (s->begun)
            (void)v2srv_voice_in(x->e->v, V2SRV_VOICE_FRAME, &t, r->kind, r->body, r->n);
        s->ended = 1;
        return;
    }
    if (before(ms, s->refused_ms)) {
        x->st.dropped_limit++;
        return;
    }
    s->frame_ms = ms;
    if ((!s->begun || (s->dirty && ms - s->placed_ms >= PLACE_MS)) && in_begin(x, p, s, ms) != 0) {
        x->st.dropped_limit++;
        return;
    }
    rc = v2srv_voice_in(x->e->v, V2SRV_VOICE_FRAME, &t, r->kind, r->body, r->n);
    if (rc == -1) { /* silence had ended it */
        s->begun = 0;
        if (in_begin(x, p, s, ms) == 0)
            rc = v2srv_voice_in(x->e->v, V2SRV_VOICE_FRAME, &t, r->kind, r->body, r->n);
    }
    if (rc == 0)
        x->st.frames_in++;
    else if (rc == -2)
        x->st.dropped_malformed++;
    else
        x->st.dropped_limit++;
}

static void count_in(struct voice_peer *vp, uint16_t number)
{
    int d = (int16_t)(uint16_t)(number - vp->rx_top);
    if (!vp->rx_any) {
        vp->rx_any = 1;
        vp->rx_top = number;
        vp->rx_all = 1;
    } else if (d > 0) {
        vp->rx_top = number;
        vp->rx_all += (uint32_t)d;
    }
    vp->rx_got++;
    vp->ack_due = 1;
}

/* A VOICE frame on a link to another server. */
static void h_voice_rx(void *ud, const tp_voice_rx *rx)
{
    ctl *c = ud;
    ctl_voice *x = c->edge->voice;
    ctl_link *l = rx->user;
    const uint8_t *q = rx->data;
    size_t n = rx->len, pos = VW_HEAD;
    uint64_t now;
    uint16_t src = 0, number;
    uint32_t inc;
    ctl_peer *p;
    vw_rec r;
    int k;
    if (x == NULL || x->e->v == NULL || l == NULL || l->dead)
        return;
    if (rx->type == CTD_RELAY && l->role == LR_RELAY_OUT && n > 3u && q[2] == CTD_VOICE) {
        src = (uint16_t)(q[0] << 8 | q[1]);
        q += 3;
        n -= 3u;
    } else if (rx->type != CTD_VOICE || (l->role != LR_PEER_IN && l->role != LR_PEER_OUT)) {
        x->st.dropped_malformed++;
        return;
    }
    p = plane_from(x->e, l, src);
    if (p == NULL || p->voice == NULL || !plane_alive(p) || vw_head_get(q, n, &inc, &number) != 0 || !p->have_inc ||
        inc != p->their_inc32) { /* not an edge of ours, or from its life before */
        x->st.dropped_unknown++;
        return;
    }
    now = ctl_now_us(c);
    x->st.datagrams_in++;
    x->st.bytes_in += rx->len;
    count_in(p->voice, number);
    if (!allowed(&p->voice->rate_us, now, PEER_RATE_US, PEER_BURST)) {
        x->st.dropped_limit++;
        return;
    }
    while ((k = vw_rec_get(q, n, &pos, &r)) == 1) {
        if (r.kind == VW_INFO)
            on_info(x, p, r.tx, r.body, r.n, now);
        else
            on_tail(x, p, &r, now);
    }
    if (k < 0)
        x->st.dropped_malformed++;
}

static void in_age(ctl_voice *x, ctl_peer *p, uint32_t now)
{
    struct voice_peer *vp = p->voice;
    uint32_t i;
    for (i = 0; i < vp->nin; i++) {
        vin *s = &vp->in[i];
        uint32_t idle;
        if (!s->used)
            continue;
        idle = now - (s->frame_ms != 0 && (int32_t)(s->frame_ms - s->info_ms) > 0 ? s->frame_ms : s->info_ms);
        if (idle > IDLE_MS || (s->ended && now - s->frame_ms > ENDED_MS))
            in_free(x, p, s, 0);
        else if (s->begun && now - s->frame_ms > SILENT_MS)
            s->dirty = 1; /* where it is goes with the next frame */
    }
}

/* ---- coupling stations -------------------------------------------------------------------------------------- */

static vcoupler *coupler_find(ctl_voice *x, uint64_t session, uint16_t owner)
{
    size_t i;
    for (i = 0; i < x->ncoup; i++)
        if (x->coup[i].session == session && x->coup[i].owner == owner)
            return &x->coup[i];
    return NULL;
}

static vcoupler *coupler_new(ctl_voice *x, uint64_t session, uint16_t owner)
{
    vcoupler *c;
    size_t i, of = 0;
    for (i = 0; i < x->ncoup; i++)
        of += x->coup[i].owner == owner;
    if (x->ncoup >= COUPLERS_MAX || of >= COUPLERS_EDGE)
        return NULL;
    if (x->ncoup == x->capcoup) {
        size_t cap = x->capcoup ? x->capcoup * 2u : 16u;
        vcoupler *g = realloc(x->coup, cap * sizeof *g);
        if (g == NULL)
            return NULL;
        x->coup = g;
        x->capcoup = cap;
    }
    c = &x->coup[x->ncoup++];
    memset(c, 0, sizeof *c);
    c->session = session;
    c->owner = owner;
    return c;
}

static void coupler_drop(ctl_voice *x, vcoupler *c)
{
    uint64_t session = c->session;
    int on = c->on;
    size_t i;
    free(c->body);
    free(c->sta);
    *c = x->coup[--x->ncoup];
    if (!on)
        return;
    if (x->e->v != NULL)
        (void)v2srv_voice_couple_in(x->e->v, session, NULL, 0);
    for (i = 0; i < x->ncoup; i++) /* another edge says it too: the next tick takes that */
        if (x->coup[i].session == session && x->coup[i].owner != 0)
            x->coup[i].wait = 1;
    x->coup_wait = 1;
}

static int coupler_set(ctl_voice *x, vcoupler *c, const uint8_t *body, size_t len)
{
    uint8_t *g;
    size_t i;
    if (len == 0 || vw_radios_table(body, len, &x->table) != 0)
        return -1;
    if (c->sta == NULL && (c->sta = malloc(sizeof *c->sta)) == NULL)
        return -1;
    if ((g = realloc(c->body, len)) == NULL)
        return -1;
    memcpy(g, body, len);
    c->body = g;
    c->len = len;
    c->n = (uint8_t)x->table.nradios;
    station_of(&x->table, 1, c->sta);
    c->rx = 0;
    for (i = 0; i < c->sta->nrx; i++)
        c->rx |= chan_bit(c->sta->rx[i].khz);
    x->heard |= c->rx;
    return 0;
}

/* An aircraft that couples has moved too little to tell. */
static int hardly_moved(ctl_voice *x, const vcoupler *c, const v2srv_voice_radio *r, size_t n)
{
    size_t i, k, m = 0;
    if (vw_radios_get(c->body, c->len, &x->room, &m) != 0 || m != n)
        return 0;
    for (i = 0; i < n; i++) {
        const v2srv_voice_radio *a = &x->room.radio[i], *b = &r[i];
        if (a->freq_khz != b->freq_khz || a->flags != b->flags || a->group != b->group || a->ground != b->ground ||
            a->nplaces != b->nplaces)
            return 0;
        for (k = 0; k < a->nplaces; k++) {
            int32_t la = (int32_t)(a->place[k].lat - b->place[k].lat), lo = (int32_t)(a->place[k].lon - b->place[k].lon);
            int64_t al = (int64_t)a->place[k].alt_cm - b->place[k].alt_cm;
            if (la > 107000 || la < -107000 || lo > 107000 || lo < -107000 || al > 10000 || al < -10000)
                return 0; /* a kilometre, 100 m of height */
        }
    }
    return 1;
}

static void h_couple(void *ud, uint64_t session, const v2srv_voice_radio *r, size_t n)
{
    ctl *c = ud;
    ctl_voice *x = c->edge->voice;
    vcoupler *k;
    uint32_t now = ctl_now_ms(c);
    if (x == NULL || x->e->v == NULL || !x->peers) /* told again within a second */
        return;
    k = coupler_find(x, session, 0);
    if (k == NULL && (n == 0 || (k = coupler_new(x, session, 0)) == NULL))
        return;
    if (n == 0 ? k->n == 0 : k->n != 0 && now - k->at_ms < REFRESH_MS && hardly_moved(x, k, r, n))
        return;
    if (n == 0) {
        k->n = 0;
        k->rx = 0;
    } else if (coupler_set(x, k, x->body, vw_radios_put(x->body, sizeof x->body, r, n)) != 0) {
        if (k->body == NULL)
            coupler_drop(x, k);
        return;
    }
    k->rev = ++x->coup_rev;
    k->at_ms = now;
}

/* In the order in which they changed, as much as the link takes. */
static void tell_couplers(ctl_voice *x, ctl_peer *p, struct voice_peer *vp)
{
    while (vp->told_couplers != x->coup_rev && !behind(x, p)) {
        const vcoupler *next = NULL;
        size_t i;
        buf b;
        for (i = 0; i < x->ncoup; i++) {
            const vcoupler *c = &x->coup[i];
            if (c->owner == 0 && (int32_t)(c->rev - vp->told_couplers) > 0 &&
                (next == NULL || (int32_t)(next->rev - c->rev) > 0))
                next = c;
        }
        if (next == NULL) {
            vp->told_couplers = x->coup_rev;
            return;
        }
        buf_init(&b, CTL_MSG_MAX);
        cw_u8(&b, PB_VOICE_COUPLE);
        cw_u64(&b, next->session);
        if (next->n > 0)
            cw_fix(&b, next->body, next->len);
        else
            cw_u16(&b, 0); /* no place, no radio */
        plane_send(x->e, p, &b);
        buf_free(&b);
        vp->told_couplers = next->rev;
    }
}

static void on_couple(ctl_voice *x, ctl_peer *p, cr *r)
{
    uint64_t session = cr_u64(r);
    size_t len;
    const uint8_t *body = cr_rest(r, &len);
    vcoupler *c;
    if (r->err || body == NULL || session == 0 || x->e->v == NULL)
        return;
    if (len > VW_RADIOS_MAX * 2u || vw_radios_table(body, len, &x->table) != 0) {
        x->st.dropped_malformed++;
        return;
    }
    c = coupler_find(x, session, p->id);
    if (x->table.nradios == 0) {
        if (c != NULL)
            coupler_drop(x, c);
        return;
    }
    if (c == NULL && (c = coupler_new(x, session, p->id)) == NULL) {
        x->st.dropped_limit++;
        return;
    }
    c->at_ms = ctl_now_ms(x->e->c);
    if (c->len == len && memcmp(c->body, body, len) == 0) { /* said again, so that it is not forgotten */
        if (!c->on) { /* the router had no room, perhaps */
            c->wait = 1;
            x->coup_wait = 1;
        }
        return;
    }
    if (coupler_set(x, c, body, len) != 0) {
        coupler_drop(x, c);
        return;
    }
    c->turn = ++x->coup_turn;
    c->wait = 1;
    x->coup_wait = 1;
}

/* Puts one peer's station into the router: the newest of its session, and only
 * while the session is not here. What it did, in places of radios. */
static size_t coupler_apply(ctl_voice *x, size_t at)
{
    vcoupler *c = &x->coup[at];
    uint64_t session = c->session;
    size_t i, n = 0, work = 1u + x->ncoup / 8u;
    if (v2srv_has_session(x->e->v, session)) {
        c->on = 0; /* the v2 server took it out itself. It waits */
        return 1;
    }
    c->wait = 0;
    for (i = 0; i < x->ncoup; i++) {
        vcoupler *d = &x->coup[i];
        if (d->session != session || d->owner == 0 || d == c)
            continue;
        if ((int32_t)(d->turn - c->turn) > 0) {
            c->on = 0;
            return work;
        }
        d->on = 0;
    }
    if (vw_radios_get(c->body, c->len, &x->room, &n) != 0)
        return work;
    for (i = 0; i < n; i++)
        work += 1u + x->room.radio[i].nplaces;
    c->on = v2srv_voice_couple_in(x->e->v, session, x->room.radio, n) == 0;
    return work;
}

/* What came goes to the router in portions: stations can be large and change
 * often. */
static void couplers_apply(ctl_voice *x)
{
    size_t i, n = x->ncoup, work = 0;
    int left = 0;
    for (i = 0; i < n && x->coup_wait; i++) {
        x->coup_at = (x->coup_at + 1u) % n;
        if (!x->coup[x->coup_at].wait)
            continue;
        if (work < COUPLE_WORK)
            work += coupler_apply(x, x->coup_at);
        left |= x->coup[x->coup_at].wait;
    }
    x->coup_wait = left;
}

/* A few times a second. */
static void couplers_age(ctl_voice *x, uint32_t now)
{
    size_t i;
    for (i = x->ncoup; i-- > 0;) {
        vcoupler *c = &x->coup[i];
        if (c->owner == 0 ? c->n == 0 && now - c->at_ms > REFRESH_MS : now - c->at_ms > FORGET_MS)
            coupler_drop(x, c);
        else if (c->on && v2srv_has_session(x->e->v, c->session)) { /* it came here */
            c->wait = 1;
            x->coup_wait = 1;
        }
    }
}

/* ---- muted accounts ----------------------------------------------------------------------------------------- */

/* A mute holds for the account on every edge: whoever decides tells all the
 * others, and each tells everything it knows to an edge that begins anew. */

static vmuted *mute_find(const ctl_voice *x, int cid)
{
    uint32_t i;
    return ctl_map_get(&x->mute_by, (uint64_t)(uint32_t)cid, &i) ? &x->mute[i - 1u] : NULL;
}

static void mute_drop(ctl_voice *x, vmuted *m)
{
    size_t i = (size_t)(m - x->mute);
    ctl_map_del(&x->mute_by, (uint64_t)(uint32_t)m->cid);
    *m = x->mute[--x->nmute];
    if (i < x->nmute)
        (void)ctl_map_put(&x->mute_by, (uint64_t)(uint32_t)m->cid, (uint32_t)i + 1u); /* it is there: no room needed */
}

/* room: for our own decision the one that is over first makes room. */
static vmuted *mute_new(ctl_voice *x, int cid, int room)
{
    vmuted *m;
    size_t i, first = 0;
    if (x->nmute == MUTES_MAX) {
        if (!room)
            return NULL;
        for (i = 1; i < x->nmute; i++)
            if (x->mute[i].until_ms < x->mute[first].until_ms)
                first = i;
        mute_drop(x, &x->mute[first]);
    }
    if (x->nmute == x->capmute) {
        size_t cap = x->capmute ? x->capmute * 2u : 16u;
        vmuted *g = realloc(x->mute, cap * sizeof *g);
        if (g == NULL)
            return NULL;
        x->mute = g;
        x->capmute = cap;
    }
    if (ctl_map_put(&x->mute_by, (uint64_t)(uint32_t)cid, (uint32_t)x->nmute + 1u) != 0)
        return NULL;
    m = &x->mute[x->nmute++];
    memset(m, 0, sizeof *m);
    m->cid = cid;
    return m;
}

/* A supervisor decided about an account that is here. */
static void h_mute(void *ud, int cid, uint32_t left_ms)
{
    ctl *c = ud;
    ctl_voice *x = c->edge->voice;
    uint64_t now = ctl_now_us(c) / 1000u;
    vmuted *m;
    if (x == NULL || x->e->v == NULL || cid <= 0)
        return;
    m = mute_find(x, cid);
    if (m == NULL && (left_ms == 0 || (m = mute_new(x, cid, 1)) == NULL))
        return;
    m->version++;
    m->by = c->cfg.id;
    m->until_ms = now + left_ms;
    m->keep_ms = m->keep_ms > m->until_ms ? m->keep_ms : m->until_ms;
    m->fresh = 0; /* the v2 server is who says it */
    if (++x->mute_rev == 0)
        x->mute_rev = 1;
    m->rev = x->mute_rev;
}

static void on_mutes(ctl_voice *x, cr *r)
{
    unsigned n = cr_u16(r);
    uint64_t now = ctl_now_us(x->e->c) / 1000u;
    while (n-- > 0) {
        uint8_t raw[VW_MUTE];
        vw_mute w;
        vmuted *m;
        uint64_t keep;
        cr_fix(r, raw, sizeof raw);
        if (r->err)
            return;
        vw_mute_get(raw, &w);
        if (w.cid == 0 || w.cid > 0x7fffffffu || w.left_s > w.keep_s || w.keep_s > MUTE_S_MAX) {
            x->st.dropped_malformed++;
            continue;
        }
        keep = now + (uint64_t)w.keep_s * 1000u;
        m = mute_find(x, (int)w.cid);
        if (m == NULL) {
            if (w.keep_s == 0)
                continue;
            if ((m = mute_new(x, (int)w.cid, 0)) == NULL) {
                x->st.dropped_limit++;
                continue;
            }
        } else if (w.version == m->version ? w.by <= m->by : (int32_t)(w.version - m->version) < 0) {
            continue; /* known, or an older decision */
        }
        m->version = w.version;
        m->by = w.by;
        m->rev = 0;
        m->until_ms = now + (uint64_t)w.left_s * 1000u;
        m->keep_ms = m->keep_ms > keep ? m->keep_ms : keep;
        m->fresh = 1;
        x->mute_fresh = 1;
    }
}

static uint32_t seconds_left(uint64_t until, uint64_t now) { return until > now ? (uint32_t)((until - now + 999u) / 1000u) : 0; }

static void tell_mutes(ctl_voice *x, ctl_peer *p, struct voice_peer *vp)
{
    uint64_t now = ctl_now_us(x->e->c) / 1000u;
    size_t i = 0;
    if (vp->told_mutes == x->mute_rev || behind(x, p))
        return;
    while (i < x->nmute) {
        buf b;
        size_t at;
        unsigned n = 0;
        buf_init(&b, CTL_MSG_MAX);
        cw_u8(&b, PB_VOICE_MUTE);
        at = b.len;
        cw_u16(&b, 0);
        for (; i < x->nmute && n < MUTES_PER_MSG; i++) {
            const vmuted *m = &x->mute[i];
            uint8_t e[VW_MUTE];
            vw_mute w;
            if (vp->told_mutes != 0 && (m->rev == 0 || (int32_t)(m->rev - vp->told_mutes) <= 0))
                continue;
            w.cid = (uint32_t)m->cid;
            w.version = m->version;
            w.by = m->by;
            w.left_s = seconds_left(m->until_ms, now);
            w.keep_s = seconds_left(m->keep_ms, now);
            vw_mute_put(e, &w);
            cw_fix(&b, e, sizeof e);
            n++;
        }
        if (!b.err && n > 0) {
            b.p[at] = (char)(n >> 8);
            b.p[at + 1u] = (char)n;
            plane_send(x->e, p, &b);
        }
        buf_free(&b);
    }
    vp->told_mutes = x->mute_rev;
}

/* What other edges decided goes to the v2 server. It ends transmissions, which
 * comes back through the hooks: nothing here is in the middle of anything. */
static void mutes_apply(ctl_voice *x)
{
    v2srv_voice_muted to[MUTES_PER_TICK];
    uint64_t now = ctl_now_us(x->e->c) / 1000u;
    size_t i, n = 0;
    if (!x->mute_fresh)
        return;
    for (i = 0; i < x->nmute && n < MUTES_PER_TICK; i++) {
        vmuted *m = &x->mute[i];
        if (!m->fresh)
            continue;
        m->fresh = 0;
        to[n].cid = m->cid;
        to[n++].left_ms = m->until_ms > now ? (uint32_t)(m->until_ms - now) : 0;
    }
    x->mute_fresh = n == MUTES_PER_TICK;
    v2srv_voice_mutes_in(x->e->v, to, n);
}

static void mutes_age(ctl_voice *x)
{
    uint64_t now = ctl_now_us(x->e->c) / 1000u;
    size_t i;
    for (i = x->nmute; i-- > 0;)
        if (x->mute[i].keep_ms <= now && !x->mute[i].fresh)
            mute_drop(x, &x->mute[i]);
}

/* ---- the peers ------------------------------------------------------------------------------------------------ */

void edge_voice_tx_reset(ctl_edge *e, ctl_peer *p)
{
    struct voice_peer *vp = p->voice;
    size_t i;
    if (vp == NULL)
        return;
    vp->told = vp->told_couplers = vp->told_mutes = 0;
    vp->number = 0;
    vp->ack_got = vp->ack_lost = 0;
    vp->got = vp->lost = 0;
    vp->lossy = 0;
    /* what it knew of our transmissions is gone too */
    for (i = 0; i < e->voice->nlist; i++) {
        e->voice->list[i]->want &= ~((uint64_t)1u << vp->idx);
        e->voice->list[i]->again |= (uint64_t)1u << vp->idx;
    }
    e->voice->again = 1;
}

void edge_voice_rx_reset(ctl_edge *e, ctl_peer *p)
{
    struct voice_peer *vp = p->voice;
    size_t i;
    if (vp == NULL)
        return;
    set_free(&vp->set);
    for (i = 0; i < vp->nin; i++)
        if (vp->in[i].used)
            in_free(e->voice, p, &vp->in[i], 1);
    vp->rx_any = vp->ack_due = 0;
    vp->rx_all = vp->rx_got = 0;
    for (i = e->voice->ncoup; i-- > 0;)
        if (e->voice->coup[i].owner == p->id)
            coupler_drop(e->voice, &e->voice->coup[i]);
    vp->more = 0;
}

void edge_voice_on_msg(ctl_edge *e, ctl_peer *p, unsigned type, cr *r)
{
    ctl_voice *x = e->voice;
    if (x == NULL || p->voice == NULL)
        return;
    if (type == PB_VOICE_SUBS) {
        on_subs(x, p->voice, r);
    } else if (type == PB_VOICE_COUPLE) {
        on_couple(x, p, r);
    } else if (type == PB_VOICE_MUTE) {
        on_mutes(x, r);
    } else {
        uint16_t num = (uint16_t)cr_u16(r);
        size_t n;
        const uint8_t *body = cr_rest(r, &n);
        if (body != NULL && num != 0)
            on_info(x, p, num, body, n, ctl_now_us(e->c));
    }
}

int edge_voice_ack(ctl_peer *p, uint32_t *got, uint32_t *lost)
{
    struct voice_peer *vp = p->voice;
    if (vp == NULL || !vp->rx_any)
        return 0;
    vp->ack_due = 0;
    *got = vp->rx_got;
    *lost = vp->rx_all > vp->rx_got ? vp->rx_all - vp->rx_got : 0;
    return 1;
}

int edge_voice_ack_due(const ctl_peer *p) { return p->voice != NULL && p->voice->ack_due; }

void edge_voice_on_ack(ctl_peer *p, uint32_t got, uint32_t lost)
{
    struct voice_peer *vp = p->voice;
    if (vp == NULL)
        return;
    if (got >= vp->ack_got) { /* or older than the last one */
        vp->got += got - vp->ack_got;
        vp->lost += (double)lost - (double)vp->ack_lost; /* less: one of them was only late */
        vp->lost = vp->lost < 0 ? 0 : vp->lost;
        vp->ack_got = got;
        vp->ack_lost = lost;
    }
}

/* Once a second: whether each frame takes the one before it along. The same
 * rule as for a client (src/v2srv/voice.c). */
static void look_at_loss(struct voice_peer *vp)
{
    double all = vp->got + vp->lost;
    if (all >= 50.0) {
        if (vp->lost > all * 0.01)
            vp->lossy = 1;
        else if (vp->lost < all * 0.005)
            vp->lossy = 0;
    }
    vp->got *= 0.75;
    vp->lost *= 0.75;
}

/* ---- time -------------------------------------------------------------------------------------------------------- */

/* Interest came, or a station that couples: transmissions under way may go to
 * more peers. (Those who do not need them any more are found once a second,
 * with the places.) */
static void again(ctl_voice *x)
{
    uint64_t by[64], ready = peers_ready(x), any = x->heard, all = x->heard != 0 ? UINT64_MAX : 0;
    size_t i, k, b;
    memset(by, 0, sizeof by);
    for (b = 0; any != 0 && b < 64u; b++)
        if (x->heard >> b & 1u)
            by[b] = UINT64_MAX;
    x->heard = 0;
    for (k = 0; k < x->e->npeers; k++) {
        struct voice_peer *vp = x->e->peers[k]->voice;
        if (vp == NULL || vp->more == 0)
            continue;
        for (b = 0; b < 64u; b++)
            if (vp->more >> b & 1u)
                by[b] |= (uint64_t)1u << k;
        any |= vp->more;
        all |= (uint64_t)1u << k;
        vp->more = 0;
    }
    for (i = 0; any != 0 && i < x->nlist; i++) {
        vout *o = x->list[i];
        uint64_t on = o->chans & any, todo = on == any ? all : 0;
        for (b = 0; b < 64u && todo != all && on >> b != 0; b++)
            if (on >> b & 1u)
                todo |= by[b];
        o->again |= todo & ready & ~o->want;
        x->again |= o->again != 0;
    }
    /* as many as there is time for, the next ones in the next tick */
    for (i = 0; x->again && i < x->nlist; i++) {
        vout *o;
        x->again_at = (x->again_at + 1u) % x->nlist;
        o = x->list[x->again_at];
        if ((o->again &= ready) == 0 || o->len == 0)
            continue;
        if (work_left(&x->work_again, ctl_now_us(x->e->c)) < WORK_MATCH)
            return;
        out_match(x, o, o->again, &x->work_again);
    }
    x->again = 0;
}

void edge_voice_tick(ctl_edge *e, uint64_t now_us)
{
    ctl_voice *x = e->voice;
    uint32_t now = (uint32_t)(now_us / 1000u), told;
    int second, quarter;
    size_t i;
    if (x == NULL || e->v == NULL)
        return;
    told = x->own.rev;
    second = now - x->loss_ms >= 1000u;
    quarter = now - x->age_ms >= 250u;
    for (i = 0; i < e->npeers; i++) {
        ctl_peer *p = e->peers[i];
        struct voice_peer *vp = p->voice;
        if (p->role != CTL_ROLE_EDGE)
            continue;
        if (vp == NULL) {
            if ((vp = calloc(1, sizeof *vp)) == NULL)
                continue;
            vp->idx = (unsigned)i;
            p->voice = vp;
            x->peers = 1;
        }
        if (second)
            look_at_loss(vp);
        if (quarter)
            in_age(x, p, now);
        peer_visit(&vp->set, now);
        if (!plane_alive(p) || !p->have_inc || plane_voice_deaf(p))
            continue;
        tell_cells(x, p, vp);
        tell_couplers(x, p, vp);
        tell_mutes(x, p, vp);
        if ((int32_t)(vp->told - told) < 0)
            told = vp->told;
    }
    own_visit(&x->own, told, now);
    if (second) {
        mutes_age(x);
        x->loss_ms = now;
    }
    if (quarter) {
        couplers_age(x, now);
        x->age_ms = now;
    }
    couplers_apply(x);
    mutes_apply(x);
    again(x);
    send_owed(x);
}

/* ---- lifecycle ------------------------------------------------------------------------------------------------------ */

void edge_voice_hooks(v2srv_config *vc)
{
    vc->hooks.voice = h_voice;
    vc->hooks.voice_rx = h_voice_rx;
    vc->hooks.voice_receiver = h_receiver;
    vc->hooks.voice_couple = h_couple;
    vc->hooks.voice_mute = h_mute;
}

void edge_voice_attach(ctl_edge *e)
{
    ctl_voice *x;
    unsigned i;
    if (e->voice != NULL || e->v == NULL || !v2srv_has_voice(e->v))
        return;
    x = calloc(1, sizeof *x);
    if (x == NULL || (x->out = calloc(65536u, sizeof *x->out)) == NULL) {
        free(x);
        log_error("ctl: out of memory for voice: other edges will not hear this one");
        return;
    }
    x->e = e;
    x->mute_rev = 1;
    for (i = 0; i < 256u; i++) {
        double a = ((double)i + 0.5) * (6.283185307179586 / 256.0);
        x->sin_[i] = sin(a);
        x->cos_[i] = cos(a);
    }
    e->voice = x;
}

void edge_voice_free(ctl_edge *e)
{
    ctl_voice *x = e->voice;
    size_t i, k;
    if (x == NULL)
        return;
    e->v = NULL; /* nothing is told any more */
    for (i = 0; i < e->npeers; i++) {
        struct voice_peer *vp = e->peers[i]->voice;
        if (vp == NULL)
            continue;
        for (k = 0; k < vp->nin; k++)
            free(vp->in[k].info);
        free(vp->in);
        free(vp->by_num);
        set_free(&vp->set);
        free(vp);
        e->peers[i]->voice = NULL;
    }
    for (i = 0; i < x->nlist; i++) {
        free(x->list[i]->info);
        free(x->list[i]);
    }
    for (i = 0; i < x->ncoup; i++) {
        free(x->coup[i].body);
        free(x->coup[i].sta);
    }
    ctl_map_free(&x->mute_by);
    free(x->mute);
    set_free(&x->own);
    free(x->coup);
    free(x->list);
    free(x->out);
    free(x);
    e->voice = NULL;
}

void edge_voice_stats(const ctl_edge *e, ctl_voice_stats *st)
{
    const ctl_voice *x = e->voice;
    size_t i;
    memset(st, 0, sizeof *st);
    if (x == NULL)
        return;
    *st = x->st;
    st->on = 1;
    st->tx_out = (unsigned)x->nlist;
    st->own_cells = x->own.live;
    for (i = 0; i < e->npeers; i++) {
        const struct voice_peer *vp = e->peers[i]->voice;
        if (vp == NULL)
            continue;
        st->tx_in += vp->live;
        st->peer_cells += vp->set.live;
        st->lossy += vp->lossy;
    }
    for (i = 0; i < x->ncoup; i++) {
        st->own_couplers += x->coup[i].owner == 0 && x->coup[i].n > 0;
        st->peer_couplers += x->coup[i].owner != 0;
    }
    for (i = 0; i < x->nmute; i++)
        st->mutes += x->mute[i].until_ms > ctl_now_us(e->c) / 1000u;
}
