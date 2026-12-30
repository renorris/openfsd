/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* How long the check of a password takes when there is nothing to check. See
 * pwpace.h. */
#include "app/pwpace.h"

#include <stdint.h>
#include <stdlib.h>

#include "crypto/crypto.h"
#include "net/loop.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */

typedef struct {
    long long took, ended; /* us */
} sample;

struct pwpace {
    pwpace_clock c;
    mutex_t mu; /* what follows */
    sample last[PWPACE_KEPT]; /* the newest is before next */
    unsigned n, next;
    int stopped;
    pwpace_stats st;
};

static long long system_now(void *ud)
{
    (void)ud;
    return loop_now_us();
}

static void system_sleep(void *ud, long long us)
{
    (void)ud;
    thread_sleep_us(us);
}

static void system_spin(void *ud, long long us)
{
    long long end = loop_now_us() + us;
    (void)ud;
    while (loop_now_us() < end)
        ;
}

pwpace *pwpace_new(const pwpace_clock *c)
{
    static const pwpace_clock SYSTEM = {system_now, system_sleep, system_spin, NULL};
    pwpace *p = calloc(1, sizeof *p);
    if (p == NULL)
        return NULL;
    p->c = c != NULL ? *c : SYSTEM;
    mutex_init(&p->mu);
    return p;
}

void pwpace_free(pwpace *p)
{
    if (p == NULL)
        return;
    mutex_destroy(&p->mu);
    free(p);
}

void pwpace_stop(pwpace *p)
{
    if (p == NULL)
        return;
    mutex_lock(&p->mu);
    p->stopped = 1;
    mutex_unlock(&p->mu);
}

long long pwpace_begin(pwpace *p) { return p != NULL ? p->c.now_us(p->c.ud) : 0; }

/* The i-th newest. */
static const sample *kept(const pwpace *p, unsigned i) { return &p->last[(p->next + PWPACE_KEPT - 1u - i) % PWPACE_KEPT]; }

/* With the lock, before a check that took so long is kept. The machine has more to
 * do than it had, or less, when a check took about twice as long as any that is
 * kept, or half as long. Or when this one and the one before it were both clearly
 * beyond all others: one alone may be chance. Then the others say nothing any
 * more. That costs a few bcrypts for nothing, no more. */
static void forget(pwpace *p, long long took)
{
    long long prev, least, most, lo, hi; /* lo, hi: without the newest */
    unsigned i;
    if (p->n == 0)
        return;
    prev = kept(p, 0)->took;
    lo = PWPACE_MAX_US * 1000;
    hi = 0;
    for (i = 1; i < p->n; i++) {
        long long t = kept(p, i)->took;
        lo = t < lo ? t : lo;
        hi = t > hi ? t : hi;
    }
    least = prev < lo ? prev : lo;
    most = prev > hi ? prev : hi;
    if (took * 5 > most * 9 || took * 9 < least * 5)
        p->n = 0;
    else if (p->n >= PWPACE_ENOUGH && ((took * 10 > hi * 11 && prev * 10 > hi * 11) || (took * 11 < lo * 10 && prev * 11 < lo * 10)))
        p->n = 1;
}

void pwpace_took(pwpace *p, long long begin)
{
    sample *s;
    long long now;
    if (p == NULL)
        return;
    now = p->c.now_us(p->c.ud);
    mutex_lock(&p->mu);
    forget(p, now - begin);
    s = &p->last[p->next];
    s->took = now - begin;
    s->ended = now;
    p->next = (p->next + 1u) % PWPACE_KEPT;
    if (p->n < PWPACE_KEPT)
        p->n++;
    mutex_unlock(&p->mu);
}

/* With the lock. How long a check takes now, or -1.
 *
 * One of the last, whole: so the slow ones come as often as they do. Then a
 * little more or less, by a part of how far two others are apart: a time that is
 * exactly that of a check before would stand out to somebody who made that check
 * too. But never less than the shortest took, which no real one does. */
static long long draw(const pwpace *p, long long now)
{
    long long of[PWPACE_KEPT], least = PWPACE_MAX_US, d;
    uint32_t r[4];
    unsigned i, n = 0;
    for (i = 0; i < p->n; i++) { /* the newest first */
        const sample *s = kept(p, i);
        if (now - s->ended >= (i == 0 ? PWPACE_FRESH_US : PWPACE_OLD_US))
            break;
        of[n++] = s->took;
        if (s->took < least)
            least = s->took;
    }
    if (n < PWPACE_ENOUGH || crypto_random(r, sizeof r) != 0)
        return -1;
    d = of[r[0] % n] + (of[r[1] % n] - of[r[2] % n]) * (long long)(r[3] % 1024u) / 2048;
    if (d < least)
        d = 2 * least - d;
    return d < PWPACE_MAX_US ? d : PWPACE_MAX_US;
}

int pwpace_wait(pwpace *p, long long begin)
{
    long long now, d, left;
    int stopped;
    if (p == NULL)
        return -1;
    now = p->c.now_us(p->c.ud);
    mutex_lock(&p->mu);
    stopped = p->stopped;
    d = stopped ? 0 : draw(p, now);
    if (d < 0)
        p->st.bcrypts++;
    else
        p->st.sleeps++;
    mutex_unlock(&p->mu);
    if (d < 0)
        return -1;
    /* Ever shorter sleeps, as each wakes a little late, by 0.1 ms or more: enough
     * to be found in some hundred attempts. So the very end is not slept. */
    while (!stopped && (left = begin + d - p->c.now_us(p->c.ud)) > 0) {
        if (left <= PWPACE_SPIN_US) {
            p->c.spin_us(p->c.ud, left);
            continue;
        }
        left -= PWPACE_SPIN_US;
        if (left > 1000)
            left /= 2;
        p->c.sleep_us(p->c.ud, left < PWPACE_SLICE_US ? left : PWPACE_SLICE_US);
        mutex_lock(&p->mu);
        stopped = p->stopped;
        mutex_unlock(&p->mu);
    }
    return 0;
}

void pwpace_get_stats(pwpace *p, pwpace_stats *out)
{
    mutex_lock(&p->mu);
    *out = p->st;
    mutex_unlock(&p->mu);
}
