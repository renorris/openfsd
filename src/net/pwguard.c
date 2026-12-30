/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Who may try a password now (pwguard.h).
 *
 * Every limit is one number: until when the attempts so far are paid for. An
 * attempt that takes from a limit moves it on by what one costs; it is used up
 * when that is further ahead than the burst allows; an entry whose time has
 * passed owes nothing and is as good as none. So nothing has to be refilled,
 * and an idle server has nothing to do.
 */
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "text/server.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "net/pwguard.h"
#include "net/sock.h"

/* ---- small tables: one 64-bit cell for each key ----------------------------- */

/* A cell is 40 bits of the key's hash and 24 of a time, in the table's own unit;
 * times are compared around the wrap, and one further ahead than `window` is
 * long past. Sets of eight; a set where all cells still owe something doubles
 * the table, and at its bound forgets the one that owes least for a new one. To
 * push out an account under attack, which owes the most there is, all others of
 * its set would have to owe as much; which set that is, only the key tells. */
#define SET 8u
#define TIME_BITS 24
#define TIME_MASK 0xffffffu

typedef struct {
    uint64_t *c;
    uint32_t n, max;
    uint32_t window;
    uint32_t steps; /* 0, or: the time has so many steps to its unit, and those below one say how readily the cell is given up */
} cells;

static uint64_t tag_of(uint64_t h) { return (h >> TIME_BITS) | 1u; }

static uint32_t cell_owes(const cells *t, uint64_t v, uint32_t now)
{
    uint32_t ahead = ((uint32_t)v - now) & TIME_MASK;
    return v == 0 || ahead > t->window ? 0 : ahead;
}

/* Who goes first when a set is full: whoever has least here. 0: owes nothing. */
static uint32_t cell_keep(const cells *t, uint32_t owes)
{
    return t->steps == 0 || owes == 0 ? owes : ((t->steps - 1u - owes % t->steps) << TIME_BITS | owes / t->steps) + 1u;
}

static uint64_t cell_make(uint64_t tag, uint32_t now, uint32_t owes)
{
    return tag << TIME_BITS | ((now + owes) & TIME_MASK);
}

static uint64_t *cell_set(const cells *t, uint64_t tag) { return t->c + (((uint32_t)(tag >> 1) & (t->n / SET - 1u)) * SET); }

/* What the key with this hash owes. */
static uint32_t cells_owe(const cells *t, uint64_t h, uint32_t now)
{
    uint64_t tag = tag_of(h), *s;
    unsigned i;
    if (t->n == 0)
        return 0;
    s = cell_set(t, tag);
    for (i = 0; i < SET; i++)
        if (s[i] >> TIME_BITS == tag)
            return cell_owes(t, s[i], now);
    return 0;
}

static int cells_resize(cells *t, uint32_t n, uint32_t now);

/* From now on the key owes this much. */
static void cells_put(cells *t, uint64_t tag, uint32_t now, uint32_t owes)
{
    uint64_t *s, *to = NULL;
    uint32_t least = UINT32_MAX;
    unsigned i;
    if (t->n == 0 && (owes == 0 || cells_resize(t, SET, now) != 0))
        return;
    s = cell_set(t, tag);
    for (i = 0; i < SET; i++) {
        uint32_t o = cell_keep(t, cell_owes(t, s[i], now));
        if (s[i] >> TIME_BITS == tag) {
            s[i] = owes ? cell_make(tag, now, owes) : 0;
            return;
        }
        if (o < least) {
            least = o;
            to = &s[i];
        }
    }
    if (owes == 0)
        return;
    if (least > 0 && t->n < t->max && cells_resize(t, t->n * 2u, now) == 0) {
        cells_put(t, tag, now, owes);
        return;
    }
    if (t->steps != 0 && cell_keep(t, owes) < least)
        return; /* the new one is the first to go */
    *to = cell_make(tag, now, owes);
}

static int cells_resize(cells *t, uint32_t n, uint32_t now)
{
    cells nt = *t;
    uint32_t i;
    nt.c = calloc(n, sizeof *nt.c);
    if (nt.c == NULL)
        return -1;
    nt.n = n;
    for (i = 0; i < t->n; i++) {
        uint32_t o = cell_keep(t, cell_owes(t, t->c[i], now)), least = UINT32_MAX;
        uint64_t *s, *to = NULL;
        unsigned k;
        if (o == 0)
            continue;
        s = cell_set(&nt, t->c[i] >> TIME_BITS);
        for (k = 0; k < SET; k++) {
            uint32_t l = cell_keep(t, cell_owes(t, s[k], now));
            if (l < least) {
                least = l;
                to = &s[k];
            }
        }
        if (least < o) /* a smaller table: those that owe most stay */
            *to = t->c[i];
    }
    free(t->c);
    t->c = nt.c;
    t->n = n;
    return 0;
}

static void cells_sweep(cells *t, uint32_t now)
{
    uint32_t i, live = 0, n = t->n;
    for (i = 0; i < t->n; i++) {
        if (cell_owes(t, t->c[i], now) == 0)
            t->c[i] = 0;
        else
            live++;
    }
    if (live == 0) {
        free(t->c);
        t->c = NULL;
        t->n = 0;
        return;
    }
    while (n > SET && live < n / 8u)
        n /= 2u;
    if (n != t->n)
        (void)cells_resize(t, n, now); /* without memory it stays as it is */
}

/* ---- the guard -------------------------------------------------------------- */

typedef struct {
    uint64_t h;
    uint32_t last_min; /* the last login from there */
} known_place;

typedef struct {
    uint32_t cid; /* 0: free */
    /* what it made known to pwg_seen: */
    uint16_t day; /* the day it last did, */
    uint8_t made; /* how many that day, */
    uint8_t many; /* and lately: less by SEEN_LESS each day */
    known_place p[PWG_KNOWN_PLACES];
} known_acct;

/* What an attempt took at its address (pwg_try.way). The first two are the
 * allowances there: see allowance_each. */
enum { WAY_ANY, WAY_FIRST, WAYS, WAY_EXTRA = WAYS, WAY_NONE };

/* An address in one lane, or in place of it a /48, or an account at a known
 * place of its own. */
struct pwg_place {
    pwg_place *next;
    uint64_t h;
    long long paid_us[WAYS]; /* its attempts are paid for until then */
    unsigned extra;          /* attempts beyond that (PWG_EXTRA_S) */
    long long extra_until_us;
    unsigned checking, waiting;
    pwg_try *head, *tail;  /* waiting, the first come first */
    int pumping;
};

typedef struct {
    long long each_us; /* 0: no limit */
    long long burst_us;
    unsigned wait_max;
} lane_cfg;

#define LOGGED 8u /* accounts under attack that the log names in an hour */

struct pwguard {
    uint8_t key[PWG_KEY_LEN];
    int (*token_form)(slice secret);
    int started;
    long long base_ms, now_ms; /* the first time it was given, and the latest */
    lane_cfg lane[PWG_LANES];
    known_acct *acct;
    uint32_t nacct;
    cells pairs;    /* account and new address: see pair_now */
    cells limited;  /* account: seconds */
    cells logins;   /* account: seconds, one for each right login */
    cells seen;     /* address: see seen_add */
    pwg_place **b;
    size_t nb, nplaces, sweep_at;
    long long swept_ms;
    struct {
        int cid;
        long long ms;
    } logged[LOGGED];
    pwg_stats st;
};

#define DAY_MIN 1440u
#define KNOWN_MIN (PWG_KNOWN_DAYS * DAY_MIN)
#define SWEEP_EVERY_MS 600000

/* A cell of `seen` has the minutes until it is forgotten, and in the last three
 * bits, in fours, how many addresses the account that made it had made lately:
 * those of an account that has many are the first to go. */
#define SEEN_STEPS 8u
#define SEEN_MANY(n) ((n) / 4u < SEEN_STEPS ? (n) / 4u : SEEN_STEPS - 1u)
#define SEEN_LESS 4u

/* The cells of `pairs` are kept for a day after the last free attempt and have
 * their number, 1 to 3, in the last two bits: a time in quarters of a minute, of
 * which the clock only uses whole ones. A full set forgets the oldest: to have an
 * address's three back early, somebody must get a check for every cell there is. */
#define PAIR_DAY (DAY_MIN * 4u)
typedef char pwg_free_fits[PWG_FREE <= 3u ? 1 : -1];

pwguard *pwg_new(const uint8_t key[PWG_KEY_LEN])
{
    pwguard *g = calloc(1, sizeof *g);
    int i;
    if (g == NULL)
        return NULL;
    memcpy(g->key, key, sizeof g->key);
    g->pairs.max = PWG_PAIRS_MAX;
    g->pairs.window = PAIR_DAY + PWG_FREE;
    g->limited.max = PWG_LIMITED_MAX;
    g->limited.window = PWG_BURST * PWG_EACH_S;
    g->logins.max = PWG_LOGINS_MAX;
    g->logins.window = PWG_LOGINS;
    g->seen.max = PWG_SEEN_MAX;
    g->seen.window = KNOWN_MIN * SEEN_STEPS + SEEN_STEPS - 1u;
    g->seen.steps = SEEN_STEPS;
    for (i = 0; i < PWG_LANES; i++)
        g->lane[i].wait_max = PWG_WAIT_MAX;
    return g;
}

pwguard *pwg_new_random(void)
{
    uint8_t key[PWG_KEY_LEN];
    if (crypto_random(key, sizeof key) != 0)
        return NULL;
    return pwg_new(key);
}

void pwg_set_token_form(pwguard *g, int (*looks_like_token)(slice secret))
{
    if (g != NULL)
        g->token_form = looks_like_token;
}

int pwg_is_token(const pwguard *g, const char *p, size_t n)
{
    return g != NULL && g->token_form != NULL && g->token_form(slice_make(p, n));
}

void pwg_free(pwguard *g)
{
    size_t i;
    if (g == NULL)
        return;
    for (i = 0; i < g->nb; i++) {
        pwg_place *p = g->b[i], *next;
        for (; p; p = next) {
            next = p->next;
            free(p);
        }
    }
    free(g->b);
    free(g->acct);
    free(g->pairs.c);
    free(g->limited.c);
    free(g->logins.c);
    free(g->seen.c);
    free(g);
}

void pwg_set_lane(pwguard *g, int lane, unsigned burst, double per_minute)
{
    lane_cfg *l;
    if (g == NULL || lane < 0 || lane >= PWG_LANES)
        return;
    l = &g->lane[lane];
    l->each_us = burst > 0 && per_minute > 0 ? (long long)(60e6 / per_minute) : 0;
    if (l->each_us < 1 && burst > 0 && per_minute > 0)
        l->each_us = 1;
    l->burst_us = l->each_us * (long long)burst;
}

void pwg_set_waiting(pwguard *g, int lane, unsigned most)
{
    if (g != NULL && lane >= 0 && lane < PWG_LANES)
        g->lane[lane].wait_max = most;
}

/* The guard's own time never goes back: the callers' clocks differ a little. */
static long long at(pwguard *g, long long now_ms)
{
    if (!g->started) {
        g->started = 1;
        g->base_ms = g->now_ms = g->swept_ms = now_ms;
    }
    if (now_ms > g->now_ms)
        g->now_ms = now_ms;
    return g->now_ms;
}

/* From 1, so that 0 is never a time. */
static uint32_t now_min(const pwguard *g) { return (uint32_t)((g->now_ms - g->base_ms) / 60000) + 1u; }
static uint32_t pair_now(const pwguard *g) { return now_min(g) * 4u; }
static uint32_t now_s(const pwguard *g) { return (uint32_t)((g->now_ms - g->base_ms) / 1000) + 1u; }

static uint64_t hash(const pwguard *g, uint8_t what, int cid, const uint8_t *ip, size_t n)
{
    uint8_t m[5 + 64], out[COOKIE_MAC_LEN];
    uint64_t h = 0;
    unsigned i;
    m[0] = what;
    for (i = 0; i < 4; i++)
        m[1 + i] = (uint8_t)((uint32_t)cid >> (8u * i));
    n = n < 64u ? n : 64u;
    if (n)
        memcpy(m + 5, ip, n);
    cookie_mac(out, g->key, m, 5u + n);
    for (i = 0; i < 8; i++)
        h |= (uint64_t)out[i] << (8u * i);
    return h;
}

/* The bytes of an address that count: 4, the first 8 of an IPv6 address (its
 * first 6 are its /48), or the text of whatever else it is. */
static size_t place_bytes(const char *ip, uint8_t out[64], int *v6)
{
    uint8_t a[16];
    int family = sock_ip_bytes(ip, a);
    size_t n;
    *v6 = family == 6;
    if (family != 0) {
        n = family == 4 ? 4u : 8u;
        memcpy(out, a, n);
        return n;
    }
    n = strlen(ip);
    n = n < 64u ? n : 64u;
    memcpy(out, ip, n);
    return n;
}

/* ---- known places ----------------------------------------------------------- */

static uint32_t cid_mix(uint32_t c)
{
    c ^= c >> 16;
    c *= 0x7feb352du;
    c ^= c >> 15;
    return c;
}

static known_acct *acct_set(const pwguard *g, uint32_t cid) { return g->acct + (cid_mix(cid) & (g->nacct / SET - 1u)) * SET; }

static known_acct *acct_find(const pwguard *g, int cid)
{
    known_acct *s;
    unsigned i;
    if (g->nacct == 0 || cid <= 0)
        return NULL;
    s = acct_set(g, (uint32_t)cid);
    for (i = 0; i < SET; i++)
        if (s[i].cid == (uint32_t)cid)
            return &s[i];
    return NULL;
}

/* When it last logged in from anywhere known; 0: never, or too long ago. */
static uint32_t acct_last(const pwguard *g, const known_acct *a)
{
    uint32_t last = 0, now = now_min(g);
    unsigned i;
    if (a->cid != 0)
        for (i = 0; i < PWG_KNOWN_PLACES; i++)
            if (a->p[i].last_min > last && now - a->p[i].last_min < KNOWN_MIN)
                last = a->p[i].last_min;
    return last;
}

static int acct_resize(pwguard *g, uint32_t n);

/* The entry of cid, made if there is none; NULL without memory. A full table
 * forgets the account that has not logged in for the longest time. */
static known_acct *acct_make(pwguard *g, uint32_t cid)
{
    known_acct *s, *to = NULL;
    uint32_t least = UINT32_MAX;
    unsigned i;
    if (g->nacct == 0 && acct_resize(g, SET) != 0)
        return NULL;
    s = acct_set(g, cid);
    for (i = 0; i < SET; i++) {
        uint32_t last = acct_last(g, &s[i]);
        if (s[i].cid == cid)
            return &s[i];
        if (last < least) {
            least = last;
            to = &s[i];
        }
    }
    if (least > 0 && g->nacct < PWG_ACCOUNTS_MAX && acct_resize(g, g->nacct * 2u) == 0)
        return acct_make(g, cid);
    memset(to, 0, sizeof *to);
    to->cid = cid;
    return to;
}

static int acct_resize(pwguard *g, uint32_t n)
{
    known_acct *old = g->acct, *na = calloc(n, sizeof *na);
    uint32_t i, k, was = g->nacct;
    if (na == NULL)
        return -1;
    g->acct = na;
    g->nacct = n;
    for (i = 0; i < was; i++) {
        known_acct *s, *to = NULL;
        uint32_t last = acct_last(g, &old[i]), least = UINT32_MAX;
        if (last == 0)
            continue;
        s = acct_set(g, old[i].cid);
        for (k = 0; k < SET; k++) {
            uint32_t l = acct_last(g, &s[k]);
            if (l < least) {
                least = l;
                to = &s[k];
            }
        }
        if (least < last)
            *to = old[i];
    }
    free(old);
    return 0;
}

static known_place *known_find(const pwguard *g, int cid, uint64_t h)
{
    known_acct *a = acct_find(g, cid);
    unsigned i;
    if (a != NULL)
        for (i = 0; i < PWG_KNOWN_PLACES; i++)
            if (a->p[i].last_min != 0 && a->p[i].h == h && now_min(g) - a->p[i].last_min < KNOWN_MIN)
                return &a->p[i];
    return NULL;
}

static uint32_t seen_now(const pwguard *g) { return now_min(g) * SEEN_STEPS; }

/* a: who logged in there; NULL: another server. */
static void seen_add(pwguard *g, known_acct *a, uint64_t h)
{
    uint32_t owes = cells_owe(&g->seen, h, seen_now(g)), many = 0;
    if (a != NULL) {
        uint16_t today = (uint16_t)(now_min(g) / DAY_MIN);
        uint32_t less = (uint32_t)(uint16_t)(today - a->day) * SEEN_LESS;
        if (less > 0) {
            a->day = today;
            a->made = 0;
            a->many = (uint8_t)(a->many > less ? a->many - less : 0);
        }
        if (owes == 0) {
            if (a->made >= PWG_SEEN_A_DAY)
                return;
            a->made++;
            a->many = (uint8_t)(a->many + (a->many < UINT8_MAX));
        }
        many = SEEN_MANY(a->many);
        if (owes != 0 && owes % SEEN_STEPS < many) /* others log in there too */
            many = owes % SEEN_STEPS;
    }
    cells_put(&g->seen, tag_of(h), seen_now(g), KNOWN_MIN * SEEN_STEPS + many);
}

/* 1: the place is new to the account. */
static int known_add(pwguard *g, int cid, uint64_t h, uint64_t h_seen)
{
    known_acct *a = cid > 0 ? acct_make(g, (uint32_t)cid) : NULL;
    known_place *to;
    unsigned i;
    if (a != NULL || cid <= 0)
        seen_add(g, a, h_seen);
    if (a == NULL)
        return 0;
    to = &a->p[0];
    for (i = 0; i < PWG_KNOWN_PLACES; i++) {
        if (a->p[i].last_min != 0 && a->p[i].h == h) {
            a->p[i].last_min = now_min(g);
            return 0;
        }
        if (a->p[i].last_min < to->last_min)
            to = &a->p[i];
    }
    to->h = h;
    to->last_min = now_min(g);
    return 1;
}

void pwg_known(pwguard *g, int cid, const char *ip, long long now_ms)
{
    uint8_t a[64];
    size_t n;
    int v6;
    if (g == NULL || ip == NULL || *ip == '\0')
        return;
    (void)at(g, now_ms);
    n = place_bytes(ip, a, &v6);
    (void)known_add(g, cid, hash(g, 'k', cid, a, n), hash(g, 's', 0, a, v6 ? 6u : n));
}

/* Did this account have as many right logins as it may? */
static int too_often(const pwguard *g, int cid, uint64_t h_cid)
{
    return cid > 0 && cells_owe(&g->logins, h_cid, now_s(g)) >= PWG_LOGINS;
}

static void count_login(pwguard *g, int cid, uint64_t h_cid)
{
    if (cid > 0 && !too_often(g, cid, h_cid))
        cells_put(&g->logins, tag_of(h_cid), now_s(g), cells_owe(&g->logins, h_cid, now_s(g)) + 1u);
}

/* A lane that is switched off, for load tests, does not count them. */
static int counts_logins(const pwguard *g, int lane)
{
    return lane < 0 || lane >= PWG_LANES || g->lane[lane].each_us != 0;
}

int pwg_again(pwguard *g, int cid, int lane, long long now_ms)
{
    uint64_t h;
    if (g == NULL || !counts_logins(g, lane))
        return 1;
    (void)at(g, now_ms);
    h = hash(g, 'c', cid, NULL, 0);
    if (too_often(g, cid, h)) {
        g->st.refused_account++;
        return 0;
    }
    count_login(g, cid, h);
    return 1;
}

int pwg_seen(pwguard *g, const uint8_t *ip, int family, long long now_ms)
{
    if (g == NULL || g->seen.n == 0)
        return 0;
    (void)at(g, now_ms);
    return cells_owe(&g->seen, hash(g, 's', 0, ip, family == 4 ? 4u : 6u), seen_now(g)) > 0;
}

/* ---- an account's allowance -------------------------------------------------- */

enum { TOOK_NOTHING = 0, TOOK_FREE, TOOK_LIMITED };

static void tell_log(pwguard *g, int cid)
{
    unsigned i, to = 0;
    for (i = 0; i < LOGGED; i++) {
        int fresh = g->logged[i].cid != 0 && g->now_ms - g->logged[i].ms < 3600000;
        if (fresh && g->logged[i].cid == cid)
            return;
        if (!fresh)
            to = i + 1u;
    }
    if (to == 0)
        return; /* enough lines for this hour: the counter goes on */
    g->logged[to - 1u].cid = cid;
    g->logged[to - 1u].ms = g->now_ms;
    log_info(TE(server_log_password_guessing), cid, g->st.refused_account);
}

/* PWG_CHECK (and what it took), PWG_ACCOUNT or PWG_TOO_OFTEN. */
static int account_take(pwguard *g, pwg_try *t)
{
    uint32_t had, owes;
    t->took = TOOK_NOTHING;
    t->first = 0;
    if (counts_logins(g, t->lane) && too_often(g, t->cid, t->h_cid))
        return PWG_TOO_OFTEN;
    if (!t->password || t->cid <= 0 || known_find(g, t->cid, t->h_known) != NULL)
        return PWG_CHECK;
    had = cells_owe(&g->pairs, t->h_pair, pair_now(g)) & 3u;
    t->first = had == 0;
    if (had < PWG_FREE) {
        cells_put(&g->pairs, tag_of(t->h_pair), pair_now(g), PAIR_DAY + had + 1u);
        t->took = TOOK_FREE;
        return PWG_CHECK;
    }
    if (t->elsewhere)
        return PWG_CHECK;
    owes = cells_owe(&g->limited, t->h_cid, now_s(g));
    if (owes + PWG_EACH_S <= PWG_BURST * PWG_EACH_S) {
        cells_put(&g->limited, tag_of(t->h_cid), now_s(g), owes + PWG_EACH_S);
        t->took = TOOK_LIMITED;
        return PWG_CHECK;
    }
    return PWG_ACCOUNT;
}

static void account_back(pwguard *g, pwg_try *t)
{
    uint32_t owes;
    if (t->took == TOOK_FREE) {
        owes = cells_owe(&g->pairs, t->h_pair, pair_now(g));
        if ((owes & 3u) != 0)
            cells_put(&g->pairs, tag_of(t->h_pair), pair_now(g), (owes & 3u) > 1u ? owes - 1u : 0);
    } else if (t->took == TOOK_LIMITED) {
        owes = cells_owe(&g->limited, t->h_cid, now_s(g));
        if (owes > 0)
            cells_put(&g->limited, tag_of(t->h_cid), now_s(g), owes > PWG_EACH_S ? owes - PWG_EACH_S : 0);
    }
    t->took = TOOK_NOTHING;
}

/* ---- an address's allowance --------------------------------------------------- */

static int place_idle(const pwguard *g, const pwg_place *p)
{
    long long now = g->now_ms * 1000;
    return p->checking == 0 && p->waiting == 0 && !p->pumping && p->paid_us[WAY_ANY] <= now &&
           p->paid_us[WAY_FIRST] <= now && (p->extra == 0 || p->extra_until_us <= now);
}

/* What it owes of one allowance, in time. */
static long long place_owes(const pwguard *g, const pwg_place *p, int way)
{
    long long now = g->now_ms * 1000;
    return p->paid_us[way] > now ? p->paid_us[way] - now : 0;
}

#define ROOM_LOOK 16u

static size_t place_bucket(const pwguard *g, uint64_t h) { return (size_t)h & (g->nb - 1u); }

static void places_sweep(pwguard *g)
{
    size_t i;
    for (i = 0; i < g->nb; i++) {
        pwg_place **pp = &g->b[i];
        while (*pp) {
            pwg_place *p = *pp;
            if (place_idle(g, p)) {
                *pp = p->next;
                free(p);
                g->nplaces--;
            } else {
                pp = &p->next;
            }
        }
    }
    if (g->nplaces == 0) {
        free(g->b);
        g->b = NULL;
        g->nb = 0;
    }
    g->sweep_at = g->nplaces * 2u > 64u ? g->nplaces * 2u : 64u;
}

static pwg_place *place_find(const pwguard *g, uint64_t h)
{
    pwg_place *p;
    if (g->nb == 0)
        return NULL;
    for (p = g->b[place_bucket(g, h)]; p; p = p->next)
        if (p->h == h)
            return p;
    return NULL;
}

/* The table is full: of a few in it whoever owes least is forgotten, and nobody
 * who has attempts under way. Which few, only the key tells. */
static void places_make_room(pwguard *g, uint64_t h)
{
    pwg_place **pp, **to = NULL, *p;
    long long least = 0;
    size_t i;
    unsigned n = 0;
    for (i = 0; i < g->nb && n < ROOM_LOOK; i++) {
        for (pp = &g->b[((size_t)h + i) & (g->nb - 1u)]; (p = *pp) != NULL; pp = &p->next) {
            long long owes = place_owes(g, p, WAY_ANY) + place_owes(g, p, WAY_FIRST);
            if (p->checking > 0 || p->waiting > 0 || p->pumping)
                continue;
            n++;
            if (place_idle(g, p))
                owes = -1;
            if (to == NULL || owes < least) {
                to = pp;
                least = owes;
            }
        }
    }
    if (to != NULL) {
        p = *to;
        *to = p->next;
        free(p);
        g->nplaces--;
    }
}

/* NULL without memory. */
static pwg_place *place_make(pwguard *g, uint64_t h)
{
    pwg_place *p = place_find(g, h);
    if (p != NULL)
        return p;
    if (g->nplaces >= g->sweep_at)
        places_sweep(g);
    if (g->nplaces >= PWG_PLACES_MAX)
        places_make_room(g, h);
    if (g->nplaces >= PWG_PLACES_MAX)
        return NULL;
    if (g->nplaces >= g->nb) {
        size_t i, was = g->nb, n = was ? was * 2u : 16u;
        pwg_place **nb = calloc(n, sizeof(pwg_place *)), **old = g->b;
        if (nb == NULL && was == 0)
            return NULL;
        if (nb != NULL) {
            g->b = nb;
            g->nb = n;
            for (i = 0; i < was; i++) {
                pwg_place *q = old[i], *next;
                for (; q; q = next) {
                    next = q->next;
                    q->next = g->b[place_bucket(g, q->h)];
                    g->b[place_bucket(g, q->h)] = q;
                }
            }
            free(old);
        }
    }
    p = calloc(1, sizeof *p);
    if (p == NULL)
        return NULL;
    p->h = h;
    p->next = g->b[place_bucket(g, h)];
    g->b[place_bucket(g, h)] = p;
    g->nplaces++;
    return p;
}

static void place_drop_idle(pwguard *g, pwg_place *p)
{
    pwg_place **pp;
    if (!place_idle(g, p))
        return;
    for (pp = &g->b[place_bucket(g, p->h)]; *pp != p; pp = &(*pp)->next)
        ;
    *pp = p->next;
    free(p);
    g->nplaces--;
}

/* An allowance: what one attempt costs, and what may be owed. */
#define FIRST_EACH_US (60000000LL / (long long)PWG_FIRST_PER_MIN)

static long long allowance_each(const lane_cfg *l, int way) { return way == WAY_FIRST ? FIRST_EACH_US : l->each_us; }

static long long allowance_all(const lane_cfg *l, int way)
{
    return way == WAY_FIRST ? FIRST_EACH_US * (long long)PWG_FIRST_BURST : l->burst_us;
}

/* Has the address's /48 used up PWG_NET_TIMES of an allowance? It pays when an
 * attempt turned out wrong, so nobody waits for it. */
static int net_used_up(const pwguard *g, const pwg_try *t, const lane_cfg *l, int way)
{
    const pwg_place *p = t->h_net != 0 ? place_find(g, t->h_net) : NULL;
    return p != NULL && place_owes(g, p, way) >= allowance_all(l, way);
}

static void net_wrong(pwguard *g, const pwg_try *t, const lane_cfg *l)
{
    int way = t->way == WAY_FIRST ? WAY_FIRST : WAY_ANY;
    pwg_place *p = t->h_net != 0 && t->way != WAY_NONE ? place_make(g, t->h_net) : NULL;
    if (p != NULL)
        p->paid_us[way] = g->now_ms * 1000 + place_owes(g, p, way) + allowance_each(l, way) / (long long)PWG_NET_TIMES;
}

static int place_take(const pwguard *g, pwg_place *p, const lane_cfg *l, pwg_try *t)
{
    int way = t->first ? WAY_FIRST : WAY_ANY;
    for (;;) {
        if (!net_used_up(g, t, l, way)) {
            long long owes = place_owes(g, p, way) + allowance_each(l, way);
            t->way = (uint8_t)way;
            if (p->h == t->h_net) /* there is only the /48 */
                return 1;
            if (owes <= allowance_all(l, way)) {
                p->paid_us[way] = g->now_ms * 1000 + owes;
                return 1;
            }
        }
        if (way == WAY_ANY)
            break;
        way = WAY_ANY;
    }
    if (p->extra > 0 && p->extra_until_us > g->now_ms * 1000 && !net_used_up(g, t, l, WAY_ANY)) {
        p->extra--;
        t->way = WAY_EXTRA;
        return 1;
    }
    t->way = WAY_NONE;
    return 0;
}

static void place_back(const pwguard *g, pwg_place *p, const lane_cfg *l, const pwg_try *t)
{
    if (t->way == WAY_EXTRA)
        p->extra++;
    else if (t->way < WAYS && p->h != t->h_net && p->paid_us[t->way] > g->now_ms * 1000)
        p->paid_us[t->way] -= allowance_each(l, t->way);
}

/* Somebody new got in there: one more may mistype. */
static void place_extra(pwguard *g, pwg_place *p, const pwg_try *t)
{
    if (t->own || p->h == t->h_net || cells_owe(&g->pairs, t->h_known, pair_now(g)) > 0)
        return; /* this account did that today */
    cells_put(&g->pairs, tag_of(t->h_known), pair_now(g), PAIR_DAY + 1u);
    if (p->extra_until_us <= g->now_ms * 1000)
        p->extra = 0;
    p->extra += p->extra < PWG_WAIT_MAX;
    p->extra_until_us = (g->now_ms + PWG_EXTRA_S * 1000) * 1000;
}

/* Whoever waits at p and can be told now what becomes of it. */
static void pump(pwguard *g, pwg_place *p)
{
    if (p->pumping)
        return; /* go() below ended up here: the loop there goes on */
    p->pumping = 1;
    while (p->head != NULL) {
        pwg_try *t = p->head;
        int verdict = account_take(g, t);
        if (verdict != PWG_CHECK) {
            g->st.refused_account++;
        } else if (place_take(g, p, &g->lane[t->lane], t)) {
            t->place = p;
            p->checking++;
        } else {
            account_back(g, t);
            if (p->checking > 0)
                break;
            verdict = PWG_ADDRESS;
            g->st.refused_address++;
        }
        p->head = t->next;
        if (p->head == NULL)
            p->tail = NULL;
        p->waiting--;
        g->st.waiting--;
        t->next = NULL;
        if (verdict == PWG_ACCOUNT)
            tell_log(g, t->cid);
        t->go(t, verdict);
    }
    p->pumping = 0;
}

#define OWN_PLACE 128 /* no letter that hash() is given elsewhere */

/* ---- what the callers use ------------------------------------------------------- */

int pwg_ask(pwguard *g, pwg_try *t, const char *ip, long long now_ms)
{
    const lane_cfg *l;
    uint8_t a[64];
    size_t n;
    int v6, verdict;
    pwg_place *p;
    t->next = NULL;
    t->place = NULL;
    t->took = TOOK_NOTHING;
    t->way = WAY_NONE;
    t->own = t->first = 0;
    t->h_net = 0;
    t->known = 0;
    t->blind = g == NULL || ip == NULL || *ip == '\0';
    if (t->blind)
        return PWG_CHECK;
    (void)at(g, now_ms);
    if (g->now_ms - g->swept_ms >= SWEEP_EVERY_MS)
        pwg_sweep(g, now_ms);
    n = place_bytes(ip, a, &v6);
    t->h_known = hash(g, 'k', t->cid, a, n);
    t->h_seen = hash(g, 's', 0, a, v6 ? 6u : n);
    t->h_pair = hash(g, 'p', t->cid, a, v6 ? 6u : n);
    t->h_cid = hash(g, 'c', t->cid, NULL, 0);
    t->own = known_find(g, t->cid, t->h_known) != NULL;
    t->known = t->own || cells_owe(&g->seen, t->h_seen, seen_now(g)) > 0;
    verdict = account_take(g, t);
    if (verdict != PWG_CHECK) {
        g->st.refused_account++;
        if (verdict == PWG_ACCOUNT)
            tell_log(g, t->cid);
        return verdict;
    }
    l = t->lane >= 0 && t->lane < PWG_LANES ? &g->lane[t->lane] : NULL;
    if (l == NULL || l->each_us == 0 || !t->password)
        return PWG_CHECK;
    t->h_place = t->own ? hash(g, (uint8_t)(OWN_PLACE + t->lane), t->cid, a, n) : hash(g, 'a', t->lane, a, n);
    if (v6 && !t->own) {
        t->h_net = hash(g, 'n', t->lane, a, 6u);
        if (g->nplaces >= PWG_PLACES_MAX / 2u && place_find(g, t->h_place) == NULL)
            t->h_place = t->h_net; /* before its /64s fill the table */
    }
    p = place_make(g, t->h_place);
    if (p == NULL)
        return PWG_CHECK; /* no memory */
    if ((p->head == NULL || t->first) && place_take(g, p, l, t)) {
        t->place = p;
        p->checking++;
        return PWG_CHECK;
    }
    account_back(g, t); /* taken again when its turn comes */
    if (p->checking == 0 || p->waiting >= l->wait_max || g->st.waiting >= PWG_WAIT_ALL) {
        g->st.refused_address++;
        return PWG_ADDRESS;
    }
    if (p->tail != NULL)
        p->tail->next = t;
    else
        p->head = t;
    p->tail = t;
    p->waiting++;
    g->st.waiting++;
    g->st.waited++;
    return PWG_WAIT;
}

void pwg_done(pwguard *g, pwg_try *t, int outcome, long long now_ms)
{
    pwg_place *p = t->place;
    t->place = NULL;
    if (t->blind)
        return;
    (void)at(g, now_ms);
    if (outcome == PWG_WRONG) {
        if (p != NULL)
            net_wrong(g, t, &g->lane[t->lane]);
    } else {
        account_back(g, t);
        if (p != NULL)
            place_back(g, p, &g->lane[t->lane], t);
        if (outcome == PWG_RIGHT) {
            if (counts_logins(g, t->lane))
                count_login(g, t->cid, t->h_cid);
            if (known_add(g, t->cid, t->h_known, t->h_seen) && p != NULL)
                place_extra(g, p, t);
        }
    }
    if (p != NULL) {
        p->checking--;
        pump(g, p);
        place_drop_idle(g, p);
    }
}

void pwg_cancel(pwguard *g, void *owner)
{
    pwg_try *gone = NULL, **end = &gone, *t;
    size_t i;
    if (g == NULL)
        return;
    for (i = 0; i < g->nb; i++) {
        pwg_place *p;
        for (p = g->b[i]; p; p = p->next) {
            pwg_try **pp = &p->head;
            p->tail = NULL;
            while ((t = *pp) != NULL) {
                if (t->owner == owner) {
                    *pp = t->next;
                    t->next = NULL;
                    *end = t;
                    end = &t->next;
                    p->waiting--;
                    g->st.waiting--;
                } else {
                    p->tail = t;
                    pp = &t->next;
                }
            }
        }
    }
    while ((t = gone) != NULL) {
        gone = t->next;
        t->next = NULL;
        t->go(t, PWG_GONE);
    }
}

void pwg_sweep(pwguard *g, long long now_ms)
{
    uint32_t i, live = 0, n;
    if (g == NULL || !g->started)
        return;
    g->swept_ms = at(g, now_ms);
    cells_sweep(&g->pairs, pair_now(g));
    cells_sweep(&g->limited, now_s(g));
    cells_sweep(&g->logins, now_s(g));
    cells_sweep(&g->seen, seen_now(g));
    places_sweep(g);
    for (i = 0; i < g->nacct; i++) {
        if (acct_last(g, &g->acct[i]) == 0)
            memset(&g->acct[i], 0, sizeof g->acct[i]);
        else
            live++;
    }
    if (live == 0) {
        free(g->acct);
        g->acct = NULL;
        g->nacct = 0;
        return;
    }
    for (n = g->nacct; n > SET && live < n / 8u; n /= 2u)
        ;
    if (n != g->nacct)
        (void)acct_resize(g, n);
}

void pwg_get_stats(const pwguard *g, pwg_stats *out)
{
    uint32_t i;
    memset(out, 0, sizeof *out);
    if (g == NULL)
        return;
    *out = g->st;
    out->places = g->nplaces;
    out->bytes = g->nacct * sizeof *g->acct + (size_t)(g->pairs.n + g->limited.n + g->logins.n + g->seen.n) * sizeof(uint64_t) +
                 g->nb * sizeof(pwg_place *) + g->nplaces * sizeof(pwg_place);
    for (i = 0; i < g->nacct; i++)
        out->accounts += g->acct[i].cid != 0;
}
