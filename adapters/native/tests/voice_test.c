/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The voice window without Windows: stations, layout, sentences, the
 * remembered file and the ATIS from a WAV file. tests/voice.sh builds and
 * runs it here, under ASan and UBSan. "--items DPI WIDTH" writes the items of
 * a made-up window instead, one a line, for a look at the layout. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/text.h"
#include "text/adapters.h"
#include "voiceview.h"
#include "voicewav.h"

static int checks, fails;
#define CHECK(x)                                                    \
    do {                                                            \
        checks++;                                                   \
        if (!(x)) {                                                 \
            fails++;                                                \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);     \
        }                                                           \
    } while (0)

/* ---- stations ------------------------------------------------------------ */

static vl_row row(int r, uint32_t khz, int rx, int tx, const char *name)
{
    vl_row x;
    memset(&x, 0, sizeof x);
    x.row = r;
    x.khz = khz;
    x.rx = rx;
    x.tx = tx;
    (void)snprintf(x.name, sizeof x.name, "%s", name);
    return x;
}

static void frequencies(void)
{
    char t[16];
    CHECK(vl_parse("121.5") == 121500);
    CHECK(vl_parse(" 118,605 ") == 118605);
    CHECK(vl_parse("118600") == 118600);
    CHECK(vl_parse("127.8500") == 127850);
    CHECK(vl_parse("8.879") == 8879 && vl_parse("8879") == 8879);
    CHECK(vl_parse("132") == 132000);
    CHECK(vl_parse("") == 0 && vl_parse("abc") == 0 && vl_parse("121.5x") == 0 && vl_parse(".5") == 0);
    CHECK(vl_parse("199.998") == 0 && vl_parse("117.9") == 0 && vl_parse("137.0") == 0 && vl_parse("121.50001") == 0);
    CHECK(vl_parse("99999999999999999999") == 0 && vl_parse("1.2.3") == 0 && vl_parse("-121.5") == 0);
    CHECK(vl_channel(118020) == 118025 && vl_channel(118005) == 118000 && vl_channel(118030) == 118025 && vl_channel(118055) == 118050);
    CHECK(vl_channel(118070) == 118075 && vl_channel(118080) == 118075 && vl_channel(118010) == 118010 && vl_channel(8880) == 8880);
    vl_khz_text(121805, t);
    CHECK(strcmp(t, "121.805") == 0);
    vl_khz_text(8879, t);
    CHECK(strcmp(t, "8.879") == 0);
}

static void stations(void)
{
    vlist l;
    vl_row r[40];
    uint32_t f[VL_FREQS];
    oa_radios o;
    int order[VL_MAX], a, b, c, i;
    vl_init(&l);
    r[0] = row(0, 118600, 1, 1, "EIDW_TWR");
    r[1] = row(1, 121800, 1, 0, "EIDW_GND");
    r[2] = row(2, 0, 0, 0, "");
    r[3] = row(3, 121875, 0, 0, "EIDW_DEL");
    CHECK(vl_rows(&l, r, 4, 118600) == (VL_RADIOS | VL_LOOKS));
    CHECK(vl_rows(&l, r, 4, 118600) == 0);
    CHECK(vl_order(&l, order) == 3);
    a = vl_find(&l, 118600), b = vl_find(&l, 121800), c = vl_find(&l, 121875);
    CHECK(a >= 0 && b >= 0 && c >= 0 && order[0] == a && order[1] == b && order[2] == c);
    CHECK(l.s[a].rx && l.s[a].tx && l.s[b].rx && !l.s[b].tx && !l.s[c].rx);
    CHECK(vl_freqs(&l, 118600, f) == 1 && f[0] == 118600 && f[1] == 0);

    /* the client's switches move voice; the window's move voice alone, until the client's move again */
    CHECK(vl_set(&l, b, VL_TX, 1) == (VL_RADIOS | VL_LOOKS));
    CHECK(l.s[b].tx && !l.s[b].client_tx && vl_apart(&l.s[b]));
    CHECK(vl_rows(&l, r, 4, 118600) == 0 && l.s[b].tx);
    CHECK(vl_freqs(&l, 118600, f) == 2 && f[0] == 118600 && f[1] == 121800);
    CHECK(vl_freqs(&l, 0, f) == 0 && f[0] == 0);
    r[1].tx = 1;
    CHECK(vl_rows(&l, r, 4, 118600) != 0 && l.s[b].tx && !vl_apart(&l.s[b]));
    r[1].rx = r[1].tx = 0;
    CHECK(vl_rows(&l, r, 4, 118600) != 0 && !l.s[b].tx && !l.s[b].rx);

    /* TX brings RX, RX off takes TX and XC along */
    CHECK(vl_set(&l, c, VL_TX, 1) > 0 && l.s[c].rx && l.s[c].tx);
    CHECK(vl_set(&l, c, VL_XC, 1) > 0 && vl_set(&l, a, VL_XC, 1) > 0 && vl_coupled(&l) == 2);
    vl_radios(&l, &o);
    CHECK(o.n == 3 && o.size == sizeof o);
    for (i = 0; i < 3; i++)
        CHECK(o.radio[i].group == (o.radio[i].freq_khz != 121800) && o.radio[i].volume == 1.0f);
    CHECK(vl_set(&l, c, VL_RX, 0) > 0 && !l.s[c].tx && !l.s[c].xc);
    vl_radios(&l, &o); /* one alone is coupled with nothing */
    for (i = 0; i < 3; i++)
        CHECK(o.radio[i].group == 0);
    CHECK(vl_set(&l, a, VL_VOLUME, 50) > 0 && vl_set(&l, a, VL_VOLUME, 50) == 0 && vl_set(&l, a, VL_VOLUME, 900) > 0 && l.s[a].volume == 200);
    vl_radios(&l, &o);
    CHECK(o.radio[0].volume == 4.0f);
    CHECK(vl_set(&l, 31, VL_RX, 1) == VL_NONE && vl_set(&l, -1, VL_RX, 1) == VL_NONE);

    /* a row that is retuned is another station; the others keep their radio */
    r[0].khz = 119550;
    r[1] = row(1, 121800, 1, 1, "EIDW_GND");
    (void)vl_rows(&l, r, 4, 119550);
    CHECK(vl_find(&l, 118600) == VL_NONE && vl_find(&l, 121800) == b && l.s[vl_find(&l, 119550)].tx);
    r[0].khz = 118600; /* back again, and as loud as it was */
    (void)vl_rows(&l, r, 4, 118600);
    CHECK(l.s[vl_find(&l, 118600)].volume == 200 && l.s[vl_find(&l, 118600)].xc == 0);

    /* two rows with one channel are one radio */
    r[2] = row(2, 118605, 1, 0, "OTHER");
    (void)vl_rows(&l, r, 4, 118600);
    CHECK(vl_order(&l, order) == 3 && l.s[vl_find(&l, 118605)].tx && strcmp(l.s[vl_find(&l, 118605)].name, "EIDW_TWR") == 0);

    /* by hand */
    a = vl_add(&l, VL_GUARD_KHZ);
    CHECK(a >= 0 && l.s[a].rx && !l.s[a].tx && l.s[a].added && !vl_apart(&l.s[a]));
    CHECK(vl_add(&l, VL_GUARD_KHZ) == a);
    CHECK(vl_set(&l, a, VL_TX, 1) > 0 && vl_freqs(&l, 118600, f) == 2); /* guard is not announced */
    CHECK(vl_order(&l, order) == 4 && order[3] == a);
    r[2] = row(2, 121500, 0, 0, "GUARD"); /* the client gets it too: voice stays as it was */
    (void)vl_rows(&l, r, 4, 118600);
    CHECK(l.s[a].listed && l.s[a].tx && l.s[a].row == 2);
    r[2].khz = 0;
    (void)vl_rows(&l, r, 4, 118600);
    CHECK(l.s[a].used && !l.s[a].listed && l.s[a].rx && l.s[a].row == -1);
    CHECK(vl_remove(&l, vl_find(&l, 118600)) == VL_NONE && vl_remove(&l, a) > 0 && vl_find(&l, 121500) == VL_NONE);

    /* no primary: nobody would hear it, and no other one takes its place */
    CHECK(!vl_unheard(&l));
    (void)vl_rows(&l, r, 4, 0);
    CHECK(vl_unheard(&l) && vl_freqs(&l, 0, f) == 0);
    /* so the library is told no TX, but for 121.500 and whoever needs none */
    a = vl_find(&l, 121800), b = vl_add(&l, VL_GUARD_KHZ);
    CHECK(vl_set(&l, b, VL_TX, 1) > 0 && l.s[a].tx && !vl_airs(&l, a) && vl_airs(&l, b) && vl_waits(&l) == VL_NONE);
    CHECK(vl_set(&l, a, VL_XC, 1) > 0 && vl_set(&l, b, VL_XC, 1) > 0);
    vl_radios(&l, &o);
    for (i = 0; i < (int)o.n; i++)
        CHECK(o.radio[i].tx == (o.radio[i].index == b) && !o.radio[i].group); /* one that waits is coupled with nothing */
    l.anywhere = 1;
    vl_radios(&l, &o);
    for (i = 0; i < (int)o.n; i++)
        CHECK(o.radio[i].tx == l.s[o.radio[i].index].tx && o.radio[i].group == l.s[o.radio[i].index].xc);
    l.anywhere = 0;
    (void)vl_rows(&l, r, 4, 118600);
    CHECK(vl_airs(&l, a) && !vl_airs(&l, -1) && !vl_airs(&l, VL_MAX));

    /* at most eight frequencies, the ATIS among them */
    vl_init(&l);
    l.loop_khz = 127850;
    for (i = 0; i < 9; i++)
        r[i] = row(i, 118100 + 100u * (uint32_t)i, 1, 0, "");
    r[0].tx = 1;
    (void)vl_rows(&l, r, 9, 118100);
    for (i = 1; i < 7; i++)
        CHECK(vl_set(&l, vl_find(&l, r[i].khz), VL_TX, 1) > 0);
    CHECK(vl_set(&l, vl_find(&l, r[7].khz), VL_TX, 1) == VL_TOO_MANY && !l.s[vl_find(&l, r[7].khz)].tx);
    CHECK(vl_freqs(&l, 118100, f) == 8 && f[0] == 118100 && f[1] == 127850 && f[7] == r[6].khz);
    CHECK(vl_waits(&l) == VL_NONE);
    r[7].tx = r[8].tx = 1; /* the client's own list knows no such limit */
    (void)vl_rows(&l, r, 9, 118100);
    CHECK(vl_waits(&l) == vl_find(&l, r[7].khz) && l.s[vl_find(&l, r[8].khz)].tx);
    vl_radios(&l, &o);
    for (i = a = 0; i < (int)o.n; i++)
        a += o.radio[i].tx;
    CHECK(a == 7);
    CHECK(vl_set(&l, vl_find(&l, r[3].khz), VL_TX, 0) > 0 && vl_waits(&l) == vl_find(&l, r[8].khz)); /* the next one has its place */

    /* 32 radios and no more */
    vl_init(&l);
    for (i = 0; i < 40; i++)
        r[i] = row(i, 119000 + 10u * (uint32_t)i + (uint32_t)i * 100u, 1, 1, "x");
    (void)vl_rows(&l, r, 40, 119000);
    CHECK(vl_order(&l, order) == 32 && vl_add(&l, 121500) == VL_FULL && vl_freqs(&l, 119000, f) == 8);
    (void)vl_rows(&l, NULL, 0, 0);
    CHECK(vl_order(&l, order) == 0);
}

static void talkers(void)
{
    vlist l;
    vl_row r = row(0, 118600, 1, 1, "EIDW_TWR");
    char t[64], small[8];
    int a, i;
    vl_init(&l);
    (void)vl_rows(&l, &r, 1, 118600);
    a = vl_find(&l, 118600);
    CHECK(vl_talkers(&l, a, t, sizeof t) == 0 && t[0] == '\0');
    CHECK(vl_talks(&l, a, 7, 1, "") == a && vl_talkers(&l, a, t, sizeof t) == 1 && strcmp(t, "...") == 0);
    CHECK(vl_talks(&l, a, 7, 2, "EIN123") == a && vl_talks(&l, a, 8, 1, "BAW12") == a);
    CHECK(vl_talkers(&l, a, t, sizeof t) == 2 && strcmp(t, "EIN123, BAW12") == 0);
    CHECK(vl_talkers(&l, a, small, sizeof small) == 2 && strlen(small) < sizeof small);
    CHECK(vl_talks(&l, a, 7, 0, "EIN123") == a && vl_talkers(&l, a, t, sizeof t) == 1 && strcmp(l.s[a].last, "EIN123") == 0);
    CHECK(vl_talks(&l, a, 99, 0, "RYR1") == a && vl_talkers(&l, a, t, sizeof t) == 1); /* an end without a beginning */
    CHECK(vl_talks(&l, 5, 1, 1, "X") == VL_NONE && vl_talks(&l, -1, 1, 1, "X") == VL_NONE && vl_talks(&l, 99, 1, 1, NULL) == VL_NONE);
    for (i = 0; i < 100; i++)
        (void)vl_talks(&l, a, 1000u + (uint32_t)i, 1, "ALLSIGNSLONGERTHAN");
    CHECK(vl_talkers(&l, a, t, sizeof t) > 0);
    vl_quiet(&l);
    CHECK(vl_talkers(&l, a, t, sizeof t) == 0);
    (void)vl_talks(&l, a, 1, 1, "EIN1");
    (void)vl_rows(&l, NULL, 0, 0); /* the station went while someone talked */
    (void)vl_rows(&l, &r, 1, 118600);
    CHECK(vl_talkers(&l, vl_find(&l, 118600), t, sizeof t) == 0);
}

/* What the client is told: each row once when it begins, once when it ends. */
static void news(void)
{
    vlist l;
    vl_row r[2];
    char t[40], small[10];
    int a, b, w, on;
    vl_init(&l);
    r[0] = row(4, 118600, 1, 1, "EIDW_TWR");
    r[1] = row(6, 121800, 1, 1, "EIDW_GND");
    (void)vl_rows(&l, r, 2, 118600);
    a = vl_find(&l, 118600), b = vl_find(&l, 121800);
    CHECK(vl_news(&l, &w, &on) == 0 && vl_callsigns(&l, t, sizeof t) == 0 && t[0] == '\0');
    (void)vl_talks(&l, a, 1, 1, "");
    CHECK(vl_callsigns(&l, t, sizeof t) == 0);
    CHECK(vl_news(&l, &w, &on) == 1 && w == 4 && on == 1 && vl_news(&l, &w, &on) == 0);
    (void)vl_talks(&l, a, 1, 2, "EIN123");
    (void)vl_talks(&l, a, 2, 1, "BAW12");
    (void)vl_talks(&l, b, 3, 1, "EIN123"); /* on two frequencies at once */
    CHECK(vl_callsigns(&l, t, sizeof t) == 2 && strcmp(t, "EIN123:BAW12") == 0);
    CHECK(vl_callsigns(&l, small, sizeof small) == 1 && strcmp(small, "EIN123") == 0); /* no half names */
    CHECK(vl_news(&l, &w, &on) == 1 && w == 6 && on == 1 && vl_news(&l, &w, &on) == 0);
    (void)vl_talks(&l, a, 1, 0, "EIN123");
    CHECK(vl_news(&l, &w, &on) == 0);
    (void)vl_talks(&l, a, 2, 0, "BAW12");
    CHECK(vl_news(&l, &w, &on) == 1 && w == 4 && on == 0);
    r[1].row = 5; /* the client's list moved: the old row ends, the new one begins */
    (void)vl_rows(&l, r, 2, 118600);
    CHECK(vl_news(&l, &w, &on) == 1 && w == 6 && on == 0 && vl_news(&l, &w, &on) == 1 && w == 5 && on == 1);
    (void)vl_rows(&l, r, 1, 118600); /* gone while someone talks */
    CHECK(vl_news(&l, &w, &on) == 1 && w == 5 && on == 0 && vl_news(&l, &w, &on) == 0);
    a = vl_add(&l, 121500); /* added by hand: no row of the client's */
    (void)vl_talks(&l, a, 9, 1, "RYR1");
    CHECK(vl_news(&l, &w, &on) == 0 && vl_callsigns(&l, t, sizeof t) == 1);
    vl_quiet(&l);
    CHECK(vl_news(&l, &w, &on) == 0 && vl_callsigns(&l, t, sizeof t) == 0);
}

/* ---- layout -------------------------------------------------------------- */

/* About the widths of the font Windows has for windows, in thousandths of its size. */
static int wide(void *ud, int font, const char *t)
{
    int px = *(const int *)ud, w = 0;
    for (; *t != '\0'; t++) {
        unsigned char c = (unsigned char)*t;
        if ((c & 0xc0) == 0x80)
            continue;
        w += strchr("iljtfr.,:;'|!I ()", c) ? 300 : strchr("mwMW%@", c) ? 880 : c >= 'A' && c <= 'Z' ? 650 : 550;
    }
    return (int)((long)w * px / 1000 * (font == VV_SMALL ? 9 : 10) * (font == VV_BOLD ? 107 : 100) / 1000);
}
static vv_metrics metrics(int dpi, int *px)
{
    vv_metrics m;
    memset(&m, 0, sizeof m);
    *px = 12 * dpi / 96;
    m.dpi = dpi;
    m.height[VV_NORMAL] = m.height[VV_BOLD] = 15 * dpi / 96;
    m.height[VV_SMALL] = 14 * dpi / 96;
    m.width = wide;
    m.ud = px;
    return m;
}

static void example(vv_state *v, vlist *l)
{
    vl_row r[5];
    memset(v, 0, sizeof *v);
    vl_init(l);
    r[0] = row(0, 118600, 1, 1, "EIDW_TWR");
    r[1] = row(1, 121800, 1, 1, "EIDW_GND");
    r[2] = row(2, 121875, 1, 0, "EIDW_DEL");
    r[3] = row(3, 121100, 0, 0, "EIDW_APP");
    r[4] = row(4, 124655, 1, 1, "A position with a very long name in it");
    (void)vl_rows(l, r, 5, 118600);
    (void)vl_add(l, VL_GUARD_KHZ);
    (void)vl_set(l, vl_find(l, 121875), VL_TX, 1);
    (void)vl_set(l, vl_find(l, 118600), VL_XC, 1);
    (void)vl_set(l, vl_find(l, 121800), VL_XC, 1);
    (void)vl_set(l, vl_find(l, 121500), VL_SPEAKER, 1);
    (void)vl_talks(l, vl_find(l, 118600), 1, 1, "EIN123");
    (void)vl_talks(l, vl_find(l, 121800), 2, 1, "BAW12");
    (void)vl_talks(l, vl_find(l, 121800), 2, 0, "BAW12");
    v->state = OA_VOICE_READY;
    v->offered = 1;
    v->client = "Example Radar";
    v->list_says = "RX and TX in the client's own list switch text and voice together. The switches here change voice alone.";
    v->no_primary = "You have no primary frequency, so nobody can hear you.";
    v->receiving = 1u << vl_find(l, 118600);
    v->mic = 0.1f;
    (void)snprintf(v->key, sizeof v->key, "Left Ctrl");
    (void)snprintf(v->atis_file, sizeof v->atis_file, "eidw-information-k.wav");
    v->atis_seconds = 42;
    v->atis_khz = 124530;
}

/* Nothing lies on anything else or outside, and everything fits its place. */
static void sound(const vv_item *it, size_t n, const vv_metrics *m, int width, int height)
{
    size_t i, k;
    for (i = 0; i < n; i++) {
        if (it[i].x < 0 || it[i].y < 0 || it[i].w <= 0 || it[i].h <= 0 || it[i].x + it[i].w > width || it[i].y + it[i].h > height) {
            printf("  outside at %d dpi, width %d: item %zu \"%s\" %d,%d %dx%d in %dx%d\n", m->dpi, width, i, it[i].text, it[i].x, it[i].y,
                   it[i].w, it[i].h, width, height);
            CHECK(!"outside");
        }
        if (it[i].kind == VV_BUTTON || it[i].kind == VV_LABEL)
            if (m->width(m->ud, it[i].font, it[i].text) > it[i].w) {
                printf("  too narrow at %d dpi: \"%s\"\n", m->dpi, it[i].text);
                CHECK(!"too narrow");
            }
        for (k = 0; k < i; k++)
            if (it[k].text[0] != '\0' && it[i].text[0] != '\0' && it[i].x < it[k].x + it[k].w && it[k].x < it[i].x + it[i].w &&
                it[i].y < it[k].y + it[k].h && it[k].y < it[i].y + it[i].h) {
                printf("  at %d dpi, width %d: \"%s\" lies on \"%s\"\n", m->dpi, width, it[i].text, it[k].text);
                CHECK(!"on each other");
            }
    }
    checks++;
}

static vv_item items[VV_ITEMS], other[VV_ITEMS];
static int has(size_t n, const char *text)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (strstr(items[i].text, text) != NULL)
            return 1;
    return 0;
}

/* This text, over as many lines as it needs, and nothing else. */
static int only(size_t n, const char *text)
{
    char all[500] = "";
    size_t i;
    for (i = 0; i < n; i++)
        (void)snprintf(all + strlen(all), sizeof all - strlen(all), "%s%s", i > 0 ? " " : "", items[i].text);
    return strcmp(all, text) == 0;
}

/* has(), for a text of locale/ with a value. */
static const char *with(const char *text, const char *value)
{
    static char t[4][300];
    static int i;
    i = (i + 1) % 4;
    (void)snprintf(t[i], sizeof t[i], text, value);
    return t[i];
}

static void layout(void)
{
    static const int dpis[] = {96, 120, 144, 168, 192, 288};
    vv_state v;
    vlist l;
    vl_row r[40];
    vv_metrics m;
    int px, h, i, now, first;
    size_t n = 0, k, d;
    for (d = 0; d < sizeof dpis / sizeof *dpis; d++) {
        m = metrics(dpis[d], &px);
        for (i = 0; i < 4; i++) {
            example(&v, &l);
            if (i == 1)
                (void)snprintf(v.notice, sizeof v.notice, "%s", "121.5x is no frequency. Type one such as 121.500.");
            if (i == 2)
                v.key[0] = '\0', v.atis_file[0] = '\0', v.atis_khz = 0, v.state = OA_VOICE_LISTEN_ONLY;
            if (i == 3)
                (void)snprintf(v.text, sizeof v.text, "%s", "A sentence of the library that is much longer than one line of this window has room for, and therefore goes on and on.");
            n = vv_build(&v, &l, &m, vv_min_width(&m) + i * 57, items, VV_ITEMS, &h);
            sound(items, n, &m, vv_min_width(&m) + i * 57, h);
        }
        CHECK(vv_min_width(&m) < 560 * dpis[d] / 96);
    }
    example(&v, &l);
    m = metrics(96, &px);
    memset(items, 0x55, sizeof items); /* the same items are the same bytes */
    n = vv_build(&v, &l, &m, 520, items, VV_ITEMS, &h);
    memset(other, 0xaa, sizeof other);
    CHECK(vv_build(&v, &l, &m, 520, other, VV_ITEMS, &h) == n && memcmp(items, other, n * sizeof items[0]) == 0);
    CHECK(has(n, with(T(adapters_voice_station_talking), "EIN123")) && has(n, with(T(adapters_voice_station_last), "BAW12")));
    CHECK(has(n, T(adapters_voice_station_tx_voice_only)) && has(n, T(adapters_voice_station_added)) && has(n, "0:42"));
    CHECK(has(n, with(T(adapters_voice_window_key), "Left Ctrl")) && has(n, T(adapters_voice_state_ready)));
    now = vv_at(items, n, VV_RX, vl_find(&l, 118600));
    CHECK(now >= 0 && items[now].look == VV_HEARD);

    /* the keyboard reaches everything that can be pressed, and comes round */
    first = now = vv_next(items, n, -1, 0);
    for (k = 0; k < n; k++) {
        CHECK(now >= 0 && items[now].id != VV_NONE && !items[now].disabled);
        now = vv_next(items, n, now, 0);
        if (now == first)
            break;
    }
    for (k = 0, d = 0; k < n; k++)
        d += items[k].id != VV_NONE && !items[k].disabled;
    CHECK(d == 6u * 6u + 1u + 7u); /* six stations, one of them removable, and the seven others */
    CHECK(vv_next(items, n, vv_next(items, n, first, 0), 1) == first);
    now = vv_at(items, n, VV_RX, vl_find(&l, 118600));
    CHECK(items[vv_beside(items, n, now, 1, 0)].id == VV_TX);
    CHECK(items[vv_beside(items, n, now, 0, 1)].id == VV_RX && items[vv_beside(items, n, now, 0, 1)].index == vl_find(&l, 121800));
    CHECK(vv_beside(items, n, vv_beside(items, n, now, 0, 1), 0, -1) == now);
    CHECK(vv_hit(items, n, items[now].x + 1, items[now].y + 1) == now && vv_hit(items, n, -5, -5) == -1);
    CHECK(vv_next(items, 0, -1, 0) == -1);

    /* a full list, and too little room for it */
    vl_init(&l);
    for (i = 0; i < 32; i++)
        r[i] = row(i, 119000 + 110u * (uint32_t)i, 1, 1, "EIDW_X_CTR");
    (void)vl_rows(&l, r, 32, 119000);
    for (i = 0; i < 32; i++)
        l.s[i].added = 1;
    n = vv_build(&v, &l, &m, 520, items, VV_ITEMS, &h);
    CHECK(n > 32u * 11u && n < VV_ITEMS);
    sound(items, n, &m, 520, h);
    CHECK(vv_build(&v, &l, &m, 520, other, 20, &h) == 20);
    vl_init(&l);
    n = vv_build(&v, &l, &m, 520, items, VV_ITEMS, &h);
    CHECK(has(n, T(adapters_voice_window_no_station)));
}

/* Whether the sentence about how voice stands is this one. */
static int says(const vv_state *v, const vlist *l, const char *text)
{
    char t[500];
    (void)vv_sentence(v, l, t, sizeof t);
    return strcmp(t, text) == 0;
}

static void sentences(void)
{
    vv_state v;
    vlist l;
    vv_metrics m;
    char t[300];
    int px, h, i;
    size_t n;
    m = metrics(96, &px);
    example(&v, &l);
    v.transmitting = 1;
    CHECK(says(&v, &l, T(adapters_voice_state_talking)));
    v.transmitting = 0;
    v.problems = OA_VOICE_NO_MIC;
    CHECK(says(&v, &l, T(adapters_voice_state_no_microphone)));
    (void)snprintf(v.text, sizeof v.text, "The library knows better.");
    CHECK(says(&v, &l, "The library knows better."));
    v.text[0] = '\0';
    v.problems = OA_VOICE_NO_SPEAKER;
    CHECK(says(&v, &l, T(adapters_voice_state_no_speaker)));
    v.problems = OA_VOICE_NO_SETTINGS;
    CHECK(says(&v, &l, T(adapters_voice_state_no_settings)));
    v.problems |= OA_VOICE_NO_MIC; /* what silences the user comes first */
    CHECK(says(&v, &l, T(adapters_voice_state_no_microphone)));
    v.problems = 0;
    v.state = OA_VOICE_MUTED;
    v.seconds = 1;
    (void)text_snprintf(t, sizeof t, TN(adapters_voice_state_muted_seconds, 1), 1u);
    CHECK(says(&v, &l, t));
    v.seconds = 0;
    CHECK(says(&v, &l, T(adapters_voice_state_muted)));
    v.seconds = 600;
    (void)text_snprintf(t, sizeof t, TN(adapters_voice_state_muted_minutes, 10), 10u);
    CHECK(says(&v, &l, t));
    v.state = OA_VOICE_READY;
    (void)vl_rows(&l, NULL, 0, 0);
    v.keyed = 1;
    CHECK(says(&v, &l, T(adapters_voice_state_no_tx)));
    (void)vl_set(&l, vl_add(&l, 122800), VL_TX, 1);
    CHECK(says(&v, &l, v.no_primary));
    v.receiving = 0;
    n = vv_build(&v, &l, &m, 520, items, VV_ITEMS, &h);
    CHECK(has(n, T(adapters_voice_station_waits_no_primary)) && items[vv_at(items, n, VV_TX, vl_find(&l, 122800))].look == VV_PLAIN);
    l.primary = 122800;
    n = vv_build(&v, &l, &m, 520, items, VV_ITEMS, &h);
    CHECK(!has(n, T(adapters_voice_station_waits_no_primary)) && !has(n, T(adapters_voice_station_waits_others)) && items[vv_at(items, n, VV_TX, vl_find(&l, 122800))].look == VV_ON);
    v.holding = 1; /* the button is held: it counts, or does not any more after an outage */
    CHECK(says(&v, &l, T(adapters_voice_state_ready)));
    v.keyed = 0;
    CHECK(says(&v, &l, T(adapters_voice_state_press_again)));
    v.holding = 0;
    CHECK(says(&v, &l, T(adapters_voice_state_ready)));
    for (i = 0; i < 9; i++)
        l.s[vl_add(&l, 123000u + 100u * (uint32_t)i)].tx = 1;
    n = vv_build(&v, &l, &m, 520, items, VV_ITEMS, &h);
    CHECK(says(&v, &l, with(T(adapters_voice_state_too_many), "123.700")) && has(n, T(adapters_voice_station_waits_others)));

    /* a network without voice: one line, and the window does not open for it */
    v.state = OA_VOICE_NONE;
    v.offered = 0;
    n = vv_build(&v, &l, &m, 520, items, VV_ITEMS, &h);
    CHECK(only(n, T(adapters_voice_state_none)) && !vv_wanted(&v, 0) && vv_wanted(&v, 1));
    v.state = OA_VOICE_OFFLINE;
    v.offered = -1;
    CHECK(!vv_wanted(&v, 0));
    v.offered = 1;
    CHECK(vv_wanted(&v, 0));
    v.state = OA_VOICE_ELSEWHERE;
    CHECK(vv_wanted(&v, 0) && says(&v, &l, T(adapters_voice_state_elsewhere)));
    v.broken = 1;
    n = vv_build(&v, &l, &m, 520, items, VV_ITEMS, &h);
    CHECK(only(n, with(T(adapters_voice_state_broken), v.client)) && vv_next(items, n, -1, 0) == -1);
    for (i = VV_RX; i <= VV_ATIS_RUN; i++)
        CHECK(vv_hint(i)[0] != '\0');
    CHECK(vv_level(0) == 0 && vv_level(1.5f) == 1000 && vv_level(0.0316f) > 480 && vv_level(0.0316f) < 520 && vv_level(-1.0f) == 0);
}

static void remembered(void)
{
    vv_place p, q;
    vlist l, k;
    char t[VV_FILE_MAX], u[VV_FILE_MAX];
    size_t n, i;
    vl_init(&l);
    memset(&p, 0, sizeof p);
    p.known = 1;
    p.x = -1900;
    p.y = 40;
    p.w = 480;
    p.top = 1;
    p.atis_khz = 124530;
    (void)snprintf(p.atis_path, sizeof p.atis_path, "C:\\ATIS files\\B\xc3\xa9 K.wav");
    (void)vl_set(&l, vl_add(&l, 121500), VL_VOLUME, 60);
    (void)vl_set(&l, vl_add(&l, 122800), VL_SPEAKER, 1);
    (void)vl_set(&l, vl_find(&l, 122800), VL_XC, 1);
    (void)vl_set(&l, vl_find(&l, 121500), VL_RX, 0);
    n = vv_save(&p, &l, t, sizeof t);
    CHECK(n > 0);
    vv_load(&q, &k, t, n);
    CHECK(q.known && q.x == -1900 && q.y == 40 && q.w == 480 && q.top && !q.small && q.atis_khz == 124530 && strcmp(q.atis_path, p.atis_path) == 0);
    CHECK(vl_find(&k, 121500) >= 0 && !k.s[vl_find(&k, 121500)].rx && k.s[vl_find(&k, 121500)].volume == 60);
    CHECK(k.s[vl_find(&k, 122800)].rx && k.s[vl_find(&k, 122800)].speaker);
    CHECK(!k.s[vl_find(&k, 122800)].tx && !k.s[vl_find(&k, 122800)].xc); /* never by itself */
    CHECK(vv_save(&q, &k, u, sizeof u) == n && memcmp(t, u, n) == 0);
    CHECK(vv_save(&p, &l, u, 40) == 0);
    for (i = 0; i <= n; i++) /* cut anywhere */
        vv_load(&q, &k, t, i);
    srand(3);
    for (i = 0; i < 20000; i++) {
        memcpy(u, t, n);
        u[(size_t)rand() % n] = (char)rand();
        u[(size_t)rand() % n] = (char)rand();
        vv_load(&q, &k, u, n);
    }
    vv_load(&q, &k, "station 121500 loud -5\nplace 1\nadded 5 1\r\nadded 121500 1\r\n", 58);
    CHECK(!q.known && k.s[vl_find(&k, 121500)].rx && k.s[vl_find(&k, 121500)].volume == 0);
}

/* ---- WAV ----------------------------------------------------------------- */

static uint8_t file[4u << 20];
static void w32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24); }

/* A tone, as a WAV file. */
static size_t wav(uint32_t rate, uint32_t channels, uint32_t ms, double hz, double loud)
{
    uint32_t n = rate / 100u * (ms / 10u), i, c;
    uint8_t *p = file;
    memcpy(p, "RIFF....WAVELIST", 16);
    w32(p + 16, 3); /* an odd one before the format */
    memcpy(p + 20, "abc\0fmt ", 8);
    w32(p + 28, 16);
    w32(p + 32, 1u | channels << 16);
    w32(p + 36, rate);
    w32(p + 40, rate * channels * 2u);
    w32(p + 44, channels * 2u | 16u << 16);
    memcpy(p + 48, "data", 4);
    w32(p + 52, n * channels * 2u);
    p += 56;
    for (i = 0; i < n; i++)
        for (c = 0; c < channels; c++, p += 2) {
            int v = (int)lrint(sin(2.0 * 3.14159265358979 * hz * i / rate) * loud * 32767.0);
            p[0] = (uint8_t)v;
            p[1] = (uint8_t)((unsigned)v >> 8);
        }
    w32(file + 4, (uint32_t)(p - file) - 8u);
    return (size_t)(p - file);
}

/* How much of a tone is in the recording's middle, and how much of all else. */
static void measure(const vwav *w, double hz, double *tone, double *rest)
{
    float f[VWAV_FRAME];
    double a = 0, b = 0, e = 0;
    uint32_t i, k, n = 0;
    for (i = 5; i < 25; i++) {
        vwav_frame(w, i, f);
        for (k = 0; k < VWAV_FRAME; k++, n++) {
            double t = 2.0 * 3.14159265358979 * hz * (double)(i * VWAV_FRAME + k) / 48000.0;
            a += f[k] * sin(t);
            b += f[k] * cos(t);
            e += (double)f[k] * f[k];
        }
    }
    a = 2.0 * a / n;
    b = 2.0 * b / n;
    *tone = sqrt(a * a + b * b);
    *rest = sqrt(fmax(0.0, e / n - (a * a + b * b) / 2.0));
}

static int fake_encode(void *ud, const float *pcm, uint8_t out[VWAV_PACKET_MAX])
{
    int *left = ud;
    (void)pcm;
    if ((*left)-- == 0)
        return -1;
    memset(out, *left & 0xff, VWAV_PACKET_MAX);
    return 1 + (*left % (int)VWAV_PACKET_MAX);
}

static void recordings(void)
{
    static const uint32_t rates[] = {8000, 11025, 16000, 22050, 32000, 44100, 48000, 96000};
    vwav w;
    vwav_recording r;
    char why[200];
    size_t i, n;
    int left;
    for (i = 0; i < sizeof rates / sizeof *rates; i++) {
        double tone, rest;
        n = wav(rates[i], 1u + (uint32_t)(i & 1u), 700, 1000.0, 0.8);
        CHECK(vwav_open(&w, file, n, why, sizeof why) == 0 && w.rate == rates[i] && w.frames == 35 && w.gain == 1.0f);
        measure(&w, 1000.0, &tone, &rest);
        CHECK(fabs(tone - 0.8) < 0.01 && rest < 0.8 * 0.003);
    }
    n = wav(96000, 1, 700, 30000.0, 0.9); /* above what 48 kHz can hold: gone, not folded down to 18 kHz */
    CHECK(vwav_open(&w, file, n, why, sizeof why) == 0);
    {
        double tone, rest;
        measure(&w, 18000.0, &tone, &rest);
        CHECK(tone < 0.003 && rest < 0.003);
    }
    n = wav(16000, 1, 1000, 500.0, 0.1); /* quiet: four times louder, and no more */
    CHECK(vwav_open(&w, file, n, why, sizeof why) == 0 && w.gain == 4.0f);
    n = wav(8000, 1, 1010, 500.0, 0.5);
    CHECK(vwav_open(&w, file, n, why, sizeof why) == 0 && w.frames == 51);
    left = 1000;
    CHECK(vwav_record(&w, fake_encode, &left, &r) == 0 && r.npackets == 51 && r.bytes > 51);
    for (i = 0, n = 0; i < r.npackets; i++)
        n += r.len[i];
    CHECK(n == r.bytes);
    vwav_free(&r);
    left = 20;
    CHECK(vwav_record(&w, fake_encode, &left, &r) == -1 && r.data == NULL);

    n = wav(8000, 1, 60000, 500.0, 0.5);
    CHECK(vwav_open(&w, file, n, why, sizeof why) == 0 && w.frames == 3000);
    n = wav(8000, 1, 60020, 500.0, 0.5);
    CHECK(vwav_open(&w, file, n, why, sizeof why) == -1 && strcmp(why, T(adapters_voice_recording_too_long)) == 0);
    n = wav(8000, 1, 1000, 500.0, 0.0);
    CHECK(vwav_open(&w, file, n, why, sizeof why) == -1 && strcmp(why, T(adapters_voice_recording_no_sound)) == 0);
    n = wav(8000, 1, 1000, 500.0, 0.5);
    CHECK(vwav_open(&w, "MZ this is a program", 20, why, sizeof why) == -1 && strcmp(why, T(adapters_voice_recording_not_wav)) == 0);
    file[46] = 24;
    CHECK(vwav_open(&w, file, n, why, sizeof why) == -1 && strcmp(why, T(adapters_voice_recording_other_format)) == 0);
    file[46] = 16;
    file[34] = 6;
    CHECK(vwav_open(&w, file, n, why, sizeof why) == -1);
    file[34] = 1;
    for (i = 0; i < n; i += i < 80 ? 1u : 997u) { /* cut short anywhere: read as far as it goes, or refused */
        uint8_t *copy = malloc(i + 1u);
        float f[VWAV_FRAME];
        memcpy(copy, file, i);
        if (vwav_open(&w, copy, i, why, sizeof why) == 0)
            vwav_frame(&w, w.frames, f);
        free(copy);
    }
    srand(5);
    for (left = 0; left < 3000; left++) { /* a damaged header */
        uint8_t keep[56];
        float f[VWAV_FRAME];
        memcpy(keep, file, 56);
        file[rand() % 56] = (uint8_t)rand();
        file[rand() % 56] = (uint8_t)rand();
        if (vwav_open(&w, file, 9000, why, sizeof why) == 0)
            vwav_frame(&w, w.frames - 1u, f);
        memcpy(file, keep, 56);
    }
}

int main(int argc, char **argv)
{
    if (argc == 4 && strcmp(argv[1], "--items") == 0) {
        vv_state v;
        vlist l;
        vv_metrics m;
        int px, h;
        size_t n, i;
        example(&v, &l);
        m = metrics(atoi(argv[2]), &px);
        n = vv_build(&v, &l, &m, atoi(argv[3]) > 0 ? atoi(argv[3]) : vv_min_width(&m), items, VV_ITEMS, &h);
        printf("%d\t%d\t%d\n", atoi(argv[3]) > 0 ? atoi(argv[3]) : vv_min_width(&m), h, px);
        for (i = 0; i < n; i++)
            printf("%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%s\n", items[i].kind, items[i].x, items[i].y, items[i].w, items[i].h, items[i].font,
                   items[i].colour, items[i].look, items[i].centred, items[i].disabled, items[i].value, items[i].text);
        return 0;
    }
    frequencies();
    stations();
    talkers();
    news();
    layout();
    sentences();
    remembered();
    recordings();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
