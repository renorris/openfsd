/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "v2srv/terrain_note.h"

#include <stdio.h>
#include <string.h>

#include "core/buf.h"
#include "crypto/crypto.h"

/* One line: this, the numbers in the order of `numbers`, the time, and the
 * header in hexadecimal digits, with one blank between two of them. */
static const char head[] = "openfsd-terrain-checked-v1";

#define NUMBERS 4u

static void numbers(const fs_id *f, unsigned long long v[NUMBERS])
{
    v[0] = f->size;
    v[1] = f->mtime;
    v[2] = f->changed;
    v[3] = f->ino;
}

size_t terrain_note_format(char out[TERRAIN_NOTE_MAX], const terrain_note *n)
{
    unsigned long long v[NUMBERS];
    char hex[2u * TERRAIN_HDR];
    unsigned i;
    size_t len;
    buf b;
    numbers(&n->file, v);
    hex_encode(n->id, TERRAIN_HDR, hex);
    buf_init(&b, TERRAIN_NOTE_MAX);
    buf_puts(&b, head);
    for (i = 0; i < NUMBERS; i++) {
        buf_putc(&b, ' ');
        buf_put_u64(&b, v[i]);
    }
    buf_putc(&b, ' ');
    buf_put_i64(&b, n->at_ms);
    buf_putc(&b, ' ');
    buf_put(&b, hex, sizeof hex);
    buf_putc(&b, '\n');
    len = b.err ? 0 : b.len;
    if (len > 0)
        memcpy(out, b.p, len);
    buf_free(&b);
    return len;
}

/* What is before the next blank; rest goes on behind it. */
static slice word(slice *rest)
{
    const char *blank = rest->n > 0 ? memchr(rest->p, ' ', rest->n) : NULL;
    slice w = slice_make(rest->p, blank != NULL ? (size_t)(blank - rest->p) : rest->n);
    *rest = slice_drop(*rest, blank != NULL ? w.n + 1u : w.n);
    return w;
}

int terrain_note_parse(slice text, terrain_note *n)
{
    uint64_t v[NUMBERS], byte;
    char again[TERRAIN_NOTE_MAX];
    slice rest = text, w;
    unsigned i;
    memset(n, 0, sizeof *n);
    if (text.n == 0 || !slice_eq_cstr(word(&rest), head))
        return -1;
    for (i = 0; i < NUMBERS; i++)
        if (slice_to_u64(word(&rest), 10, &v[i]) != 0)
            return -1;
    n->file.size = v[0];
    n->file.mtime = v[1];
    n->file.changed = v[2];
    n->file.ino = v[3];
    if (slice_to_i64(word(&rest), &n->at_ms) != 0)
        return -1;
    w = word(&rest);
    if (w.n != 2u * TERRAIN_HDR + 1u)
        return -1;
    for (i = 0; i < TERRAIN_HDR; i++) {
        if (slice_to_u64(slice_make(w.p + 2u * i, 2), 16, &byte) != 0)
            return -1;
        n->id[i] = (uint8_t)byte;
    }
    /* There is one way to write it: with that, nothing is left to look at. */
    return slice_eq(text, slice_make(again, terrain_note_format(again, n))) ? 0 : -1;
}

int terrain_note_holds(const terrain_note *n, const fs_id *file, int64_t now_ms)
{
    const fs_id *f = &n->file;
    uint64_t settled;
    if (n->at_ms > now_ms || n->at_ms <= TERRAIN_NOTE_SETTLED_MS) /* from the future, or a clock that was not set */
        return 0;
    settled = (uint64_t)(n->at_ms - TERRAIN_NOTE_SETTLED_MS) * 1000000u;
    return f->size == file->size && f->mtime == file->mtime && f->changed == file->changed &&
           f->ino == file->ino && f->mtime < settled && f->changed < settled;
}

int terrain_note_read(const char *path, const fs_id *file, int64_t now_ms, uint8_t id[TERRAIN_HDR])
{
    char text[TERRAIN_NOTE_MAX + 1u];
    terrain_note n;
    size_t len;
    FILE *f = fopen(path, "rb");
    if (f == NULL)
        return -1;
    len = fread(text, 1, sizeof text, f);
    if (ferror(f))
        len = 0;
    (void)fclose(f);
    if (terrain_note_parse(slice_make(text, len), &n) != 0 || !terrain_note_holds(&n, file, now_ms))
        return -1;
    memcpy(id, n.id, TERRAIN_HDR);
    return 0;
}

int terrain_note_write(const char *path, const terrain_note *n)
{
    char text[TERRAIN_NOTE_MAX];
    size_t len = terrain_note_format(text, n);
    if (len == 0 || !terrain_note_holds(n, &n->file, n->at_ms))
        return -1;
    return fs_write(path, text, len);
}
