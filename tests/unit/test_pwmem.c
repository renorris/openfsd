/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Remembered passwords (app/pwmem.h), how long a refusal takes (app/pwpace.h),
 * and both together in auth_password. Whether bcrypt ran is counted, and time is
 * a made-up clock: nothing here is measured. */
#include <stdlib.h>
#include <string.h>

#include "app/auth.h"
#include "app/pwmem.h"
#include "app/settings.h"
#include "core/thread.h"
#include "crypto/crypto.h"
#include "harness.h"
#include "store_env.h"
#include "suites.h"

#define HOUR (3600LL * 1000)

static unsigned long long bcrypts(pwmem *m)
{
    pwmem_stats st;
    pwmem_get_stats(m, &st);
    return st.bcrypts;
}

static size_t entries(pwmem *m)
{
    pwmem_stats st;
    pwmem_get_stats(m, &st);
    return st.entries;
}

/* A hash of the lowest cost there is: these tests make many. */
static void hash_of(slice password, char out[BCRYPT_HASH_LEN + 1])
{
    T_EQ_INT(bcrypt_hash(password, 4, out), 0);
}

static int check(pwmem *m, int cid, const char *password, const char *hash, long long now)
{
    return pwmem_verify(m, cid, slice_cstr(password), slice_cstr(hash), now, NULL);
}

static void test_memory(void)
{
    char h[BCRYPT_HASH_LEN + 1], h2[BCRYPT_HASH_LEN + 1], costly[BCRYPT_HASH_LEN + 1];
    pwmem *m = pwmem_new(0);
    pwmem_stats st;
    T_ASSERT(m != NULL);
    hash_of(slice_cstr("right"), h);
    hash_of(slice_cstr("right"), h2);

    T_CASE("password memory: a wrong password before a right one always takes a bcrypt");
    T_EQ_INT(check(m, 7, "wrong", h, 0), 0);
    T_EQ_INT(check(m, 7, "wrong", h, 0), 0);
    T_EQ_INT((long long)bcrypts(m), 2);
    T_EQ_INT((long long)entries(m), 0);

    T_CASE("password memory: after a right one, right and wrong are known without bcrypt");
    T_EQ_INT(check(m, 7, "right", h, 0), 1);
    T_EQ_INT((long long)bcrypts(m), 3);
    T_EQ_INT(check(m, 7, "right", h, 1), 1);
    T_EQ_INT(check(m, 7, "wrong", h, 1), 0);
    T_EQ_INT(check(m, 7, "", h, 1), 0);
    T_EQ_INT(check(m, 7, "right", h, 2), 1); /* a wrong one leaves it as it is */
    pwmem_get_stats(m, &st);
    T_EQ_INT((long long)st.bcrypts, 3);
    T_EQ_INT((long long)st.right, 2);
    T_EQ_INT((long long)st.wrong, 2);
    T_EQ_INT((long long)st.entries, 1);

    T_CASE("password memory: another account with the same hash and password is another account");
    T_EQ_INT(check(m, 8, "right", h, 2), 1);
    T_EQ_INT((long long)bcrypts(m), 4);

    T_CASE("password memory: another hash of the same password is not known, and takes its place");
    T_EQ_INT(check(m, 7, "right", h2, 3), 1);
    T_EQ_INT((long long)bcrypts(m), 5);
    T_EQ_INT(check(m, 7, "right", h2, 3), 1);
    T_EQ_INT((long long)bcrypts(m), 5);
    T_EQ_INT(check(m, 7, "right", h, 3), 1);
    T_EQ_INT((long long)bcrypts(m), 6);
    T_EQ_INT((long long)entries(m), 2);

    T_CASE("password memory: a hash that bcrypt does not take is refused, and nothing is kept of it");
    memcpy(costly, h, sizeof costly);
    costly[4] = '1';
    costly[5] = '7';
    T_EQ_INT(check(m, 9, "right", costly, 3), 0);
    T_EQ_INT(check(m, 9, "right", "", 3), 0);
    T_EQ_INT(check(m, 9, "right", "x", 3), 0);
    T_EQ_INT((long long)bcrypts(m), 6);
    T_EQ_INT((long long)entries(m), 2);

    T_CASE("password memory: whether it knows a password to be right is told without bcrypt, and it says if bcrypt ran");
    {
        int ran = -1;
        T_EQ_INT(pwmem_knows(m, 7, slice_cstr("right"), slice_cstr(h), 4), 1);
        T_EQ_INT(pwmem_knows(m, 7, slice_cstr("wrong"), slice_cstr(h), 4), 0);
        T_EQ_INT(pwmem_knows(m, 9, slice_cstr("right"), slice_cstr(h), 4), 0);
        T_EQ_INT(pwmem_knows(m, 7, slice_cstr("right"), slice_cstr("x"), 4), 0);
        T_EQ_INT(pwmem_knows(NULL, 7, slice_cstr("right"), slice_cstr(h), 4), 0);
        T_EQ_INT((long long)bcrypts(m), 6);
        T_EQ_INT(pwmem_verify(m, 7, slice_cstr("wrong"), slice_cstr(h), 4, &ran), 0);
        T_EQ_INT(ran, 0);
        T_EQ_INT(pwmem_verify(m, 9, slice_cstr("wrong"), slice_cstr(h), 4, &ran), 0);
        T_EQ_INT(ran, 1);
        T_EQ_INT(pwmem_verify(m, 9, slice_cstr("wrong"), slice_cstr("x"), 4, &ran), 0);
        T_EQ_INT(ran, 0);
        T_EQ_INT(pwmem_verify(NULL, 7, slice_cstr("right"), slice_cstr(h), 4, &ran), 1);
        T_EQ_INT(ran, 1);
        T_EQ_INT((long long)bcrypts(m), 7);
        T_EQ_INT(pwmem_knows(m, 7, slice_cstr("right"), slice_cstr(h2), 5), 0); /* a new password: the old one goes */
        T_EQ_INT((long long)entries(m), 1);
    }
    pwmem_free(m);

    T_CASE("password memory: without one, bcrypt decides");
    T_EQ_INT(check(NULL, 7, "right", h, 0), 1);
    T_EQ_INT(check(NULL, 7, "wrong", h, 0), 0);
    pwmem_get_stats(NULL, &st);
    T_EQ_INT((long long)st.entries, 0);
    pwmem_free(NULL);
}

static void test_expiry(void)
{
    char h[BCRYPT_HASH_LEN + 1];
    pwmem *m = pwmem_new(0);
    T_ASSERT(m != NULL);
    hash_of(slice_cstr("right"), h);

    T_CASE("password memory: 24 hours after bcrypt ran it runs again, however often the password was used");
    T_EQ_INT(check(m, 1, "right", h, 5), 1);
    T_EQ_INT(check(m, 1, "right", h, 5 + 12 * HOUR), 1);
    T_EQ_INT(check(m, 1, "right", h, 5 + 24 * HOUR - 1), 1);
    T_EQ_INT((long long)bcrypts(m), 1);
    T_EQ_INT(check(m, 1, "right", h, 5 + 24 * HOUR), 1);
    T_EQ_INT((long long)bcrypts(m), 2);
    T_EQ_INT(check(m, 1, "right", h, 5 + 48 * HOUR - 1), 1);
    T_EQ_INT((long long)bcrypts(m), 2);

    T_CASE("password memory: nor is a wrong password refused by what is too old");
    T_EQ_INT(check(m, 1, "wrong", h, 5 + 48 * HOUR), 0);
    T_EQ_INT((long long)bcrypts(m), 3);
    T_EQ_INT((long long)entries(m), 0);

    T_CASE("password memory: what is too old goes when anybody's password is checked");
    T_EQ_INT(check(m, 1, "right", h, 100 * HOUR), 1);
    T_EQ_INT(check(m, 2, "right", h, 101 * HOUR), 1);
    T_EQ_INT(check(m, 3, "right", h, 110 * HOUR), 1);
    T_EQ_INT(check(m, 1, "right", h, 111 * HOUR), 1);
    T_EQ_INT((long long)entries(m), 3);
    T_EQ_INT(check(m, 9, "wrong", h, 125 * HOUR), 0);
    T_EQ_INT((long long)entries(m), 1);
    T_EQ_INT(check(m, 9, "wrong", h, 134 * HOUR), 0);
    T_EQ_INT((long long)entries(m), 0);
    pwmem_free(m);
}

static void test_bounds(void)
{
    char h[BCRYPT_HASH_LEN + 1];
    pwmem *m = pwmem_new(3);
    unsigned long long n;
    int i;
    T_ASSERT(m != NULL);
    hash_of(slice_cstr("right"), h);

    T_CASE("password memory: when it is full, whoever has not logged in for the longest time goes");
    for (i = 1; i <= 3; i++)
        T_EQ_INT(check(m, i, "right", h, i), 1);
    T_EQ_INT(check(m, 1, "right", h, 4), 1);
    T_EQ_INT(check(m, 2, "wrong", h, 5), 0); /* a wrong password is no login: nobody keeps an account in with it */
    T_EQ_INT((long long)bcrypts(m), 3);
    T_EQ_INT(check(m, 4, "right", h, 6), 1); /* 2 goes */
    T_EQ_INT((long long)entries(m), 3);
    n = bcrypts(m);
    T_EQ_INT(check(m, 1, "right", h, 7), 1);
    T_EQ_INT(check(m, 3, "right", h, 7), 1);
    T_EQ_INT(check(m, 4, "right", h, 7), 1);
    T_EQ_INT((long long)(bcrypts(m) - n), 0);
    T_EQ_INT(check(m, 2, "right", h, 8), 1); /* 1 goes */
    T_EQ_INT((long long)(bcrypts(m) - n), 1);
    T_EQ_INT(check(m, 3, "right", h, 9), 1);
    T_EQ_INT((long long)(bcrypts(m) - n), 1);
    T_EQ_INT(check(m, 1, "right", h, 9), 1);
    T_EQ_INT((long long)(bcrypts(m) - n), 2);
    pwmem_free(m);

    T_CASE("password memory: no more than its size, and wrong passwords take no room");
    m = pwmem_new(100);
    T_ASSERT(m != NULL);
    for (i = 0; i < 250; i++) {
        T_EQ_INT(check(m, 1000 + i, "right", h, i), 1);
        T_ASSERT(entries(m) <= 100);
    }
    T_EQ_INT((long long)entries(m), 100);
    for (i = 0; i < 50; i++)
        T_EQ_INT(check(m, 5000 + i, "wrong", h, 300), 0);
    n = bcrypts(m);
    for (i = 150; i < 250; i++)
        T_EQ_INT(check(m, 1000 + i, "right", h, 301), 1);
    T_EQ_INT((long long)(bcrypts(m) - n), 0);
    pwmem_free(m);

    T_CASE("password memory: as it grows, everybody in it stays known");
    m = pwmem_new(0);
    T_ASSERT(m != NULL);
    for (i = 0; i < 300; i++)
        T_EQ_INT(check(m, 800000 + 64 * i, "right", h, i), 1);
    n = bcrypts(m);
    for (i = 0; i < 300; i++) {
        T_EQ_INT(check(m, 800000 + 64 * i, "wrong", h, 400), 0);
        T_EQ_INT(check(m, 800000 + 64 * i, "right", h, 400), 1);
    }
    T_EQ_INT((long long)(bcrypts(m) - n), 0);
    T_EQ_INT((long long)entries(m), 300);
    pwmem_free(m);
}

/* ---- the same answer as bcrypt ---- */

static uint32_t rnd(uint32_t *s)
{
    *s = *s * 1664525u + 1013904223u;
    return *s >> 8;
}

/* A password near to p: often another one to a person, and the same to bcrypt. */
static size_t variant(uint32_t *s, const char *p, size_t n, char *out, size_t cap)
{
    size_t k;
    memcpy(out, p, n);
    switch (rnd(s) % 6u) {
    case 0: /* over again after a NUL, as bcrypt does itself */
        for (k = rnd(s) % 3u + 1u; k > 0 && n + 1u + n <= cap && n < 90u; k--) {
            out[n] = '\0';
            memmove(out + n + 1u, out, n);
            n = n * 2u + 1u;
        }
        break;
    case 1: /* more at the end: past byte 72 it does not count */
        for (k = rnd(s) % 12u; k > 0 && n < cap; k--)
            out[n++] = (char)("ab\0"[rnd(s) % 3u]);
        break;
    case 2: /* less */
        k = rnd(s) % 12u;
        n = n > k ? n - k : 0;
        break;
    case 3: /* one byte is another */
        if (n)
            out[rnd(s) % n] ^= 1;
        break;
    case 4: /* NULs at the end */
        for (k = rnd(s) % 4u; k > 0 && n < cap; k--)
            out[n++] = '\0';
        break;
    default:
        break;
    }
    return n;
}

static void test_as_bcrypt(void)
{
    char p[96], q[256], h[BCRYPT_HASH_LEN + 1];
    unsigned char ka[BCRYPT_KEY_LEN], kb[BCRYPT_KEY_LEN];
    int i, j, same = 0, other = 0, twins = 0;
    uint32_t s = 20261229u;
    pwmem *m = pwmem_new(0);
    T_ASSERT(m != NULL);

    T_CASE("password memory: what bcrypt takes for the same password is the same");
    hash_of(slice_cstr("ab"), h);
    T_EQ_INT(check(m, 1, "ab", h, 0), 1);
    T_EQ_INT(pwmem_verify(m, 1, slice_make("ab\0ab", 5), slice_cstr(h), 0, NULL), 1);
    T_EQ_INT(pwmem_verify(m, 1, slice_make("ab\0", 3), slice_cstr(h), 0, NULL), bcrypt_verify(slice_make("ab\0", 3), slice_cstr(h)));
    memset(q, 'x', sizeof q);
    hash_of(slice_make(q, 72), h);
    T_EQ_INT(pwmem_verify(m, 2, slice_make(q, 100), slice_cstr(h), 0, NULL), 1);
    T_EQ_INT(pwmem_verify(m, 2, slice_make(q, 72), slice_cstr(h), 0, NULL), 1);
    T_EQ_INT(pwmem_verify(m, 2, slice_make(q, 71), slice_cstr(h), 0, NULL), 0);
    T_EQ_INT((long long)bcrypts(m), 2);
    hash_of(slice_cstr(""), h);
    T_EQ_INT(check(m, 3, "", h, 0), 1);
    T_EQ_INT(pwmem_verify(m, 3, slice_make("\0\0\0", 3), slice_cstr(h), 0, NULL), 1);
    T_EQ_INT((long long)bcrypts(m), 3);

    T_CASE("password memory: random passwords and their neighbours are judged as by bcrypt");
    for (i = 0; i < 60; i++) {
        size_t n = i % 3 ? rnd(&s) % 12u : 60u + rnd(&s) % 20u, k;
        unsigned long long before;
        for (k = 0; k < n; k++)
            p[k] = (char)("aab\0\xff"[rnd(&s) % 5u]);
        hash_of(slice_make(p, n), h);
        T_EQ_INT(pwmem_verify(m, 100 + i, slice_make(p, n), slice_cstr(h), 0, NULL), 1);
        before = bcrypts(m);
        for (j = 0; j < 12; j++) {
            size_t qn = variant(&s, p, n, q, sizeof q);
            int want = bcrypt_verify(slice_make(q, qn), slice_cstr(h));
            T_EQ_INT(pwmem_verify(m, 100 + i, slice_make(q, qn), slice_cstr(h), 0, NULL), want);
            bcrypt_key(slice_make(p, n), ka);
            bcrypt_key(slice_make(q, qn), kb);
            T_EQ_INT(memcmp(ka, kb, sizeof ka) == 0, want);
            same += want;
            other += !want;
            twins += want && (qn != n || memcmp(p, q, n) != 0);
        }
        T_EQ_INT((long long)(bcrypts(m) - before), 0);
    }
    T_ASSERT(same > 50 && other > 50 && twins > 20);
    pwmem_free(m);
}

/* ---- threads ---- */

#define CROWD 8
#define CROWD_ACCOUNTS 12

typedef struct {
    pwmem *m;
    const char (*hash)[BCRYPT_HASH_LEN + 1];
    uint32_t seed;
    int wrong_answers;
} crowd;

static void crowd_run(void *arg)
{
    crowd *c = arg;
    int i;
    for (i = 0; i < 300; i++) {
        int a = (int)(rnd(&c->seed) % CROWD_ACCOUNTS), right = rnd(&c->seed) % 4u != 0;
        /* Two hashes of each account: its password is changed all the time. */
        const char *h = c->hash[rnd(&c->seed) % 16u == 0];
        c->wrong_answers += check(c->m, 1 + a, right ? "right" : "wrong", h, i) != right;
    }
}

static void test_threads(void)
{
    static char h[2][BCRYPT_HASH_LEN + 1];
    crowd c[CROWD];
    thread_t t[CROWD];
    pwmem_stats st;
    pwmem *m = pwmem_new(8); /* fewer than there are accounts */
    int i, wrong = 0;
    T_ASSERT(m != NULL);
    hash_of(slice_cstr("right"), h[0]);
    hash_of(slice_cstr("right"), h[1]);

    T_CASE("password memory: many threads at once get the right answers");
    for (i = 0; i < CROWD; i++) {
        c[i].m = m;
        c[i].hash = (const char (*)[BCRYPT_HASH_LEN + 1])h;
        c[i].seed = (uint32_t)i * 7919u + 1u;
        c[i].wrong_answers = 0;
        T_EQ_INT(thread_start(&t[i], crowd_run, &c[i]), 0);
    }
    for (i = 0; i < CROWD; i++) {
        thread_join(t[i]);
        wrong += c[i].wrong_answers;
    }
    T_EQ_INT(wrong, 0);
    pwmem_get_stats(m, &st);
    T_ASSERT(st.entries <= 8 && st.entries > 0);
    T_ASSERT(st.right > 0 && st.wrong > 0);
    T_EQ_INT((long long)(st.bcrypts + st.right + st.wrong), CROWD * 300);
    pwmem_free(m);
}

/* ---- how long a refusal takes ---- */

/* A clock that a sleep moves on, and each bcrypt too, by 40 to 59 ms. */
typedef struct {
    long long slept, longest, spun; /* slept: all the time that passed otherwise */
    pwpace *p;
    pwmem *m; /* bcrypts of these two are counted (m may be NULL) */
    int stop_at; /* the sleep in which the server stops; 0: none */
    int sleeps;
    int late; /* percent that each sleep is longer than it was asked for */
} fake;

static unsigned long long for_nothing(pwpace *p)
{
    pwpace_stats st;
    pwpace_get_stats(p, &st);
    return st.bcrypts;
}

static long long cost_of(unsigned long long i) { return 40000 + (long long)(i * 7u % 20u) * 1000; }

static long long fake_now(void *ud)
{
    const fake *f = ud;
    unsigned long long i, n = for_nothing(f->p) + (f->m != NULL ? bcrypts(f->m) : 0);
    long long t = 1000000000 + f->slept;
    for (i = 0; i < n; i++)
        t += cost_of(i);
    return t;
}

static void fake_sleep(void *ud, long long us)
{
    fake *f = ud;
    f->slept += us + us * f->late / 100;
    if (us > f->longest)
        f->longest = us;
    if (++f->sleeps == f->stop_at)
        pwpace_stop(f->p);
}

static void fake_spin(void *ud, long long us)
{
    fake *f = ud;
    f->slept += us;
    f->spun += us;
}

static void fake_open(fake *f, pwmem *m)
{
    pwpace_clock c;
    memset(f, 0, sizeof *f);
    c.now_us = fake_now;
    c.sleep_us = fake_sleep;
    c.spin_us = fake_spin;
    c.ud = f;
    f->m = m;
    f->p = pwpace_new(&c);
    T_ASSERT(f->p != NULL);
}

/* A real check that took so long. */
static void took(fake *f, long long us)
{
    long long begin = pwpace_begin(f->p);
    f->slept += us;
    pwpace_took(f->p, begin);
}

/* How long a refusal is on its thread that has nothing to check; -1: it runs a bcrypt. */
static long long refusal(fake *f)
{
    long long begin = pwpace_begin(f->p);
    return pwpace_wait(f->p, begin) == 0 ? pwpace_begin(f->p) - begin : -1;
}

static void test_pace(void)
{
    static const long long TOOK[] = {52000, 41000, 47000, 90000, 44000, 45000, 60000, 43000};
    fake f;
    long long least = 1 << 30, most = 0, sum = 0, begin;
    int i, slow = 0, same = 0;
    fake_open(&f, NULL);

    T_CASE("refusals: until a few checks were measured, each runs a bcrypt");
    T_EQ_INT(refusal(&f), -1);
    for (i = 0; i < (int)PWPACE_ENOUGH; i++) {
        T_EQ_INT(refusal(&f), -1);
        took(&f, TOOK[i]);
    }
    T_ASSERT(refusal(&f) > 0);

    T_CASE("refusals: then they take as long as one of the last eight, the slow ones as often as those came");
    for (i = 0; i < 8; i++)
        took(&f, 1000000); /* all these are forgotten */
    for (i = 0; i < 8; i++)
        took(&f, TOOK[i]);
    for (i = 0; i < 400; i++) {
        long long d;
        int k;
        f.slept = 0; /* no time passes: the eight stay as they are */
        for (k = 0; k < 8; k++)
            took(&f, TOOK[k]);
        d = refusal(&f);
        sum += d;
        slow += d > 80000;
        least = d < least ? d : least;
        most = d > most ? d : most;
        for (k = 0; k < 8; k++)
            same += d == TOOK[k];
    }
    T_ASSERT(least >= 41000 && most <= 90000 + 49000 / 2 + 1);
    T_ASSERT(sum / 400 > 48000 && sum / 400 < 58000); /* on average as they did: 52750 */
    T_ASSERT(slow > 20 && slow < 100);                /* one in eight */
    T_ASSERT(same < 100); /* few are exactly as long as a check was that somebody may have made */

    T_CASE("refusals: the time since the check began counts, not since it found nothing to do");
    begin = pwpace_begin(f.p);
    f.slept += 30000;
    T_EQ_INT(pwpace_wait(f.p, begin), 0);
    T_ASSERT(pwpace_begin(f.p) - begin >= 41000 && pwpace_begin(f.p) - begin <= 115000);
    begin = pwpace_begin(f.p);
    f.slept += 200000;
    T_EQ_INT(pwpace_wait(f.p, begin), 0);
    T_EQ_INT(pwpace_begin(f.p) - begin, 200000);

    T_CASE("refusals: they sleep, but for the last moment");
    f.spun = 0;
    T_ASSERT(refusal(&f) > 0);
    T_ASSERT(f.spun > 0 && f.spun <= PWPACE_SPIN_US);

    T_CASE("refusals: when the last check was 10 s ago, one is made for nothing, and then they sleep again");
    f.slept += PWPACE_FRESH_US;
    begin = (long long)for_nothing(f.p);
    T_EQ_INT(refusal(&f), -1);
    took(&f, 50000);
    T_ASSERT(refusal(&f) >= 0);
    T_EQ_INT((long long)for_nothing(f.p) - begin, 1);

    T_CASE("refusals: what is a minute old says nothing any more");
    f.slept += PWPACE_OLD_US;
    for (i = 0; i < (int)PWPACE_ENOUGH; i++) {
        T_EQ_INT(refusal(&f), -1);
        took(&f, 70000);
    }
    for (i = 0; i < 20; i++)
        T_EQ_INT(refusal(&f), 70000);

    T_CASE("refusals: a check that took far longer, or far shorter, than all others makes them forgotten");
    for (i = 0; i < 8; i++)
        took(&f, 50000 + i * 100);
    T_ASSERT(refusal(&f) >= 50000 && refusal(&f) < 52000);
    took(&f, 100000); /* now the machine is busy */
    for (i = 1; i < (int)PWPACE_ENOUGH; i++) {
        T_EQ_INT(refusal(&f), -1);
        took(&f, 100000);
    }
    for (i = 0; i < 20; i++)
        T_EQ_INT(refusal(&f), 100000);
    took(&f, 50000); /* and not any more */
    for (i = 1; i < (int)PWPACE_ENOUGH; i++) {
        T_EQ_INT(refusal(&f), -1);
        took(&f, 50000);
    }
    T_EQ_INT(refusal(&f), 50000);

    T_CASE("refusals: one that took a little longer may be chance, but not two in a row");
    for (i = 0; i < 8; i++)
        took(&f, 50000 + i * 100);
    took(&f, 65000);
    T_ASSERT(refusal(&f) > 0);
    for (i = 0; i < 8; i++)
        took(&f, 50000 + i * 100);
    T_ASSERT(refusal(&f) > 0);
    took(&f, 65000);
    took(&f, 66000);
    for (i = 2; i < (int)PWPACE_ENOUGH; i++) {
        T_EQ_INT(refusal(&f), -1);
        took(&f, 65000);
    }
    for (i = 0; i < 20; i++)
        T_ASSERT(refusal(&f) >= 65000);
    took(&f, 50000);
    T_ASSERT(refusal(&f) > 0);
    took(&f, 50000);
    T_EQ_INT(refusal(&f), -1);

    T_CASE("refusals: that every sleep is longer than it was asked for does not show");
    for (i = 0; i < (int)PWPACE_KEPT; i++)
        took(&f, 50000);
    f.late = 10;
    for (i = 0; i < 20; i++)
        T_EQ_INT(refusal(&f), 50000);
    f.late = 0;

    T_CASE("refusals: nobody sleeps for more than a second");
    for (i = 0; i < 8; i++)
        took(&f, 5000000);
    T_EQ_INT(refusal(&f), PWPACE_MAX_US);

    T_CASE("refusals: they sleep in short pieces, and wake when the server stops");
    f.longest = 0;
    f.sleeps = 0;
    f.stop_at = 3;
    T_ASSERT(refusal(&f) <= 3 * PWPACE_SLICE_US);
    T_ASSERT(f.longest <= PWPACE_SLICE_US);
    T_EQ_INT(refusal(&f), 0);
    pwpace_free(f.p);

    T_CASE("refusals: without one, a bcrypt each");
    T_EQ_INT(pwpace_wait(NULL, pwpace_begin(NULL)), -1);
    pwpace_took(NULL, 0);
    pwpace_stop(NULL);
    fake_open(&f, NULL);
    pwpace_stop(f.p);
    T_EQ_INT(refusal(&f), 0); /* nor is a bcrypt run for nothing then */
    pwpace_free(f.p);
    pwpace_free(NULL);
}

/* ---- with accounts in the store ---- */

/* All runs of one login: 0, AUTH_WRONG or AUTH_NO_ANSWER. */
static int login(auth *a, int cid, slice password, store_user *u)
{
    fsd_auth_state t;
    int rc, runs = 0;
    memset(&t, 0, sizeof t);
    do
        rc = auth_password(a, &t, cid, password, 0, u);
    while (rc > 0 && ++runs < 3);
    T_ASSERT(rc <= 0);
    return rc;
}

static void test_accounts(store *d)
{
    settings *st = settings_load(d);
    store_user u, got;
    fsd_auth_result r;
    char h[BCRYPT_HASH_LEN + 1];
    auth a;
    T_ASSERT(st != NULL);
    a.d = d;
    a.s = st;
    a.mem = pwmem_new(0);
    a.pace = NULL;
    memset(&u, 0, sizeof u);
    u.cid = 4000;
    u.network_rating = 5;
    hash_of(slice_cstr("first"), u.password_hash);
    T_EQ_INT(store_user_create(d, &u), 0);

    T_CASE("login: the second one of an account takes no bcrypt, nor does a wrong password after it");
    T_EQ_INT(login(&a, 4000, slice_cstr("first"), &got), 0);
    T_EQ_INT((long long)bcrypts(a.mem), 1);
    T_EQ_INT(login(&a, 4000, slice_cstr("first"), &got), 0);
    T_EQ_INT(got.network_rating, 5);
    T_EQ_INT(login(&a, 4000, slice_cstr("nope"), &got), -1);
    T_EQ_INT((long long)bcrypts(a.mem), 1);

    T_CASE("login: a CID without an account, or without a password, takes none either");
    T_EQ_INT(login(&a, 4999, slice_cstr("first"), &got), -1);
    T_EQ_INT(login(&a, 0, slice_cstr("first"), &got), -1);
    T_EQ_INT(login(&a, -4000, slice_cstr("first"), &got), -1);
    memset(&got, 0, sizeof got);
    got.cid = 4001;
    got.network_rating = 1;
    memcpy(got.password_hash, "x", 2);
    T_EQ_INT(store_user_create(d, &got), 0);
    T_EQ_INT(login(&a, 4001, slice_cstr("x"), &got), -1);
    T_EQ_INT((long long)bcrypts(a.mem), 1);

    T_CASE("login: a rating is the store's, whatever is remembered");
    u.network_rating = 2;
    T_EQ_INT(store_user_update(d, &u), 0);
    memset(&r, 0, sizeof r);
    auth_fsd_callback(&a, 4000, "first", 5, &r); /* remembered: one call */
    T_ASSERT(r.ok && r.max_rating == 2);
    u.network_rating = 0; /* suspended */
    T_EQ_INT(store_user_update(d, &u), 0);
    memset(&r, 0, sizeof r);
    auth_fsd_callback(&a, 4000, "first", 5, &r); /* remembered: one call */
    T_ASSERT(r.ok && r.max_rating < 1); /* the servers refuse it: "suspended" */
    T_EQ_INT((long long)bcrypts(a.mem), 1);
    u.network_rating = 5;
    T_EQ_INT(store_user_update(d, &u), 0);

    T_CASE("login: after a change of password the old one is refused and the new one is right");
    hash_of(slice_cstr("second"), u.password_hash);
    T_EQ_INT(store_user_update(d, &u), 0);
    T_EQ_INT(login(&a, 4000, slice_cstr("first"), &got), -1);
    T_EQ_INT((long long)bcrypts(a.mem), 2);
    T_EQ_INT(login(&a, 4000, slice_cstr("second"), &got), 0);
    T_EQ_INT(login(&a, 4000, slice_cstr("first"), &got), -1);
    T_EQ_INT((long long)bcrypts(a.mem), 3);

    T_CASE("login: a deleted account is gone, and one made again has its own password");
    T_EQ_INT(store_user_delete(d, 4000), 0);
    T_EQ_INT(login(&a, 4000, slice_cstr("second"), &got), -1);
    T_EQ_INT((long long)bcrypts(a.mem), 3);
    memset(&u, 0, sizeof u);
    u.cid = 4000;
    u.network_rating = 1;
    hash_of(slice_cstr("third"), u.password_hash);
    T_EQ_INT(store_user_create(d, &u), 0);
    T_EQ_INT(login(&a, 4000, slice_cstr("second"), &got), -1);
    T_EQ_INT(login(&a, 4000, slice_cstr("third"), &got), 0);
    T_EQ_INT(got.network_rating, 1);
    T_EQ_INT((long long)bcrypts(a.mem), 5);

    T_CASE("login: a hash that would take too long is refused without it");
    memcpy(h, u.password_hash, sizeof h);
    u.password_hash[4] = '1';
    u.password_hash[5] = '7';
    T_EQ_INT(store_user_update(d, &u), 0);
    T_EQ_INT(login(&a, 4000, slice_cstr("third"), &got), -1);
    memcpy(u.password_hash, h, sizeof h);
    T_EQ_INT(store_user_update(d, &u), 0);
    T_EQ_INT((long long)bcrypts(a.mem), 5);

    T_CASE("login: without a memory everything is as bcrypt says");
    pwmem_free(a.mem);
    a.mem = NULL;
    T_EQ_INT(login(&a, 4000, slice_cstr("third"), &got), 0);
    T_EQ_INT(login(&a, 4000, slice_cstr("second"), &got), -1);
    settings_free(st);
}

/* ---- what a login does to the thread of the checks ---- */

typedef struct {
    int looks, checks, afters; /* runs */
    int bcrypts;
    long long on_thread, look_us;
    int rc;
} trace;

static trace traced(auth *a, fake *f, int cid, const char *password, int below)
{
    trace t;
    fsd_auth_state st;
    store_user u;
    unsigned long long had = bcrypts(a->mem) + for_nothing(f->p);
    long long t0 = fake_now(f);
    memset(&t, 0, sizeof t);
    memset(&st, 0, sizeof st);
    t.looks = 1;
    t.rc = auth_password(a, &st, cid, slice_cstr(password), below, &u);
    t.look_us = fake_now(f) - t0;
    if (t.rc == AUTH_NEXT_CHECK) {
        t.checks = 1;
        t0 = fake_now(f);
        t.rc = auth_password(a, &st, cid, slice_cstr(password), below, &u);
        t.on_thread = fake_now(f) - t0;
        if (t.rc == AUTH_NEXT_PLAIN) {
            t.afters = 1;
            t0 = fake_now(f);
            t.rc = auth_password(a, &st, cid, slice_cstr(password), below, &u);
            T_EQ_INT(fake_now(f) - t0, 0);
        }
    }
    t.bcrypts = (int)(bcrypts(a->mem) + for_nothing(f->p) - had);
    return t;
}

static void add_account(store *d, int cid, int rating, const char *hash)
{
    store_user u;
    memset(&u, 0, sizeof u);
    u.cid = cid;
    u.network_rating = rating;
    memcpy(u.password_hash, hash, strlen(hash) + 1);
    T_EQ_INT(store_user_create(d, &u), 0);
}

/* A refusal is one check that takes from 40 ms to what the longest of the last took, whatever the reason. */
static void test_all_alike(store *d)
{
    /* Who has no hash, one that is no hash, one of a cost never allowed, a cheap one. */
    enum { STRANGER = 6000, KNOWN, EXISTS, NO_HASH, BAD_HASH, COSTLY, CHEAP, SUSPENDED, NOBODY_AT_ALL };
    char h[BCRYPT_HASH_LEN + 1], right[BCRYPT_HASH_LEN + 1], cheap[BCRYPT_HASH_LEN + 1];
    auth a;
    fake f;
    trace t;
    store_user u;
    fsd_auth_state st;
    int round, cid;
    a.d = d;
    a.s = NULL;
    a.mem = pwmem_new(0);
    fake_open(&f, a.mem);
    a.pace = f.p;
    T_EQ_INT(bcrypt_hash(slice_cstr("right"), AUTH_BCRYPT_COST, h), 0);
    memcpy(right, h, sizeof right);
    hash_of(slice_cstr("right"), cheap);
    add_account(d, KNOWN, 1, h);
    add_account(d, EXISTS, 1, h);
    add_account(d, NO_HASH, 1, "");
    add_account(d, BAD_HASH, 1, "$2b$10$short");
    add_account(d, CHEAP, 1, cheap);
    add_account(d, SUSPENDED, 0, h);
    h[4] = '3';
    h[5] = '0';
    add_account(d, COSTLY, 1, h);

    T_CASE("logins: a right password takes a check the first time, and is told at the first look after that");
    t = traced(&a, &f, KNOWN, "right", 1);
    T_ASSERT(t.rc == 0 && t.checks == 1 && t.afters == 1 && t.bcrypts == 1);
    t = traced(&a, &f, KNOWN, "right", 1);
    T_ASSERT(t.rc == 0 && t.checks == 0 && t.bcrypts == 0);

    T_CASE("logins: every refused password is one check and no more, and takes as long as one");
    for (round = 0; round < 4; round++) {
        int bcrypt_runs = 0;
        for (cid = STRANGER; cid <= NOBODY_AT_ALL; cid++) {
            t = traced(&a, &f, cid == NOBODY_AT_ALL ? -5 : cid, cid == SUSPENDED ? "right" : "wrong", 1);
            T_EQ_INT(t.rc, AUTH_WRONG);
            T_EQ_INT(t.look_us, 0);
            T_EQ_INT(t.checks, 1);
            T_EQ_INT(t.afters, 0);
            T_ASSERT(t.on_thread >= 40000 && t.on_thread <= 59000 + 19000 / 2 + 1);
            if (cid != EXISTS && cid != SUSPENDED && cid != CHEAP)
                bcrypt_runs += t.bcrypts;
        }
        /* Not known how long one takes, known, and not any more. */
        T_EQ_INT(bcrypt_runs, round == 0 ? 2 : round == 1 ? 0 : 1);
        if (round > 0)
            f.slept += PWPACE_FRESH_US;
    }

    T_CASE("logins: a check that memory answers is counted once, whatever the account may do");
    for (round = 0; round < 3; round++) {
        static const struct { int cid; const char *password; int right, wrong; } ASKED[] = {
            {KNOWN, "right", 1, 0}, {KNOWN, "wrong", 0, 1}, {SUSPENDED, "right", 1, 0}, {STRANGER, "right", 0, 0}};
        size_t i;
        for (i = 0; i < sizeof ASKED / sizeof ASKED[0]; i++) {
            pwmem_stats was, is;
            pwmem_get_stats(a.mem, &was);
            t = traced(&a, &f, ASKED[i].cid, ASKED[i].password, 1);
            pwmem_get_stats(a.mem, &is);
            T_EQ_INT((long long)(is.right - was.right), ASKED[i].right);
            T_EQ_INT((long long)(is.wrong - was.wrong), ASKED[i].wrong);
            T_EQ_INT((long long)(is.bcrypts - was.bcrypts), 0);
        }
    }

    T_CASE("logins: of two at once with the same right password the second does not wait as if it were refused");
    {
        fsd_auth_state one, two;
        long long t0;
        memset(&one, 0, sizeof one);
        memset(&two, 0, sizeof two);
        add_account(d, NOBODY_AT_ALL + 1, 1, right);
        T_EQ_INT(auth_password(&a, &one, NOBODY_AT_ALL + 1, slice_cstr("right"), 0, &u), AUTH_NEXT_CHECK);
        T_EQ_INT(auth_password(&a, &two, NOBODY_AT_ALL + 1, slice_cstr("right"), 0, &u), AUTH_NEXT_CHECK);
        T_EQ_INT(auth_password(&a, &one, NOBODY_AT_ALL + 1, slice_cstr("right"), 0, &u), AUTH_NEXT_PLAIN);
        t0 = fake_now(&f);
        T_EQ_INT(auth_password(&a, &two, NOBODY_AT_ALL + 1, slice_cstr("right"), 0, &u), AUTH_NEXT_PLAIN);
        T_EQ_INT(fake_now(&f) - t0, 0);
    }

    T_CASE("logins: what is run for nothing takes as long as a check");
    {
        auth real = a;
        long long t0;
        real.pace = pwpace_new(NULL);
        memset(&st, 0, sizeof st);
        T_EQ_INT(auth_password(&real, &st, STRANGER, slice_cstr("no"), 0, &u), AUTH_NEXT_CHECK);
        t0 = loop_now_us();
        T_EQ_INT(auth_password(&real, &st, STRANGER, slice_cstr("no"), 0, &u), AUTH_WRONG);
        T_ASSERT(loop_now_us() - t0 > 5000); /* 40000 and more */
        pwpace_free(real.pace);
    }

    T_CASE("logins: a password that is changed while the old one is checked is not let in with that");
    memset(&st, 0, sizeof st);
    T_EQ_INT(auth_password(&a, &st, EXISTS, slice_cstr("right"), 0, &u), AUTH_NEXT_CHECK);
    T_EQ_INT(auth_password(&a, &st, EXISTS, slice_cstr("right"), 0, &u), AUTH_NEXT_PLAIN);
    T_EQ_INT(store_user_get(d, EXISTS, &u), 0);
    memcpy(u.password_hash, cheap, sizeof cheap);
    T_EQ_INT(store_user_update(d, &u), 0);
    T_EQ_INT(auth_password(&a, &st, EXISTS, slice_cstr("right"), 0, &u), AUTH_WRONG);
    memset(&st, 0, sizeof st);
    T_EQ_INT(auth_password(&a, &st, KNOWN, slice_cstr("no"), 0, &u), AUTH_NEXT_CHECK);
    T_EQ_INT(store_user_delete(d, KNOWN), 0);
    T_EQ_INT(auth_password(&a, &st, KNOWN, slice_cstr("no"), 0, &u), AUTH_WRONG);

    pwpace_free(f.p);
    pwmem_free(a.mem);
}

void suite_pwmem(void)
{
    int b;
    test_memory();
    test_expiry();
    test_bounds();
    test_as_bcrypt();
    test_threads();
    test_pace();
    for (b = 0; b < tstore_backends(); b++) {
        tstore t;
        store *d = tstore_open(&t, b);
        T_ASSERT(d != NULL);
        if (d == NULL)
            continue;
        test_accounts(d);
        test_all_alike(d);
        tstore_close(&t);
    }
}
