/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A taxi instruction put together by clicking on the map: each click is a
 * place on a taxiway or runway, or a stand, and the names between the last one
 * and that are found by the shortest way, along runways only when there is no
 * other. A taxiway that is clicked before the runway it leads onto is where to
 * enter that. The result is a command line, "taxi k a 28r hs 01"; whether an
 * aircraft can go that way is up to sbx_route_plan (sweatbox/sim.h). PURE.
 */
#ifndef OPENFSD_GUI_SBXROUTE_H
#define OPENFSD_GUI_SBXROUTE_H

#include "sweatbox/apt.h"

typedef struct sbr sbr;
sbr *sbr_new(const sbx_apt *a); /* the ways of an airport; it is not needed afterwards. NULL: no memory */
void sbr_free(sbr *g);

#define SBR_CLICKS 24
#define SBR_HOLDS 9
#define SBR_NAMES 32
typedef struct {
    sbx_pt from;              /* the aircraft */
    char on[SBX_NAME_MAX + 1]; /* what it is on, "" not known */
    struct {
        int surface;
        sbx_pt at;
    } click[SBR_CLICKS];
    int nclick;
    char head[200];           /* names written by hand that the clicks go on from, "" */
    char hold[SBR_HOLDS][SBX_NAME_MAX + 1];
    int nhold;
    char line[320];           /* "taxi ..." as it is now */
} sbr_route;

/* Begin at an aircraft. line: what is in the command line already ("taxi k "). */
void sbr_begin(sbr_route *r, sbx_pt from, const char *on, const char *line);
/* The next place. A runway or a stand is where it goes to: another click after
 * it takes its place. 0; or -1: nothing changed, there is no way there. */
int sbr_click(const sbr *g, sbr_route *r, int surface, sbx_pt at);
void sbr_undo(const sbr *g, sbr_route *r);          /* the last click */
int sbr_hold(const sbr *g, sbr_route *r, const char *name); /* hold short of it, or not after all. -1: too many */

/* Where a way crosses runways, in its order, but not `not` (the one it goes to). */
typedef struct {
    char name[SBX_NAME_MAX + 1];
    sbx_pt at;
} sbr_cross;
size_t sbr_crossings(const sbx_apt *a, const sbx_pt *pt, size_t n, const char *not, sbr_cross *out, size_t cap);

#endif
