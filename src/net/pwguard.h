/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Who may try a password now (docs/abuse-limits.md, docs/crypto.md): asked
 * before every login of plaintext FSD, v2, the website and its API, and before
 * those that edge servers forward to their core. net/gate.h then decides how
 * many checks run at once.
 *
 * Two limits on passwords, and only wrong ones count for either: what an attempt
 * took is given back if it was right, and if it was never checked. A device key
 * or a token, which nobody can guess, meets neither.
 *
 * For each address (IPv4 as it is, IPv6 per /64), in lanes: each protocol has
 * allowances of its own. An attempt that finds them used up while others of the
 * same address are still being checked waits for them (PWG_WAIT): of 200 people
 * behind one address who come back in the same second none is refused, and of
 * 200 wrong passwords of one account ten are checked.
 *   - The first attempt of an account there in a day has an allowance of its own
 *     (PWG_FIRST_BURST), so that somebody who guesses one account's password does
 *     not use up what the other people there need to log in.
 *   - All others share the lane's (pwg_set_lane). Where many people log in for the
 *     first time more of them mistype: each that got in lets one more wrong
 *     attempt pass there for PWG_EXTRA_S, once a day.
 *   - An account's known place (below) has the lane's allowance for this account
 *     alone, and takes nothing from the two above, nor they from it.
 * All /64s of an IPv6 /48 together have PWG_NET_TIMES the first two.
 *
 * For each account, whatever address an attempt comes from:
 *   - From a known place, an address from which this account logged in within
 *     PWG_KNOWN_DAYS by any means, there is no limit for the account.
 *   - From every other address (IPv6: per /48) the first PWG_FREE attempts in a
 *     day are always checked, whoever else is guessing.
 *   - What goes beyond that takes from one allowance of the account. When it is
 *     used up the attempt is refused without a check, a right one too, so the
 *     answer says nothing about the password.
 * It is the same for a number that has no account: nothing here knows which do.
 *
 * And one limit on what is right: PWG_LOGINS logins of one account at once, then
 * one a second, by any means. Whoever has more is a program that went wrong.
 *
 * Nothing but keyed hashes is kept, never an address. All tables have a fixed
 * bound, start empty and are given back. A full one forgets whoever owes least.
 * Only without memory an attempt is let in uncounted. After a restart no place is
 * known.
 *
 * Loop thread only. No I/O (but one log line now and then), no clock: time is
 * passed in, in ms, and may jump back a little (Windows has two clocks).
 */
#ifndef OPENFSD_NET_PWGUARD_H
#define OPENFSD_NET_PWGUARD_H

#include <stddef.h>
#include <stdint.h>

#include "core/slice.h"

#define PWG_KEY_LEN 32

/* An address's allowance: pwg_set_lane. */
#define PWG_NET_TIMES 16u      /* an IPv6 /48 has this many times an address's */
#define PWG_WAIT_MAX 1024u     /* attempts of one address that wait, in one lane: pwg_set_waiting */
#define PWG_WAIT_ALL 4096u     /* of all addresses */
#define PWG_EXTRA_S 300        /* see above */
#define PWG_FIRST_BURST 100u   /* first attempts of accounts there, in a day: at once ... */
#define PWG_FIRST_PER_MIN 30u  /* ... and more each minute */
/* An account's. */
#define PWG_FREE 3u            /* from an address that is new to the account, in a day */
#define PWG_BURST 20u          /* beyond those, from all new addresses together: at once ... */
#define PWG_EACH_S 20u         /* ... and one more every 20 s */
#define PWG_KNOWN_DAYS 30u
#define PWG_KNOWN_PLACES 4u    /* known places of one account: the last ones it came from */
#define PWG_LOGINS 100u        /* right ones at once, and one more every second */
#define PWG_SEEN_A_DAY 16u     /* addresses that one account can make known to pwg_seen in a day */
/* Tables, at most. */
#define PWG_ACCOUNTS_MAX 32768u  /* accounts with known places, 72 bytes each: only successes make one */
#define PWG_PAIRS_MAX 262144u    /* account and new address, 8 bytes each */
#define PWG_LIMITED_MAX 65536u   /* accounts that owe something, 8 bytes each */
#define PWG_LOGINS_MAX 32768u    /* accounts that logged in just now, 8 bytes each */
#define PWG_SEEN_MAX 32768u      /* addresses (IPv6: /48s) somebody logged in from, 8 bytes each */
#define PWG_PLACES_MAX 32768u    /* addresses that owe something, or have attempts under way */

typedef struct pwguard pwguard;
typedef struct pwg_try pwg_try;
typedef struct pwg_place pwg_place;

enum { PWG_LANE_NONE = -1, PWG_LANE_FSD, PWG_LANE_V2, PWG_LANE_WEB, PWG_LANES };

/* What pwg_ask says, and go() later. */
enum {
    PWG_CHECK = 1,    /* check it now, and call pwg_done with what came of it */
    PWG_WAIT = 0,     /* go() is called when its turn comes */
    PWG_ADDRESS = -1, /* refused: too many wrong ones from this address */
    PWG_ACCOUNT = -2, /* refused: too many wrong ones for this account */
    PWG_GONE = -3,    /* go() only: pwg_cancel */
    PWG_TOO_OFTEN = -4 /* refused: too many right ones of this account (PWG_LOGINS) */
};
enum { PWG_RIGHT = 1, PWG_WRONG, PWG_UNCHECKED };

/* One attempt, a member of the caller's job; it stays where it is until it is
 * refused or pwg_done was called. */
struct pwg_try {
    /* set by the caller */
    int cid;          /* whose; <= 0: nobody's that the caller knows of */
    int lane;         /* PWG_LANE_NONE: another server keeps the addresses' limits (the core for its edges) */
    int password;     /* 1: a password. 0: a device key or a token, which nobody can guess: only PWG_LOGINS */
    int elsewhere;    /* 1: another server keeps the account's limit (an edge: its core) */
    void *owner;      /* for pwg_cancel */
    void (*go)(pwg_try *t, int verdict); /* after PWG_WAIT; may free the job */
    /* set by pwg_ask */
    int known;        /* it comes from a known place of the account, or from an address people log in from */
    /* internal */
    pwg_try *next;
    pwg_place *place;
    uint64_t h_known, h_pair, h_cid, h_seen, h_place, h_net;
    uint8_t took, way, first, own, v6, blind;
};

/* key: PWG_KEY_LEN random bytes. NULL when memory runs out. */
pwguard *pwg_new(const uint8_t key[PWG_KEY_LEN]);
/* The same with a key from the system's generator. */
pwguard *pwg_new_random(void);
/* Whoever still waits must have been cancelled. g may be NULL. */
void pwg_free(pwguard *g);
/* An address's allowance in a lane: burst attempts at once, per_minute more
 * each minute. burst or per_minute 0: no limit (as every lane is at first). */
void pwg_set_lane(pwguard *g, int lane, unsigned burst, double per_minute);

/* At most so many attempts of one address wait in this lane (PWG_WAIT_MAX). */
void pwg_set_waiting(pwguard *g, int lane, unsigned most);
/* How to tell a token from a password by its form (auth_looks_like_jwt). The
 * check decides by the form, whatever the client says it sent, and so does
 * everybody who sets pwg_try.password. Without one all are passwords. */
void pwg_set_token_form(pwguard *g, int (*looks_like_token)(slice secret));
int pwg_is_token(const pwguard *g, const char *p, size_t n);

/* May this attempt be checked now? ip: the bare address as text; NULL or empty
 * if nobody said it (then nothing limits it here: without an address the
 * account's owner could not be told from everybody else). */
int pwg_ask(pwguard *g, pwg_try *t, const char *ip, long long now_ms);
/* What came of an attempt that was to be checked. May call go() of others that
 * waited for it. */
void pwg_done(pwguard *g, pwg_try *t, int outcome, long long now_ms);
/* Takes every attempt of owner that waits out of its line: go(PWG_GONE). Those
 * being checked end with pwg_done as always. */
void pwg_cancel(pwguard *g, void *owner);
/* cid logged in from ip without pwg_ask: a resume, or at another server.
 * cid 0: the address alone is one to trust (another server of the network). */
void pwg_known(pwguard *g, int cid, const char *ip, long long now_ms);
/* A login of cid that needs no pwg_ask, a resume: 0 if it had too many
 * (PWG_LOGINS), else 1, and it is counted. */
int pwg_again(pwguard *g, int cid, int lane, long long now_ms);
/* Did anybody log in from this address (IPv6: from its /48) within
 * PWG_KNOWN_DAYS? ip: its 4 bytes (family 4) or 16 (6). Cheap: it is asked while
 * strangers knock. An account can make PWG_SEEN_A_DAY addresses known in a day,
 * and in a full table those of accounts that made many are forgotten first. */
int pwg_seen(pwguard *g, const uint8_t *ip, int family, long long now_ms);
/* Gives back the memory of whatever is over. Happens by itself while attempts
 * come in; call it when the server becomes empty. */
void pwg_sweep(pwguard *g, long long now_ms);

typedef struct {
    unsigned long long refused_address, refused_account; /* attempts refused without a check (PWG_TOO_OFTEN: account) */
    unsigned long long waited; /* attempts that waited for others of their address */
    unsigned waiting;          /* now */
    size_t bytes;              /* of the tables, now */
    size_t accounts, places;   /* entries now: accounts with known places, addresses */
} pwg_stats;
void pwg_get_stats(const pwguard *g, pwg_stats *out);

#endif
