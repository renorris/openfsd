/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the STARS display's files share: stars.c (tracks, consolidation,
 * the view), starscmd.c (commands), starscoord.c (coordination lists,
 * configuration plans, unsupported data blocks) and starsauto.c (the
 * automation: conflict alerts, ATPA, coasting tracks, line numbers,
 * automatic scratchpads, the system altimeter). */
#ifndef OPENFSD_NAS_STARSINT_H
#define OPENFSD_NAS_STARSINT_H

#include "nas/internal.h"

/* A STARS facility's consolidation: who works each TCP. */
typedef struct {
    int sf;                 /* the STARS facility */
    size_t n;               /* a->ntcp */
    unsigned char *open;
    int *owner;             /* the TCP whose controller works it (-1: its own, or nobody) */
    uint64_t *sess;         /* who staffs each open TCP */
    unsigned char *manual;  /* consolidated by hand (STARS_CONSOL) ... */
    int *to;                /* ... into this TCP */
    unsigned char *basic;   /* basic consolidation, and its old tracks are still owned */
} ns_consol;

int ns_consol_build(nas *e, int sf, ns_consol *k);
void ns_consol_free(ns_consol *k);
/* Who works TCP ti: whoever staffs it or has it consolidated (0 nobody). */
uint64_t ns_consol_session(const ns_consol *k, int ti);

/* A position's TCP (-1 none); the display's own. */
int ns_tcp_of_pos(const nas_artcc *a, const nas_pos *p);
int ns_own_tcp(nas *e);
void ns_tcp_rec(const nas_artcc *a, int i, nas_stars_tcp *t);
/* A TCP of STARS facility sf by its text ("1A"): its index, or -1. */
int ns_tcp_by_text(const nas_artcc *a, int sf, const char *text);
int ns_stars_fac_of(const nas_artcc *a, const char *facility);
/* A point-out party as a TCP (one made up for a controller on none). */
void ns_party_tcp(nas *e, uint64_t s, nas_stars_tcp *t, char id[17]);

/* STARS_TCP records: one TCP's state on a track. */
void ns_tcp_state(nas *e, const char *tcp_id, const nas_ac *x, nas_stars_shared *out, nas_rec_tail *tail);
int ns_tcp_state_put(nas *e, const nas_stars_shared *st, const v2c_aircraft *a, const nas_rec_tail *tail);
void ns_tcp_mark(nas *e, int ti, const v2c_aircraft *a, int prev_owned, int recent_po);

/* The client gets a track again. */
void ns_push_one(nas *e, v2c_aircraft *a);

/* ---- unsupported data blocks (starscoord.c) ------------------------------------------- */

/* The block with track id id (NULL none), its record and facility. */
typedef struct {
    const nas_frec *r;
    nas_unsuprec u;
} ns_unsup;

int ns_unsup_get(nas *e, const char *id, ns_unsup *out);
/* The blocks for an aircraft id, one at a time: index i from 0, -1 at the end. */
int ns_unsup_by_aid(nas *e, const char *aid, size_t *i, ns_unsup *out);
int ns_unsup_put(nas *e, const char *fac, const char *id, const nas_unsuprec *u);
int ns_unsup_delete(nas *e, const ns_unsup *b);
/* Every block the client sees, as tracks (count, then records). */
size_t ns_unsup_count(nas *e);
void ns_unsup_put_tracks(nas *e, buf *b);
/* One block to the client, or its removal. */
void ns_unsup_push(nas *e, const nas_frec *r, int del);

/* ---- coordination lists and configuration (starscoord.c) ------------------------------------ */

void ns_coord_frec(nas *e, const nas_frec *r, int del);
/* The timed states and the leader's cleanup; the next time it is due. */
uint64_t ns_coord_poll(nas *e, uint64_t now);
/* A coordination command (F13); NULL done, else the display error, with a
 * reason in *log. */
const char *ns_coord_command(nas *e, nas_secondary *sec, const nas_sx *x, const char **log);
/* An aircraft's exit (departures) or entry fix, by route-based
 * coordination and the fixes' abbreviations ("" none). */
void ns_coord_fix(nas *e, int sf, const char *route, int departure, char out[8]);
/* The active configuration plan of a terminal sector. */
const char *ns_config_plan(nas *e, int sf, const char *terminal_sector);
/* The aircraft a FLID names (an aircraft id or an assigned code): 1, or 0. */
int ns_flid_aid(nas *e, const char *flid, char aid[16]);
/* The flight type of an aircraft's plan for facility sf: NAS_FT_*. */
int ns_flight_type(nas *e, int sf, const char *dep, const char *dest);

/* ---- automation (starsauto.c) ----------------------------------------------------------------- */

/* The session that runs a STARS facility's automation: the lowest live
 * controlling session whose position shows its STARS (0 nobody). */
uint64_t ns_auto_leader(nas *e, const char *stars_facility);
/* The pass each second; the next time it is due. */
uint64_t ns_auto_poll(nas *e, uint64_t now);
void ns_auto_reset(nas *e);
/* A target leaves the view (e->unbind_why says why): its track may coast.
 * 1 if the display keeps it (coasting, or waiting for its coast record),
 * 0 if it goes now. */
int ns_auto_unbind(nas *e, v2c_aircraft *a);
/* What the automation adds to a live track: ADS-B, special codes, the
 * altitude with the system altimeter, ATPA. */
#define NAS_AUTO_TCPS 16
typedef struct {
    char target[17];
    char text[2 * NAS_AUTO_TCPS][24];
    const char *alert[NAS_AUTO_TCPS], *monitor[NAS_AUTO_TCPS];
    size_t nalert, nmonitor;
} ns_auto_buf;
void ns_auto_fill(nas *e, v2c_aircraft *a, nas_stars_track *t, ns_auto_buf *ab);
/* A record of the automation changed (STARS_LINE, _COAST, _CA, _ATPA). */
void ns_auto_frec(nas *e, const nas_frec *r, int del);
/* A METAR came (the system altimeter's station?). */
void ns_auto_metar(nas *e, slice station, const char *text);
/* Coasting tracks the client sees, as tracks (count, then records). */
size_t ns_coast_count(nas *e);
void ns_coast_put_tracks(nas *e, buf *b);
/* A coasting track by track id, or by aircraft id: 1, or 0 none. */
int ns_coast_get(nas *e, const char *id, nas_coastrec *c, char fac[NAS_FREC_FAC_MAX + 1]);
int ns_coast_by_aid(nas *e, const char *aid, char id[17], nas_coastrec *c, char fac[NAS_FREC_FAC_MAX + 1]);
/* The flight with a line number in the display's facility: 1, or 0. */
int ns_line_aid(nas *e, int number, char aid[16]);

#endif
