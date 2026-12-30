/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The note of a checked terrain file (v2srv/terrain_note.h): its text, when it
 * holds, and its file. What the server does with it: test_v2srv_voice.c. */

#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "harness.h"
#include "suites.h"

#include "net/clock.h"
#include "net/fs.h"
#include "v2srv/terrain_note.h"

#define S INT64_C(1000)
#define NOW (INT64_C(1790000000) * S)

static terrain_note a_note(void)
{
    terrain_note n;
    unsigned i;
    memset(&n, 0, sizeof n);
    n.file.size = 106512384u;
    n.file.mtime = (unsigned long long)(NOW - 60 * S) * 1000000u + 123456789u;
    n.file.changed = (unsigned long long)(NOW - 50 * S) * 1000000u + 987654321u;
    n.file.ino = 0xffffffffffffffffu;
    n.at_ms = NOW;
    for (i = 0; i < TERRAIN_HDR; i++)
        n.id[i] = (uint8_t)(i * 37u + 5u);
    return n;
}

static int same(const terrain_note *a, const terrain_note *b)
{
    return a->file.size == b->file.size && a->file.mtime == b->file.mtime && a->file.changed == b->file.changed &&
           a->file.ino == b->file.ino && a->at_ms == b->at_ms &&
           memcmp(a->id, b->id, sizeof a->id) == 0;
}

static void test_text(void)
{
    static const char line[] = "openfsd-terrain-checked-v1 106512384 1789999940123456789 1789999950987654321 "
                               "18446744073709551615 1790000000000 "
                               "052a4f7499bee3082d52779cc1e60b30557a9fc4e90e33587da2c7ec11365b80"
                               "a5caef14395e83a8cdf2173c6186abd0f51a3f6489aed3f81d42678cb1d6fb20\n";
    terrain_note n = a_note(), back;
    char text[TERRAIN_NOTE_MAX], x[TERRAIN_NOTE_MAX + 8];
    size_t len = terrain_note_format(text, &n), i;
    unsigned v, taken = 0;
    T_CASE("terrain note: there and back");
    /* when the form changes, the version in front has to, or an older note would be read wrongly */
    T_EQ_MEM(text, len, line);
    T_EQ_INT(terrain_note_parse(slice_make(text, len), &back), 0);
    T_ASSERT(same(&n, &back));
    memset(&n.file, 0xff, sizeof n.file);
    n.at_ms = INT64_MIN;
    memset(n.id, 0xff, sizeof n.id);
    i = terrain_note_format(x, &n);
    T_ASSERT(i > 0 && terrain_note_parse(slice_make(x, i), &back) == 0 && same(&n, &back)); /* the longest there is */

    T_CASE("terrain note: anything else is none");
    for (i = 0; i < len; i++) {
        T_EQ_INT(terrain_note_parse(slice_make(text, i), &back), -1);
        memcpy(x, text, len);
        for (v = 0; v < 256; v++) {
            x[i] = (char)v;
            if (terrain_note_parse(slice_make(x, len), &back) == 0) {
                char again[TERRAIN_NOTE_MAX]; /* another digit: then it says another thing */
                T_EQ_INT(terrain_note_format(again, &back), (long long)len);
                T_EQ_INT(memcmp(again, x, len), 0);
                taken++;
            }
        }
    }
    T_ASSERT(taken > 1000 && taken < 10u * 100u + 16u * 128u);
    memcpy(x, text, len);
    x[len] = '\n';
    T_EQ_INT(terrain_note_parse(slice_make(x, len + 1u), &back), -1);
    x[len] = '\0';
    T_EQ_INT(terrain_note_parse(slice_make(x, len + 1u), &back), -1);
    x[len - 1u] = '\r';
    x[len] = '\n';
    T_EQ_INT(terrain_note_parse(slice_make(x, len + 1u), &back), -1);
    T_EQ_INT(terrain_note_parse(slice_cstr("openfsd-terrain-checked-v1 1 +2 3 4 5 "), &back), -1);
    T_EQ_INT(terrain_note_parse(slice_make(NULL, 0), &back), -1);
}

static void test_holds(void)
{
    terrain_note n = a_note();
    fs_id f = n.file;
    T_CASE("terrain note: it holds for the same file only");
    T_EQ_INT(terrain_note_holds(&n, &f, NOW), 1);
    T_EQ_INT(terrain_note_holds(&n, &f, NOW + 1000 * 86400 * S), 1);
#define OTHER(field)                                  \
    do {                                              \
        f.field++;                                    \
        T_EQ_INT(terrain_note_holds(&n, &f, NOW), 0); \
        f.field--;                                    \
    } while (0)
    OTHER(size);
    OTHER(mtime);
    OTHER(changed);
    OTHER(ino);
#undef OTHER
    T_CASE("terrain note: not one from the future");
    T_EQ_INT(terrain_note_holds(&n, &f, NOW - 1), 0);
    T_EQ_INT(terrain_note_holds(&n, &f, 0), 0);
    T_EQ_INT(terrain_note_holds(&n, &f, -5), 0);
    T_CASE("terrain note: not for a file that had only just changed");
    n.file.changed = f.changed = (unsigned long long)(NOW - TERRAIN_NOTE_SETTLED_MS) * 1000000u;
    T_EQ_INT(terrain_note_holds(&n, &f, NOW + S), 0);
    n.file.changed = f.changed = f.changed - 1u;
    T_EQ_INT(terrain_note_holds(&n, &f, NOW + S), 1);
    n.file.mtime = f.mtime = (unsigned long long)(NOW + S) * 1000000u;
    T_EQ_INT(terrain_note_holds(&n, &f, NOW + S), 0);
    n = a_note();
    n.at_ms = 0; /* the clock was never set */
    T_EQ_INT(terrain_note_holds(&n, &n.file, NOW), 0);
    n.at_ms = -NOW;
    T_EQ_INT(terrain_note_holds(&n, &n.file, NOW), 0);
}

static void put(const char *path, const char *text, size_t n)
{
    FILE *f = fopen(path, "wb");
    T_ASSERT(f != NULL);
    if (f != NULL) {
        T_EQ_INT(fwrite(text, 1, n, f), (long long)n);
        T_EQ_INT(fclose(f), 0);
    }
}

static void test_file(void)
{
    static const char path[] = "test_terrain_note.checked", tmp[] = "test_terrain_note.checked.new";
    terrain_note n = a_note(), m = n;
    uint8_t id[TERRAIN_HDR];
    char text[4096];
    size_t len = terrain_note_format(text, &n);
    fs_id was, is;
    FILE *f;
    T_CASE("terrain note: its file");
    (void)remove(path);
    T_EQ_INT(terrain_note_read(path, &n.file, NOW, id), -1);
    put(tmp, "left by somebody who was killed", 31);
    T_EQ_INT(terrain_note_write(path, &n), 0);
    T_ASSERT((f = fopen(tmp, "rb")) == NULL);
    T_EQ_INT(terrain_note_read(path, &n.file, NOW, id), 0);
    T_EQ_INT(memcmp(id, n.id, sizeof id), 0);
#ifndef _WIN32
    {
        struct stat st;
        T_EQ_INT(stat(path, &st), 0);
        T_EQ_INT(st.st_mode & 0777, 0600);
    }
#endif
    m.at_ms++;
    m.id[0] ^= 1u;
    T_EQ_INT(terrain_note_write(path, &m), 0); /* in place of the one there is */
    T_EQ_INT(terrain_note_read(path, &n.file, NOW + 1, id), 0);
    T_EQ_INT(memcmp(id, m.id, sizeof id), 0);
    T_EQ_INT(terrain_note_read(path, &n.file, NOW, id), -1);
    m.file.changed = (unsigned long long)NOW * 1000000u;
    T_EQ_INT(terrain_note_write(path, &m), -1); /* one that would not hold: the other stays */
    T_EQ_INT(terrain_note_read(path, &n.file, NOW + 1, id), 0);

    T_CASE("terrain note: a file that is something else");
    put(path, text, len - 1u);
    T_EQ_INT(terrain_note_read(path, &n.file, NOW, id), -1);
    memset(text + len, ' ', sizeof text - len);
    put(path, text, len + 1u);
    T_EQ_INT(terrain_note_read(path, &n.file, NOW, id), -1);
    put(path, text, sizeof text);
    T_EQ_INT(terrain_note_read(path, &n.file, NOW, id), -1);
    put(path, "", 0);
    T_EQ_INT(terrain_note_read(path, &n.file, NOW, id), -1);
    put(path, text, len);
    T_EQ_INT(terrain_note_read(path, &n.file, NOW, id), 0);
    T_EQ_INT(terrain_note_read(".", &n.file, NOW, id), -1);
    T_EQ_INT(terrain_note_write("test_terrain_note.nowhere/checked", &n), -1);

    T_CASE("what tells one file from the next");
    T_EQ_INT(fs_identify(path, &was), 0);
    T_EQ_INT(was.size, (long long)len);
    /* Unix time, on every system */
    T_ASSERT((int64_t)(was.mtime / 1000000000u) <= clock_unix_s() + 2 && (int64_t)(was.mtime / 1000000000u) > clock_unix_s() - 60);
    T_ASSERT((int64_t)(was.changed / 1000000000u) <= clock_unix_s() + 2 && (int64_t)(was.changed / 1000000000u) > clock_unix_s() - 60);
#ifndef _WIN32
    T_ASSERT(was.ino != 0);
#endif
    T_EQ_INT(fs_identify(path, &is), 0);
    T_ASSERT(was.size == is.size && was.mtime == is.mtime && was.changed == is.changed && was.ino == is.ino);
    T_EQ_INT(fs_identify("test_terrain_note.nowhere", &is), -1);
    T_ASSERT(is.size == 0 && is.mtime == 0 && is.changed == 0 && is.ino == 0);
    (void)remove(path);
}

void suite_terrain_note(void)
{
    test_text();
    test_holds();
    test_file();
}
