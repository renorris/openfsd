/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "gui/navkeep.h"

#include <stdlib.h>
#include <string.h>

#include "app/keys.h"
#include "core/text.h"
#include "gui/model.h"
#include "gui/platform.h"

#define PATH 1200
#define NVK_WORLD "AIRAC"  /* a cycle of the whole world's data; airports have four letters */

typedef struct {
    nvk_set s;
    int64_t used;           /* when its file was written or it was used, only to compare */
    char *mem;              /* without a folder */
} item;

struct nvk {
    char dir[PATH - 64];    /* "": none */
    item *v;
    size_t n;
    unsigned gen;
};

static void words(char *out, size_t cap, const char *z, size_t most)
{
    size_t n = 0;
    for (; *z != '\0' && n < most && n + 1u < cap; z++)
        if ((*z >= 'A' && *z <= 'Z') || (*z >= '0' && *z <= '9'))
            out[n++] = *z;
    out[n] = '\0';
}

void nvk_name(const sbx_nav_about *a, char out[24])
{
    char icao[8], cycle[8];
    gm_str s;
    words(icao, sizeof icao, a->icao, 4);
    words(cycle, sizeof cycle, a->cycle, 6);
    gm_str_init(&s, out, 24);
    gm_str_puts(&s, icao[0] ? icao : NVK_WORLD);
    if (cycle[0]) {
        gm_str_putc(&s, ' ');
        gm_str_puts(&s, cycle);
    }
}

static void path_of(const nvk *k, const char *name, char out[PATH])
{
    gm_str s;
    gm_str_init(&s, out, PATH);
    gm_str_puts(&s, k->dir);
    if (name[0]) {
        gm_str_putc(&s, '/');
        gm_str_puts(&s, name);
        gm_str_puts(&s, SBX_NAV_EXT);
    }
}

static int order(const nvk_set *a, const nvk_set *b)
{
    int c = strcmp(a->about.icao, b->about.icao);
    return c != 0 ? c : -strcmp(a->about.cycle, b->about.cycle);
}

/* In its place. -1: no memory. */
static int insert(nvk *k, const item *e)
{
    size_t i;
    item *v = realloc(k->v, (k->n + 1u) * sizeof *v);
    if (v == NULL)
        return -1;
    k->v = v;
    for (i = 0; i < k->n && order(&v[i].s, &e->s) <= 0; i++) {}
    memmove(&v[i + 1u], &v[i], (k->n - i) * sizeof *v);
    v[i] = *e;
    k->n++;
    return (int)i;
}

static void drop(nvk *k, size_t i)
{
    free(k->v[i].mem);
    memmove(&k->v[i], &k->v[i + 1u], (k->n - i - 1u) * sizeof *k->v);
    k->n--;
}

/* Only the head of a file: what it is. */
static int head_of(const char *path, sbx_nav_about *a, size_t *bytes)
{
    char b[600];
    long all;
    size_t n;
    FILE *f = plat_fopen(path, "rb");
    if (f == NULL)
        return -1;
    n = fread(b, 1, sizeof b, f);
    all = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    fclose(f);
    if (all <= 0 || (unsigned long)all > SBX_NAV_FILE_MAX || sbx_nav_peek(slice_make(b, n), a) != 0)
        return -1;
    *bytes = (size_t)all;
    return 0;
}

static void listed(void *ud, const char *name, int dir, uint64_t size, int64_t mtime)
{
    nvk *k = ud;
    char path[PATH], base[24], should[24];
    size_t n = strlen(name), e = sizeof SBX_NAV_EXT - 1u;
    item it;
    (void)size;
    if (dir || k->n >= NVK_MAX || n <= e || n - e >= sizeof base || strcmp(name + n - e, SBX_NAV_EXT) != 0)
        return;
    memset(&it, 0, sizeof it);
    memcpy(base, name, n - e);
    base[n - e] = '\0';
    path_of(k, base, path);
    if (head_of(path, &it.s.about, &it.s.bytes) != 0)
        return;
    nvk_name(&it.s.about, should);
    if (strcmp(base, should) != 0) /* a file of ours says of itself what its name says */
        return;
    memcpy(it.s.name, base, sizeof it.s.name);
    it.used = mtime;
    (void)insert(k, &it);
}

nvk *nvk_new(const char *dir)
{
    nvk *k = calloc(1, sizeof *k);
    gm_str s;
    if (k == NULL)
        return NULL;
    if (dir[0] == '\0')
        return k;
    gm_str_init(&s, k->dir, sizeof k->dir);
    gm_str_puts(&s, dir);
    gm_str_puts(&s, "/navdata");
    (void)plat_list(k->dir, listed, k);
    return k;
}

void nvk_free(nvk *k)
{
    if (k == NULL)
        return;
    while (k->n > 0)
        drop(k, k->n - 1u);
    free(k->v);
    free(k);
}

size_t nvk_count(const nvk *k) { return k->n; }
const nvk_set *nvk_at(const nvk *k, size_t i) { return i < k->n ? &k->v[i].s : NULL; }
unsigned nvk_gen(const nvk *k) { return k->gen; }

int nvk_find(const nvk *k, const char *icao, const char *cycle, int any)
{
    int best = -1;
    size_t i;
    int all = cycle == NULL || cycle[0] == '\0';
    for (i = 0; i < k->n; i++) {
        const sbx_nav_about *a = &k->v[i].s.about;
        if (a->icao[0] != '\0' && strcmp(a->icao, icao) != 0)
            continue;
        if (!all && strcmp(a->cycle, cycle) == 0)
            return (int)i; /* the world's comes first */
        if (best < 0 || strcmp(a->cycle, k->v[best].s.about.cycle) > 0)
            best = (int)i;
    }
    return any || all ? best : -1;
}

int nvk_remove(nvk *k, size_t i)
{
    char path[PATH];
    if (i >= k->n)
        return -1;
    if (k->dir[0]) {
        path_of(k, k->v[i].s.name, path);
        if (plat_remove(path) != 0 && plat_exists(path, NULL))
            return -1;
    }
    drop(k, i);
    k->gen++;
    return 0;
}

static int64_t newest(const nvk *k)
{
    int64_t t = 0;
    size_t i;
    for (i = 0; i < k->n; i++)
        t = k->v[i].used >= t ? k->v[i].used + 1 : t;
    return t;
}

/* Room for one more of that size: the oldest go. */
static void make_room(nvk *k, size_t bytes)
{
    for (;;) {
        size_t i, all = bytes, old = 0;
        for (i = 0; i < k->n; i++) {
            all += k->v[i].s.bytes;
            old = k->v[i].used < k->v[old].used ? i : old;
        }
        if (k->n == 0 || (k->n < NVK_MAX && all <= NVK_BYTES) || nvk_remove(k, old) != 0)
            return;
    }
}

int nvk_put(nvk *k, slice file)
{
    char path[PATH];
    item it;
    size_t i;
    int at;
    memset(&it, 0, sizeof it);
    if (file.n > SBX_NAV_FILE_MAX || sbx_nav_peek(file, &it.s.about) != 0)
        return -1;
    nvk_name(&it.s.about, it.s.name);
    it.s.bytes = file.n;
    for (i = 0; i < k->n && strcmp(k->v[i].s.name, it.s.name) != 0; i++) {}
    if (i < k->n)
        drop(k, i);
    make_room(k, file.n);
    if (k->dir[0]) {
        path_of(k, it.s.name, path);
        if (plat_mkdir(k->dir) != 0 || keys_private_write_cached(path, file.p, file.n) != 0) {
            (void)plat_remove(path); /* what was there is of no use beside a list without it */
            k->gen++;
            return -1;
        }
    } else {
        it.mem = malloc(file.n);
        if (it.mem == NULL)
            return -1;
        memcpy(it.mem, file.p, file.n);
    }
    it.used = newest(k);
    k->gen++;
    at = insert(k, &it);
    if (at < 0)
        free(it.mem);
    return at;
}

int nvk_load(nvk *k, size_t i, const sbx_nav **out, buf *file)
{
    char path[PATH], why[300], *b;
    size_t n;
    int rc = -1;
    *out = NULL;
    if (i >= k->n)
        return -1;
    n = k->v[i].s.bytes;
    b = malloc(n + 1u);
    if (b == NULL)
        return -1;
    if (k->v[i].mem != NULL) {
        memcpy(b, k->v[i].mem, n);
        rc = 0;
    } else {
        path_of(k, k->v[i].s.name, path);
        rc = keys_private_read(path, b, n + 1u, &n) == 0 ? 0 : -1;
    }
    if (rc == 0)
        rc = sbx_nav_read(slice_make(b, n), out, text_lang_now, why, sizeof why);
    if (rc == 0 && file != NULL)
        buf_put(file, b, n);
    free(b);
    if (rc != 0)
        return -1;
    k->v[i].used = newest(k);
    return 0;
}
