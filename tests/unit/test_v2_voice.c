/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 VOICE datagram bodies and LOOP_PUT recordings: golden fixtures
 * (tests/fixtures/v2/voice/, from an independent encoder) in both directions,
 * forwarding with a head per listener and one tail, limits, malformed input,
 * sequence numbers. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "core/buf.h"
#include "v2/motion.h"
#include "v2/msg.h"
#include "v2/voice.h"

static uint64_t g_rng = 0x766f696365ull;

static uint32_t rnd(uint32_t n)
{
    g_rng = g_rng * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)(g_rng >> 33) % n;
}

/* ---- golden fixtures --------------------------------------------------------- */

/* The packets of gen.py's opus(): 0x78, then a pattern. */
static slice opus(size_t n, unsigned salt)
{
    static char mem[4][256];
    static unsigned next;
    char *p = mem[next++ % 4u];
    size_t i;
    p[0] = 0x78;
    for (i = 1; i < n; i++)
        p[i] = (char)(unsigned char)((0x11u * i + salt) & 0xFFu);
    return slice_make(p, n);
}

static void set_audio(v2_voice_audio *a, uint16_t seq, unsigned n, slice f0, slice f1)
{
    memset(a, 0, sizeof *a);
    a->seq = seq;
    a->n = (uint8_t)n;
    a->frame[0] = f0;
    a->frame[1] = f1;
}

static int same_audio(const v2_voice_audio *a, const v2_voice_audio *b)
{
    unsigned i;
    if (a->seq != b->seq || a->n != b->n)
        return 0;
    for (i = 0; i < a->n; i++)
        if (!slice_eq(a->frame[i], b->frame[i]))
            return 0;
    return 1;
}

typedef struct {
    const char *name;
    uint8_t gen;
    uint32_t radios;
    uint16_t seq;
    uint8_t n;
    uint8_t len[2], salt[2];
} up_want;

static const up_want UP[] = {
    {"client-one", 5, 0x2, 1000, 1, {12, 0}, {0, 0}},
    {"client-two-radios", 5, 0x3, 1001, 1, {1, 0}, {0, 0}},
    {"client-radio-31", 255, 0x80000000u, 65535, 1, {1, 0}, {0, 0}},
    {"client-copy", 5, 0x2, 1000, 2, {12, 9}, {0, 5}},
    {"client-longest", 0, 0x80000081u, 0, 2, {160, 160}, {0, 9}},
    {"client-end", 5, 0x2, 1004, 0, {0, 0}, {0, 0}},
};

typedef struct {
    const char *name;
    uint16_t tx;
    uint8_t coupled, nheard;
    v2_voice_heard heard[V2_VOICE_HEARD_MAX];
    uint16_t seq;
    uint8_t n;
    uint8_t len[2], salt[2];
} down_want;

static const down_want DOWN[] = {
    {"server-one", 300, 0, 1, {{0, 188}}, 1000, 1, {12, 0}, {0, 0}},
    {"server-two-radios", 300, 0, 2, {{2, 255}, {0, 26}}, 1001, 1, {1, 0}, {0, 0}},
    {"server-coupled", 1, 1, 1, {{3, 87}}, 1001, 1, {1, 0}, {0, 0}},
    {"server-copy", 300, 0, 1, {{0, 188}}, 1000, 2, {12, 9}, {0, 5}},
    {"server-longest", 65535, 1, 8,
     {{24, 255}, {25, 254}, {26, 253}, {27, 252}, {28, 251}, {29, 250}, {30, 249}, {31, 248}},
     65535, 2, {160, 160}, {0, 9}},
    {"server-end", 300, 0, 1, {{0, 188}}, 1004, 0, {0, 0}, {0, 0}},
};

static void want_audio(v2_voice_audio *a, uint16_t seq, uint8_t n, const uint8_t len[2], const uint8_t salt[2])
{
    set_audio(a, seq, n, n > 0 ? opus(len[0], salt[0]) : slice_make(NULL, 0),
              n > 1 ? opus(len[1], salt[1]) : slice_make(NULL, 0));
}

static void golden_up(const char *name, const uint8_t *body, size_t n)
{
    uint8_t out[V2_VOICE_UP_MAX];
    v2_voice_audio a;
    v2_voice_up got;
    size_t i, k;
    for (i = 0; i < sizeof UP / sizeof UP[0] && strcmp(UP[i].name, name) != 0; i++)
        ;
    T_ASSERT(i < sizeof UP / sizeof UP[0]);
    if (i == sizeof UP / sizeof UP[0])
        return;
    want_audio(&a, UP[i].seq, UP[i].n, UP[i].len, UP[i].salt);
    T_EQ_INT(v2_voice_up_encode(out, sizeof out, UP[i].gen, UP[i].radios, &a), n);
    T_ASSERT(memcmp(out, body, n) == 0);
    for (k = 0; k < n; k++)
        T_EQ_INT(v2_voice_up_encode(out, k, UP[i].gen, UP[i].radios, &a), 0);
    T_EQ_INT(v2_voice_up_decode(body, n, &got), 0);
    T_EQ_INT(got.gen, UP[i].gen);
    T_EQ_INT(got.radios, UP[i].radios);
    T_ASSERT(same_audio(&got.audio, &a));
    T_ASSERT(got.tail.p + got.tail.n == (const char *)body + n);
    T_EQ_INT(v2_voice_put_tail(out, sizeof out, &a), got.tail.n);
    T_ASSERT(memcmp(out, got.tail.p, got.tail.n) == 0);
}

static void golden_down(const char *name, const uint8_t *body, size_t n)
{
    uint8_t out[V2_VOICE_DOWN_MAX];
    v2_voice_audio a;
    v2_voice_down got;
    size_t i, k, h;
    for (i = 0; i < sizeof DOWN / sizeof DOWN[0] && strcmp(DOWN[i].name, name) != 0; i++)
        ;
    T_ASSERT(i < sizeof DOWN / sizeof DOWN[0]);
    if (i == sizeof DOWN / sizeof DOWN[0])
        return;
    want_audio(&a, DOWN[i].seq, DOWN[i].n, DOWN[i].len, DOWN[i].salt);
    h = v2_voice_put_head(out, sizeof out, DOWN[i].tx, a.n, DOWN[i].coupled, DOWN[i].heard, DOWN[i].nheard);
    T_EQ_INT(h, 3 + 2 * DOWN[i].nheard);
    for (k = 0; k < n - h; k++)
        T_EQ_INT(v2_voice_put_tail(out + h, k, &a), 0);
    T_EQ_INT(v2_voice_put_tail(out + h, n - h, &a), n - h);
    T_ASSERT(memcmp(out, body, n) == 0);
    for (k = 0; k < h; k++)
        T_EQ_INT(v2_voice_put_head(out, k, DOWN[i].tx, a.n, 0, DOWN[i].heard, DOWN[i].nheard), 0);
    T_EQ_INT(v2_voice_down_decode(body, n, &got), 0);
    T_EQ_INT(got.tx, DOWN[i].tx);
    T_EQ_INT(got.coupled, DOWN[i].coupled);
    T_EQ_INT(got.nheard, DOWN[i].nheard);
    for (k = 0; k < got.nheard; k++) {
        T_EQ_INT(got.heard[k].radio, DOWN[i].heard[k].radio);
        T_EQ_INT(got.heard[k].quality, DOWN[i].heard[k].quality);
    }
    T_ASSERT(same_audio(&got.audio, &a));
}

static void golden_recording(const uint8_t *body, size_t n)
{
    slice want[4], got, rec = slice_make((const char *)body, n);
    size_t i, pos = 0;
    buf b;
    want[0] = opus(12, 0);
    want[1] = opus(1, 0);
    want[2] = opus(130, 0);
    want[3] = opus(9, 5);
    buf_init(&b, 1024);
    for (i = 0; i < 4; i++) {
        T_EQ_INT(v2_voice_rec_put(&b, want[i]), 0);
        T_EQ_INT(v2_voice_rec_next(rec, &pos, &got), 1);
        T_ASSERT(slice_eq(got, want[i]));
        T_EQ_INT(pos, b.len);
    }
    T_EQ_INT(v2_voice_rec_next(rec, &pos, &got), 0);
    T_ASSERT(b.len == n && memcmp(b.p, body, n) == 0);
    buf_free(&b);
}

/* A malformed body is refused, whatever else it might be read as. */
static void golden_bad(const char *name, const char *kind, const uint8_t *body, size_t n)
{
    v2_voice_up up;
    v2_voice_down down;
    if (strcmp(kind, "client") == 0) {
        if (v2_voice_up_decode(body, n, &up) == 0)
            t_fail(__FILE__, __LINE__, "%s: accepted", name);
    } else if (strcmp(kind, "server") == 0) {
        if (v2_voice_down_decode(body, n, &down) == 0)
            t_fail(__FILE__, __LINE__, "%s: accepted", name);
    } else {
        slice f;
        size_t pos = 0;
        int r;
        T_EQ_STR(kind, "recording");
        while ((r = v2_voice_rec_next(slice_make((const char *)body, n), &pos, &f)) == 1)
            ;
        if (r != -1)
            t_fail(__FILE__, __LINE__, "%s: accepted", name);
    }
    t_checks++;
}

static int hexval(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

/* Calls fn with each fixture; the body is a block of exactly its size, so
 * that a sanitizer sees a read past the end. */
static int each_fixture(void (*fn)(const char *name, const char *kind, const uint8_t *body, size_t n))
{
    static char line[2048];
    FILE *fp = fopen("tests/fixtures/v2/voice/bodies.tsv", "rb");
    int count = 0;
    T_ASSERT(fp != NULL);
    if (fp == NULL)
        return 0;
    while (fgets(line, sizeof line, fp) != NULL) {
        char *kind = strchr(line, '\t'), *hex = kind ? strchr(kind + 1, '\t') : NULL;
        uint8_t *body;
        size_t n = 0;
        if (line[0] == '#')
            continue;
        T_ASSERT(hex != NULL);
        if (hex == NULL)
            break;
        *kind++ = '\0';
        *hex++ = '\0';
        body = malloc(strlen(hex) / 2 + 1);
        if (body == NULL)
            break;
        for (; hexval(hex[0]) >= 0 && hexval(hex[1]) >= 0; hex += 2)
            body[n++] = (uint8_t)(hexval(hex[0]) * 16 + hexval(hex[1]));
        T_ASSERT(hex[0] == '\n');
        if (n > 0) {
            uint8_t *fit = realloc(body, n);
            body = fit ? fit : body;
        }
        fn(line, kind, body, n);
        free(body);
        count++;
    }
    fclose(fp);
    return count;
}

static int g_good, g_bad;

static void check_golden(const char *name, const char *kind, const uint8_t *body, size_t n)
{
    if (strncmp(kind, "bad-", 4) == 0) {
        g_bad++;
        golden_bad(name, kind + 4, body, n);
        return;
    }
    g_good++;
    if (strcmp(kind, "client") == 0)
        golden_up(name, body, n);
    else if (strcmp(kind, "server") == 0)
        golden_down(name, body, n);
    else
        golden_recording(body, n);
}

static void test_golden(void)
{
    T_CASE("v2 VOICE golden fixtures");
    g_good = g_bad = 0;
    T_EQ_INT(each_fixture(check_golden), g_good + g_bad);
    T_EQ_INT(g_good, sizeof UP / sizeof UP[0] + sizeof DOWN / sizeof DOWN[0] + 1);
    T_EQ_INT(g_bad, 35);
}

/* ---- whatever is accepted is written the same way again ----------------------- */

static void check_again(const uint8_t *p, size_t n)
{
    uint8_t out[V2_VOICE_DOWN_MAX];
    v2_voice_up up;
    v2_voice_down down;
    if (v2_voice_up_decode(p, n, &up) == 0) {
        T_EQ_INT(v2_voice_up_encode(out, sizeof out, up.gen, up.radios, &up.audio), n);
        T_ASSERT(memcmp(out, p, n) == 0);
    }
    if (v2_voice_down_decode(p, n, &down) == 0) {
        size_t h = v2_voice_put_head(out, sizeof out, down.tx, down.audio.n, down.coupled, down.heard, down.nheard);
        T_ASSERT(h > 0);
        T_EQ_INT(h + v2_voice_put_tail(out + h, sizeof out - h, &down.audio), n);
        T_ASSERT(memcmp(out, p, n) == 0);
    }
}

static void cut_and_mutate(const char *name, const char *kind, const uint8_t *body, size_t n)
{
    size_t k;
    int i;
    (void)name;
    if (strcmp(kind, "client") != 0 && strcmp(kind, "server") != 0)
        return;
    for (k = 0; k <= n; k++) {
        uint8_t *p = malloc(k ? k : 1);
        if (p == NULL)
            return;
        memcpy(p, body, k);
        check_again(p, k);
        for (i = 0; k > 0 && i < 40; i++) {
            size_t at = rnd(3) ? rnd((uint32_t)(k < 12 ? k : 12)) : rnd((uint32_t)k);
            uint8_t was = p[at];
            p[at] = (uint8_t)(rnd(2) ? was ^ (1u << rnd(8)) : rnd(256));
            check_again(p, k);
            if (rnd(4) != 0)
                p[at] = was;
        }
        free(p);
    }
}

static void test_cut(void)
{
    T_CASE("v2 VOICE cut and changed bodies");
    (void)each_fixture(cut_and_mutate);
}

/* ---- forwarding ----------------------------------------------------------------- */

/* A server sends one tail to everybody, each behind a head of their own. */
static void test_forward(void)
{
    uint8_t in[V2_VOICE_UP_MAX], out[V2_VOICE_DOWN_MAX];
    int round;
    T_CASE("v2 VOICE forwarding");
    T_EQ_INT(V2_VOICE_UP_MAX, 331);
    T_EQ_INT(V2_VOICE_DOWN_MAX, 343);
    for (round = 0; round < 2000; round++) {
        v2_voice_audio a;
        v2_voice_up up;
        unsigned n = rnd(3), listener;
        uint32_t radios = (uint32_t)1 << rnd(32) | (uint32_t)1 << rnd(32);
        uint8_t gen = (uint8_t)rnd(256);
        uint16_t tx = (uint16_t)(1 + rnd(65535));
        size_t len;
        set_audio(&a, (uint16_t)rnd(65536), n, opus(1 + rnd(V2_VOICE_FRAME_MAX), rnd(256)),
                  opus(1 + rnd(V2_VOICE_FRAME_MAX), rnd(256)));
        len = v2_voice_up_encode(in, sizeof in, gen, radios, &a);
        T_ASSERT(len > 0);
        T_EQ_INT(v2_voice_up_decode(in, len, &up), 0);
        T_ASSERT(up.gen == gen && up.radios == radios && same_audio(&up.audio, &a));
        for (listener = 1; listener <= V2_VOICE_HEARD_MAX; listener++) {
            v2_voice_heard heard[V2_VOICE_HEARD_MAX];
            v2_voice_down down;
            unsigned i, first = rnd(32), coupled = rnd(2);
            size_t h;
            for (i = 0; i < listener; i++) {
                heard[i].radio = (uint8_t)((first + 3u * i) % 32u);
                heard[i].quality = (uint8_t)(V2_VOICE_QUALITY_MIN + rnd(230));
            }
            h = v2_voice_put_head(out, V2_VOICE_HEAD_MAX, tx, up.audio.n, (int)coupled, heard, listener);
            T_EQ_INT(h, 3 + 2 * listener);
            memcpy(out + h, up.tail.p, up.tail.n);
            T_EQ_INT(v2_voice_down_decode(out, h + up.tail.n, &down), 0);
            T_ASSERT(down.tx == tx && down.coupled == coupled && down.nheard == listener);
            for (i = 0; i < listener; i++)
                T_ASSERT(down.heard[i].radio == heard[i].radio && down.heard[i].quality == heard[i].quality);
            T_ASSERT(same_audio(&down.audio, &a));
        }
    }
}

/* ---- copies: datagrams that overlap ----------------------------------------------- */

static v2_voice_audio one_frame(uint16_t seq, slice f)
{
    v2_voice_audio a;
    set_audio(&a, seq, 1, f, slice_make(NULL, 0));
    return a;
}

/* A client's body, taken in by a server: 1 and the tails, or 0. */
static uint8_t g_up[V2_VOICE_UP_MAX];
static int arrive(v2_voice_run *r, const v2_voice_audio *a, v2_voice_tails *t)
{
    v2_voice_up up;
    size_t n = v2_voice_up_encode(g_up, sizeof g_up, 1, 1, a);
    T_ASSERT(n > 0);
    T_EQ_INT(v2_voice_up_decode(g_up, n, &up), 0);
    return v2_voice_forward(r, &up.audio, up.tail, t);
}

/* What a listener reads behind a head for `frames`. */
static v2_voice_audio listen(slice tail, unsigned frames)
{
    static uint8_t mem[V2_VOICE_DOWN_MAX];
    static const v2_voice_heard H = {0, 100};
    v2_voice_down down;
    size_t h = v2_voice_put_head(mem, sizeof mem, 9, frames, 0, &H, 1);
    memset(&down, 0, sizeof down);
    T_ASSERT(tail.p != NULL && h > 0);
    if (tail.p != NULL)
        memcpy(mem + h, tail.p, tail.n);
    T_EQ_INT(v2_voice_down_decode(mem, h + tail.n, &down), 0);
    return down.audio;
}

static void test_run(void)
{
    v2_voice_run r;
    v2_voice_audio a, b;
    T_CASE("v2 VOICE frames seen");
    v2_voice_run_init(&r);
    a = one_frame(65535, opus(3, 1));
    T_EQ_INT(v2_voice_with_copy(&r, &a, &b), 0); /* nothing before it */
    T_EQ_INT(v2_voice_run_add(&r, &a), 1);
    T_EQ_INT(v2_voice_run_add(&r, &a), 0);
    set_audio(&a, 65535, 2, opus(3, 1), opus(4, 2)); /* overlaps, across the wrap */
    T_EQ_INT(v2_voice_run_add(&r, &a), 2);
    T_EQ_INT(r.top, 0);
    set_audio(&a, 1, 2, opus(5, 3), opus(6, 4)); /* two new ones */
    T_EQ_INT(v2_voice_run_add(&r, &a), 3);
    a = one_frame(4, opus(7, 5)); /* 3 is missing */
    T_EQ_INT(v2_voice_with_copy(&r, &a, &b), 0);
    T_EQ_INT(v2_voice_run_add(&r, &a), 1);
    set_audio(&a, 3, 2, opus(8, 6), opus(7, 5)); /* and comes after all */
    T_EQ_INT(v2_voice_run_add(&r, &a), 1);
    T_EQ_INT(v2_voice_run_add(&r, &a), 0);
    a = one_frame(5, opus(9, 7));
    T_EQ_INT(v2_voice_with_copy(&r, &a, &b), 1);
    T_EQ_INT(b.seq, 4);
    T_EQ_INT(b.n, 2);
    T_ASSERT(slice_eq(b.frame[0], opus(7, 5)) && slice_eq(b.frame[1], opus(9, 7)));
    a.n = 0; /* END */
    T_EQ_INT(v2_voice_run_add(&r, &a), 0);
    T_EQ_INT(v2_voice_with_copy(&r, &a, &b), 0);
    T_EQ_INT(r.top, 4);
    /* how late a frame may be */
    v2_voice_run_init(&r);
    a = one_frame(1000, opus(3, 1));
    T_EQ_INT(v2_voice_run_add(&r, &a), 1);
    a.seq = (uint16_t)(1001 - V2_VOICE_RUN_FRAMES);
    T_EQ_INT(v2_voice_run_add(&r, &a), 1);
    T_EQ_INT(v2_voice_run_add(&r, &a), 0);
    a.seq--;
    T_EQ_INT(v2_voice_run_add(&r, &a), 0);
    a.seq = (uint16_t)(1000 + V2_VOICE_RUN_FRAMES); /* a jump forgets what was before */
    T_EQ_INT(v2_voice_run_add(&r, &a), 1);
    T_EQ_INT(r.seen, 1);
    a.seq = 1000;
    T_EQ_INT(v2_voice_run_add(&r, &a), 0);
    T_EQ_INT(r.top, 1000 + V2_VOICE_RUN_FRAMES);
}

static void test_tails(void)
{
    v2_voice_run r;
    v2_voice_tails t;
    v2_voice_audio a, got;
    T_CASE("v2 VOICE tails");
    v2_voice_run_init(&r);
    /* the first frame: nothing to copy; the tail is the client's own bytes */
    a = one_frame(10, opus(20, 1));
    T_EQ_INT(arrive(&r, &a, &t), 1);
    T_ASSERT(t.one.p == (const char *)g_up + 3 && t.two.p == NULL && t.one_frames == 1);
    got = listen(t.one, t.one_frames);
    T_ASSERT(same_audio(&got, &a));
    T_EQ_INT(arrive(&r, &a, &t), 0); /* the same again */
    /* the next: alone as it came, or behind the one before */
    a = one_frame(11, opus(30, 2));
    T_EQ_INT(arrive(&r, &a, &t), 1);
    T_ASSERT(t.one.p == (const char *)g_up + 3 && t.two.p != NULL);
    got = listen(t.two, 2);
    T_EQ_INT(got.seq, 10);
    T_ASSERT(slice_eq(got.frame[0], opus(20, 1)) && slice_eq(got.frame[1], opus(30, 2)));
    /* 12 is lost on the way up; the client sends copies: everybody gets both */
    set_audio(&a, 12, 2, opus(40, 3), opus(50, 4));
    T_EQ_INT(arrive(&r, &a, &t), 1);
    T_ASSERT(t.one.p == NULL && t.two.p == (const char *)g_up + 3);
    /* only the second is new: alone, or as it came */
    set_audio(&a, 13, 2, opus(50, 4), opus(60, 5));
    T_EQ_INT(arrive(&r, &a, &t), 1);
    T_ASSERT(t.two.p == (const char *)g_up + 3 && t.one_frames == 1);
    got = listen(t.one, 1);
    T_EQ_INT(got.seq, 14);
    T_ASSERT(slice_eq(got.frame[0], opus(60, 5)));
    /* 16 overtakes 15 and its copy: only the first is new */
    a = one_frame(16, opus(8, 7));
    T_EQ_INT(arrive(&r, &a, &t), 1);
    T_ASSERT(t.one.p != NULL && t.two.p == NULL);
    set_audio(&a, 15, 2, opus(7, 6), opus(8, 7));
    T_EQ_INT(arrive(&r, &a, &t), 1);
    T_ASSERT(t.two.p == NULL);
    got = listen(t.one, 1);
    T_EQ_INT(got.seq, 15);
    T_ASSERT(slice_eq(got.frame[0], opus(7, 6)));
    T_EQ_INT(arrive(&r, &a, &t), 0);
    /* END */
    set_audio(&a, 17, 0, slice_make(NULL, 0), slice_make(NULL, 0));
    T_EQ_INT(arrive(&r, &a, &t), 1);
    T_ASSERT(t.one_frames == 0 && t.one.n == 2 && t.two.p == NULL);
    got = listen(t.one, t.one_frames);
    T_ASSERT(got.n == 0 && got.seq == 17);
}

/* A talker who sends copies, a server and two listeners, one of whom gets
 * copies, with every tenth datagram lost at random on each way. */
static void test_lossy(void)
{
    enum { FRAMES = 20000 };
    v2_voice_run sent, server, ear[2];
    unsigned i, k, lost_up = 0, heard[2] = {0, 0}, bad = 0, up_gap = 0, was_lost = 0;
    T_CASE("v2 VOICE copies against loss");
    v2_voice_run_init(&sent);
    v2_voice_run_init(&server);
    v2_voice_run_init(&ear[0]);
    v2_voice_run_init(&ear[1]);
    for (i = 0; i < FRAMES; i++) {
        uint16_t seq = (uint16_t)(60000u + i);
        v2_voice_audio a = one_frame(seq, opus(1 + (size_t)seq * 7u % V2_VOICE_FRAME_MAX, seq)), copy;
        v2_voice_tails t;
        int has = v2_voice_with_copy(&sent, &a, &copy), lost = rnd(10) == 0;
        T_EQ_INT(has, i > 0);
        up_gap += lost && was_lost; /* two in a row: the first of them is gone */
        was_lost = (unsigned)lost;
        lost_up += (unsigned)lost;
        if (!lost && arrive(&server, has ? &copy : &a, &t)) {
            for (k = 0; k < 2; k++) {
                int two = t.one.p == NULL || (k == 1 && t.two.p != NULL);
                v2_voice_audio got = listen(two ? t.two : t.one, two ? 2 : t.one_frames);
                unsigned fresh, j;
                if (rnd(10) == 0)
                    continue;
                fresh = v2_voice_run_add(&ear[k], &got);
                for (j = 0; j < got.n; j++) {
                    uint16_t s = (uint16_t)(got.seq + j);
                    heard[k] += fresh >> j & 1u;
                    bad += !slice_eq(got.frame[j], opus(1 + (size_t)s * 7u % V2_VOICE_FRAME_MAX, s));
                }
            }
        }
        (void)v2_voice_run_add(&sent, &a);
    }
    T_EQ_INT(bad, 0);
    T_ASSERT(lost_up > FRAMES / 11 && lost_up < FRAMES / 9);
    T_ASSERT(up_gap > FRAMES / 200 && up_gap < FRAMES / 50);
    T_ASSERT(heard[0] <= FRAMES && heard[0] > FRAMES * 85 / 100 && heard[0] < FRAMES * 91 / 100);
    T_ASSERT(heard[1] <= FRAMES && heard[1] > FRAMES * 96 / 100); /* lost twice in a row, on the way up or down: 3 % */
}

/* ---- what the encoders refuse ------------------------------------------------------ */

static void test_refused(void)
{
    uint8_t out[V2_VOICE_DOWN_MAX];
    v2_voice_audio a;
    v2_voice_heard h[V2_VOICE_HEARD_MAX + 1];
    slice one = opus(20, 0), none = slice_make(NULL, 0);
    size_t i;
    T_CASE("v2 VOICE encoder limits");
    set_audio(&a, 1, 1, one, none);
    T_ASSERT(v2_voice_up_encode(out, sizeof out, 0, 1, &a) > 0);
    T_EQ_INT(v2_voice_up_encode(out, sizeof out, 0, 0, &a), 0); /* on no radio */
    a.n = 3;
    T_EQ_INT(v2_voice_put_tail(out, sizeof out, &a), 0);
    a.n = 2; /* the second frame is empty */
    T_EQ_INT(v2_voice_put_tail(out, sizeof out, &a), 0);
    a.n = 1;
    a.frame[0] = opus(V2_VOICE_FRAME_MAX, 0);
    T_EQ_INT(v2_voice_put_tail(out, sizeof out, &a), 2 + V2_VOICE_FRAME_MAX);
    a.frame[0] = opus(V2_VOICE_FRAME_MAX + 1u, 0);
    T_EQ_INT(v2_voice_put_tail(out, sizeof out, &a), 0);
    a.frame[0] = slice_make(NULL, 5);
    T_EQ_INT(v2_voice_put_tail(out, sizeof out, &a), 0);

    for (i = 0; i < sizeof h / sizeof h[0]; i++) {
        h[i].radio = (uint8_t)i;
        h[i].quality = V2_VOICE_QUALITY_MIN;
    }
    T_EQ_INT(v2_voice_put_head(out, sizeof out, 1, 1, 0, h, V2_VOICE_HEARD_MAX), V2_VOICE_HEAD_MAX);
    T_EQ_INT(v2_voice_put_head(out, sizeof out, 0, 1, 0, h, 1), 0);
    T_EQ_INT(v2_voice_put_head(out, sizeof out, 1, 3, 0, h, 1), 0);
    T_EQ_INT(v2_voice_put_head(out, sizeof out, 1, 1, 0, h, 0), 0);
    T_EQ_INT(v2_voice_put_head(out, sizeof out, 1, 1, 0, h, V2_VOICE_HEARD_MAX + 1u), 0);
    h[1].quality = V2_VOICE_QUALITY_MIN - 1u;
    T_EQ_INT(v2_voice_put_head(out, sizeof out, 1, 1, 0, h, 2), 0);
    h[1].quality = 255;
    T_EQ_INT(v2_voice_put_head(out, sizeof out, 1, 1, 0, h, 2), 7);
    h[1].radio = 0;
    T_EQ_INT(v2_voice_put_head(out, sizeof out, 1, 1, 0, h, 2), 0);
    h[1].radio = V2_MAX_RADIOS;
    T_EQ_INT(v2_voice_put_head(out, sizeof out, 1, 1, 0, h, 2), 0);
    {
        buf b;
        buf_init(&b, 24);
        T_EQ_INT(v2_voice_rec_put(&b, none), -1);
        T_EQ_INT(v2_voice_rec_put(&b, opus(V2_VOICE_FRAME_MAX + 1u, 0)), -1);
        T_EQ_INT(b.len, 0);
        T_EQ_INT(v2_voice_rec_put(&b, one), 0);
        T_EQ_INT(b.len, 21);
        T_EQ_INT(v2_voice_rec_put(&b, one), -1); /* no room: what is there stays */
        T_EQ_INT(b.len, 21);
        buf_free(&b);
    }
    {
        size_t pos = 0;
        slice f;
        T_EQ_INT(v2_voice_rec_next(none, &pos, &f), 0);
    }
}

/* ---- sequence numbers --------------------------------------------------------------- */

static void test_seq(void)
{
    unsigned i;
    T_CASE("v2 VOICE sequence numbers");
    T_ASSERT(v2_voice_newer(1, 0) && !v2_voice_newer(0, 1) && !v2_voice_newer(7, 7));
    T_ASSERT(v2_voice_newer(0, 65535) && !v2_voice_newer(65535, 0));
    T_ASSERT(v2_voice_newer(32767, 0) && !v2_voice_newer(32768, 0) && !v2_voice_newer(0, 32768));
    T_ASSERT(!v2_voice_newer(32769, 0) && v2_voice_newer(0, 32769));
    T_EQ_INT(v2_seq_diff(3, 65534), 5);
    T_EQ_INT(v2_seq_diff(65534, 3), -5);
    for (i = 0; i < 2000; i++) {
        uint16_t a = (uint16_t)rnd(65536), d = (uint16_t)(1 + rnd(32767));
        T_ASSERT(v2_voice_newer((uint16_t)(a + d), a) && !v2_voice_newer(a, (uint16_t)(a + d)));
        T_EQ_INT(v2_seq_diff((uint16_t)(a + d), a), d);
    }
}

void suite_v2_voice(void)
{
    test_golden();
    test_cut();
    test_forward();
    test_run();
    test_tails();
    test_lossy();
    test_refused();
    test_seq();
}
