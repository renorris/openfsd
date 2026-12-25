/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What an editor has not saved, kept for the next start (edsave.h). */
#include "gui/edsave.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/json.h"
#include "gui/model.h" /* on Windows its sockets have to come before core/thread.h */
#include "core/thread.h"
#include "gui/platform.h"
#include "sweatbox/native.h"

#define SLOTS 8
#define WAIT_S 1.5             /* after a change ... */
#define MOST_S 6.0             /* ... at the latest, while they go on */

static void part_path(const eds *s, const char *ext, int n, char *out, size_t cap)
{
    gm_str g;
    gm_str_init(&g, out, cap);
    gm_str_puts(&g, s->base);
    gm_str_puts(&g, ext);
    if (n > 0)
        gm_str_u64(&g, (uint64_t)n);
}

static int name_in(const char *dir, const char *kind, int slot, const char *ext, char *out, size_t cap)
{
    char leaf[60];
    gm_str g;
    gm_str_init(&g, leaf, sizeof leaf);
    gm_str_puts(&g, kind);
    gm_str_putc(&g, '-');
    gm_str_u64(&g, (uint64_t)slot);
    gm_str_puts(&g, ext);
    return fl_join(dir, leaf, plat_is_windows(), out, cap);
}

/* Does number i have anything of this kind: a copy of unsaved work, or one that was left before? */
static int slot_has(const char *dir, const char *kind, int i)
{
    char z[FL_PATH];
    int k;
    if (name_in(dir, kind, i, ".autosave", z, sizeof z) == 0 && plat_exists(z, NULL))
        return 1;
    for (k = 1; k <= EDS_LEFT; k++) {
        char ext[8] = ".left0";
        ext[5] = (char)('0' + k);
        if (name_in(dir, kind, i, ext, z, sizeof z) == 0 && plat_exists(z, NULL))
            return 1;
    }
    return 0;
}

/* The number of this process in dir: one with something left behind before the others. */
static int own_slot(const char *dir)
{
    static char of[FL_PATH];
    static int slot;
    int pass, i;
    char z[FL_PATH];
    if (slot != 0 && strcmp(of, dir) == 0)
        return slot;
    if (strlen(dir) >= sizeof of)
        return 0;
    if (slot != 0)
        plat_unlock();
    memcpy(of, dir, strlen(dir) + 1u);
    slot = 0;
    for (pass = 0; pass < 2 && slot == 0; pass++)
        for (i = 1; i <= SLOTS && slot == 0; i++) {
            int has = slot_has(dir, "airport", i) || slot_has(dir, "scenario", i);
            if (has == (pass == 0) && name_in(dir, "editors", i, ".lock", z, sizeof z) == 0 && plat_lock(z) == 1)
                slot = i;
        }
    return slot; /* 0: no lock can be had here, or more windows than anyone opens */
}

/* What a window with this number did not take away is set aside, and what is set aside is found. */
static void gather(eds *s)
{
    double age[EDS_LEFT + 1];
    char a[FL_PATH], b[FL_PATH];
    int i, k;
    part_path(s, ".autosave", 0, a, sizeof a);
    if (plat_exists(a, NULL)) {
        int to = 0;
        double oldest = -1.0, t;
        for (i = 1; i <= EDS_LEFT; i++) { /* a free name, else the oldest one's */
            part_path(s, ".left", i, b, sizeof b);
            if (!plat_exists(b, NULL)) {
                to = i;
                break;
            }
            if (plat_age_s(b, &t) == 0 && t > oldest) {
                oldest = t;
                to = i;
            }
        }
        part_path(s, ".left", to, b, sizeof b);
        if (plat_rename(a, b) != 0)
            s->there = 1; /* it stays where it is until there is something newer */
    }
    for (i = 1; i <= EDS_LEFT; i++) {
        double t = 0.0;
        part_path(s, ".left", i, b, sizeof b);
        if (!plat_exists(b, NULL))
            continue;
        (void)plat_age_s(b, &t);
        for (k = s->nleft; k > 0 && age[k - 1] > t; k--) {
            age[k] = age[k - 1];
            s->left[k] = s->left[k - 1];
        }
        age[k] = t;
        s->left[k] = i;
        s->nleft++;
    }
}

/* This window's number, and so its files' names: 0, or -1. */
static int claim(eds *s)
{
    int slot;
    if (s->base[0])
        return 0;
    if (s->dir[0] == '\0')
        return -1;
    (void)plat_mkdir(s->dir);
    slot = own_slot(s->dir);
    if (slot != 0 && name_in(s->dir, s->kind, slot, "", s->base, sizeof s->base) == 0 && strlen(s->base) + 16u <= sizeof s->base) {
        gather(s);
        return 0;
    }
    s->base[0] = '\0';
    return -1;
}

void eds_open(eds *s, const char *dir, const char *kind)
{
    int i;
    memset(s, 0, sizeof *s);
    s->kind = kind;
    s->since = -1.0;
    if (strlen(dir) >= sizeof s->dir)
        return;
    memcpy(s->dir, dir, strlen(dir) + 1u);
    for (i = 1; i <= SLOTS && dir[0]; i++)
        if (slot_has(dir, kind, i)) { /* else nothing is written before there is something to keep */
            (void)claim(s);
            return;
        }
}

static int store(const char *path, const buf *b)
{
    char tmp[FL_PATH + 8];
    FILE *f;
    int bad;
    size_t n = strlen(path);
    if (b->err || n + 5u > sizeof tmp)
        return -1;
    memcpy(tmp, path, n);
    memcpy(tmp + n, ".new", 5);
    f = plat_fopen(tmp, "wb");
    if (f == NULL)
        return -1;
    bad = fwrite(b->p, 1, b->len, f) != b->len || fflush(f) != 0 || file_sync(f) != 0;
    bad |= fclose(f) != 0;
    if (bad || file_replace(tmp, path) != 0) {
        (void)plat_remove(tmp);
        return -1;
    }
    return 0;
}

/* One copy and the thread that writes it. The window touches only `done`, under the mutex, until that is 1. */
struct eds_job {
    char path[FL_PATH];
    buf b;
    thread_t thread;
    mutex_t m;
    int bad, done;
};

static void work(void *arg)
{
    struct eds_job *j = arg;
    int bad = store(j->path, &j->b);
    mutex_lock(&j->m);
    j->bad = bad;
    j->done = 1;
    mutex_unlock(&j->m);
}

static void job_free(struct eds_job *j)
{
    buf_free(&j->b);
    mutex_destroy(&j->m);
    free(j);
}

/* The copy that is being written: 0 it is there, or there was none, -1 it could not be written, 1 not done yet. */
static int job_end(eds *s, int wait)
{
    struct eds_job *j = s->job;
    int done, bad;
    if (j == NULL)
        return 0;
    mutex_lock(&j->m);
    done = j->done;
    mutex_unlock(&j->m);
    if (!done && !wait)
        return 1;
    thread_join(j->thread);
    bad = j->bad;
    job_free(j);
    s->job = NULL;
    return bad;
}

void eds_end(eds *s) { (void)job_end(s, 1); }

/* The copy as text. NULL and why: EDS_NOT_MADE, or -1. */
static struct eds_job *made(eds *s, unsigned long rev, int (*write)(void *ud, buf *out), void *ud, const char *path, const char *name,
                            const char *more, int *why)
{
    struct eds_job *j = NULL;
    int ok = claim(s) == 0;
    s->rev = rev; /* if it cannot be, that is asked again at the next change */
    s->since = -1.0;
    s->there = 1;
    *why = -1;
    if (!ok || (j = calloc(1, sizeof *j)) == NULL)
        return NULL;
    mutex_init(&j->m);
    buf_init(&j->b, EDS_MAX);
    buf_puts(&j->b, "{\"name\":");
    json_put_string(&j->b, name);
    buf_puts(&j->b, ",\"path\":");
    json_put_string(&j->b, path);
    buf_puts(&j->b, more);
    buf_puts(&j->b, "}\n");
    part_path(s, ".autosave", 0, j->path, sizeof j->path);
    j->b.limit = j->b.len + SBX_COPY_MAX; /* no more than can be read again */
    if (write(ud, &j->b) != 0) {
        *why = EDS_NOT_MADE;
        job_free(j);
        return NULL;
    }
    return j;
}

int eds_now(eds *s, unsigned long rev, int (*write)(void *ud, buf *out), void *ud, const char *path, const char *name, const char *more)
{
    struct eds_job *j;
    int bad;
    (void)job_end(s, 1);
    j = made(s, rev, write, ud, path, name, more, &bad);
    if (j == NULL)
        return bad;
    bad = store(j->path, &j->b);
    job_free(j);
    return bad;
}

int eds_poll(eds *s, double now, unsigned long rev, int dirty, int busy, int (*write)(void *ud, buf *out), void *ud,
             const char *path, const char *name, const char *more)
{
    struct eds_job *j;
    int first, bad, had = s->job != NULL;
    if (s->dir[0] == '\0')
        return 0;
    bad = job_end(s, 0);
    if (bad == 1 && dirty)
        return 0; /* what is new is written after it */
    if (bad < 0 && dirty)
        goto failed;
    if (had && bad == 0)
        s->failed = 0;
    if (!dirty) {
        eds_clear(s);
        s->rev = s->seen = rev;
        return 0;
    }
    if (rev == s->rev && s->there) {
        s->since = -1.0;
        return 0;
    }
    if (s->since < 0.0)
        s->since = now;
    if (rev != s->seen) {
        s->seen = rev;
        s->wrote = now;
    }
    if ((now - s->wrote < WAIT_S || busy) && now - s->since < MOST_S)
        return 0;
    j = made(s, rev, write, ud, path, name, more, &bad);
    if (j != NULL) {
        if (thread_start(&j->thread, work, j) == 0) {
            s->job = j;
            s->began = now;
            return 0;
        }
        bad = store(j->path, &j->b);
        job_free(j);
        if (bad == 0) {
            s->failed = 0;
            return 0;
        }
    }
failed:
    first = !s->failed;
    s->failed = 1;
    return first ? bad : 0;
}

double eds_next(const eds *s)
{
    double a, b;
    if (s->job != NULL)
        return s->began + 0.1;
    if (s->dir[0] == '\0' || s->since < 0.0)
        return -1.0;
    a = s->wrote + WAIT_S;
    b = s->since + MOST_S;
    return a < b ? a : b;
}

void eds_clear(eds *s)
{
    char z[FL_PATH];
    (void)job_end(s, 1);
    s->since = -1.0;
    if (!s->there || s->base[0] == '\0') {
        s->there = 0;
        return;
    }
    part_path(s, ".autosave", 0, z, sizeof z);
    (void)plat_remove(z);
    s->there = 0;
}

void eds_age(double t, char *out, size_t cap)
{
    static const struct {
        double s;
        const char *one, *many;
    } unit[] = {{86400.0, " day ago", " days ago"}, {3600.0, " hour ago", " hours ago"}, {60.0, " minute ago", " minutes ago"}};
    size_t i;
    gm_str g;
    gm_str_init(&g, out, cap);
    for (i = 0; i < sizeof unit / sizeof unit[0]; i++)
        if (t >= unit[i].s) {
            uint64_t n = (uint64_t)(t / unit[i].s);
            gm_str_u64(&g, n);
            gm_str_puts(&g, n == 1 ? unit[i].one : unit[i].many);
            return;
        }
    gm_str_puts(&g, "less than a minute ago");
}

/* The first line of a file, and the rest. */
static int split(const buf *b, char *path, size_t pcap, char *name, size_t ncap, size_t *at)
{
    static json_tok t[EDS_TOKENS];
    const char *nl = b->len > 0 ? memchr(b->p, '\n', b->len) : NULL;
    int n, i;
    if (nl == NULL)
        return -1;
    *at = (size_t)(nl - b->p) + 1u;
    n = json_parse(slice_make(b->p, (size_t)(nl - b->p)), t, EDS_TOKENS);
    if (n < 1 || t[0].kind != JSON_OBJECT)
        return -1;
    name[0] = path[0] = '\0';
    i = json_get(t, 0, "name");
    if (i >= 0 && json_string(&t[i], name, ncap) != 0)
        name[0] = '\0';
    i = json_get(t, 0, "path");
    if (i >= 0 && json_string(&t[i], path, pcap) != 0)
        path[0] = '\0';
    return 0;
}

static int load(const char *path, buf *out)
{
    FILE *f = plat_fopen(path, "rb");
    char t[8192];
    size_t n;
    int bad;
    if (f == NULL)
        return -1;
    while ((n = fread(t, 1, sizeof t, f)) > 0)
        buf_put(out, t, n);
    bad = ferror(f) != 0 || out->err;
    fclose(f);
    return bad ? -1 : 0;
}

int eds_offer(const eds *s, char *name, size_t ncap, char *age, size_t acap)
{
    char z[FL_PATH], from[FL_PATH];
    double t = 0.0;
    size_t at;
    buf b;
    if (s->nleft == 0)
        return 0;
    part_path(s, ".left", s->left[0], z, sizeof z);
    (void)plat_age_s(z, &t);
    eds_age(t, age, acap);
    buf_init(&b, EDS_MAX);
    if (load(z, &b) != 0 || split(&b, from, sizeof from, name, ncap, &at) != 0)
        name[0] = '\0';
    buf_free(&b);
    return 1;
}

int eds_take(const eds *s, buf *out, char *path, size_t pcap, char *name, size_t ncap, buf *head)
{
    char z[FL_PATH];
    size_t at = 0;
    buf b;
    int rc = -1;
    if (s->nleft == 0)
        return -1;
    part_path(s, ".left", s->left[0], z, sizeof z);
    buf_init(&b, EDS_MAX);
    if (load(z, &b) == 0 && split(&b, path, pcap, name, ncap, &at) == 0) {
        buf_put(out, b.p + at, b.len - at);
        buf_put(head, b.p, at);
        rc = out->err || head->err ? -1 : 0;
    }
    buf_free(&b);
    return rc;
}

void eds_drop(eds *s)
{
    char z[FL_PATH];
    if (s->nleft == 0)
        return;
    part_path(s, ".left", s->left[0], z, sizeof z);
    (void)plat_remove(z);
    s->nleft--;
    memmove(s->left, s->left + 1, (size_t)s->nleft * sizeof s->left[0]);
}
