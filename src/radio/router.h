/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Who hears a transmission: receivers by channel, and for every running
 * transmission a cached list of listeners with their quality (radio/path.h),
 * so that forwarding a frame is a walk over an array. Pure: no I/O, no clock
 * (time passed in, ms), no knowledge of sessions, sockets or messages beyond
 * the owner's opaque numbers. Loop-thread state like a session.
 *
 * A station is one session: a pilot (its radios are at the aircraft, whose
 * position the owner gives when asked) or a controller (its radios are at
 * fixed sites). A listener hears a transmission once, on every radio of its
 * that receives it, each with its best quality over all pairs of sites.
 * Radios of one station in the same non-zero group are cross-coupled: what
 * one of them receives goes out on the others, once (never coupled again),
 * with the noise of both paths (radio_quality_relay). */
#ifndef OPENFSD_RADIO_ROUTER_H
#define OPENFSD_RADIO_ROUTER_H

#include <stddef.h>
#include <stdint.h>

#include "radio/path.h"
#include "radio/terrain.h"

#define ROUTER_RADIOS 32u
#define ROUTER_SITES 64u
#define ROUTER_HEARD 8u          /* radios of one listener that one transmission reports */
#define ROUTER_NONE UINT32_MAX
#define ROUTER_REFRESH_MS 1000u
#define ROUTER_SWEEP_MS 2000u    /* every station's position is asked for at least this often */
/* Paths a call may compute beside router_tick's budget, or as much other work;
 * the rest waits for the next tick, the nearest listeners come first. No call
 * takes longer because of what clients do, however many radios and sites. */
#define ROUTER_BEGIN_PATHS 512u  /* router_tx_begin */
#define ROUTER_TUNE_PATHS 256u   /* new radios, sites or place, and router_tx_end */
#define ROUTER_SPARE_PATHS 2048u /* all such calls together between two ticks */
#define ROUTER_HF_PATHS 8u       /* what an HF path counts for in all of them: it takes that much longer */

#define ROUTER_RX 0x01u
#define ROUTER_TX 0x02u

typedef struct {
    uint32_t freq_khz;           /* as tuned; matched by router_channel. 0: off. Up to 4 GHz */
    uint8_t index;               /* 0..31, the owner's; each once */
    uint8_t flags;               /* ROUTER_RX, ROUTER_TX */
    uint8_t group;               /* cross-coupling, 0 none; only between different channels */
    uint8_t nsites;              /* 0: at the station's position */
    uint8_t site[ROUTER_SITES];  /* indices into the station's sites; one that it does not have is no place */
} router_radio;

/* 32 bytes: a frame walks an array of them. */
typedef struct {
    void *user;
    uint32_t station;            /* router_station's number */
    uint8_t quality;             /* the best, heard[0]'s: whom to drop first */
    uint8_t n;                   /* radios that hear it, best first */
    uint8_t coupled;             /* heard only through cross-coupling */
    struct { uint8_t radio, quality; } heard[ROUTER_HEARD];
} router_listener;

typedef struct {
    uint32_t stations, radios, channels, transmissions, listeners;
    uint64_t paths, refreshes, candidates;
    uint64_t work;               /* beside the paths, in receivers gone over: a third of a nanosecond each */
    uint64_t no_memory;          /* allocations that failed */
    uint32_t incomplete;         /* transmissions whose first list is not whole yet */
    uint32_t overdue;            /* those whose refresh is late by another ROUTER_REFRESH_MS: max_paths is too small */
    size_t memory;               /* bytes */
} router_stats;

typedef struct radio_router radio_router;

/* The station's position now; 0, or -1 when it has none (it then neither
 * hears nor is heard, unless it has sites). Asked at most four times a second
 * for each station. Neither this nor router_change_fn may call the router. */
typedef int (*router_pos_fn)(void *ctx, void *user, radio_pos *out);

radio_router *router_new(const terrain *t, router_pos_fn pos, void *ctx); /* t may be NULL */
void router_free(radio_router *r);
void router_set_terrain(radio_router *r, const terrain *t);
void router_set_env(radio_router *r, const radio_env *env); /* copied; the owner renews it every few minutes */

/* The channel a tuned frequency means. In the airband (117.975 to 137 MHz)
 * names of the same centre frequency are one channel: 118.020 and 118.025,
 * 118.000 and 118.005. Everywhere else only the same number is: on HF, 8,870
 * and 8,880 kHz are two channels. */
uint32_t router_channel(uint32_t freq_khz);

/* A number is not 0, and of a dropped station it means nothing: every call
 * with it does nothing and fails. */
uint32_t router_station(radio_router *r, void *user);  /* ROUTER_NONE: out of memory */
void router_drop(radio_router *r, uint32_t station);   /* ends its transmission too */
/* Both replace the whole set, and what is as it was goes on undisturbed. -1:
 * out of memory or over a limit; nothing changed. Sites are ground stations.
 * A radio that changes while it transmits is taken off the transmission,
 * which goes on without it, if need be with no listeners, until
 * router_tx_end. The lists follow at once; those who hear through a coupling
 * station that changed follow at the next tick. Where that is too much work,
 * or a station changes all the time, they follow with the next refresh. */
int router_set_sites(radio_router *r, uint32_t station, const radio_pos *site, size_t n);
int router_set_radios(radio_router *r, uint32_t station, const router_radio *radio, size_t n);

/* The station is suddenly elsewhere, or has a position for the first time.
 * Flying does not need this: the router asks. */
void router_moved(radio_router *r, uint32_t station);

/* A transmission on the radios of the mask (those with ROUTER_TX count). One
 * per station at a time. Returns its number, 1..65535 and not used again
 * soon, or 0 when no radio may transmit, one is running or memory is short.
 * The list is there at once: all of it, or the nearest where it is long; from
 * the next tick on when many began since the last. Of coupling stations the
 * 64 best frequencies pass a transmission on. A station never hears itself,
 * by coupling neither. */
uint32_t router_tx_begin(radio_router *r, uint32_t station, uint32_t radio_mask, uint32_t now);
void router_tx_end(radio_router *r, uint32_t tx);

/* The listeners now, in no order. Cached: what one frame costs. Valid until
 * the next call that changes the router. Radios of the listener that are
 * transmitting themselves do not hear (half duplex). */
const router_listener *router_tx_listeners(radio_router *r, uint32_t tx, size_t *n);

/* Refreshes the lists that are due, at most max_paths path computations and
 * as much other work as goes with them, so that it spreads over the ticks: new
 * transmissions first, then those that wait longest; lists that take very long
 * take turns with the rest. Too small a budget makes the refreshes rarer,
 * nothing else. Returns the paths computed. Call it every tick, also with 0:
 * it renews what the calls above may take. */
size_t router_tick(radio_router *r, uint32_t now, size_t max_paths);
/* Milliseconds until router_tick has a list to look at, at most
 * ROUTER_REFRESH_MS; 0: now, or the last call's budget left some. For an
 * owner that ticks in small slices: a pass goes on where it stopped. */
uint32_t router_next(const radio_router *r, uint32_t now);

/* Called for each listener that starts (on = 1) or stops hearing tx. */
typedef void (*router_change_fn)(void *ctx, uint32_t tx, const router_listener *l, int on);
void router_on_change(radio_router *r, router_change_fn fn, void *ctx);

/* The allocator: as realloc, and n = 0 frees. For tests. */
typedef void *(*router_realloc_fn)(void *ctx, void *p, size_t n);
void router_set_realloc(radio_router *r, router_realloc_fn fn, void *ctx);
/* Plain C instead of vector code (core/cpu.h). For tests and benchmarks. */
void router_set_scalar(radio_router *r, int on);

void router_get_stats(const radio_router *r, router_stats *out);

#endif
