/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Callsign aliases for one FSD client (docs/link.md, "Callsign aliases").
 *
 * FSD names everyone by callsign and clients assume callsigns are unique;
 * v2 labels are not. The link keeps, for its one client, a table of the
 * sessions the client knows and the name it knows each by:
 *
 *   - a label nobody else in the table uses is shown as it is;
 *   - a duplicate gets <label>_<n> (n = 2, 3, ...), cut so the whole name
 *     stays within the FSD callsign rule (2..10 of A-Z 0-9 - _), the same
 *     form openfsd's plaintext listener uses for server-side aliases;
 *   - the client's own callsign is always its own: another session with the
 *     same label gets an alias;
 *   - a name is stable: a session keeps it while it is in view, and for
 *     known_ms after it leaves (it gets the same name back if it returns);
 *   - a released name is held for hold_ms before another session may take
 *     it, so the client has dropped the old aircraft (it was sent #DP/#DA)
 *     before a different one appears under that name.
 *
 * Sessions enter the table from a bind (in view), from a label search
 * (addressed by the client but out of view) or when a message arrives from
 * a session never seen (named by a placeholder, see lnk_alias_stranger).
 * No I/O; time is passed in (ms, any monotonic clock).
 */
#ifndef OPENFSD_LINK_ALIAS_H
#define OPENFSD_LINK_ALIAS_H

#include <stddef.h>
#include <stdint.h>

#include "core/slice.h"

#define LNK_NAME_MAX 10u

enum { LA_VIEW = 1, LA_KNOWN = 2 };

typedef struct {
    uint64_t session;
    char label[LNK_NAME_MAX + 1]; /* the v2 label */
    char name[LNK_NAME_MAX + 1];  /* what the FSD client calls it; "" = none (lost to another session) */
    uint8_t state;                /* LA_VIEW, LA_KNOWN */
    uint8_t kind;                 /* V2_ROLE_* */
    uint32_t since;               /* LA_KNOWN: when it left the view (or was learned) */
} lnk_alias;

typedef struct {
    lnk_alias *e;
    size_t n, cap;
    char own[LNK_NAME_MAX + 1];
    uint64_t own_session;
    uint32_t hold_ms;  /* a released name is held this long from other sessions (60 s) */
    uint32_t known_ms; /* a session out of view keeps its name this long (10 min) */
} lnk_aliases;

void lnk_alias_init(lnk_aliases *t, uint32_t hold_ms, uint32_t known_ms);
void lnk_alias_free(lnk_aliases *t);
/* The client's own callsign and (once known) session. */
void lnk_alias_set_own(lnk_aliases *t, const char *callsign, uint64_t session);

/* Results of lnk_alias_bind. */
enum {
    LA_SAME = 0,    /* already in view under this name: nothing to tell the client */
    LA_NEW = 1,     /* new to the client (or back in view): announce it */
    LA_RENAMED = 2, /* its label changed: *old_name (if set) leaves, the new name enters */
    LA_FAIL = -1    /* no valid name (out of memory, or no free suffix) */
};

/* A session is in view with this label. *name is set to its name. */
int lnk_alias_bind(lnk_aliases *t, uint64_t session, slice label, uint8_t kind, uint32_t now, const char **name,
                   char old_name[LNK_NAME_MAX + 1]);
/* It left the view: its name is kept (LA_KNOWN). */
void lnk_alias_unbind(lnk_aliases *t, uint64_t session, uint32_t now);
/* Learned from a label search: known by this label, not in view. Returns
 * its name or NULL. */
const char *lnk_alias_learn(lnk_aliases *t, uint64_t session, slice label, uint8_t kind, uint32_t now);
/* A session never seen sent something: name it by a placeholder built from
 * its id ("X" and hex digits), unique in the table. Returns the name. */
const char *lnk_alias_stranger(lnk_aliases *t, uint64_t session, uint32_t now);

/* Name -> session (the own callsign included). 0 and *session, or -1. */
int lnk_alias_session(const lnk_aliases *t, slice name, uint64_t *session);
/* Session -> name, NULL if the client has no name for it. */
const char *lnk_alias_name(const lnk_aliases *t, uint64_t session);
lnk_alias *lnk_alias_find(lnk_aliases *t, uint64_t session);

/* Forget out-of-view sessions older than known_ms. */
void lnk_alias_expire(lnk_aliases *t, uint32_t now);
/* In-view entries, for walking (index < t->n). */

/* The alias form, for tests: label with suffix k (k >= 2), within the rule.
 * Returns the length written to out (NUL-terminated), 0 if impossible. */
size_t lnk_alias_form(const char *label, unsigned k, char out[LNK_NAME_MAX + 1]);

#endif
