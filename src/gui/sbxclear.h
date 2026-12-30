/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The IFR clearance of an aircraft as a form: a few short texts and choices, in the order in which a clearance is spoken. What it
 * begins with, the one command that is made of it ("clr sid lumi1a cvia 10000 sq 4321"), what the aircraft will do, and how that is
 * read back. An empty field was not said: it stays as it is filed or published. PURE: no window, no I/O.
 *
 * What a clearance is, and its words: sweatbox/clearance.h. */
#ifndef OPENFSD_GUI_SBXCLEAR_H
#define OPENFSD_GUI_SBXCLEAR_H

#include <stddef.h>

#include "sweatbox/clearance.h"
#include "sweatbox/navdata.h"
#include "v2/sweatbox.h"

/* The fields, in the order in which Tab goes through them. */
enum { SCL_TO = 0,           /* the clearance limit, "": its destination */
       SCL_UNTIL,            /* expect further clearance: only with a limit before that */
       SCL_RUNWAY,
       SCL_DEPARTURE,        /* a SID, a heading or a fix, see `by` */
       SCL_ROUTE,
       SCL_ALTITUDE, SCL_SQUAWK, SCL_EXPECT, SCL_MINUTES, SCL_FREQUENCY,
       SCL_NO_ALTS, SCL_NO_SPEEDS, /* where restrictions of the SID are cancelled: "all", or fixes */
       SCL_FIELDS };

enum { SCL_NOT_SAID = -1,    /* no SID is known, and nothing was chosen */
       SCL_SID = 0,
       SCL_VECTORS,          /* the field: "" radar vectors, "RWY" runway heading, "270", "270L" */
       SCL_DIRECT };         /* the field: a fix; "" its own navigation */
enum { SCL_VIA = 0, SCL_MAINTAIN, SCL_UNRESTRICTED }; /* SCL_NOT_SAID: the first with a SID, else the second */

typedef struct {
    char to[12], until[6], runway[5], departure[3][16], route[SBX_CLR_ROUTE_MAX + 1u], altitude[12], squawk[6], expect[12], minutes[4], frequency[9],
        no_alts[48], no_speeds[48];
    int by;                  /* SCL_SID ..: which of `departure` counts */
    int up;                  /* SCL_VIA .., SCL_NOT_SAID */
} scl_form;

/* The text of a field, and its size. */
char *scl_text(scl_form *f, int field, size_t *cap);

/* The aircraft that it is for. */
typedef struct {
    const v2_sbx_aircraft *a;
    const v2_sbx_fms *f;     /* its plan, NULL */
    const char *here;        /* the airport it belongs to */
    const sbx_nav *set;      /* the navigation data of the session, NULL: none */
    int no_data;             /* the session has none at all: the aircraft cannot fly a SID */
    int trans_ft;            /* the transition altitude, 0: not known */
} scl_seen;

/* Can it get one? 0: it flies by VFR, it has landed, or the server is older. */
int scl_may(const v2_sbx_aircraft *a);
/* Has one of them an IFR clearance? A session that only trains a tower gives none, and is not told about it. */
int scl_used(const v2_sbx_aircraft *a, size_t n);
const char *scl_runway(const scl_form *f, const scl_seen *s); /* the one it departs from: in the form, or its own, "" */
const char *scl_airport(const scl_seen *s);           /* that it departs from */
/* What a form begins with: what it is cleared for already, else its SID, and the squawk code and altitude that a controller has entered for
 * it in their own client. */
void scl_of(const scl_seen *s, scl_form *out);
int scl_same(const scl_form *a, const scl_form *b);
/* The fields that nobody has changed since `was` become as they are now, `is`. */
void scl_follow(scl_form *f, const scl_form *was, const scl_form *is);
int scl_by(const scl_form *f);                        /* how it departs, also when only the field says so: SCL_* */
int scl_up(const scl_form *f);                        /* SCL_*: "via SID" only with one */

enum { SCL_OK = 0, SCL_NOTHING /* it is cleared for that already */, SCL_WRONG /* a field is no part of a clearance */ };
/* The command. The first one says all of it, "clr rte filed" when that is all; later ones only what is another. was: what it began with.
 * says: what is cleared with it, for scl_reads and so on. bad: with SCL_WRONG why, and *field where. */
int scl_line(const scl_form *f, const scl_form *was, const scl_seen *s, char *out, size_t cap, sbx_clearance *says, sbx_clr_bad *bad, int *field);

/* What the aircraft does then, in a line or two. "" nothing is known of that. */
void scl_does(const scl_form *f, const scl_seen *s, char *out, size_t cap);
/* What a controller entered in their client and is not in the form: "squawk 4322, 6000 ft"; "" it agrees. take: and into the form with it. */
void scl_differs(const scl_form *f, const scl_seen *s, char *out, size_t cap);
void scl_take(scl_form *f, const scl_seen *s);

/* The next altitude up (by > 0) or down. */
void scl_step(scl_form *f, const scl_seen *s, int by);

#endif
