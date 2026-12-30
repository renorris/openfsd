/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Navigation data from the user's files (gui/navimport.h), with its thread and
 * real files: the invented ones of tests/fixtures/sweatbox/nav, in folders, in
 * zips made here, and as ARINC 424 text. SBXUI_ONLY=nav runs this alone; with
 * SBXUI_NAV=PATH it reads that instead and says how long it took. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "bench.h"
#include "gui/fetch.h"
#include "gui/navimport.h"
#include "gui/platform.h"
#include "gui/unzip.h"
#include "sbxui.h"
#include "text/gui.h"

#define FROM "tests/fixtures/sweatbox/nav/"
static const char *const FILES[] = {"earth_fix.dat", "earth_nav.dat", "earth_awy.dat", "earth_hold.dat", "earth_mora.dat", "earth_aptmeta.dat", "cycle_info.txt", "airspaces/airspace.txt",
                                    "CIFP/XXDB.dat", "CIFP/XXNB.dat"};
#define NFILES (sizeof FILES / sizeof FILES[0])

static char dir[400];

static const char *at(const char *name)
{
    static char z[4][700];
    static int i;
    i = (i + 1) % 4;
    snprintf(z[i], sizeof z[i], "%s/%s", dir, name);
    return z[i];
}

static void nap(void)
{
    struct timespec t = {0, 1000000};
    (void)nanosleep(&t, NULL);
}

static void get(const char *name, buf *b)
{
    char path[200];
    snprintf(path, sizeof path, FROM "%s", name);
    buf_init(b, 1u << 20);
    CHECK(gft_read(path, 1u << 20, b) == 0);
}

static void put(const char *path, const char *p, size_t n)
{
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (f != NULL) {
        CHECK(fwrite(p, 1, n, f) == n);
        fclose(f);
    }
}

static void put_text(const char *path, const char *z) { put(path, z, strlen(z)); }

/* The invented X-Plane folder, without the files whose names begin with `without`. */
static void folder(const char *to, const char *without)
{
    char path[700];
    size_t i;
    snprintf(path, sizeof path, "%s/CIFP", to);
    CHECK(plat_mkdir(to) == 0 && plat_mkdir(path) == 0);
    snprintf(path, sizeof path, "%s/airspaces", to);
    CHECK(plat_mkdir(path) == 0);
    for (i = 0; i < NFILES; i++) {
        char name[60];
        buf b;
        if (without != NULL && strncmp(FILES[i], without, strlen(without)) == 0)
            continue;
        snprintf(name, sizeof name, "xplane/%s", FILES[i]);
        get(name, &b);
        snprintf(path, sizeof path, "%s/%s", to, FILES[i]);
        put(path, (const char *)b.p, b.len);
        buf_free(&b);
    }
}

/* ---- a zip, compressed: every byte by a code of its own, which is no smaller but as real ---- */

typedef struct {
    buf z, list;
    uint32_t bits, count, files;
} zip;

static void le(buf *b, uint32_t v, unsigned n)
{
    for (; n > 0; n--, v >>= 8)
        buf_putc(b, (char)(v & 255u));
}

static void bits(zip *z, uint32_t v, unsigned n) /* the highest first, as codes are */
{
    while (n-- > 0) {
        z->bits |= (v >> n & 1u) << z->count;
        if (++z->count == 8) {
            buf_putc(&z->z, (char)z->bits);
            z->bits = z->count = 0;
        }
    }
}

static void zip_add(zip *z, const char *name, const buf *b)
{
    uint32_t start = (uint32_t)z->z.len, data, crc = guz_crc32((const uint8_t *)b->p, b->len);
    size_t i;
    le(&z->z, 0x04034b50u, 4);
    le(&z->z, 20, 2);
    le(&z->z, 8, 2);
    le(&z->z, 8, 2);
    for (i = 0; i < 4; i++)
        le(&z->z, 0, 4);
    le(&z->z, (uint32_t)strlen(name), 4);
    buf_puts(&z->z, name);
    data = (uint32_t)z->z.len;
    z->bits = z->count = 0;
    bits(z, 1, 1); /* the last block, with the fixed codes */
    bits(z, 2, 2);
    for (i = 0; i < b->len; i++) {
        unsigned c = (unsigned char)b->p[i];
        bits(z, c < 144u ? 0x30u + c : 0x190u + c - 144u, c < 144u ? 8 : 9);
    }
    bits(z, 0, 7);
    if (z->count > 0)
        bits(z, 0, 8u - z->count);
    le(&z->list, 0x02014b50u, 4);
    le(&z->list, 0x140014, 4);
    le(&z->list, 8, 2);
    le(&z->list, 8, 2);
    le(&z->list, 0, 4);
    le(&z->list, crc, 4);
    le(&z->list, (uint32_t)z->z.len - data, 4);
    le(&z->list, (uint32_t)b->len, 4);
    le(&z->list, (uint32_t)strlen(name), 4);
    le(&z->list, 0, 4);
    le(&z->list, 0, 2);
    le(&z->list, 0, 4);
    le(&z->list, start, 4);
    buf_puts(&z->list, name);
    z->files++;
}

static void zip_begin(zip *z)
{
    memset(z, 0, sizeof *z);
    buf_init(&z->z, 1u << 22);
    buf_init(&z->list, 1u << 20);
}

static void zip_done(zip *z, const char *path)
{
    uint32_t start = (uint32_t)z->z.len;
    buf_put(&z->z, z->list.p, z->list.len);
    le(&z->z, 0x06054b50u, 4);
    le(&z->z, 0, 4);
    le(&z->z, z->files, 2);
    le(&z->z, z->files, 2);
    le(&z->z, (uint32_t)z->list.len, 4);
    le(&z->z, start, 4);
    le(&z->z, 0, 2);
    CHECK(!z->z.err && !z->list.err);
    put(path, (const char *)z->z.p, z->z.len);
    buf_free(&z->z);
    buf_free(&z->list);
}

/* ---- */

static int until(nvi *x) /* 10 s at most */
{
    time_t end = time(NULL) + 10;
    while ((nvi_state(x) == NVI_READING || nvi_busy(x)) && time(NULL) < end) {
        CHECK(nvi_percent(x) >= 0 && nvi_percent(x) <= 100);
        (void)nvi_poll(x);
        nap();
    }
    return nvi_state(x);
}

static void says(const char *got, const char *want)
{
    if (strcmp(got, want) != 0)
        printf("  \"%s\" and not \"%s\"\n", got, want);
    CHECK(strcmp(got, want) == 0);
}

/* It is of no use, and says so. */
static void not_this(nvi *x, const char *path, const char *want)
{
    nvi_open(x, path);
    CHECK(nvi_state(x) == NVI_READING && nvi_get_about(x) == NULL);
    CHECK(until(x) == NVI_FAILED && nvi_get_about(x) == NULL);
    says(nvi_why(x), want);
    says(nvi_path(x), path);
    nvi_make(x, NULL); /* nothing to make it of */
    CHECK(!nvi_busy(x));
}

/* It is the wrong file: the reason names the right one, as it is called now, and nothing beside it is offered. text: with {file} in it. */
#define WRONG(x, path, text)                                \
    do {                                                    \
        char name_[NVI_NAME], want_[NVI_WHY];               \
        nvi_zip_name(name_, (int64_t)time(NULL));           \
        (void)text_snprintf(want_, sizeof want_, text, name_); \
        not_this(x, path, want_);                           \
        says(nvi_beside(x), "");                            \
    } while (0)

/* own: the airport of the window, or NULL. */
static const nvi_result *made(nvi *x, const sbx_apt *own)
{
    static const nvi_result none;
    const nvi_result *r;
    nvi_make(x, own);
    CHECK(nvi_busy(x));
    (void)until(x);
    r = nvi_made(x);
    CHECK(!nvi_busy(x) && r != NULL);
    return r != NULL ? r : &none;
}

/* It can be used: the data of the invented world. ends: how the place where it was found ends. */
static void usable(nvi *x, const char *path, int kind, int zipped, const char *ends, buf *file)
{
    const nvi_about *a;
    const nvi_result *r;
    const sbx_nav_route *ways;
    const sbx_nav *again = NULL;
    char err[400] = "";
    nvi_open(x, path);
    CHECK(until(x) == NVI_READY);
    says(nvi_why(x), "");
    a = nvi_get_about(x);
    CHECK(a != NULL);
    if (a == NULL)
        return;
    CHECK(a->kind == kind && a->zip == zipped && a->points > 15 && a->airways == 6);
    says(a->cycle, "2601");
    says(a->from, "2026-01-22");
    says(a->to, "2026-02-18");
    says(a->source, kind == NVI_XPLANE ? "X-Plane 12" : "ARINC 424");
    CHECK(strlen(a->at) > strlen(ends) && strcmp(a->at + strlen(a->at) - strlen(ends), ends) == 0);
    CHECK(nvi_made(x) == NULL);
    r = made(x, NULL);
    says(r->why, "");
    says(r->about.icao, "");
    CHECK(nvi_state(x) == NVI_NONE && nvi_get_about(x) == NULL); /* what was read is not kept */
    nvi_make(x, NULL);
    CHECK(!nvi_busy(x));
    CHECK(r->nav != NULL && r->notes.n == (kind == NVI_XPLANE ? 0u : 1u) && r->file.len > 1000); /* of ARINC 424 the airspaces are not read */
    if (r->nav == NULL)
        return;
    CHECK(sbx_nav_routes(r->nav, "XXDB", &ways) == 19 && sbx_nav_routes(r->nav, "XXNB", &ways) == 1);
    CHECK(sbx_nav_read(slice_make((const char *)r->file.p, r->file.len), &again, TEXT_ENGLISH, err, sizeof err) == 0);
    says(err, "");
    CHECK(sbx_nav_points(again) == sbx_nav_points(r->nav));
    sbx_nav_drop(again);
    again = NULL;
    buf_free(file);
    CHECK(nvi_take(x, &again, file) == 0 && again != NULL && file->len > 1000);
    sbx_nav_drop(again);
}

static void found_one(void *ud, const char *path, int own)
{
    size_t n = strlen(ud), k = strlen(dir);
    CHECK(strncmp(path, dir, k) == 0);
    snprintf((char *)ud + n, 400 - n, "%d%s ", own, path + k);
}

static void folders(nvi *x, buf *first)
{
    char found[400] = "";
    buf b, other;
    buf_init(first, 16);
    buf_init(&other, 16);
    CHECK(plat_mkdir(at("X-Plane 12")) == 0 && plat_mkdir(at("X-Plane 12/Resources")) == 0);
    folder(at("X-Plane 12/Custom Data"), NULL);
    folder(at("X-Plane 12/Resources/default data"), NULL);
    CHECK(plat_mkdir(at("down")) == 0);
    folder(at("down/xplane12"), NULL);
    get("arinc424.txt", &b);
    CHECK(plat_mkdir(at("faa")) == 0);
    put(at("faa/FAACIFP18"), (const char *)b.p, b.len);
    put_text(at("faa/readme.txt"), "Hello");
    buf_free(&b);
    nvi_find(found_one, found);
    says(found, "1/X-Plane 12/Custom Data 0/X-Plane 12/Resources/default data ");

    usable(x, at("X-Plane 12/Custom Data"), NVI_XPLANE, 0, "Custom Data", first);
    usable(x, at("X-Plane 12"), NVI_XPLANE, 0, "Custom Data", &other);
    CHECK(other.len == first->len && memcmp(other.p, first->p, other.len) == 0);
    usable(x, at("X-Plane 12/Custom Data/earth_awy.dat"), NVI_XPLANE, 0, "Custom Data", &other);
    usable(x, at("X-Plane 12/Custom Data/CIFP"), NVI_XPLANE, 0, "Custom Data", &other);
    usable(x, at("X-Plane 12/Custom Data/CIFP/XXNB.dat"), NVI_XPLANE, 0, "Custom Data", &other);
    usable(x, at("down"), NVI_XPLANE, 0, "down/xplane12", &other);
    usable(x, at("faa/FAACIFP18"), NVI_ARINC, 0, "faa/FAACIFP18", &other);
    usable(x, at("faa"), NVI_ARINC, 0, "faa/FAACIFP18", &other);
    buf_free(&other);
}

static void zips(nvi *x, const buf *first)
{
    zip z;
    size_t i;
    buf b, other;
    buf_init(&other, 16);
    zip_begin(&z);
    for (i = 0; i < NFILES; i++) {
        char name[60];
        snprintf(name, sizeof name, "xplane/%s", FILES[i]);
        get(name, &b);
        snprintf(name, sizeof name, "native/%s", FILES[i]);
        zip_add(&z, name, &b);
        buf_free(&b);
    }
    zip_done(&z, at("data.zip"));
    usable(x, at("data.zip"), NVI_XPLANE, 1, "data.zip", &other);
    CHECK(other.len == first->len && memcmp(other.p, first->p, other.len) == 0);
    buf_init(&b, 1u << 22);
    CHECK(gft_read(at("data.zip"), 1u << 22, &b) == 0);
    put(at("short.zip"), (const char *)b.p, b.len / 2u);
    not_this(x, at("short.zip"), T(gui_navimport_why_zip_damaged));
    b.p[200] = (char)(b.p[200] ^ 4); /* a bit in the first file, earth_fix.dat */
    put(at("bit.zip"), (const char *)b.p, b.len);
    buf_free(&b);
    {
        char want[400];
        text_snprintf(want, sizeof want, T(gui_navimport_why_file_not_read), "earth_fix.dat");
        not_this(x, at("bit.zip"), want);
    }
    zip_begin(&z);
    get("arinc424.txt", &b);
    zip_add(&z, "CIFP_260122/FAACIFP18", &b);
    buf_free(&b);
    zip_done(&z, at("faa.zip"));
    usable(x, at("faa.zip"), NVI_ARINC, 1, "faa.zip", &other);
    buf_init(&b, 100);
    buf_puts(&b, "SQLite format 3");
    zip_begin(&z);
    zip_add(&z, "little_navmap_db/some.sqlite", &b);
    zip_done(&z, at("lnm.zip"));
    WRONG(x, at("lnm.zip"), T(gui_navimport_why_navmap));
    zip_begin(&z);
    zip_add(&z, "readme.txt", &b);
    zip_done(&z, at("other.zip"));
    WRONG(x, at("other.zip"), T(gui_navimport_why_nothing_in_zip));
    buf_free(&b);
    buf_free(&other);
}

static void of_no_use(nvi *x)
{
    char want[400];
    not_this(x, at("nowhere"), T(gui_navimport_why_gone));
    not_this(x, "", T(gui_navimport_why_gone));
    CHECK(plat_mkdir(at("empty")) == 0 && plat_mkdir(at("empty/in")) == 0);
    WRONG(x, at("empty/in"), T(gui_navimport_why_nothing_here));
    put_text(at("empty/some.txt"), "Some text of the user's\n");
    WRONG(x, at("empty/some.txt"), T(gui_navimport_why_other_file));
    put_text(at("empty/none.txt"), "");
    WRONG(x, at("empty/none.txt"), T(gui_navimport_why_other_file));
    put_text(at("empty/navmap.sqlite"), "SQLite format 3 and so on");
    WRONG(x, at("empty/navmap.sqlite"), T(gui_navimport_why_navmap));
    put_text(at("empty/all.7z"), "7z\xBC\xAF\x27\x1C and so on");
    WRONG(x, at("empty/all.7z"), T(gui_navimport_why_packed));
    put_text(at("empty/all.rar"), "Rar!\x1A\x07 and so on");
    WRONG(x, at("empty/all.rar"), T(gui_navimport_why_packed));
    folder(at("part"), "earth_nav");
    text_snprintf(want, sizeof want, T(gui_navimport_why_file_missing), "earth_nav.dat");
    not_this(x, at("part"), want);
    put_text(at("part/earth_nav.dat"), "Hello\n");
    text_snprintf(want, sizeof want, T(gui_navimport_why_file_other), "earth_nav.dat");
    not_this(x, at("part"), want);
    put_text(at("part/earth_nav.dat"), "I\n810 Version - data cycle 1301\n");
    WRONG(x, at("part"), T(gui_navimport_why_old));
}

/* What the file is called at any time, and which one it is of many. */
static void names(void)
{
    static const struct {
        int64_t day; /* since 1970 */
        const char *name;
    } cycle[] = {{20475, "xplane12-native-2601-r1.zip"}, {20502, "xplane12-native-2601-r1.zip"}, {20503, "xplane12-native-2602-r1.zip"},
                 {20816, "xplane12-native-2613-r1.zip"}, {20838, "xplane12-native-2613-r1.zip"}, {20839, "xplane12-native-2701-r1.zip"},
                 {21203, "xplane12-native-2801-r1.zip"}, {0, "xplane12-native-2601-r1.zip"}};
    static const char *const better[] = { /* each one before the next */
        "earth_fix.dat", "xplane12-native-2701-r1.zip", "XPlane12-Native-2613-R2.ZIP", "xplane12-native-2613-r1 (1).zip", "xplane11-native-2613-r1.zip",
        "xplane12_native_2412.zip", "xplane11_native_2412.zip", "xplane12-native.zip"};
    static const char *const none[] = {"", ".zip", "xplane12", "xplane12-native", "xplane10-native-2613-r1.zip", "xplane-gns430-native-2613-r1.zip", "xplane12-native-2613-r1.zip.part",
                                       "active-sky-xp12-2613-r1.zip", "little-navmap-native-2613-r1.zip", "tds-gtnxi-xplane-native-2613-r1.zip", "earth_nav.dat", "fsx.zip"};
    char name[NVI_NAME];
    size_t i;
    for (i = 0; i < sizeof cycle / sizeof cycle[0]; i++) {
        nvi_zip_name(name, cycle[i].day * 86400 + 86399);
        says(name, cycle[i].name);
        CHECK(nvi_rank(name, 0) > 0);
    }
    for (i = 0; i < sizeof better / sizeof better[0]; i++)
        CHECK(nvi_rank(better[i], 0) > (i + 1 < sizeof better / sizeof better[0] ? nvi_rank(better[i + 1], 0) : 0));
    for (i = 0; i < sizeof none / sizeof none[0]; i++)
        CHECK(nvi_rank(none[i], 0) == 0);
    CHECK(nvi_rank("xplane12-native-2613-r1", 1) > 0 && nvi_rank("earth_fix.dat", 1) == 0 && nvi_rank("Custom Data", 1) == 0); /* unpacked */
}

/* A folder with Navigraph's zips for all programs: it finds the right one, and beside a wrong one it says which it is. */
static void many(nvi *x)
{
    static const char *const OTHER[] = {"fsx-pilot-2601-r1.zip", "little-navmap-native-2601-r1.zip", "xplane10-native-2601-r1.zip"};
    char want[NVI_WHY], path[FL_PATH];
    buf b, file;
    size_t i;
    buf_init(&file, SBX_NAV_FILE_MAX);
    CHECK(plat_mkdir(at("all")) == 0);
    buf_init(&b, 1u << 22);
    CHECK(gft_read(at("other.zip"), 1u << 22, &b) == 0);
    for (i = 0; i < sizeof OTHER / sizeof OTHER[0]; i++) {
        snprintf(path, sizeof path, "%s/%s", at("all"), OTHER[i]);
        put(path, (const char *)b.p, b.len);
    }
    buf_free(&b);
    WRONG(x, at("all"), T(gui_navimport_why_nothing_here));
    CHECK(!nvi_zip_in(at("all"), path) && !nvi_zip_in(at("nowhere"), path));
    buf_init(&b, 1u << 22);
    CHECK(gft_read(at("data.zip"), 1u << 22, &b) == 0);
    put(at("all/xplane11-native-2601-r1.zip"), (const char *)b.p, b.len);
    usable(x, at("all"), NVI_XPLANE, 1, "xplane11-native-2601-r1.zip", &file);
    put(at("all/xplane12-native-2601-r1.zip"), (const char *)b.p, b.len);
    buf_free(&b);
    usable(x, at("all"), NVI_XPLANE, 1, "xplane12-native-2601-r1.zip", &file);
    says(nvi_beside(x), "");
    (void)text_snprintf(want, sizeof want, T(gui_navimport_why_beside), "xplane12-native-2601-r1.zip");
    for (i = 0; i < sizeof OTHER / sizeof OTHER[0]; i++) {
        snprintf(path, sizeof path, "%s/%s", at("all"), OTHER[i]);
        not_this(x, path, want);
        says(nvi_beside(x), at("all/xplane12-native-2601-r1.zip"));
    }
    nvi_open(x, at("all/xplane12-native-2601-r1.zip"));
    says(nvi_beside(x), "");
    CHECK(until(x) == NVI_READY);
    says(nvi_beside(x), "");
    put_text(at("all/xplane12-native-2601-r1.zip"), "PK\3\4 and no more"); /* the right one, and damaged: that is what it says */
    not_this(x, at("all/xplane12-native-2601-r1.zip"), T(gui_navimport_why_zip_damaged));
    says(nvi_beside(x), "");
    buf_free(&file);
}

static size_t runways(const sbx_nav *n)
{
    size_t i, k = 0;
    for (i = 0; i < sbx_nav_points(n); i++) {
        const sbx_nav_pt *p = sbx_nav_point(n, (uint32_t)i);
        k += p->kind == SBX_NV_RUNWAY && strcmp(p->apt, "XXDB") == 0;
    }
    return k;
}

/* A folder without the runways of an airport, which the window has, and files that change meanwhile. */
static void airports(nvi *x)
{
    const nvi_result *r;
    unsigned gen;
    sbx_apt own;
    sbx_surface s;
    sbx_pt ends[2] = {{52.49898, -14.23091}, {52.50101, -14.26906}};
    time_t end;
    folder(at("mine"), "CIFP/XXDB");
    put_text(at("mine/CIFP/XXDB.dat"), "RWY:RW28L,     ,      ,00210, ,    , ,   ;         ,          ,    ;\nRWY:RW10R,     ,      ,00230, ,    , ,   ;         ,          ,    ;\n");
    nvi_open(x, at("mine"));
    CHECK(until(x) == NVI_READY);
    r = made(x, NULL);
    CHECK(r->nav != NULL && runways(r->nav) == 1 && r->notes.n == 0 && r->about.airports == 1); /* 28L by its path; XXNB has a procedure */
    gen = r->gen;
    CHECK(nvi_take(x, NULL, NULL) == 0 && nvi_take(x, NULL, NULL) == -1);

    nvi_open(x, at("mine")); /* from the start, now with the airport that the window has */
    CHECK(until(x) == NVI_READY);
    memset(&own, 0, sizeof own);
    memset(&s, 0, sizeof s);
    snprintf(own.icao, sizeof own.icao, "XXDB");
    own.field_ft = 215;
    s.kind = SBX_RUNWAY;
    snprintf(s.name, sizeof s.name, "28L");
    snprintf(s.name2, sizeof s.name2, "10R");
    s.pt = ends;
    s.npt = 2;
    own.s = &s;
    own.ns = 1;
    r = made(x, &own);
    CHECK(r->nav != NULL && runways(r->nav) == 2 && r->gen != gen);

    nvi_open(x, at("mine"));
    CHECK(until(x) == NVI_READY);
    put_text(at("mine/earth_fix.dat"), "I\n1200 Version - data cycle 2602\n\n 52.4 -14.2 QEWER ENRT XX 1 QEWER\n99\n");
    r = made(x, NULL);
    says(r->why, T(gui_navimport_why_changed));
    CHECK(r->nav == NULL);
    end = time(NULL) + 10; /* they are read again without asking */
    while ((nvi_state(x) != NVI_READY || strcmp(nvi_get_about(x)->cycle, "2602") != 0) && time(NULL) < end) {
        (void)nvi_poll(x);
        nap();
    }
    CHECK(nvi_state(x) == NVI_READY);
    r = made(x, NULL);
    CHECK(r->nav != NULL);

    put_text(at("mine/CIFP/XXNB.dat"), "");
    nvi_open(x, at("mine"));
    CHECK(until(x) == NVI_READY);
    r = made(x, NULL);
    CHECK(r->nav != NULL && r->about.routes == 0 && r->notes.n == 1); /* no procedures at all */
    if (r->notes.n == 1)
        says(r->notes.v[0].text, T(gui_navimport_no_procedures));
}

/* The user changes their mind at any moment. */
static void hurry(nvi *x)
{
    int i;
    for (i = 0; i < 60; i++) {
        nvi_open(x, at(i % 3 == 0 ? "data.zip" : i % 3 == 1 ? "X-Plane 12" : "faa"));
        if (i % 4 == 1)
            nap();
        if (i % 4 == 2) {
            nvi_stop(x);
            CHECK(nvi_state(x) == NVI_NONE);
        }
        if (i % 4 == 3 && until(x) == NVI_READY) {
            unsigned gen = nvi_made(x) != NULL ? nvi_made(x)->gen : 0;
            nvi_make(x, NULL);
            nvi_make(x, NULL); /* one is enough */
            if (i % 8 == 3) {
                (void)until(x);
                CHECK(nvi_made(x) != NULL && nvi_made(x)->nav != NULL && nvi_made(x)->gen == gen + 1u);
            }
        }
        (void)nvi_poll(x);
    }
    nvi_stop(x);
    nvi_open(x, at("faa"));
    CHECK(until(x) == NVI_READY);
    says(nvi_get_about(x)->source, "ARINC 424"); /* the last one, and none before it */
    for (i = 0; i < 20; i++) { /* ... or closes the window */
        nvi *y = nvi_new();
        CHECK(y != NULL);
        nvi_open(y, at("data.zip"));
        if (i % 2 == 0 && until(y) == NVI_READY)
            nvi_make(y, NULL);
        nvi_free(y);
    }
}

static double now(void)
{
    struct timespec t;
    (void)clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static void real_one(nvi *x, const char *path)
{
    double t = now();
    const nvi_about *a;
    const nvi_result *r;
    nvi_open(x, path);
    CHECK(until(x) == NVI_READY);
    a = nvi_get_about(x);
    if (a == NULL) {
        printf("%s\n", nvi_why(x));
        return;
    }
    printf("%s, cycle %s, %s: %.2f s\n", a->source, a->cycle, a->at, now() - t);
    t = now();
    r = made(x, NULL);
    printf("%zu points, %zu bytes, %zu notes, %.3f s %s\n", r->nav != NULL ? sbx_nav_points(r->nav) : 0u, r->file.len, r->notes.n, now() - t, r->why);
}

void navigation_data(void)
{
    const char *tmp = getenv("TMPDIR");
    nvi *x = nvi_new();
    buf first;
    snprintf(dir, sizeof dir, "%s/sbxui-nav-%ld", tmp != NULL && tmp[0] ? tmp : "/tmp", (long)getpid());
    if (strstr(dir, "//") != NULL)
        memmove(strstr(dir, "//"), strstr(dir, "//") + 1, strlen(strstr(dir, "//")));
    (void)plat_remove_tree(dir);
    CHECK(x != NULL && plat_mkdir(dir) == 0);
    CHECK(setenv("HOME", dir, 1) == 0);
    CHECK(nvi_state(x) == NVI_NONE && !nvi_busy(x) && nvi_made(x) == NULL && nvi_poll(x) == 0);
    if (getenv("SBXUI_NAV") != NULL) {
        real_one(x, getenv("SBXUI_NAV"));
    } else {
        folders(x, &first);
        zips(x, &first);
        of_no_use(x);
        names();
        many(x);
        airports(x);
        hurry(x);
        buf_free(&first);
    }
    nvi_free(x);
    (void)plat_remove_tree(dir);
}
