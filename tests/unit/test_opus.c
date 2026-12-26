/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Opus framing (v2/opus.h): the packets of tests/fixtures/v2/opus.tsv (made by
 * opus_gen.py there), every frame length, and what a radio may send. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "v2/opus.h"

#define FIXTURE "tests/fixtures/v2/opus.tsv"
#define PACKET_MAX 80000u
#define MS20 20000u
#define WIRE_MAX 160u

static uint8_t g_pkt[PACKET_MAX];

static slice bytes(const uint8_t *p, size_t n) { return slice_make((const char *)p, n); }

/* Parses a copy that ends where its memory ends, so that AddressSanitizer
 * sees a read past it. out keeps its bytes when the packet is malformed. */
static int parse(const uint8_t *p, size_t n, v2_opus_info *out)
{
    v2_opus_info was = *out;
    uint8_t *copy = n > 0 ? (uint8_t *)malloc(n) : NULL;
    int rc;
    if (n > 0 && copy == NULL) {
        t_fail(__FILE__, __LINE__, "no memory");
        return -1;
    }
    if (n > 0)
        memcpy(copy, p, n);
    rc = v2_opus_parse(bytes(copy, n), out);
    T_ASSERT(rc == 0 || (rc == -1 && memcmp(&was, out, sizeof was) == 0));
    T_EQ_INT(v2_opus_parse(bytes(copy, n), NULL), rc);
    free(copy);
    return rc;
}

static int check(const uint8_t *p, size_t n, uint32_t us, size_t max) { return v2_opus_check(bytes(p, n), us, max); }

/* v2_opus_unpad into memory of exactly the size it needs, with one byte less,
 * and in place: all the same. Returns the length, the bytes in g_bare. */
static uint8_t g_bare[PACKET_MAX];

static size_t unpad(const uint8_t *p, size_t n)
{
    size_t m = v2_opus_unpad(bytes(p, n), g_bare, sizeof g_bare);
    uint8_t *copy = n > 0 ? (uint8_t *)malloc(n) : NULL, *exact = m > 0 ? (uint8_t *)malloc(m) : NULL;
    T_ASSERT(m <= n);
    if ((n > 0 && copy == NULL) || (m > 0 && exact == NULL)) {
        t_fail(__FILE__, __LINE__, "no memory");
    } else {
        if (n > 0)
            memcpy(copy, p, n);
        T_EQ_INT(v2_opus_unpad(bytes(copy, n), exact, m), m);
        T_ASSERT(m == 0 || memcmp(exact, g_bare, m) == 0);
        if (m > 0) {
            memset(exact, 0x5a, m);
            T_EQ_INT(v2_opus_unpad(bytes(copy, n), exact, m - 1u), 0);
            T_ASSERT(exact[0] == 0x5a && memcmp(exact, exact + 1, m - 1u) == 0);
        }
        T_EQ_INT(v2_opus_unpad(bytes(copy, n), copy, n), m);
        T_ASSERT(n == 0 || memcmp(copy, m > 0 ? g_bare : p, m > 0 ? m : n) == 0);
    }
    free(copy);
    free(exact);
    return m;
}

/* ---- the fixtures ------------------------------------------------------------------ */

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* "4b41 a1*30": hex, XX*N is N times the byte, "-" is nothing. Returns the
 * number of bytes, or -1. */
static long unpack(const char *s, uint8_t *out, size_t cap)
{
    size_t n = 0;
    if (strcmp(s, "-") == 0)
        return 0;
    while (*s != '\0') {
        unsigned long times = 1;
        int v;
        if (*s == ' ') {
            s++;
            continue;
        }
        if (hexval(s[0]) < 0 || hexval(s[1]) < 0)
            return -1;
        v = hexval(s[0]) * 16 + hexval(s[1]);
        s += 2;
        if (*s == '*') {
            char *end;
            times = strtoul(s + 1, &end, 10);
            s = end;
        }
        if (times > cap - n)
            return -1;
        memset(out + n, v, times);
        n += times;
    }
    return (long)n;
}

static void good_row(const char *name, size_t n, const char *want)
{
    v2_opus_info in, bare;
    size_t m;
    char got[96];
    int fit;
    memset(&in, 0, sizeof in);
    if (parse(g_pkt, n, &in) != 0) {
        t_fail(__FILE__, __LINE__, "%s: refused", name);
        return;
    }
    snprintf(got, sizeof got, "%u %u %u %u %lu %u %u", (unsigned)in.config, (unsigned)in.stereo, (unsigned)in.frames,
             (unsigned)in.vbr, (unsigned long)in.us, (unsigned)in.padding, (unsigned)in.largest);
    t_checks++;
    if (strcmp(got, want) != 0)
        t_fail(__FILE__, __LINE__, "%s: %s, want %s", name, got, want);
    fit = !in.stereo && in.padding == 0 ? 0 : -1;
    T_EQ_INT(check(g_pkt, n, in.us, n), fit);
    T_EQ_INT(check(g_pkt, n, in.us, n - 1u), -1);
    T_EQ_INT(check(g_pkt, n, in.us + 2500u, n), -1);
    T_EQ_INT(check(g_pkt, n, in.us - 2500u, n), -1);

    m = unpad(g_pkt, n);
    memset(&bare, 0, sizeof bare);
    T_EQ_INT(parse(g_bare, m, &bare), 0);
    T_ASSERT(bare.config == in.config && bare.stereo == in.stereo && bare.frames == in.frames && bare.us == in.us &&
             bare.padding == 0 && bare.largest == in.largest);
    T_ASSERT(m < n || memcmp(g_bare, g_pkt, n) == 0);
    T_EQ_INT(v2_opus_unpad(bytes(g_bare, m), g_bare, m), m); /* no shorter a second time */
}

static void bare_row(const char *name, size_t n, const char *hex)
{
    static uint8_t want[PACKET_MAX];
    long wn = unpack(hex, want, sizeof want);
    t_checks++;
    if (wn <= 0 || (size_t)wn != unpad(g_pkt, n) || memcmp(want, g_bare, (size_t)wn) != 0)
        t_fail(__FILE__, __LINE__, "%s: not the shortest packet with these frames", name);
}

static void bad_row(const char *name, size_t n, const char *rule)
{
    v2_opus_info in;
    uint32_t us;
    memset(&in, 0x5a, sizeof in);
    t_checks++;
    if (parse(g_pkt, n, &in) != -1)
        t_fail(__FILE__, __LINE__, "%s: taken, but breaks %s", name, rule);
    for (us = 0; us <= 120000u; us += 2500u)
        T_EQ_INT(check(g_pkt, n, us, n), -1);
    T_EQ_INT(unpad(g_pkt, n), 0);
}

static void cut_row(const char *name, size_t n, const char *counts)
{
    static uint8_t want[PACKET_MAX];
    v2_opus_info in;
    size_t i;
    if (unpack(counts, want, sizeof want) != (long)n + 1) {
        t_fail(__FILE__, __LINE__, "%s: bad fixture", name);
        return;
    }
    memset(&in, 0, sizeof in);
    for (i = 0; i <= n; i++) {
        int got = parse(g_pkt, i, &in) == 0 ? in.frames : 0;
        t_checks++;
        if (got != want[i])
            t_fail(__FILE__, __LINE__, "%s: %d frames in the first %lu bytes, want %d", name, got, (unsigned long)i,
                   want[i]);
    }
}

static void test_fixtures(void)
{
    static char line[8192];
    int rows = 0;
    FILE *fp = fopen(FIXTURE, "rb");
    T_CASE("opus fixtures");
    if (fp == NULL) {
        t_fail(__FILE__, __LINE__, "cannot open " FIXTURE);
        return;
    }
    while (fgets(line, sizeof line, fp) != NULL) {
        char *f[4];
        int i;
        long n;
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] == '#')
            continue;
        f[0] = line;
        for (i = 1; i < 4; i++) {
            f[i] = strchr(f[i - 1], '\t');
            if (f[i] == NULL)
                break;
            *f[i]++ = '\0';
        }
        n = i == 4 ? unpack(f[1], g_pkt, sizeof g_pkt) : -1;
        if (n < 0) {
            t_fail(__FILE__, __LINE__, "%s: bad fixture", line);
            continue;
        }
        if (strcmp(f[2], "ok") == 0)
            good_row(f[0], (size_t)n, f[3]);
        else if (strcmp(f[2], "bad") == 0)
            bad_row(f[0], (size_t)n, f[3]);
        else if (strcmp(f[2], "bare") == 0)
            bare_row(f[0], (size_t)n, f[3]);
        else if (strcmp(f[2], "cut") == 0)
            cut_row(f[0], (size_t)n, f[3]);
        else
            t_fail(__FILE__, __LINE__, "%s: unknown kind %s", f[0], f[2]);
        rows++;
    }
    fclose(fp);
    T_ASSERT(rows > 400);
}

/* ---- every frame length ------------------------------------------------------------ */

/* A frame length as an encoder writes it: one byte, or two from 252 on. */
static size_t put_length(uint8_t *p, size_t len)
{
    if (len < 252u) {
        p[0] = (uint8_t)len;
        return 1;
    }
    p[0] = (uint8_t)(252u + (len & 3u));
    p[1] = (uint8_t)((len - p[0]) >> 2);
    return 2;
}

/* Two frames of 10 ms, the first of every length there is: with the second
 * one empty, one byte short, and the second one longer. */
static void test_lengths(void)
{
    v2_opus_info in;
    size_t len, at;
    int code;
    T_CASE("opus frame lengths");
    memset(&in, 0, sizeof in);
    memset(g_pkt, 0xA5, 2600);
    for (len = 0; len <= V2_OPUS_FRAME_MAX; len++) {
        for (code = 2; code <= 3; code++) {
            at = 0;
            g_pkt[at++] = (uint8_t)(8 << 3 | code);
            if (code == 3)
                g_pkt[at++] = 0x82;
            at += put_length(g_pkt + at, len);
            T_EQ_INT(parse(g_pkt, at + len, &in), 0);
            T_EQ_INT(in.frames, 2);
            T_EQ_INT(in.us, MS20);
            T_EQ_INT(in.vbr, code == 3);
            T_EQ_INT(in.largest, len);
            T_EQ_INT(parse(g_pkt, at + len - 1u, &in), -1);
            if (len < V2_OPUS_FRAME_MAX) {
                T_EQ_INT(parse(g_pkt, at + len + len + 1u, &in), 0);
                T_EQ_INT(in.largest, len + 1u);
            } else {
                T_EQ_INT(parse(g_pkt, at + len + len + 1u, &in), -1);
            }
        }
    }
}

/* ---- what a radio may send --------------------------------------------------------- */

static void test_check(void)
{
    static const uint8_t two_10ms[] = {0x41, 1, 2, 3, 4};           /* config 8, code 1 */
    static const uint8_t eight_2500us[] = {0xE3, 8, 1, 2, 3, 4, 5, 6, 7, 8}; /* config 28 */
    static const uint8_t padded[] = {0x4B, 0x41, 0, 1, 2, 3};       /* a count of 0: still padding */
    static const uint8_t silent[] = {0x48};                         /* what libopus makes of silence with DTX */
    static const uint8_t one_byte[] = {0x48, 0xFF};
    v2_opus_info in;
    T_CASE("opus v2_opus_check");
    memset(&in, 0, sizeof in);
    memset(g_pkt, 0xA5, 200);

    g_pkt[0] = 9 << 3; /* SILK, wideband, 20 ms */
    T_EQ_INT(check(g_pkt, 60, MS20, WIRE_MAX), 0);
    T_EQ_INT(check(g_pkt, 160, MS20, WIRE_MAX), 0);
    T_EQ_INT(check(g_pkt, 161, MS20, WIRE_MAX), -1);
    T_EQ_INT(check(g_pkt, 60, 10000, WIRE_MAX), -1);
    T_EQ_INT(check(g_pkt, 60, 40000, WIRE_MAX), -1);
    T_EQ_INT(check(g_pkt, 60, 0, WIRE_MAX), -1);
    T_EQ_INT(check(g_pkt, 0, MS20, WIRE_MAX), -1);
    T_EQ_INT(check(NULL, 0, MS20, WIRE_MAX), -1);
    T_EQ_INT(check(g_pkt, 60, MS20, 0), -1);

    g_pkt[0] = 9 << 3 | 4; /* stereo */
    T_EQ_INT(check(g_pkt, 60, MS20, WIRE_MAX), -1);
    g_pkt[0] = 10 << 3; /* 40 ms */
    T_EQ_INT(check(g_pkt, 60, MS20, WIRE_MAX), -1);
    T_EQ_INT(check(g_pkt, 60, 40000, WIRE_MAX), 0);
    g_pkt[0] = 11 << 3; /* 60 ms */
    T_EQ_INT(check(g_pkt, 60, MS20, WIRE_MAX), -1);
    g_pkt[0] = 9 << 3 | 1; /* two of 20 ms */
    T_EQ_INT(check(g_pkt, 61, MS20, WIRE_MAX), -1);

    T_EQ_INT(check(two_10ms, sizeof two_10ms, MS20, WIRE_MAX), 0);
    T_EQ_INT(check(eight_2500us, sizeof eight_2500us, MS20, WIRE_MAX), 0);
    T_EQ_INT(parse(padded, sizeof padded, &in), 0);
    T_EQ_INT(in.padding, 1);
    T_EQ_INT(check(padded, sizeof padded, MS20, WIRE_MAX), -1);
    T_EQ_INT(unpad(padded, sizeof padded), 4); /* 48 01 02 03 */
    T_EQ_INT(check(g_bare, 4, MS20, WIRE_MAX), 0);

    /* no sound in them, and fine: largest says so */
    T_EQ_INT(check(silent, sizeof silent, MS20, WIRE_MAX), 0);
    T_EQ_INT(parse(silent, sizeof silent, &in), 0);
    T_EQ_INT(in.largest, 0);
    T_EQ_INT(check(one_byte, sizeof one_byte, MS20, WIRE_MAX), 0);
    T_EQ_INT(parse(one_byte, sizeof one_byte, &in), 0);
    T_EQ_INT(in.largest, 1);
}

void suite_opus(void)
{
    test_fixtures();
    test_lengths();
    test_check();
}
