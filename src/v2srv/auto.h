/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: the facility automation's shared state and helpers, for the
 * files that make it up: atcauto.c (the pass, leases, STARS), eramauto.c
 * (ERAM: conflict alert, coasting and record tracks, computer ids, what
 * track changes imply), towauto.c (ASDE-X and SAID: coasts, suspended
 * tracks, safety logic) and stripsvc.c (flight strips and TDLS). Loop
 * thread only. Not for anything outside src/v2srv.
 */
#ifndef OPENFSD_V2SRV_AUTO_H
#define OPENFSD_V2SRV_AUTO_H

#include <stddef.h>
#include <stdint.h>

#include "atc/nasrec.h"
#include "atc/posrec.h"
#include "atc/starsgeo.h"
#include "atc/surface.h"
#include "v2srv/fac.h"
#include "v2srv/internal.h"

#define AU_FT_PER_NM 6076.12
#define AU_CMS_PER_KT 51.4444
#define AU_CM_PER_FT 30.48
#define AU_PI 3.14159265358979323846
#define AU_ERAM_VIEW_NM 400u           /* an ARTCC's ERAM coverage around its visibility centres */

static inline double au_lat_deg(uint32_t v) { return (double)v * (360.0 / 4294967296.0) - 90.0; }
static inline double au_lon_deg(uint32_t v) { return (double)(int32_t)v * (360.0 / 4294967296.0); }

/* ---- what a pass gathers ------------------------------------------------------------------------ */

typedef struct {
    char label[V2_LABEL_MAX + 1];
    uint64_t subject;
    uint64_t from;              /* who filed or last changed it */
    char rules[5], aircraft[65], dep[9], dest[9], alt[17], etd[9], tas[9];
    char *route;
    char *remarks;
    uint8_t digest[32];         /* of what a printed strip shows (stripsvc.c) */
} au_plan;

typedef struct {
    uint64_t id;
    char label[V2_LABEL_MAX + 1];
    char tid[17];               /* the track id clients show: the session in hex */
    uint32_t slot;
    nas_auto_trk t;
    int ground, modec;
    int alt_cm;                 /* geometric altitude */
    double hdg;                 /* degrees true */
    uint16_t squawk;
    int tracked;                /* k holds a track */
    v2s_track_info k;
    int owner_ti;               /* the owner's TCP in the ARTCC at hand (-1 none) */
    double dist;                /* ATPA: distance from the threshold */
    const au_plan *plan;
    char aircraft[65];          /* the type it connected with */
    uint32_t air_ms;            /* last seen airborne (network ms; 0 never) */
} au_tgt;

typedef struct {
    uint64_t id;
    char callsign[V2_LABEL_MAX + 1];
    uint32_t freq_hz;
    int controls;               /* a controller (not an observer) */
} au_ctl;

typedef struct {
    uint64_t session;
    char artcc[NAS_ID_MAX + 1];
    nas_posrec r;
} au_pos;

/* Clear passes of an alert that is no longer found (by record kind). */
typedef struct {
    uint8_t kind;
    char fac[NAS_ID_MAX + 1];
    char key[65];
    int clear;
} au_ca;

typedef struct {
    uint64_t id;
    uint8_t airborne;
    uint32_t air_ms;            /* last seen airborne (network ms) */
} au_seen;

typedef struct {               /* a plan elsewhere (an edge's), from its broadcasts */
    uint64_t subject;
    long long seen_ms;
    uint8_t *msg;
    size_t len;
} au_rplan;

struct v2s_auto;

typedef struct {
    struct v2s_auto *au;        /* NULL: the server stopped */
    char artcc[NAS_ID_MAX + 1];
    long long sent_ms;
} au_claim;

typedef struct {
    char id[NAS_ID_MAX + 1];
    uint16_t holder;            /* the other edge, from the authority */
    int held;                   /* all-in-one: always */
    long long term;
    long long until_ms;         /* wall: stop writing then */
    long long next_try_ms;
    long long settle_ms;        /* wall: write from then */
    au_claim *pending;
    long long next_ca_ms;       /* ERAM: the next conflict alert pass (wall) */
} au_lease;

/* A computer id whose plan is gone, kept a while (eramauto.c). */
typedef struct {
    char artcc[NAS_ID_MAX + 1];
    char label[V2_LABEL_MAX + 1];
    uint32_t since_ms;          /* network ms the plan was last seen */
} au_cidhold;

/* A surface track the facility had in the last pass (towauto.c). */
typedef struct {
    char fac[NAS_ID_MAX + 1];
    int sys;                    /* 0 ASDE-X, 1 SAID */
    uint64_t session;
    char id[17];                /* the track id: the session in hex ("" nothing to coast) */
    nas_sl_coast snap;
    uint8_t seen, departed;
} au_surf;

/* A strips facility's staffing (stripsvc.c). */
typedef struct {
    char fac[NAS_ID_MAX + 1];
    int staffed;
    uint32_t left_ms;           /* network ms the last controller left (staffed 0) */
    int closed;                 /* its bays were cleared since */
} au_stripfac;

typedef struct v2s_auto {
    v2srv *v;
    long long next_ms;
    int lease_mode;
    uint64_t lease_session;
    au_lease *ls;
    size_t nls, capls;
    au_ca *ca;
    size_t nca, capca;
    au_seen *seen;
    size_t nseen, capseen;
    au_rplan *rp;
    size_t nrp, caprp;
    au_cidhold *ch;
    size_t nch, capch;
    au_surf *sf;
    size_t nsf, capsf;
    au_stripfac *stf;
    size_t nstf, capstf;
    au_cidhold *sg;             /* strip memories of plans that are gone (artcc: the facility) */
    size_t nsg, capsg;
    /* the pass */
    au_tgt *tg;
    size_t ntg, captg;
    au_plan *pl;
    size_t npl, cappl;
    au_ctl *ctl;
    size_t nctl, capctl;
    au_pos *pos;
    size_t npos, cappos;
    uint32_t now;               /* network ms */
    int budget;
} v2s_auto;

/* Keys of records, copied (the store changes as records go). */
typedef struct {
    char (*k)[65];
    size_t n, cap;
} keys;

/* ---- helpers (atcauto.c) -------------------------------------------------------------------------- */

v2s_auto *au_of(v2srv *v);
const v2s_fmodel *au_model(v2srv *v);
void au_cpy(char *dst, size_t cap, const char *src);
void au_cpy_slice(char *dst, size_t cap, slice s);
int au_grow(void **p, size_t *cap, size_t n, size_t size);

/* Records: read any; write and delete as the server, within the pass's
 * budget (an identical write is free). */
int au_rec_get(v2srv *v, const char *fac, uint8_t kind, const char *key, slice *val);
int au_put_rec(v2s_auto *u, const char *fac, uint8_t kind, const char *key, uint64_t subject, const buf *b);
void au_del_rec(v2s_auto *u, const char *fac, uint8_t kind, const char *key);
void au_keys_add(keys *s, const char *key);
void au_keys_del(v2s_auto *u, const char *fac, uint8_t kind, keys *s);
/* The keys of every record of a kind at a facility (caller frees s->k). */
void au_keys_of(v2s_auto *u, const char *fac, uint8_t kind, keys *s);
/* A callsign's NAS_TRACK as clients fold it; written as the server into
 * the ARTCC's copy. */
int au_trk_get(v2srv *v, const char *artcc, const char *label, nas_trackrec *out);
int au_trk_put(v2s_auto *u, const char *artcc, const char *label, uint64_t subject, nas_trackrec *r);

/* Alert clear counts. */
au_ca *au_ca_count(v2s_auto *u, uint8_t kind, const char *fac, const char *key, int add);
void au_ca_forget(v2s_auto *u, au_ca *c);

/* Who works what. */
const au_pos *au_posrec_of(const v2s_auto *u, uint64_t s);
const au_ctl *au_ctl_of(const v2s_auto *u, uint64_t s);
const nas_pos *au_pos_of(const v2s_auto *u, const nas_artcc *a, uint64_t s, uint64_t target, const char *hint);
int au_tcp_of(const nas_artcc *a, const nas_pos *p);
int au_pos_works(const nas_pr_pos *p);
/* Gather controllers and POSITION records now (outside a pass). */
void au_gather_ctls(v2s_auto *u);
void au_gather_pos(v2s_auto *u);

const au_plan *au_plan_by_label(const v2s_auto *u, const char *label);
au_tgt *au_tgt_by_id(v2s_auto *u, uint64_t id);
au_tgt *au_tgt_by_tid(v2s_auto *u, const char *tid);
au_tgt *au_tgt_by_label(v2s_auto *u, const char *label);
int au_owned(const au_tgt *t);
int au_associated(const au_tgt *t);
int au_owned_in(const nas_artcc *a, const au_tgt *t, int sf);
int au_same_airport(const v2s_fmodel *md, const char *x, const char *y);
int au_network_vfr(const au_plan *p);
int au_plan_activated(v2s_auto *u, const char *artcc, const au_tgt *t, const au_plan *p);
uint64_t au_acting_for(const v2s_auto *u, const au_tgt *t);
void au_code_text(uint16_t code, char out[8]);
/* Is the ARTCC's automation run here (the lease held and settled)? */
int au_runs_artcc(v2s_auto *u, const char *artcc);
au_lease *au_lease_of(v2s_auto *u, const char *artcc);
/* The altitude a flight is assigned, in feet (the track's final altitude,
 * else its plan's; 0 none). */
uint32_t au_assigned_ft(const au_tgt *t);

/* A shared track changed (track.c: here or from another edge). */
void v2s_auto_track(v2srv *v, uint64_t target, uint64_t writer, const v2s_track_info *before,
                    const v2s_track_info *after);

/* ---- ERAM (eramauto.c) ---------------------------------------------------------------------------- */

void au_eram_run(v2s_auto *u, const nas_artcc *a);
/* Do the ARTCC's controllers work with a plan (it gets a computer id)? */
int au_plan_in_scope(v2s_auto *u, const nas_artcc *a, const au_plan *p);
/* A tracked target left the network (from the leave hook). */
void au_eram_left(v2s_auto *u, const nas_artcc *a, uint64_t session, const char *label, const v2_motion *m,
                  const v2s_track_info *k);
/* What a change of a shared track implies for the NAS data of the ARTCCs
 * run here (before and after: the track as it was and is; writer: who
 * changed it). */
void au_track_changed(v2s_auto *u, uint64_t target, uint64_t writer, const v2s_track_info *before,
                      const v2s_track_info *after);

/* ---- surface (towauto.c) -------------------------------------------------------------------------- */

void au_tower_run(v2s_auto *u, const nas_artcc *a);
void au_tower_forget(v2s_auto *u, const char *artcc);

/* ---- strips and TDLS (stripsvc.c) ----------------------------------------------------------------- */

void au_strips_run(v2s_auto *u, const nas_artcc *a);

#endif
