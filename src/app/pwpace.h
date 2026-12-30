/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* How long the check of a password takes when there is nothing to check
 * (docs/crypto.md, "Passwords").
 *
 * bcrypt takes 40 to 60 ms. A refusal can do without it: there is no such
 * account, or the password is known to be wrong (pwmem.h). But whoever is told
 * sooner, or finds that others had to wait less, learns which accounts there
 * are. So such a refusal stays on its thread as long as a check would have
 * taken, asleep: from the same beginning, for a time drawn from what the last
 * real ones took. That follows how fast the machine is at the moment.
 *
 * What the last ones took has to be known for that. When it is not, or not any
 * more, the caller runs a bcrypt for nothing, as every such refusal once did,
 * and that is measured. However many refusals there are, this comes to
 * one in PWPACE_FRESH_US.
 *
 * Thread-safe; no lock is held while anybody sleeps.
 */
#ifndef OPENFSD_APP_PWPACE_H
#define OPENFSD_APP_PWPACE_H

#define PWPACE_KEPT 8u /* checks: few, so that they are soon others when the load is another */
/* The newest is no older than this, or the next refusal takes a bcrypt. */
#define PWPACE_FRESH_US 10000000LL
/* Nothing is drawn from what is older than this. Of the rest there have to be
 * PWPACE_ENOUGH: with one alone, all refusals would take the same time to the
 * microsecond, and no real check does. */
#define PWPACE_OLD_US 60000000LL
#define PWPACE_ENOUGH 4u
#define PWPACE_MAX_US 1000000LL /* nobody sleeps for longer */
#define PWPACE_SPIN_US 300LL     /* at the end of a sleep, awake: under 1 % of a bcrypt's CPU */

typedef struct pwpace pwpace;

/* The clock (monotonic), the sleep, and the wait that is awake, for tests. */
typedef struct {
    long long (*now_us)(void *ud);
    void (*sleep_us)(void *ud, long long us);
    void (*spin_us)(void *ud, long long us);
    void *ud;
} pwpace_clock;

/* c NULL: the system's. NULL: out of memory. */
pwpace *pwpace_new(const pwpace_clock *c);
/* No thread may still use it. */
void pwpace_free(pwpace *p);
/* The server stops: whoever sleeps wakes within PWPACE_SLICE_US, and nobody
 * sleeps any more. Any thread. */
void pwpace_stop(pwpace *p);
#define PWPACE_SLICE_US 20000LL

/* Every check, right at its beginning. p may be NULL in all of these. */
long long pwpace_begin(pwpace *p);
/* At its end, if it took one bcrypt of the usual cost. */
void pwpace_took(pwpace *p, long long begin);
/* At its end, if it took none and refuses. 0: it has now taken as long as one
 * with a bcrypt. -1: nobody knows how long that is (or p is NULL): run one, and
 * then pwpace_took. */
int pwpace_wait(pwpace *p, long long begin);
typedef struct {
    unsigned long long sleeps, bcrypts; /* pwpace_wait gave 0, -1 */
} pwpace_stats;
void pwpace_get_stats(pwpace *p, pwpace_stats *out);

#endif
