/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Voice between edges on the wire (src/ctl/vwire.h, wire.h), against the
 * golden bytes of tests/fixtures/ctl/gen.py, an encoder that shares no code
 * with it. How edges behave is in test_roles.c (roles_voice). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "ctl/vwire.h"
#include "ctl/wire.h"

#define SID 0x0002123456789abcull

static vw_room g_room;

static v2srv_voice_place site(unsigned i)
{
    v2srv_voice_place p;
    p.lat = 0x66000000u + i * 0x10000u;
    p.lon = 0xfb000000u + i * 0x20000u;
    p.alt_cm = 5000 + (int32_t)i;
    return p;
}

static int same_places(const v2srv_voice_radio *r, unsigned from, unsigned n)
{
    unsigned i;
    if (r->nplaces != n)
        return 0;
    for (i = 0; i < n; i++) {
        v2srv_voice_place p = site(from + i);
        if (r->place[i].lat != p.lat || r->place[i].lon != p.lon || r->place[i].alt_cm != p.alt_cm)
            return 0;
    }
    return 1;
}

static void good_radios(const char *name, const uint8_t *p, size_t n)
{
    uint8_t out[VW_RADIOS_MAX];
    size_t k = 99, i;
    const v2srv_voice_radio *r = g_room.radio;
    T_EQ_INT(vw_radios_get(p, n, &g_room, &k), 0);
    /* the bytes again, from what was read */
    T_EQ_INT((long long)vw_radios_put(out, sizeof out, r, k), (long long)n);
    T_ASSERT(memcmp(out, p, n) == 0);
    T_EQ_INT((long long)vw_radios_put(out, n - 1u, r, k), 0); /* no room */
    for (i = 0; i < n; i++)
        T_EQ_INT(vw_radios_get(p, i, &g_room, &k), -1); /* cut anywhere */
    T_EQ_INT(vw_radios_get(p, n, &g_room, &k), 0);
    if (strcmp(name, "an aircraft") == 0) {
        T_EQ_INT((long long)k, 1);
        T_EQ_INT(r[0].freq_khz, 122800);
        T_EQ_INT(r[0].ground, 0);
        T_EQ_INT(r[0].flags, 0);
        T_EQ_INT(r[0].nplaces, 1);
        T_EQ_INT(r[0].place[0].lat, 0x65FA0000);
        T_EQ_INT(r[0].place[0].alt_cm, 304800);
    } else if (strcmp(name, "two coupled radios of a controller") == 0) {
        T_EQ_INT((long long)k, 2);
        T_EQ_INT(r[1].flags, V2SRV_VOICE_RX | V2SRV_VOICE_TX);
        T_EQ_INT(r[1].ground, 1);
        T_EQ_INT(r[1].group, 1);
        T_ASSERT(same_places(&r[0], 0, 1));
        T_ASSERT(same_places(&r[1], 0, 2));
    } else if (strcmp(name, "three radios with 40 sites each") == 0) {
        T_EQ_INT((long long)k, 3);
        T_ASSERT(same_places(&r[0], 0, 40));
        T_ASSERT(same_places(&r[1], 0, 40)); /* none is cut */
        T_ASSERT(same_places(&r[2], 24, 40));
        T_ASSERT(r[1].place == r[0].place);
    } else if (strcmp(name, "32 radios with 64 sites each") == 0) {
        T_EQ_INT((long long)k, 32);
        for (i = 0; i < 32; i++)
            T_ASSERT(same_places(&r[i], 0, 64) && r[i].freq_khz == 118000u + 25u * i);
    } else if (strcmp(name, "no radio") == 0) {
        T_EQ_INT((long long)k, 0);
    } else {
        T_EQ_INT(r[0].freq_khz, 8891);
        T_EQ_INT(r[0].nplaces, 0);
    }
}

static void good_info(const char *name, const uint8_t *p, size_t n)
{
    uint8_t out[VW_INFO_MAX];
    v2srv_voice_tx t;
    size_t len;
    T_EQ_INT(vw_info_get(p, n, &g_room, &t), 0);
    T_EQ_INT((long long)t.session, (long long)SID);
    T_EQ_INT(t.nradios, 1);
    T_EQ_INT(t.recording, strcmp(name, "recording") == 0);
    T_EQ_INT(t.kind, t.recording ? V2_ROLE_ATC : V2_ROLE_PILOT);
    if (strcmp(name, "without a name") == 0)
        T_ASSERT(t.label == NULL);
    else
        T_EQ_STR(t.label, t.recording ? "EIDW_ATIS" : "EIN1");
    len = vw_info_put(out, sizeof out, &t);
    T_EQ_INT((long long)len, (long long)n - (strcmp(name, "info of a later version") == 0 ? 4 : 0));
    T_ASSERT(memcmp(out, p, len) == 0);
}

static void good_voice(const uint8_t *p, size_t n)
{
    static const struct {
        unsigned kind;
        uint16_t tx;
        size_t n;
    } want[] = {{VW_INFO, 513, 42}, {VW_ONE, 513, 6}, {VW_TWO, 514, 10}, {VW_END, 515, 2}};
    uint8_t out[256];
    uint32_t inc;
    uint16_t number;
    size_t pos = VW_HEAD, i = 0, len = VW_HEAD;
    vw_rec r;
    int k;
    T_EQ_INT(vw_head_get(p, n, &inc, &number), 0);
    vw_head_put(out, inc, number);
    if (n > VW_HEAD) {
        T_EQ_INT(inc, 0xa1b2c3d5);
        T_EQ_INT(number, 65535);
    }
    while ((k = vw_rec_get(p, n, &pos, &r)) == 1 && i < 4) {
        T_EQ_INT(r.kind, want[i].kind);
        T_EQ_INT(r.tx, want[i].tx);
        T_EQ_INT((long long)r.n, (long long)want[i].n);
        vw_rec_put(out + len, r.kind, r.tx, r.n);
        memcpy(out + len + VW_REC, r.body, r.n);
        len += VW_REC + r.n;
        i++;
    }
    T_EQ_INT(k, 0);
    T_EQ_INT((long long)i, n > VW_HEAD ? 4 : 0);
    T_EQ_INT((long long)len, (long long)n);
    T_ASSERT(memcmp(out, p, n) == 0);
}

static void good(const char *name, const char *kind, const uint8_t *p, size_t n)
{
    uint8_t out[64];
    if (strcmp(kind, "hello") == 0) {
        ctl_hello h;
        T_EQ_INT(ctl_hello_decode(p, n, &h), 0);
        T_EQ_INT(h.role, CTL_ROLE_EDGE);
        T_EQ_INT(h.link, CTL_LINK_PEER);
        T_EQ_INT(h.id, 7);
        T_EQ_INT((long long)h.inc, 0x0102030405060708ll);
        T_EQ_INT(h.caps, n == CTL_HELLO_MIN ? 0 : CTL_CAP_VOICE); /* an older server says none */
        T_EQ_INT((long long)ctl_hello_encode(&h, out, sizeof out), CTL_HELLO_LEN);
        T_ASSERT(memcmp(out, p, n) == 0); /* and what it reads is where it was */
    } else if (strcmp(kind, "caps") == 0) {
        T_EQ_INT(ctl_caps_decode(p, n), CTL_CAP_VOICE);
        T_EQ_INT(ctl_caps_decode(p, 0), 0);
        T_EQ_INT(ctl_caps_decode(NULL, 0), 0);
        ctl_caps_encode(CTL_CAP_VOICE, out);
        T_ASSERT(n == CTL_CAPS_LEN && memcmp(out, p, n) == 0);
    } else if (strcmp(kind, "cell") == 0) {
        vw_cell c;
        T_EQ_INT((long long)n, VW_CELL);
        vw_cell_get(p, &c);
        T_EQ_INT(c.khz, strcmp(name, "cell") == 0 ? 122800 : 0);
        T_EQ_INT(c.lat, strcmp(name, "cell") == 0 ? 0x65 : 255);
        T_EQ_INT(c.height, strcmp(name, "cell") == 0 ? 8 : 255);
        vw_cell_put(out, &c);
        T_ASSERT(memcmp(out, p, n) == 0);
    } else if (strcmp(kind, "mute") == 0) {
        vw_mute m;
        int lifted = strcmp(name, "mute") != 0;
        T_EQ_INT((long long)n, VW_MUTE);
        vw_mute_get(p, &m);
        T_EQ_INT(m.cid, 1005);
        T_EQ_INT(m.version, lifted ? 2 : 0xfffffff1u);
        T_EQ_INT(m.by, lifted ? 3 : 0x0203);
        T_EQ_INT(m.left_s, lifted ? 0 : 900);
        T_EQ_INT(m.keep_s, 3600);
        vw_mute_put(out, &m);
        T_ASSERT(memcmp(out, p, n) == 0);
    } else if (strcmp(kind, "radios") == 0) {
        good_radios(name, p, n);
    } else if (strcmp(kind, "info") == 0) {
        good_info(name, p, n);
    } else {
        T_EQ_STR(kind, "voice");
        good_voice(p, n);
    }
}

static void bad(const char *name, const char *kind, const uint8_t *p, size_t n)
{
    v2srv_voice_tx t;
    ctl_hello h;
    size_t k = 0, pos = VW_HEAD;
    uint32_t inc;
    uint16_t number;
    vw_rec r;
    int rc = 0;
    if (strcmp(kind, "bad-hello") == 0) {
        rc = ctl_hello_decode(p, n, &h);
    } else if (strcmp(kind, "bad-radios") == 0) {
        rc = vw_radios_get(p, n, &g_room, &k);
    } else if (strcmp(kind, "bad-info") == 0) {
        rc = vw_info_get(p, n, &g_room, &t);
    } else if (vw_head_get(p, n, &inc, &number) != 0) {
        rc = -1;
    } else {
        while ((rc = vw_rec_get(p, n, &pos, &r)) == 1) {
        }
    }
    if (rc != -1)
        fprintf(stderr, "taken: %s\n", name);
    T_EQ_INT(rc, -1);
}

static int nibble(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static void test_fixtures(void)
{
    static char line[8192];
    FILE *fp = fopen("tests/fixtures/ctl/voice.tsv", "rb");
    int count = 0;
    T_CASE("ctl voice: golden bytes");
    T_ASSERT(fp != NULL);
    while (fp != NULL && fgets(line, sizeof line, fp) != NULL) {
        char *kind = strchr(line, '\t'), *hex = kind ? strchr(kind + 1, '\t') : NULL;
        uint8_t *p, *fit;
        size_t n = 0;
        if (line[0] == '#')
            continue;
        T_ASSERT(hex != NULL);
        if (hex == NULL)
            break;
        *kind++ = '\0';
        *hex++ = '\0';
        p = malloc(strlen(hex) / 2u + 1u);
        if (p == NULL)
            break;
        for (; nibble(hex[0]) >= 0 && nibble(hex[1]) >= 0; hex += 2)
            p[n++] = (uint8_t)(nibble(hex[0]) * 16 + nibble(hex[1]));
        T_ASSERT(hex[0] == '\n');
        fit = realloc(p, n); /* so that a read past the end is one for the sanitizer */
        p = fit != NULL ? fit : p;
        if (strncmp(kind, "bad-", 4) == 0)
            bad(line, kind, p, n);
        else
            good(line, kind, p, n);
        free(p);
        count++;
    }
    if (fp != NULL)
        fclose(fp);
    T_ASSERT(count > 30);
}

static void test_noise(void)
{
    uint32_t x = 1;
    int i, taken = 0;
    T_CASE("ctl voice: random bytes are refused, or are what they say");
    for (i = 0; i < 200000; i++) {
        uint8_t p[96];
        v2srv_voice_tx t;
        size_t n, k, pos = 0, got = 0;
        vw_rec r;
        x = x * 1664525u + 1013904223u;
        n = x >> 25 & 63u;
        for (k = 0; k < n; k++) {
            x = x * 1664525u + 1013904223u;
            p[k] = (uint8_t)(x >> 24 & (x & 0x10000u ? 0x03u : 0xffu)); /* small counts are likelier to go on */
        }
        if (vw_info_get(p, n, &g_room, &t) == 0) {
            taken++;
            for (k = 0; k < t.nradios; k++)
                T_ASSERT(t.radio[k].nplaces <= VW_PLACES && t.radio[k].freq_khz != 0);
        }
        while (vw_rec_get(p, n, &pos, &r) == 1)
            got += VW_REC + r.n;
        T_ASSERT(got <= n);
    }
    (void)taken;
}

static void test_limits(void)
{
    static v2srv_voice_place at[2][VW_PLACES];
    v2srv_voice_radio r[2];
    uint8_t out[VW_RADIOS_MAX];
    size_t n, k;
    unsigned i;
    int32_t alt;
    T_CASE("ctl voice: more different places than a station can have");
    memset(r, 0, sizeof r);
    for (i = 0; i < VW_PLACES; i++) {
        at[0][i] = site(i);
        at[1][i] = site(i + 60u);
    }
    r[0].freq_khz = 118000;
    r[1].freq_khz = 118100;
    r[0].place = at[0];
    r[1].place = at[1];
    r[0].nplaces = r[1].nplaces = VW_PLACES;
    n = vw_radios_put(out, sizeof out, r, 2);
    T_ASSERT(n > 0);
    T_EQ_INT(vw_radios_get(out, n, &g_room, &k), 0);
    T_ASSERT(same_places(&g_room.radio[0], 0, 64));
    T_ASSERT(same_places(&g_room.radio[1], 60, 4)); /* what the router has room for */
    T_CASE("ctl voice: a height is never told too low");
    for (alt = -50000; alt < 4000000; alt += 777) {
        uint8_t h = vw_height(alt);
        T_ASSERT(h == 255 || vw_height_cm(h) >= alt);
        T_ASSERT(h > 0 && h <= vw_height(alt + 777));
    }
}

void suite_ctl_voice(void)
{
    test_fixtures();
    test_noise();
    test_limits();
}
