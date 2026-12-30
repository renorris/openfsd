/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Who may try a password now (net/pwguard.h): the limits by themselves, with
 * time passed in and no server around them. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "harness.h"
#include "net/pwguard.h"
#include "net/sock.h"
#include "suites.h"

#define SECOND 1000LL
#define MINUTE (60 * SECOND)
#define HOUR (60 * MINUTE)
#define DAY (24 * HOUR)

static int seen(pwguard *g, const char *ip)
{
    uint8_t b[16];
    int family = sock_ip_bytes(ip, b);
    return pwg_seen(g, b, family, 0);
}

static const uint8_t key[PWG_KEY_LEN] = {1, 2, 3, 4, 5, 6, 7, 8, 9};

/* An attempt, with what the test wants to know about it. */
typedef struct {
    pwg_try t;
    int right;     /* its password */
    int verdict;   /* the last one it was told */
    int told;      /* times go() was called */
    int checked;
} attempt;

static void on_go(pwg_try *t, int verdict)
{
    attempt *a = (attempt *)(void *)t;
    a->verdict = verdict;
    a->told++;
    a->checked |= verdict == PWG_CHECK;
}

static int ask(pwguard *g, attempt *a, int lane, int cid, const char *ip, long long now)
{
    memset(a, 0, sizeof *a);
    a->t.cid = cid;
    a->t.lane = lane;
    a->t.password = 1;
    a->t.owner = g;
    a->t.go = on_go;
    a->verdict = pwg_ask(g, &a->t, ip, now);
    a->checked = a->verdict == PWG_CHECK;
    return a->verdict;
}

/* The same with a device key or a token, always checked at once. */
static int key_now(pwguard *g, int cid, const char *ip, int outcome, long long now)
{
    attempt a;
    memset(&a, 0, sizeof a);
    a.t.cid = cid;
    a.t.lane = PWG_LANE_V2;
    a.t.go = on_go;
    a.verdict = pwg_ask(g, &a.t, ip, now);
    if (a.verdict == PWG_CHECK)
        pwg_done(g, &a.t, outcome, now);
    return a.verdict;
}

/* An attempt that is checked at once: what the guard said. */
static int attempt_now(pwguard *g, int lane, int cid, const char *ip, int outcome, long long now)
{
    attempt a;
    int v = ask(g, &a, lane, cid, ip, now);
    if (v == PWG_CHECK)
        pwg_done(g, &a.t, outcome, now);
    T_ASSERT(v != PWG_WAIT); /* nothing else is under way */
    return v;
}

static const char *address(unsigned i)
{
    static char ip[4][32];
    static unsigned k;
    k = (k + 1u) % 4u;
    snprintf(ip[k], sizeof ip[k], "10.%u.%u.%u", (i >> 16) & 255u, (i >> 8) & 255u, i & 255u);
    return ip[k];
}

static pwguard *guard_new(void)
{
    pwguard *g = pwg_new(key);
    int i;
    T_ASSERT(g != NULL);
    for (i = 0; i < PWG_LANES; i++)
        pwg_set_lane(g, i, 10, 10);
    return g;
}

static size_t bytes(const pwguard *g)
{
    pwg_stats st;
    pwg_get_stats(g, &st);
    return st.bytes;
}

static void test_address(void)
{
    pwguard *g = guard_new();
    static attempt a[140];
    pwg_stats st;
    int i, n = 0, late;

    T_CASE("password guard: an address has ten wrong attempts a minute, and a hundred first ones; right ones are free");
    for (i = 0; i < 500; i++)
        T_EQ_INT(attempt_now(g, PWG_LANE_V2, 5000 + i, "192.0.2.1", PWG_RIGHT, 0), PWG_CHECK);
    for (i = 0; i < 130; i++) /* a different account each time: only the address counts */
        n += attempt_now(g, PWG_LANE_V2, 6000 + i, "192.0.2.10", PWG_WRONG, 0) == PWG_CHECK;
    T_EQ_INT(n, 110);
    for (i = 0, n = 0; i < 20; i++) /* one account: the first, and ten */
        n += attempt_now(g, PWG_LANE_V2, 6200, "192.0.2.13", PWG_WRONG, 0) == PWG_CHECK;
    T_EQ_INT(n, 11);
    T_EQ_INT(attempt_now(g, PWG_LANE_V2, 7000, "192.0.2.10", PWG_RIGHT, 0), PWG_ADDRESS);
    T_EQ_INT(attempt_now(g, PWG_LANE_V2, 7000, "192.0.2.2", PWG_RIGHT, 0), PWG_CHECK); /* the next address */
    T_EQ_INT(attempt_now(g, PWG_LANE_WEB, 7001, "192.0.2.10", PWG_RIGHT, 0), PWG_CHECK); /* another protocol */
    T_EQ_INT(attempt_now(g, PWG_LANE_V2, 7002, "192.0.2.10", PWG_RIGHT, 6 * SECOND), PWG_CHECK);

    T_CASE("password guard: where many just logged in for the first time, as many more may mistype");
    for (i = 0; i < 30; i++)
        T_EQ_INT(attempt_now(g, PWG_LANE_V2, 5600 + i, "192.0.2.11", PWG_RIGHT, 0), PWG_CHECK);
    for (i = 0; i < 30; i++) /* again: nothing more for that */
        T_EQ_INT(attempt_now(g, PWG_LANE_V2, 5600 + i, "192.0.2.11", PWG_RIGHT, 0), PWG_CHECK);
    for (i = 0, n = 0; i < 200; i++)
        n += attempt_now(g, PWG_LANE_V2, 15700 + i, "192.0.2.11", PWG_WRONG, 0) == PWG_CHECK;
    T_EQ_INT(n, 140);
    for (i = 0; i < 30; i++)
        T_EQ_INT(attempt_now(g, PWG_LANE_V2, 5800 + i, "192.0.2.12", PWG_RIGHT, 0), PWG_CHECK);
    for (i = 0, n = 0; i < 200; i++) /* an hour later it is over */
        n += attempt_now(g, PWG_LANE_V2, 15900 + i, "192.0.2.12", PWG_WRONG, HOUR) == PWG_CHECK;
    T_EQ_INT(n, 110);
    pwg_free(g);
    g = guard_new();

    T_CASE("password guard: an attempt that was not checked costs nothing");
    for (i = 0; i < 100; i++)
        T_EQ_INT(attempt_now(g, PWG_LANE_V2, 7100, "192.0.2.3", PWG_UNCHECKED, 0), PWG_CHECK);

    T_CASE("password guard: attempts beyond the allowance wait for those being checked");
    for (i = 0; i < 140; i++)
        (void)ask(g, &a[i], PWG_LANE_V2, 8000 + i, "192.0.2.4", 10 * SECOND);
    for (i = 0, n = 0; i < 140; i++)
        n += a[i].verdict == PWG_CHECK;
    T_EQ_INT(n, 110);
    pwg_get_stats(g, &st);
    T_EQ_INT(st.waiting, 30);
    for (i = 0; i < 140; i++) { /* all right: each one done lets the next in */
        T_EQ_INT(a[i].verdict, PWG_CHECK);
        pwg_done(g, &a[i].t, PWG_RIGHT, 10 * SECOND);
    }
    pwg_get_stats(g, &st);
    T_EQ_INT(st.waiting, 0);
    for (i = 0, late = 0; i < 140; i++)
        (void)ask(g, &a[i], PWG_LANE_V2, 8200 + i, "192.0.2.6", 10 * SECOND);
    for (i = 0, n = 0; i < 140; i++)
        if (a[i].checked) {
            n++;
            pwg_done(g, &a[i].t, PWG_WRONG, 10 * SECOND);
        }
    for (i = 0; i < 140; i++)
        late += a[i].verdict == PWG_ADDRESS;
    T_EQ_INT(n, 110); /* all wrong: so many were checked, the others are refused when the last is known */
    T_EQ_INT(late, 30);

    T_CASE("password guard: a server that stops takes its attempts out of the line");
    for (i = 0; i < 120; i++)
        (void)ask(g, &a[i], PWG_LANE_V2, 8400 + i, "192.0.2.5", 10 * SECOND);
    a[115].t.owner = &a[115]; /* somebody else's */
    pwg_cancel(g, g);
    for (i = 0, n = 0; i < 120; i++)
        n += a[i].verdict == PWG_GONE;
    T_EQ_INT(n, 9);
    T_EQ_INT(a[115].verdict, PWG_WAIT);
    for (i = 0; i < 110; i++)
        pwg_done(g, &a[i].t, PWG_UNCHECKED, 10 * SECOND);
    T_EQ_INT(a[115].verdict, PWG_CHECK);
    pwg_done(g, &a[115].t, PWG_RIGHT, 10 * SECOND);

    T_CASE("password guard: no address, no guard and no limit let everybody in");
    for (i = 0; i < 100; i++) {
        T_EQ_INT(attempt_now(g, PWG_LANE_V2, 1, "", PWG_WRONG, 0), PWG_CHECK);
        T_EQ_INT(attempt_now(g, PWG_LANE_V2, 1, NULL, PWG_WRONG, 0), PWG_CHECK);
        T_EQ_INT(attempt_now(NULL, PWG_LANE_V2, 1, "192.0.2.9", PWG_WRONG, 0), PWG_CHECK);
    }
    pwg_set_lane(g, PWG_LANE_V2, 0, 10);
    for (i = 0; i < 100; i++)
        T_EQ_INT(attempt_now(g, PWG_LANE_V2, 9000 + i, "192.0.2.1", PWG_WRONG, 10 * SECOND), PWG_CHECK);
    pwg_free(g);
}

static void test_ipv6(void)
{
    pwguard *g = guard_new();
    char ip[64];
    int i, k, n = 0;

    T_CASE("password guard: an IPv6 /48 has 16 times what an address has, and three free attempts at an account");
    for (i = 0; i < 2500; i++) {
        snprintf(ip, sizeof ip, "2001:db8:7:%x::%x", i, i);
        n += attempt_now(g, PWG_LANE_V2, 20000 + i, ip, PWG_WRONG, 0) == PWG_CHECK;
    }
    T_EQ_INT(n, 1600 + 160);
    T_EQ_INT(attempt_now(g, PWG_LANE_V2, 1, "2001:db8:8::1", PWG_WRONG, 0), PWG_CHECK);
    for (i = 0; i < 100; i++) /* two addresses of one /64 are one */
        T_EQ_INT(attempt_now(g, PWG_LANE_FSD, 30000 + i, "2001:db8:9:1::1", PWG_RIGHT, 0), PWG_CHECK);
    T_EQ_INT(seen(g, "2001:db8:9:1:ffff::2"), 1);
    T_EQ_INT(seen(g, "2001:db8:9:2::1"), 1); /* of a /48 all or nothing */
    T_EQ_INT(seen(g, "2001:db8:b::1"), 0);
    T_EQ_INT(seen(g, "192.0.2.1"), 0);
    pwg_known(g, 1, "::ffff:192.0.2.1", 0);
    T_EQ_INT(seen(g, "192.0.2.1"), 1);
    /* a /48 against one account: 3 from the /48 and the account's 20 */
    for (i = 0, n = 0; i < 20; i++)
        for (k = 0; k < 5; k++) {
            snprintf(ip, sizeof ip, "2001:db8:a:%x::1", i);
            n += attempt_now(g, PWG_LANE_WEB, 40000, ip, PWG_WRONG, 0) == PWG_CHECK;
        }
    T_EQ_INT(n, 23);
    pwg_free(g);
}

/* The attack this is made for: 10,000 addresses guess one account's password,
 * 300 times a second, for 20 minutes. Its owner logs in from home, where they
 * were before, and from a hotel. */
static void test_attack(void)
{
    enum { ADDRESSES = 10000, VICTIM = 1234567 };
    pwguard *g = guard_new();
    long long now = 0, t0;
    unsigned long long guesses = 0, asked = 0;
    unsigned i, k = 0;
    int home = 0, hotel = 0, homes = 0;
    pwg_stats st;
    size_t most = 0;

    T_CASE("password guard: 10,000 addresses against one account, whose owner gets in from everywhere");
    T_EQ_INT(attempt_now(g, PWG_LANE_V2, VICTIM, "198.51.100.7", PWG_RIGHT, now), PWG_CHECK);
    t0 = now += HOUR;
    for (; now < t0 + 20 * MINUTE; now += 100) {
        for (i = 0; i < 30; i++) { /* 300 a second, all that a server checks */
            asked++;
            guesses += attempt_now(g, PWG_LANE_V2, VICTIM, address(k++ % ADDRESSES), PWG_WRONG, now) == PWG_CHECK;
        }
        if ((now - t0) % MINUTE == 0) { /* from home, mistyped twice each time */
            home += attempt_now(g, PWG_LANE_V2, VICTIM, "198.51.100.7", PWG_WRONG, now) == PWG_CHECK;
            home += attempt_now(g, PWG_LANE_V2, VICTIM, "198.51.100.7", PWG_WRONG, now) == PWG_CHECK;
            home += attempt_now(g, PWG_LANE_V2, VICTIM, "198.51.100.7", PWG_RIGHT, now) == PWG_CHECK;
            homes += 3;
        }
        if (now == t0 + 15 * MINUTE) { /* a hotel: two wrong, then right, then it is a known place */
            hotel += attempt_now(g, PWG_LANE_V2, VICTIM, "203.0.113.5", PWG_WRONG, now) == PWG_CHECK;
            hotel += attempt_now(g, PWG_LANE_V2, VICTIM, "203.0.113.5", PWG_WRONG, now) == PWG_CHECK;
            hotel += attempt_now(g, PWG_LANE_V2, VICTIM, "203.0.113.5", PWG_RIGHT, now) == PWG_CHECK;
            hotel += attempt_now(g, PWG_LANE_V2, VICTIM, "203.0.113.5", PWG_WRONG, now) == PWG_CHECK;
            hotel += attempt_now(g, PWG_LANE_V2, VICTIM, "203.0.113.5", PWG_RIGHT, now) == PWG_CHECK;
        }
        if (bytes(g) > most)
            most = bytes(g);
    }
    T_EQ_INT(home, homes);
    T_EQ_INT(hotel, 5);
    /* Three a day for each address, 20, and three a minute. */
    T_ASSERT(guesses >= 3u * ADDRESSES);
    T_ASSERT(guesses <= 3u * ADDRESSES + 20u + 20u * 3u + 1u);
    T_EQ_INT((long long)asked, 360000);
    T_ASSERT(most < 1024u * 1024u);
    pwg_get_stats(g, &st);
    T_ASSERT(st.refused_account > 300000u);

    T_CASE("password guard: a right password that is refused looks like a wrong one");
    (void)attempt_now(g, PWG_LANE_V2, VICTIM, address(1), PWG_WRONG, now); /* the one of the last 20 s */
    T_EQ_INT(attempt_now(g, PWG_LANE_V2, VICTIM, address(1), PWG_RIGHT, now), PWG_ACCOUNT);
    T_EQ_INT(attempt_now(g, PWG_LANE_V2, VICTIM, address(1), PWG_WRONG, now), PWG_ACCOUNT);

    T_CASE("password guard: device keys and tokens do not wait for the account");
    {
        T_EQ_INT(key_now(g, VICTIM, address(1), PWG_RIGHT, now), PWG_CHECK);
        T_EQ_INT(attempt_now(g, PWG_LANE_V2, VICTIM, address(1), PWG_RIGHT, now), PWG_CHECK); /* known now */
    }

    T_CASE("password guard: when the attack is over everything but the known places is given back");
    pwg_sweep(g, now + 25 * HOUR);
    pwg_get_stats(g, &st);
    T_EQ_INT((long long)st.places, 0);
    T_EQ_INT((long long)st.accounts, 1);
    T_ASSERT(st.bytes < 2048);
    T_EQ_INT(attempt_now(g, PWG_LANE_V2, VICTIM, "198.51.100.7", PWG_WRONG, now + 25 * HOUR), PWG_CHECK);
    pwg_sweep(g, now + 40 * DAY);
    T_EQ_INT((long long)bytes(g), 0);
    pwg_free(g);
}

/* After a restart in the middle of an attack no place is known. */
static void test_restart(void)
{
    enum { VICTIM = 77 };
    pwguard *g = guard_new();
    long long now;
    unsigned i, k = 0;
    int in = 0;
    T_CASE("password guard: after a restart under attack the owner's first attempts are checked, from everywhere");
    for (now = 0; now < 5 * MINUTE; now += 100)
        for (i = 0; i < 30; i++)
            (void)attempt_now(g, PWG_LANE_V2, VICTIM, address(k++ % 100u), PWG_WRONG, now);
    T_EQ_INT(attempt_now(g, PWG_LANE_V2, VICTIM, address(1), PWG_WRONG, now), PWG_ACCOUNT);
    for (i = 0; i < 3; i++)
        in += attempt_now(g, PWG_LANE_V2, VICTIM, "198.51.100.7", i < 2 ? PWG_WRONG : PWG_RIGHT, now) == PWG_CHECK;
    T_EQ_INT(in, 3);
    /* one who mistypes three times there is among those who wait for the allowance */
    for (i = 0, in = 0; i < 4; i++)
        in += attempt_now(g, PWG_LANE_V2, VICTIM, "198.51.100.8", PWG_WRONG, now) == PWG_CHECK;
    T_EQ_INT(in, 3);
    pwg_free(g);
}

/* An attacker behind the same address as others: a school, a mobile network. */
static void test_shared(void)
{
    pwguard *g = guard_new();
    attempt a[200];
    long long now = 0;
    int i, n, right = 0, wrong = 0, open[200], nopen = 0;

    T_CASE("password guard: 200 people behind one address log in within a second after a restart");
    for (i = 0; i < 200; i++) {
        now = i * 5;
        T_ASSERT(ask(g, &a[i], PWG_LANE_V2, 100 + i, "192.0.2.77", now) >= PWG_WAIT);
        a[i].right = i % 10 != 7; /* twenty of them mistype */
    }
    while (right + wrong < 200) { /* eight are checked at once, 50 ms each */
        now += 50;
        for (i = 0, nopen = 0; i < 200 && nopen < 8; i++)
            if (a[i].checked && a[i].right >= 0)
                open[nopen++] = i;
        T_ASSERT(nopen > 0);
        if (nopen == 0)
            break;
        for (i = 0; i < nopen; i++) {
            right += a[open[i]].right;
            wrong += !a[open[i]].right;
            pwg_done(g, &a[open[i]].t, a[open[i]].right ? PWG_RIGHT : PWG_WRONG, now);
            a[open[i]].right = -1;
        }
    }
    T_EQ_INT(right, 180);
    T_EQ_INT(wrong, 20);
    T_ASSERT(now < 3 * SECOND);
    for (i = 0; i < 200; i += 10) { /* they try again */
        now += 100;
        T_EQ_INT(attempt_now(g, PWG_LANE_V2, 107 + i, "192.0.2.77", PWG_RIGHT, now), PWG_CHECK);
    }

    T_CASE("password guard: who logged in from an address gets in while somebody else there guesses");
    now += HOUR;
    for (i = 0, n = 0; i < 6000; i++) {
        now += 100;
        n += attempt_now(g, PWG_LANE_V2, 9000 + i, "192.0.2.77", PWG_WRONG, now) == PWG_CHECK;
        if (i % 600 == 599) { /* every minute one of them comes back, mistyping once */
            T_EQ_INT(attempt_now(g, PWG_LANE_V2, 100 + i / 600, "192.0.2.77", PWG_WRONG, now), PWG_CHECK);
            T_EQ_INT(attempt_now(g, PWG_LANE_V2, 100 + i / 600, "192.0.2.77", PWG_RIGHT, now), PWG_CHECK);
        }
    }
    T_ASSERT(n <= 100 + 300 + 10 + 100 + 2);
    /* ... which is no way to guess theirs: ten, and ten a minute */
    for (i = 0, n = 0; i < 600; i++) {
        now += 1000;
        (void)attempt_now(g, PWG_LANE_V2, 9000 + i, "192.0.2.77", PWG_WRONG, now);
        n += attempt_now(g, PWG_LANE_V2, 150, "192.0.2.77", PWG_WRONG, now) == PWG_CHECK;
    }
    T_ASSERT(n <= 10 + 100 + 1);

    T_CASE("password guard: who has an account gains nothing for guessing others'");
    now += HOUR;
    for (i = 0; i < 6; i++) /* they are used up: nobody's first attempt counts as one */
        for (n = 0; n < 200; n++)
            (void)attempt_now(g, PWG_LANE_V2, 9000 + n, address(500u + (unsigned)i), PWG_WRONG, now);
    now += 4 * MINUTE;
    for (i = 0, n = 0; i < 600; i++) { /* a minute, at six addresses in turn: before each guess a login of one of their ten accounts */
        now += 100;
        (void)attempt_now(g, PWG_LANE_V2, 100 + i / 6 % 10, address(500u + (unsigned)i % 6u), PWG_RIGHT, now);
        n += attempt_now(g, PWG_LANE_V2, 9000 + i % 100, address(500u + (unsigned)i % 6u), PWG_WRONG, now) == PWG_CHECK;
    }
    T_ASSERT(n >= 6 * 20 && n <= 6 * (10 + 10 + 10 + 2)); /* once for each account */
    pwg_free(g);
}

/* Somebody guesses at an address that others use too, without a pause. What
 * they need to log in is not what the guesser takes. */
static void test_neighbour(void)
{
    enum { THEIRS = 60 };
    pwguard *g = guard_new();
    long long now = 0;
    int i, in, n;

    T_CASE("password guard: people log in for the first time while somebody at their address guesses one password");
    for (i = 0, in = 0; i < 2 * THEIRS; i++) {
        for (n = 0; n < 10; n++)
            (void)attempt_now(g, PWG_LANE_V2, 42, "192.0.2.7", PWG_WRONG, now);
        in += i % 2 && attempt_now(g, PWG_LANE_V2, 100 + i, "192.0.2.7", PWG_RIGHT, now) == PWG_CHECK;
        now += SECOND;
    }
    T_EQ_INT(in, THEIRS);

    T_CASE("password guard: ... and guesses at one account after the other, for as long as there are a hundred");
    now += HOUR;
    for (i = 0, in = 0; i < 100; i++, now += SECOND) {
        (void)attempt_now(g, PWG_LANE_V2, 1000 + i, "192.0.2.8", PWG_WRONG, now);
        in += attempt_now(g, PWG_LANE_V2, 2000 + i, "192.0.2.8", PWG_RIGHT, now) == PWG_CHECK;
    }
    T_EQ_INT(in, 100);

    T_CASE("password guard: an edge knows a first attempt too, and leaves the account's limit to its core");
    for (i = 0, n = 0; i < 40; i++) {
        attempt a;
        memset(&a, 0, sizeof a);
        a.t.cid = 43;
        a.t.lane = PWG_LANE_V2;
        a.t.password = a.t.elsewhere = 1;
        a.t.go = on_go;
        if (pwg_ask(g, &a.t, i < 20 ? "192.0.2.21" : address((unsigned)i), now) == PWG_CHECK) {
            pwg_done(g, &a.t, PWG_WRONG, now);
            n++;
        }
    }
    T_EQ_INT(n, 1 + 10 + 20);

    T_CASE("password guard: wrong device keys and tokens are in nobody's way, and are not limited");
    for (i = 0, n = 0; i < 1000; i++)
        n += key_now(g, 3000 + i, "192.0.2.9", PWG_WRONG, now) == PWG_CHECK;
    T_EQ_INT(n, 1000);
    for (i = 0, n = 0; i < 130; i++)
        n += attempt_now(g, PWG_LANE_V2, 4000 + i, "192.0.2.9", PWG_WRONG, now) == PWG_CHECK;
    T_EQ_INT(n, 110); /* the address still has all it had */
    T_EQ_INT(key_now(g, 4200, "192.0.2.9", PWG_RIGHT, now), PWG_CHECK);

    T_CASE("password guard: at an account's known place its own mistakes and its address's do not count for each other");
    T_EQ_INT(attempt_now(g, PWG_LANE_V2, 4300, "192.0.2.20", PWG_RIGHT, now), PWG_CHECK);
    for (i = 0, n = 0; i < 30; i++)
        n += attempt_now(g, PWG_LANE_V2, 4300, "192.0.2.20", PWG_WRONG, now) == PWG_CHECK;
    T_EQ_INT(n, 10);
    T_EQ_INT(attempt_now(g, PWG_LANE_FSD, 4300, "192.0.2.20", PWG_RIGHT, now), PWG_CHECK); /* another protocol */
    for (i = 0, n = 0; i < 130; i++)
        n += attempt_now(g, PWG_LANE_V2, 4400 + i, "192.0.2.20", PWG_WRONG, now) == PWG_CHECK;
    T_ASSERT(n >= 110 && n <= 111); /* the one more is for the login above */
    T_EQ_INT(attempt_now(g, PWG_LANE_V2, 4600, "192.0.2.20", PWG_WRONG, now), PWG_ADDRESS);
    T_EQ_INT(attempt_now(g, PWG_LANE_V2, 4300, "192.0.2.20", PWG_RIGHT, now + 6 * SECOND), PWG_CHECK);
    for (i = 0, n = 0; i < 60; i++) /* another minute: ten more for the owner's mistakes */
        n += attempt_now(g, PWG_LANE_V2, 4300, "192.0.2.20", PWG_WRONG, now + 6 * SECOND + i * SECOND) == PWG_CHECK;
    T_ASSERT(n >= 10 && n <= 11);
    pwg_free(g);
}

/* One account logs in without end. */
static void test_logins(void)
{
    pwguard *g = guard_new();
    long long now = 0;
    int i, n, lane;
    pwg_stats st;

    T_CASE("password guard: a hundred logins of one account at once, then one a second, by any means");
    for (i = 0, n = 0; i < 1000; i++) {
        lane = i % PWG_LANES;
        n += (i % 3 == 0   ? key_now(g, 50, address((unsigned)i), PWG_RIGHT, now)
              : i % 3 == 1 ? attempt_now(g, lane, 50, address((unsigned)i), PWG_RIGHT, now)
                           : pwg_again(g, 50, lane, now)) == PWG_CHECK;
    }
    T_EQ_INT(n, 100);
    T_EQ_INT(attempt_now(g, PWG_LANE_NONE, 50, address(1), PWG_RIGHT, now), PWG_TOO_OFTEN);
    pwg_get_stats(g, &st);
    T_EQ_INT((long long)st.refused_account, 901);
    for (i = 0, n = 0; i < 600; i++, now += 100)
        n += attempt_now(g, PWG_LANE_V2, 50, address(1), PWG_RIGHT, now) == PWG_CHECK;
    T_ASSERT(n >= 59 && n <= 60);
    T_EQ_INT(attempt_now(g, PWG_LANE_V2, 51, address(1), PWG_RIGHT, now), PWG_CHECK); /* nobody else feels it */

    T_CASE("password guard: wrong passwords do not count there, and a lane that is switched off counts nothing");
    for (i = 0; i < 300; i++)
        (void)attempt_now(g, PWG_LANE_NONE, 52, address((unsigned)i), PWG_WRONG, now);
    T_EQ_INT(attempt_now(g, PWG_LANE_NONE, 52, "198.51.100.7", PWG_RIGHT, now), PWG_CHECK);
    pwg_set_lane(g, PWG_LANE_V2, 0, 0);
    for (i = 0, n = 0; i < 300; i++)
        n += attempt_now(g, PWG_LANE_V2, 53, "192.0.2.1", PWG_RIGHT, now) == PWG_CHECK && pwg_again(g, 53, PWG_LANE_V2, now);
    T_EQ_INT(n, 300);
    pwg_free(g);
}

/* Which addresses people log in from: one account cannot fill that. */
static void test_seen(void)
{
    enum { HONEST = 500 };
    pwguard *g = guard_new();
    char ip[64];
    long long now = 0;
    int i, k, n, day;

    T_CASE("password guard: one account makes 16 addresses known in a day, and keeps those it had");
    for (day = 0; day < 2; day++, now += DAY) {
        for (i = 0; i < 60; i++)
            T_EQ_INT(attempt_now(g, PWG_LANE_V2, 7, address((unsigned)(day * 1000 + i)), PWG_RIGHT, now + i * SECOND), PWG_CHECK);
        for (i = 0, n = 0; i < 60; i++)
            n += seen(g, address((unsigned)(day * 1000 + i)));
        T_EQ_INT(n, (int)PWG_SEEN_A_DAY);
    }
    for (i = 0, n = 0; i < 60; i++)
        n += seen(g, address((unsigned)i));
    T_EQ_INT(n, (int)PWG_SEEN_A_DAY);

    T_CASE("password guard: neither one account with many addresses nor many of those push the others' out");
    for (i = 0; i < HONEST; i++) {
        snprintf(ip, sizeof ip, "198.51.%d.%d", i / 250, i % 250 + 1);
        T_EQ_INT(attempt_now(g, PWG_LANE_V2, 100 + i, ip, PWG_RIGHT, now), PWG_CHECK);
    }
    for (i = 0; i < 65536; i++) {
        snprintf(ip, sizeof ip, "2001:db8:1:%x::1", i);
        pwg_known(g, 8, ip, now);
    }
    for (i = 0; i < 4000; i++) /* 64,000 addresses, in a table for 32,768 */
        for (k = 0; k < (int)PWG_SEEN_A_DAY; k++)
            pwg_known(g, 1000 + i, address(1000000u + (unsigned)(16 * i + k)), now);
    for (i = 0, n = 0; i < HONEST; i++) {
        snprintf(ip, sizeof ip, "198.51.%d.%d", i / 250, i % 250 + 1);
        n += seen(g, ip);
    }
    T_ASSERT(n >= HONEST - HONEST / 100);
    /* somebody new still becomes known */
    for (i = 0, n = 0; i < HONEST; i++) {
        snprintf(ip, sizeof ip, "203.0.%d.%d", i / 250, i % 250 + 1);
        pwg_known(g, 9000 + i, ip, now + MINUTE);
        n += seen(g, ip);
    }
    T_ASSERT(n >= HONEST - HONEST / 100);
    pwg_free(g);
}

/* As many addresses as the table has room for, and more. */
static void test_places(void)
{
    pwguard *g = guard_new();
    char ip[64];
    long long now = 0;
    int i, n;
    pwg_stats st;

    T_CASE("password guard: the table of addresses is bounded, and full of others it still limits who guesses");
    for (i = 0; i < 200; i++)
        (void)attempt_now(g, PWG_LANE_V2, 100 + i, "203.0.113.5", PWG_WRONG, now);
    for (i = 0; i < 60000; i++)
        T_EQ_INT(attempt_now(g, PWG_LANE_V2, 1000 + i, address((unsigned)i), PWG_WRONG, now), PWG_CHECK);
    pwg_get_stats(g, &st);
    T_EQ_INT((long long)st.places, PWG_PLACES_MAX);
    T_EQ_INT(attempt_now(g, PWG_LANE_V2, 400, "203.0.113.5", PWG_WRONG, now), PWG_ADDRESS); /* it owes the most */
    for (i = 0, n = 0; i < 1000; i++)
        n += attempt_now(g, PWG_LANE_V2, 100000 + i, "203.0.113.6", PWG_WRONG, now) == PWG_CHECK;
    T_EQ_INT(n, 110);
    pwg_free(g);
    g = guard_new();

    T_CASE("password guard: the /64s of one /48 do not fill it, neither with logins nor with guesses");
    for (i = 0; i < 40000; i++, now += 5) {
        snprintf(ip, sizeof ip, "2001:db8:1:%x::1", i);
        T_EQ_INT(attempt_now(g, PWG_LANE_V2, 1000 + i, ip, PWG_RIGHT, now), PWG_CHECK);
    }
    for (i = 0, n = 0; i < 60000; i++) {
        snprintf(ip, sizeof ip, "2001:db8:2:%x::1", i);
        n += attempt_now(g, PWG_LANE_V2, 100000 + i, ip, PWG_WRONG, now) == PWG_CHECK;
    }
    T_EQ_INT(n, 1600 + 160);
    pwg_get_stats(g, &st);
    T_ASSERT(st.places <= PWG_PLACES_MAX / 2u + 10u);
    for (i = 0, n = 0; i < 1000; i++)
        n += attempt_now(g, PWG_LANE_V2, 200000 + i, "203.0.113.6", PWG_WRONG, now) == PWG_CHECK;
    T_EQ_INT(n, 110);
    pwg_free(g);
}

static void test_many(void)
{
    pwguard *g = guard_new();
    pwg_stats st;
    long long now = 0;
    unsigned i, k, n = 0;
    int cid;

    T_CASE("password guard: many accounts under attack at once, each with its own allowance");
    for (cid = 1; cid <= 500; cid++)
        for (i = 0; i < 40; i++)
            for (k = 0; k < 4; k++) /* the fourth from an address is the account's */
                n += attempt_now(g, PWG_LANE_NONE, cid, address(i), PWG_WRONG, now) == PWG_CHECK;
    T_EQ_INT(n, 500 * (40 * 3 + 20));
    for (cid = 1; cid <= 500; cid++)
        T_EQ_INT(attempt_now(g, PWG_LANE_NONE, cid, "198.51.100.7", PWG_RIGHT, now), PWG_CHECK);

    T_CASE("password guard: full tables lock nobody out and do not free an account under attack");
    cid = 1;
    T_EQ_INT(attempt_now(g, PWG_LANE_NONE, cid, address(3), PWG_WRONG, now), PWG_ACCOUNT);
    for (i = 0; i < 400000; i++) /* four at each: three free ones and one that the account owes */
        for (k = 0; k < 4; k++)
            (void)attempt_now(g, PWG_LANE_NONE, 1000 + (int)i, address(i), PWG_WRONG, now);
    pwg_get_stats(g, &st);
    T_ASSERT(st.bytes <= PWG_ACCOUNTS_MAX * 72u + (PWG_PAIRS_MAX + PWG_LIMITED_MAX + PWG_LOGINS_MAX + PWG_SEEN_MAX) * 8u);
    now += MINUTE; /* three more for the account */
    for (cid = 1, n = 0; cid <= 500; cid++) /* from an address that has had its three: some of those were forgotten */
        for (k = 0; k < 8; k++)
            n += attempt_now(g, PWG_LANE_NONE, cid, address(3), PWG_WRONG, now) == PWG_CHECK;
    T_ASSERT(n >= 500 * 3 && n <= 500 * (3 + 3));
    for (cid = 1; cid <= 500; cid++) {
        T_EQ_INT(attempt_now(g, PWG_LANE_NONE, cid, address(3), PWG_WRONG, now), PWG_ACCOUNT);
        T_EQ_INT(attempt_now(g, PWG_LANE_NONE, cid, "198.51.100.7", PWG_WRONG, now), PWG_CHECK); /* known */
        T_EQ_INT(attempt_now(g, PWG_LANE_NONE, cid, address(900000), PWG_RIGHT, now), PWG_CHECK); /* new */
    }

    T_CASE("password guard: an account keeps its last four places");
    for (i = 0; i < 6; i++)
        pwg_known(g, 900, address(700000 + i), now + (long long)i * MINUTE);
    now += 6 * MINUTE;
    for (i = 0, n = 0; i < 6; i++)
        for (k = 0; k < 60; k++)
            n += attempt_now(g, PWG_LANE_NONE, 900, address(700000 + i), PWG_WRONG, now) == PWG_CHECK;
    T_EQ_INT(n, 4 * 60 + 2 * 3 + 20);
    pwg_free(g);
}

static void no_line(void *ud, log_level lvl, const char *line)
{
    (void)ud;
    (void)lvl;
    (void)line;
}

static int logged;
static void count_line(void *ud, log_level lvl, const char *line)
{
    (void)ud;
    (void)lvl;
    logged += strstr(line, "CID") != NULL;
}

static void test_log(void)
{
    pwguard *g = guard_new();
    long long now;
    int i, cid;
    log_level was = log_get_level();
    T_CASE("password guard: an account under attack is in the log once an hour, and few accounts are");
    log_set_level(LOG_INFO);
    log_set_sink(count_line, NULL);
    logged = 0;
    for (now = 0; now < 2 * HOUR; now += SECOND)
        for (i = 0; i < 4; i++)
            (void)attempt_now(g, PWG_LANE_NONE, 7, address((unsigned)(now / SECOND) % 50u), PWG_WRONG, now);
    T_EQ_INT(logged, 2);
    logged = 0;
    for (cid = 100; cid < 200; cid++)
        for (i = 0; i < 40; i++)
            (void)attempt_now(g, PWG_LANE_NONE, cid, "192.0.2.1", PWG_WRONG, now);
    log_set_sink(no_line, NULL);
    log_set_level(was);
    T_ASSERT(logged >= 1 && logged <= 8);
    pwg_free(g);
}

/* Anything in any order, by a seed: nobody is left waiting, and the memory
 * comes back. */
static void test_any(void)
{
    enum { N = 300 };
    pwguard *g = guard_new();
    attempt a[N];
    int used[N], i, k;
    uint32_t r = 12345;
    long long now = 0;
    pwg_stats st;
    T_CASE("password guard: anything in any order leaves nobody waiting");
    memset(used, 0, sizeof used);
    for (k = 0; k < 200000; k++) {
        r = r * 1664525u + 1013904223u;
        i = (int)((r >> 8) % N);
        now += (r >> 4) % 40u;
        if (!used[i]) {
            int v = ask(g, &a[i], (int)((r >> 20) % PWG_LANES), 1 + (int)((r >> 12) % 50u), address((r >> 16) % 7u), now);
            used[i] = v >= PWG_WAIT;
        } else if (a[i].verdict == PWG_CHECK) {
            pwg_done(g, &a[i].t, 1 + (int)((r >> 24) % 3u), now);
            used[i] = 0;
        } else if (a[i].verdict != PWG_WAIT) { /* it waited and was refused */
            used[i] = 0;
        }
        if (r % 5000u == 0)
            pwg_sweep(g, now);
    }
    for (i = 0; i < N; i++) {
        int j;
        for (j = 0; j < N; j++)
            if (used[j] && a[j].verdict == PWG_CHECK) {
                pwg_done(g, &a[j].t, PWG_RIGHT, now);
                used[j] = 0;
            }
    }
    for (i = 0; i < N; i++)
        T_ASSERT(!used[i] || a[i].verdict != PWG_WAIT);
    pwg_get_stats(g, &st);
    T_EQ_INT(st.waiting, 0);
    pwg_sweep(g, now + 40 * DAY);
    T_EQ_INT((long long)bytes(g), 0);
    pwg_free(g);
}

void suite_pwguard(void)
{
    log_set_sink(no_line, NULL);
    test_address();
    test_ipv6();
    test_attack();
    test_restart();
    test_shared();
    test_neighbour();
    test_logins();
    test_seen();
    test_places();
    test_many();
    test_log();
    test_any();
    log_set_sink(NULL, NULL);
}
