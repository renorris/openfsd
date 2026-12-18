/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: facility data and the facility automation (facfiles.c,
 * atcauto.c). Loop thread, except the jobs' run functions. */
#ifndef OPENFSD_V2SRV_FAC_H
#define OPENFSD_V2SRV_FAC_H

#include <stddef.h>
#include <stdint.h>

#include "atc/acdata.h"
#include "atc/facility.h"
#include "atc/navdata.h"
#include "atc/surface.h"
#include "v2/msg.h"

struct v2srv;
struct v2s_sess;

#define V2S_FF_PATH 160        /* a file's path in the data directory */
#define V2S_FF_FILES 20000u    /* files served at most */
#define V2S_FF_SIZE (64u << 20) /* the largest file served */

/* One file of the data directory. */
typedef struct {
    char path[V2S_FF_PATH];    /* relative, '/' separated */
    long long size, mtime;
    uint8_t hash[32];          /* SHA-256 */
} v2s_ffile;

/* An ASDE-X facility's surface geometry (runways, taxiways, hold bars). */
typedef struct {
    char artcc[NAS_ID_MAX + 1];
    char fac[NAS_ID_MAX + 1];
    nas_sl_airport *ap;
} v2s_fsurf;

/* The data the automation runs on, parsed from the directory. */
typedef struct {
    nas_artcc *artcc;
    size_t nartcc;
    nas_navdata nav;
    nas_acdata ac;
    v2s_fsurf *surf;
    size_t nsurf;
} v2s_fmodel;

struct v2s_ffetch;             /* a session's file requests (facfiles.c) */
struct v2s_fd_job;
struct v2s_auto;               /* the automation (atcauto.c) */

typedef struct v2s_fac {
    /* the directory */
    struct v2s_fd_job *job;    /* a scan in progress */
    long long next_ms;         /* the next scan (wall ms) */
    v2s_ffile *f;              /* sorted by path */
    size_t nf;
    uint8_t *manifest;
    size_t mlen;
    uint8_t root[32];          /* the manifest's hash */
    v2s_fmodel *m;             /* NULL: no usable data yet */
    uint32_t gen;              /* +1 whenever m changes */
    char err[200];             /* the last problem logged */
    int scans;                 /* scans finished */
    /* sessions fetching files */
    struct v2s_ffetch *fetch;
    size_t nfetch, capfetch;
    /* the automation */
    struct v2s_auto *au;
} v2s_fac;

/* facfiles.c */
void v2s_fac_start(struct v2srv *v);
void v2s_fac_stop(struct v2srv *v);
void v2s_fac_tick(struct v2srv *v);      /* housekeeping: rescans */
void v2s_fac_pump(struct v2srv *v);      /* every pass: serve queued file requests */
void v2s_fac_file_request(struct v2s_sess *s, const v2_file_request *q);
void v2s_fac_sess_free(struct v2s_sess *s);
void v2s_fmodel_free(v2s_fmodel *m);
/* An ARTCC of the model by id (NULL none). */
const nas_artcc *v2s_fac_artcc(const v2s_fmodel *m, const char *id);
/* An ASDE-X facility's surface geometry (NULL: none). */
const nas_sl_airport *v2s_fac_surface(const v2s_fmodel *m, const char *fac);

/* atcauto.c */
void v2s_auto_start(struct v2srv *v);
void v2s_auto_stop(struct v2srv *v);
void v2s_auto_model(struct v2srv *v);    /* the data changed */
void v2s_auto_poll(struct v2srv *v);     /* run what is due (every loop pass) */
/* Does the automation run the facility here (writes of its kinds from
 * clients are refused)? */
int v2s_auto_owns(struct v2srv *v, const char *facility, uint8_t kind);
/* Files, ARTCCs, ARTCCs run here. */
void v2s_fac_stats(struct v2srv *v, size_t *files, size_t *artccs, size_t *running);
/* A flight plan from another edge (FLIGHT_PLAN as it came, encoded p/n). */
void v2s_auto_plan_remote(struct v2srv *v, const v2_msg *m, const uint8_t *p, size_t n);
/* Ask every other edge for its flight plans (a new lease holder). */
void v2s_auto_ask_plans(struct v2srv *v);

/* A session's POSITION record changed (old to now): the tracks of the
 * positions it left go to whoever else works them. */
void v2s_auto_position(struct v2srv *v, const char *artcc, uint64_t session, slice old, slice now);

/* A plan kept for a callsign became its pilot's (stripsvc.c): the
 * records about it follow it. */
void v2s_auto_plan_attached(struct v2srv *v, uint64_t kept, uint64_t session);

/* Kept plans' codes (eramauto.c): the codes the ARTCCs' plans hold but
 * label's (a 4096-bit set, returns label's code or V2_CODE_NONE),
 * and a code a controller (by) got for a plan of
 * an aircraft not connected. */
uint16_t v2s_auto_codes_held(struct v2srv *v, const char *label, unsigned char used[4096 / 8]);
const char *v2s_auto_code_artcc(struct v2srv *v, uint64_t by, const char *label, uint16_t *holder);
int v2s_auto_plan_code(struct v2srv *v, const char *artcc, uint64_t by, const char *callsign, const char *label,
                       uint16_t code);

#endif
