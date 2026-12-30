/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The file beside the database that says whose it is. It decides, after a
 * crash at any moment, that no two servers think they are the one: so it is
 * on the disk before anybody is told. */
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "handoff/wire.h"
#include "text/server.h"

#include "core/thread.h" /* windows.h: after winsock2.h */

#define SUFFIX ".handoff"
#define FILE_MAX (HO_KILLED_MAX + 2048u)

static const char first_line[] = "openfsd handoff 1";
static const char *const state_words[] = {"", "moved", "pending", "taken"};

int ho_path(char *out, size_t cap, const char *db, const char *suffix)
{
    size_t n = strlen(db), k = strlen(suffix) + 1u;
    if (n == 0 || n + k > cap)
        return -1;
    memcpy(out, db, n);
    memcpy(out + n, suffix, k);
    return 0;
}

int ho_state_format(buf *b, const ho_state *st)
{
    size_t i;
    if (st->state < HO_ST_MOVED || st->state > HO_ST_TAKEN)
        return -1;
    buf_puts(b, first_line);
    buf_puts(b, "\nstate ");
    buf_puts(b, state_words[st->state]);
    buf_puts(b, "\nid ");
    for (i = 0; i < sizeof st->id; i++) {
        buf_putc(b, "0123456789abcdef"[st->id[i] >> 4]);
        buf_putc(b, "0123456789abcdef"[st->id[i] & 15u]);
    }
    buf_puts(b, "\npeer ");
    buf_puts(b, st->peer);
    if (st->before[0] != '\0') {
        buf_puts(b, "\nbefore ");
        buf_puts(b, st->before);
    }
    buf_puts(b, "\nserial ");
    buf_put_u64(b, st->serial);
    buf_puts(b, "\nkilled ");
    buf_puts(b, st->killed);
    buf_puts(b, "\nend\n"); /* whoever finds this has read all of it */
    return b->err ? -1 : 0;
}

static int copy_text(char *out, size_t cap, slice s)
{
    if (s.n >= cap || (s.n > 0 && memchr(s.p, '\0', s.n) != NULL))
        return -1;
    if (s.n > 0)
        memcpy(out, s.p, s.n);
    out[s.n] = '\0';
    return 0;
}

static int read_id(slice s, uint8_t id[HO_ID_LEN])
{
    size_t i;
    if (s.n != 2u * HO_ID_LEN)
        return -1;
    for (i = 0; i < HO_ID_LEN; i++) {
        uint64_t v;
        if (slice_to_u64(slice_make(s.p + 2u * i, 2), 16, &v) != 0)
            return -1;
        id[i] = (uint8_t)v;
    }
    return 0;
}

int ho_state_parse(slice text, ho_state *st)
{
    slice line;
    int have_id = 0, end = 0;
    memset(st, 0, sizeof *st);
    if (!slice_next_line(&text, &line) || !slice_eq_cstr(line, first_line))
        return -1;
    while (!end && slice_next_line(&text, &line)) {
        uint64_t v;
        int i;
        if (slice_has_prefix(line, "state ")) {
            for (i = HO_ST_MOVED; i <= HO_ST_TAKEN; i++)
                if (slice_eq_cstr(slice_drop(line, 6), state_words[i]))
                    st->state = i;
        } else if (slice_has_prefix(line, "id ")) {
            have_id = read_id(slice_drop(line, 3), st->id) == 0;
        } else if (slice_has_prefix(line, "peer ")) {
            if (copy_text(st->peer, sizeof st->peer, slice_drop(line, 5)) != 0)
                return -1;
        } else if (slice_has_prefix(line, "before ")) {
            if (copy_text(st->before, sizeof st->before, slice_drop(line, 7)) != 0)
                return -1;
        } else if (slice_has_prefix(line, "serial ")) {
            if (slice_to_u64(slice_drop(line, 7), 10, &v) != 0 || v > UINT32_MAX)
                return -1;
            st->serial = (uint32_t)v;
        } else if (slice_has_prefix(line, "killed ")) {
            if (copy_text(st->killed, sizeof st->killed, slice_drop(line, 7)) != 0)
                return -1;
        }
        end = slice_eq_cstr(line, "end");
    }
    return end && have_id && st->state != HO_ST_NONE && st->peer[0] != '\0' ? 0 : -1;
}

int ho_state_read(const char *db, ho_state *st)
{
    char path[1024];
    char *text;
    size_t n;
    FILE *f;
    int rc;
    memset(st, 0, sizeof *st);
    if (ho_path(path, sizeof path, db, SUFFIX) != 0)
        return -1;
    f = fopen(path, "rb");
    if (f == NULL) {
        if (errno == ENOENT)
            return 0;
        log_error(TE(server_handoff_log_state_unreadable), path);
        return -1;
    }
    text = malloc(FILE_MAX);
    n = text != NULL ? fread(text, 1, FILE_MAX, f) : 0;
    rc = text != NULL && !ferror(f) ? ho_state_parse(slice_make(text, n), st) : -1;
    fclose(f);
    free(text);
    if (rc != 0)
        log_error(TE(server_handoff_log_state_unreadable), path);
    return rc;
}

int ho_state_write(const char *db, const ho_state *st)
{
    char path[1024], tmp[1024];
    buf b;
    FILE *f;
    int rc = -1;
    if (ho_path(path, sizeof path, db, SUFFIX) != 0 || ho_path(tmp, sizeof tmp, db, SUFFIX ".tmp") != 0)
        return -1;
    buf_init(&b, FILE_MAX);
    if (ho_state_format(&b, st) == 0 && (f = fopen(tmp, "wb")) != NULL) {
        rc = fwrite(b.p, 1, b.len, f) == b.len && file_sync(f) == 0 ? 0 : -1;
        if (fclose(f) != 0)
            rc = -1;
        if (rc == 0)
            rc = file_replace(tmp, path);
        else
            (void)remove(tmp);
    }
    buf_free(&b);
    if (rc != 0)
        log_error(TE(server_handoff_log_state_not_written), path);
    return rc;
}

void handoff_undecided(const char *db, const ho_state *st)
{
    FILE *f = fopen(db, "rb");
    if (f != NULL) {
        fclose(f);
        log_error(TE(server_handoff_log_undecided), db, st->peer, st->peer, db);
    } else { /* it ended before the copy was in its place */
        log_error(TE(server_handoff_log_unfinished), st->peer, st->peer, db);
    }
}

int ho_state_remove(const char *db)
{
    char path[1024];
    return ho_path(path, sizeof path, db, SUFFIX) == 0 ? file_erase(path) : -1;
}
