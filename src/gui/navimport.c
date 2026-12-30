/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Navigation data from the user's files (navimport.h). As in xpdata.c the thread
 * gets its orders and leaves its results in struct nvi under the mutex, each with
 * the number of the order: the window counts orders, so that an answer to an old
 * one is known and thrown away, and the thread sees that nobody waits for what it
 * is doing.
 *
 * What was read (struct world) is the thread's alone. A zip is never unpacked: the
 * files are read out of it into memory, each with a limit to its size. */
#include "gui/navimport.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "gui/model.h" /* on Windows its sockets have to come before core/thread.h */
#include "core/text.h"
#include "core/thread.h"
#include "gui/platform.h"
#include "gui/unzip.h"
#include "gui/widgets.h"
#include "gui/xpdata.h"
#include "sweatbox/nav424.h"
#include "sweatbox/navxp.h"
#include "text/gui.h"

#define MB ((size_t)1 << 20)
#define PIECE MB
#define LOOK ((size_t)65536)     /* of the beginning of a file, to see what it is */
#define FILE_MAX_MB 128u         /* one of X-Plane's; the largest has 25 */
#define TEXT_MAX_MB 256u         /* ARINC 424 text; the FAA's has 53 */
#define INFO_MAX LOOK
#define CIFP_MAX (8u * MB)       /* the procedures of one airport; the largest has 0.6 */
#define CIFP_ALL (512u * MB)     /* of all airports; the world has 115 */
#define LIST_MAX (64u * MB)      /* the list of a zip */
#define AIRPORTS_MAX 60000u      /* the world has 18,000 with procedures or runways for them */
#define FOLDERS_MAX 400u         /* looked into below the one that was chosen */
#define OWN_MAX 40u
#define FT_PER_NM 6076.1155

typedef struct {
    unsigned no;
    char path[FL_PATH];
} open_order;

typedef struct {
    char id[4];
    sbx_pt at;                   /* where one lands */
    double displaced_ft;
} own_end;

typedef struct {
    unsigned no;
    char icao[8];                /* the airport that the window has, "": none */
    own_end own[OWN_MAX];
    size_t nown;
    double elev_ft;
} make_order;

typedef struct {                 /* a file in the zip */
    char id[5];                  /* CIFP/id.dat, or "" */
    int file;                    /* SBX_NAVXP_*, INFO_TXT, INFO_JSON, TEXT, or -1 */
    guz_file z;                  /* its name is not valid any more */
} member;
enum { INFO_TXT = SBX_NAVXP_FILES, INFO_JSON, TEXT, MEMBERS };

typedef struct {
    int kind, zip;
    char at[FL_PATH];            /* the folder, the zip or the text file */
    char stamp_of[FL_PATH];      /* the file that is another one when the data has changed */
    uint64_t size;
    int64_t time;
    member file[MEMBERS];        /* of a zip */
    member *cifp;                /* sorted by id */
    size_t ncifp;
    sbx_navb *b;
    sbx_navxp *xp;               /* NVI_XPLANE */
    int wrong;                   /* it could be read, and is not what is needed */
} world;

struct nvi {
    /* the window's */
    char path[FL_PATH], why[NVI_WHY];
    int state, percent;
    nvi_about about;
    nvi_result *made;
    unsigned answered, gen;      /* the number of the last nvi_make that was answered */
    thread_t thread;
    int started;
    /* under the mutex */
    mutex_t m;
    cond_t c;
    int quit, held;
    open_order open;             /* the newest orders; one is done when `opened`, `made_no` has its number */
    make_order make;
    unsigned opened, made_no;
    uint64_t fed, all;
    int got;                     /* the answer to order `opened`: 1 it is there, else got_why */
    nvi_about got_about;
    char got_why[NVI_WHY];
    nvi_result *got_made;
    int stale;                   /* the files are not those that were read */
    /* the thread's */
    world *w;
};

/* ---- where it may be --------------------------------------------------------------------------- */

static const char *const IN_XPLANE[] = {"Custom Data", "Resources/default data"};

typedef struct {
    void (*fn)(void *ud, const char *path, int own);
    void *ud;
    char seen[24][FL_PATH];
    int n;
} finder;

static int has_file(const char *dir, const char *name)
{
    char path[FL_PATH];
    uint64_t size = 0;
    return fl_join(dir, name, plat_is_windows(), path, sizeof path) == 0 && plat_exists(path, &size) && size > 0;
}

static void look_in(void *ud, const char *root)
{
    finder *f = ud;
    size_t i;
    int k, win = plat_is_windows();
    for (i = 0; i < sizeof IN_XPLANE / sizeof IN_XPLANE[0]; i++) {
        char path[FL_PATH];
        if (!fl_absolute(root, win) || fl_join(root, IN_XPLANE[i], win, path, sizeof path) != 0 ||
            !has_file(path, sbx_navxp_name[SBX_NAVXP_FIX]))
            continue;
        for (k = 0; k < f->n && strcmp(f->seen[k], path) != 0; k++)
            ;
        if (k == f->n && f->n < (int)(sizeof f->seen / sizeof f->seen[0])) {
            gw_copy(f->seen[f->n++], FL_PATH, path);
            f->fn(f->ud, path, i == 0);
        }
    }
}

void nvi_find(void (*fn)(void *ud, const char *path, int own), void *ud)
{
    finder *f = calloc(1, sizeof *f);
    if (f == NULL)
        return;
    f->fn = fn;
    f->ud = ud;
    xpd_places(look_in, f);
    free(f);
}

/* ---- the thread: files ---------------------------------------------------------------------------- */

static void say(char why[NVI_WHY], const char *text) { gw_copy(why, NVI_WHY, text); }

/* That it is the wrong file. text: a reason with the name of the right one in it, {file}. */
#define SAY_WRONG(w, why, text)                          \
    do {                                                 \
        char name_[NVI_NAME];                            \
        nvi_zip_name(name_, (int64_t)time(NULL));        \
        (void)text_snprintf(why, NVI_WHY, text, name_);  \
        (w)->wrong = 1;                                  \
    } while (0)

/* So much more is done. 1: nobody waits for it any more. */
static int gone_on(nvi *x, unsigned no, uint64_t bytes)
{
    int stop;
    mutex_lock(&x->m);
    while (x->held && !x->quit && x->open.no == no)
        cond_wait(&x->c, &x->m);
    x->fed += bytes;
    stop = x->quit || x->open.no != no;
    mutex_unlock(&x->m);
    return stop;
}

/* n bytes from `off`. NULL: not there, or no memory. */
static uint8_t *read_part(FILE *f, uint64_t off, size_t n)
{
    uint8_t *p;
    if (off > (uint64_t)2147483647 || fseek(f, (long)off, SEEK_SET) != 0)
        return NULL;
    p = malloc(n + 1u);
    if (p != NULL && n > 0 && fread(p, 1, n, f) != n) {
        free(p);
        return NULL;
    }
    return p;
}

enum { GOT = 1, NOT_THERE = 0, NOT_READ = -1, TOO_LARGE = -2 };

/* A whole file. */
static int read_file(const char *path, size_t max, uint8_t **p, size_t *n)
{
    uint64_t size = 0;
    FILE *f;
    *p = NULL;
    *n = 0;
    if (!plat_exists(path, &size))
        return NOT_THERE;
    if (size > max)
        return TOO_LARGE;
    if ((f = plat_fopen(path, "rb")) == NULL)
        return NOT_READ;
    *p = read_part(f, 0, (size_t)size);
    *n = (size_t)size;
    fclose(f);
    return *p != NULL ? GOT : NOT_READ;
}

/* A whole file out of a zip. */
static int read_member(FILE *zip, uint64_t size, const guz_file *z, size_t max, uint8_t **p, size_t *n)
{
    uint8_t *head, *data = NULL;
    uint32_t at = 0;
    int rc = NOT_READ;
    *p = NULL;
    *n = z->usize;
    if (z->usize > max || z->csize > max)
        return TOO_LARGE;
    head = guz_possible(z) ? read_part(zip, z->off, GUZ_HEAD) : NULL;
    if (head != NULL && guz_data(head, z, size, &at) == 0 && (data = read_part(zip, at, z->csize)) != NULL &&
        (*p = malloc((size_t)z->usize + 1u)) != NULL) {
        rc = guz_take(z, data, *p) == 0 ? GOT : NOT_READ;
        if (rc != GOT) {
            free(*p);
            *p = NULL;
        }
    }
    free(head);
    free(data);
    return rc;
}

/* One of the data's files, by its number. */
static int get_file(const world *w, FILE *zip, int file, size_t max, uint8_t **p, size_t *n)
{
    static const char *const info[] = {"cycle_info.txt", "cycle.json"};
    char path[FL_PATH];
    *p = NULL;
    *n = 0;
    if (w->zip)
        return w->file[file].file == file ? read_member(zip, w->size, &w->file[file].z, max, p, n) : NOT_THERE;
    if (w->kind == NVI_ARINC)
        return read_file(w->at, max, p, n);
    if (fl_join(w->at, file < SBX_NAVXP_FILES ? sbx_navxp_name[file] : info[file - SBX_NAVXP_FILES], plat_is_windows(), path, sizeof path) != 0)
        return NOT_THERE;
    return read_file(path, max, p, n);
}

static int same_text(const char *p, size_t n, const char *z)
{
    size_t i;
    for (i = 0; i < n && z[i] != '\0'; i++)
        if ((p[i] >= 'A' && p[i] <= 'Z' ? p[i] + 32 : p[i]) != (z[i] >= 'A' && z[i] <= 'Z' ? z[i] + 32 : z[i]))
            return 0;
    return i == n && z[i] == '\0';
}

static int begins(const char *p, size_t n, const char *z) { return n >= strlen(z) && same_text(p, strlen(z), z); }

/* ---- the right file ------------------------------------------------------------------------------- */

#define RANK_FIX 100000000
#define DAY_S 86400
#define CYCLE_DAYS 28
#define DAY_2601 20475 /* 2026-01-22, the first day of cycle 2601, in days since 1970 */
#define DAY_2026 20454

static const char *digits(const char *z, int most, int *v)
{
    int n;
    *v = 0;
    for (n = 0; n < most && z[n] >= '0' && z[n] <= '9'; n++)
        *v = *v * 10 + (z[n] - '0');
    return z + n;
}

int nvi_rank(const char *name, int dir)
{
    static const char BEGIN[] = "xplane1", NATIVE[] = "native";
    size_t n = strlen(name), at = sizeof BEGIN; /* behind the 1 or 2 */
    int cycle = 0, rev = 0, newer;
    const char *z;
    if (!dir && same_text(name, n, sbx_navxp_name[SBX_NAVXP_FIX]))
        return RANK_FIX;
    if (n < at + 1u + sizeof NATIVE - 1u || !same_text(name, sizeof BEGIN - 1u, BEGIN) || (name[at - 1u] != '1' && name[at - 1u] != '2') ||
        (name[at] != '-' && name[at] != '_') || !same_text(name + at + 1u, sizeof NATIVE - 1u, NATIVE) ||
        (!dir && !same_text(name + n - 4u, 4, ".zip")))
        return 0;
    newer = name[at - 1u] == '2';
    z = name + at + sizeof NATIVE; /* "-2613-r1.zip" */
    if (*z == '-' || *z == '_')
        z = digits(z + 1, 4, &cycle);
    if ((*z == '-' || *z == '_') && (z[1] == 'r' || z[1] == 'R'))
        (void)digits(z + 2, 2, &rev);
    return 1 + cycle * 1000 + newer * 500 + rev;
}

void nvi_zip_name(char out[NVI_NAME], int64_t utc)
{
    int64_t day = utc / DAY_S, year = 2026, first = DAY_2026, length;
    day = day < DAY_2601 ? DAY_2601 : day > DAY_2601 + 70 * 365 ? DAY_2601 + 70 * 365 : day; /* a clock that is not set */
    day -= (day - DAY_2601) % CYCLE_DAYS;
    while (day >= first + (length = 365 + (year % 4 == 0))) { /* to 2096 */
        first += length;
        year++;
    }
    snprintf(out, NVI_NAME, "xplane12-native-%02d%02d-r1.zip", (int)(year % 100), (int)((day - first) / CYCLE_DAYS) + 1);
}

typedef struct {
    char name[FL_NAME];
    int rank;
} best_zip;

static void better_zip(void *ud, const char *name, int is_dir, uint64_t size, int64_t mtime)
{
    best_zip *b = ud;
    int rank = is_dir ? 0 : nvi_rank(name, 0);
    (void)size;
    (void)mtime;
    if (rank > b->rank && rank < RANK_FIX && strlen(name) < sizeof b->name) {
        b->rank = rank;
        gw_copy(b->name, sizeof b->name, name);
    }
}

int nvi_zip_in(const char *dir, char out[FL_PATH])
{
    best_zip b;
    memset(&b, 0, sizeof b);
    return plat_list(dir, better_zip, &b) == 0 && b.rank > 0 && fl_join(dir, b.name, plat_is_windows(), out, FL_PATH) == 0;
}

/* ---- the thread: what was chosen, a folder ------------------------------------------------------------- */

/* How the FAA's file is called, with or without the number of the supplement behind it. */
static int faa_name(const char *p, size_t n) { return begins(p, n, "FAACIFP") && memchr(p, '.', n) == NULL; }

typedef struct {
    const char *dir;
    char text[FL_NAME];          /* the FAA's file, or "" */
    fl_list *folders;
} listing;

static void list_one(void *ud, const char *name, int is_dir, uint64_t size, int64_t mtime)
{
    listing *l = ud;
    if (!is_dir && size > 0 && l->text[0] == '\0' && faa_name(name, strlen(name)))
        gw_copy(l->text, sizeof l->text, name);
    if (is_dir && l->folders != NULL && l->folders->n < FOLDERS_MAX && name[0] != '.')
        (void)fl_add(l->folders, name, 1, size, mtime);
}

/* Is it in this very folder? folders: gets those in it, NULL: not wanted. */
static int look_dir(world *w, const char *dir, fl_list *folders)
{
    listing l;
    if (has_file(dir, sbx_navxp_name[SBX_NAVXP_FIX])) {
        w->kind = NVI_XPLANE;
        gw_copy(w->at, sizeof w->at, dir);
        return fl_join(dir, sbx_navxp_name[SBX_NAVXP_FIX], plat_is_windows(), w->stamp_of, sizeof w->stamp_of) == 0;
    }
    memset(&l, 0, sizeof l);
    l.folders = folders;
    if (plat_list(dir, list_one, &l) != 0 || l.text[0] == '\0')
        return 0;
    w->kind = NVI_ARINC;
    return fl_join(dir, l.text, plat_is_windows(), w->at, sizeof w->at) == 0;
}

static int find_in_folder(world *w, const char *dir)
{
    fl_list in;
    char path[FL_PATH];
    size_t i;
    int win = plat_is_windows(), found;
    memset(&in, 0, sizeof in);
    found = look_dir(w, dir, &in);
    for (i = 0; !found && i < sizeof IN_XPLANE / sizeof IN_XPLANE[0]; i++)
        found = fl_join(dir, IN_XPLANE[i], win, path, sizeof path) == 0 && look_dir(w, path, NULL);
    fl_sort(&in, FL_BY_NAME);
    for (i = 0; !found && i < in.n; i++)
        found = fl_join(dir, in.v[i].name, win, path, sizeof path) == 0 && look_dir(w, path, NULL);
    fl_free(&in);
    return found || (fl_parent(dir, win, path, sizeof path) == 0 && look_dir(w, path, NULL));
}

static int by_id(const void *a, const void *b) { return strcmp(((const member *)a)->id, ((const member *)b)->id); }

/* "CIFP/EIDW.dat", without the folder it is all in. 1 with the name of the airport. */
static int is_cifp(const char *p, size_t n, char id[5])
{
    slice s = slice_make(p, n);
    if (n < 5u + 5u || !begins(p, n, "CIFP/") || !same_text(p + n - 4u, 4, ".dat"))
        return 0;
    s = slice_drop(s, 5);
    s.n -= 4u;
    return navc_name(s, id, 5) == 1;
}

/* What of it a zip has. `list` is its list. 0, or -1 with why. */
static int find_in_list(world *w, FILE *f, const uint8_t *list, size_t n, char why[NVI_WHY])
{
    static const char *const info[] = {"cycle_info.txt", "cycle.json"};
    guz_file z, large[8];
    size_t at, best = 0, nroot = 0, i, k, cap = 0, nlarge = 0;
    char root[GUZ_NAME_MAX];
    int r, found = 0, navmap = 0;
    root[0] = '\0';
    memset(large, 0, sizeof large);
    for (at = 0; (r = guz_list(list, n, &at, &z)) == 1;) { /* where: the folder nearest to the top */
        size_t leaf = z.nname;
        while (leaf > 0 && z.name[leaf - 1u] != '/')
            leaf--;
        if (same_text(z.name + leaf, z.nname - leaf, sbx_navxp_name[SBX_NAVXP_FIX]) && leaf < sizeof root && (!found || leaf < best)) {
            found = 1;
            best = nroot = leaf;
            memcpy(root, z.name, leaf);
        }
        cap += z.nname >= 10u; /* "CIFP/A.dat" */
        navmap |= z.nname > 7u && same_text(z.name + z.nname - 7u, 7, ".sqlite");
        for (i = 0; i < sizeof large / sizeof large[0]; i++) { /* the largest: one can be ARINC 424 text */
            if (guz_possible(&z) && z.usize > large[i].usize) {
                memmove(&large[i + 1u], &large[i], (sizeof large / sizeof large[0] - 1u - i) * sizeof large[0]);
                large[i] = z;
                nlarge += nlarge < sizeof large / sizeof large[0];
                break;
            }
        }
    }
    if (r != 0) {
        say(why, T(gui_navimport_why_zip_damaged));
        return -1;
    }
    for (i = 0; !found && i < nlarge; i++) {
        uint8_t *head = read_part(f, large[i].off, GUZ_HEAD), *data = NULL, *begin = malloc(LOOK);
        uint32_t off = 0;
        size_t some = large[i].csize < LOOK ? large[i].csize : LOOK;
        if (head != NULL && begin != NULL && guz_data(head, &large[i], w->size, &off) == 0 && (data = read_part(f, off, some)) != NULL &&
            sbx_nav424_is(slice_make((const char *)begin, guz_peek(&large[i], data, some, begin, LOOK)))) {
            found = 1;
            w->kind = NVI_ARINC;
            w->file[TEXT].file = TEXT;
            w->file[TEXT].z = large[i];
        }
        free(head);
        free(data);
        free(begin);
    }
    if (!found) {
        if (navmap)
            SAY_WRONG(w, why, T(gui_navimport_why_navmap));
        else
            SAY_WRONG(w, why, T(gui_navimport_why_nothing_in_zip));
        return -1;
    }
    if (w->kind == NVI_ARINC)
        return 0;
    w->kind = NVI_XPLANE;
    w->cifp = malloc((cap + 1u) * sizeof *w->cifp);
    if (w->cifp == NULL) {
        say(why, T(gui_navimport_why_no_memory));
        return -1;
    }
    for (at = 0; guz_list(list, n, &at, &z) == 1;) {
        const char *name = z.name + nroot;
        size_t len = z.nname - nroot;
        if (z.nname <= nroot || memcmp(z.name, root, nroot) != 0)
            continue;
        if (w->ncifp < cap && is_cifp(name, len, w->cifp[w->ncifp].id)) {
            w->cifp[w->ncifp++].z = z;
            continue;
        }
        for (k = 0; k < TEXT; k++) {
            if (same_text(name, len, k < SBX_NAVXP_FILES ? sbx_navxp_name[k] : info[k - SBX_NAVXP_FILES])) {
                w->file[k].file = (int)k;
                w->file[k].z = z;
            }
        }
    }
    if (w->ncifp > 0)
        qsort(w->cifp, w->ncifp, sizeof *w->cifp, by_id);
    return 0;
}

static int find_in_zip(world *w, const char *path, char why[NVI_WHY])
{
    FILE *f = plat_fopen(path, "rb");
    uint8_t *tail = NULL, *list = NULL;
    uint32_t off = 0, len = 0;
    size_t n = w->size < GUZ_TAIL ? (size_t)w->size : GUZ_TAIL;
    int rc = -1;
    w->zip = 1;
    gw_copy(w->at, sizeof w->at, path);
    if (f == NULL)
        say(why, T(gui_navimport_why_not_opened));
    else if (w->size > 2147483647u)
        say(why, T(gui_navimport_why_zip_large));
    else if ((tail = read_part(f, w->size - n, n)) == NULL)
        say(why, T(gui_navimport_why_not_read));
    else if (guz_end(tail, n, w->size, &off, &len) != 0 || len > LIST_MAX || (list = read_part(f, off, len)) == NULL)
        say(why, T(gui_navimport_why_zip_damaged));
    else
        rc = find_in_list(w, f, list, len, why);
    if (f != NULL)
        fclose(f);
    free(tail);
    free(list);
    return rc;
}

static int find_in_file(world *w, const char *path, char why[NVI_WHY])
{
    FILE *f;
    uint8_t *p = NULL;
    size_t n, len;
    const char *leaf;
    char dir[FL_PATH], up[FL_PATH];
    int win = plat_is_windows(), rc = -1;
    if (xpd_look_at(path, &w->size, &w->time) != 0) {
        say(why, T(gui_navimport_why_gone));
        return -1;
    }
    gw_copy(w->stamp_of, sizeof w->stamp_of, path);
    n = w->size < LOOK ? (size_t)w->size : LOOK;
    f = plat_fopen(path, "rb");
    if (f == NULL || (p = read_part(f, 0, n)) == NULL)
        say(why, f == NULL ? T(gui_navimport_why_not_opened) : T(gui_navimport_why_not_read));
    if (f != NULL)
        fclose(f);
    if (p == NULL)
        return -1;
    leaf = fl_leaf(path, win);
    len = strlen(leaf);
    if (n >= 4u && memcmp(p, "PK\3\4", 4) == 0) {
        rc = find_in_zip(w, path, why);
    } else if (sbx_nav424_is(slice_make((const char *)p, n))) {
        w->kind = NVI_ARINC;
        gw_copy(w->at, sizeof w->at, path);
        rc = 0;
    } else if (((len > 4u && same_text(leaf + len - 4u, 4, ".dat")) || same_text(leaf, len, "cycle_info.txt") || same_text(leaf, len, "cycle.json")) &&
               fl_parent(path, win, dir, sizeof dir) == 0 &&
               (look_dir(w, dir, NULL) || (fl_parent(dir, win, up, sizeof up) == 0 && look_dir(w, up, NULL)))) {
        rc = 0;
    } else if (n >= 15u && memcmp(p, "SQLite format 3", 15) == 0) {
        SAY_WRONG(w, why, T(gui_navimport_why_navmap));
    } else if (n >= 6u && (memcmp(p, "7z\xBC\xAF\x27\x1C", 6) == 0 || memcmp(p, "Rar!\x1A\x07", 6) == 0)) {
        SAY_WRONG(w, why, T(gui_navimport_why_packed));
    } else {
        SAY_WRONG(w, why, T(gui_navimport_why_other_file));
    }
    free(p);
    return rc;
}

/* ---- the thread: reading --------------------------------------------------------------------------------- */

static void world_free(world *w)
{
    if (w == NULL)
        return;
    sbx_navxp_free(w->xp);
    sbx_navb_free(w->b);
    free(w->cifp);
    free(w);
}

/* Why a file that has to be there is of no use. */
static void say_file(char why[NVI_WHY], int rc, const char *name, unsigned most_mb)
{
    if (rc == TOO_LARGE)
        text_snprintf(why, NVI_WHY, T(gui_navimport_why_file_large), name, most_mb);
    else if (rc == NOT_THERE)
        text_snprintf(why, NVI_WHY, T(gui_navimport_why_file_missing), name);
    else
        text_snprintf(why, NVI_WHY, T(gui_navimport_why_file_not_read), name);
}

/* How much there is to read, for the percentage. */
static uint64_t whole_size(const world *w)
{
    uint64_t all = 0, size;
    int i;
    if (w->kind == NVI_ARINC)
        return w->zip ? w->file[TEXT].z.usize : w->size;
    for (i = 0; i < SBX_NAVXP_FILES; i++) {
        char path[FL_PATH];
        size = 0;
        if (w->zip)
            all += w->file[i].file == i ? w->file[i].z.usize : 0u;
        else if (fl_join(w->at, sbx_navxp_name[i], plat_is_windows(), path, sizeof path) == 0 && plat_exists(path, &size))
            all += size;
    }
    return all;
}

static int read_xplane(nvi *x, unsigned no, world *w, FILE *zip, char why[NVI_WHY])
{
    int i;
    w->xp = sbx_navxp_new(w->b);
    if (w->xp == NULL) {
        say(why, T(gui_navimport_why_no_memory));
        return -1;
    }
    for (i = 0; i < TEXT; i++) {
        uint8_t *p;
        size_t n, at, k;
        int info = i >= SBX_NAVXP_FILES, must = i == SBX_NAVXP_FIX || i == SBX_NAVXP_NAV, stop = 0, rc;
        rc = get_file(w, zip, i, info ? INFO_MAX : FILE_MAX_MB * MB, &p, &n);
        if (rc != GOT) {
            if (!must && (info || rc == NOT_THERE))
                continue;
            say_file(why, rc, sbx_navxp_name[i], FILE_MAX_MB);
            return -1;
        }
        if (info) {
            sbx_navxp_info(w->xp, slice_make((const char *)p, n));
            free(p);
            continue;
        }
        for (at = 0, rc = 0; at < n && rc == 0 && !stop; at += k) {
            k = n - at < PIECE ? n - at : PIECE;
            rc = sbx_navxp_feed(w->xp, i, (const char *)p + at, k);
            stop = gone_on(x, no, k);
        }
        free(p);
        if (stop)
            return -1;
        if (rc == 0)
            rc = sbx_navxp_end(w->xp, i);
        if (rc == SBX_NAVXP_MEMORY)
            say(why, T(gui_navimport_why_no_memory));
        else if (rc == SBX_NAVXP_OLD)
            SAY_WRONG(w, why, T(gui_navimport_why_old));
        else if (rc != 0)
            text_snprintf(why, NVI_WHY, T(gui_navimport_why_file_other), sbx_navxp_name[i]);
        if (rc != 0)
            return -1;
    }
    return 0;
}

static int read_arinc(nvi *x, unsigned no, world *w, FILE *zip, nvi_about *about, char why[NVI_WHY])
{
    uint8_t *p;
    size_t n, at, k;
    int rc = get_file(w, zip, TEXT, TEXT_MAX_MB * MB, &p, &n), stop = 0;
    sbx_nav424 *r;
    if (rc != GOT) {
        say_file(why, rc, fl_leaf(w->at, plat_is_windows()), TEXT_MAX_MB);
        return -1;
    }
    r = sbx_nav424_new(w->b);
    rc = r == NULL ? -1 : 0;
    for (at = 0; rc == 0 && !stop && at < n; at += k) {
        k = n - at < PIECE ? n - at : PIECE;
        rc = sbx_nav424_feed(r, (const char *)p + at, k);
        stop = gone_on(x, no, k);
    }
    if (rc == 0 && !stop)
        rc = sbx_nav424_end(r);
    if (rc > 0)
        SAY_WRONG(w, why, T(gui_navimport_why_other_file));
    else if (rc != 0)
        say(why, T(gui_navimport_why_no_memory));
    if (rc == 0 && !stop) {
        const sbx_nav_got *g = sbx_nav424_got(r);
        about->points = g->points + g->airports;
        about->airways = g->airways;
        gw_copy(about->cycle, sizeof about->cycle, sbx_nav424_cycle(r));
        (void)navc_cycle(about->cycle, about->from, about->to);
        sbx_nav424_source(r, about->source);
    }
    sbx_nav424_free(r);
    free(p);
    return rc != 0 || stop ? -1 : 0;
}

/* All of it but the procedures. NULL with why, or with why empty: nobody wants it any more. */
static world *read_world(nvi *x, const open_order *o, nvi_about *about, char why[NVI_WHY])
{
    world *w = calloc(1, sizeof *w);
    FILE *zip = NULL;
    uint64_t size = 0;
    char right[FL_PATH];
    int i, bad = 0;
    why[0] = '\0';
    memset(about, 0, sizeof *about);
    if (w == NULL) {
        say(why, T(gui_navimport_why_no_memory));
        return NULL;
    }
    for (i = 0; i < MEMBERS; i++)
        w->file[i].file = -1;
    if (xpd_look_at(o->path, &size, &w->time) == 0) {
        bad = find_in_file(w, o->path, why) != 0;
    } else if (!plat_exists(o->path, NULL)) {
        say(why, T(gui_navimport_why_gone));
        bad = 1;
    } else if (!find_in_folder(w, o->path)) {
        if (nvi_zip_in(o->path, right)) { /* what somebody unpacked who has the zips for all programs */
            bad = find_in_file(w, right, why) != 0;
        } else {
            SAY_WRONG(w, why, T(gui_navimport_why_nothing_here));
            bad = 1;
        }
    }
    if (!bad && !w->zip && xpd_look_at(w->kind == NVI_XPLANE ? w->stamp_of : w->at, &w->size, &w->time) != 0) {
        say(why, T(gui_navimport_why_gone));
        bad = 1;
    }
    if (!bad && w->zip && (zip = plat_fopen(w->at, "rb")) == NULL) {
        say(why, T(gui_navimport_why_not_opened));
        bad = 1;
    }
    if (!bad && (w->b = sbx_navb_new()) == NULL) {
        say(why, T(gui_navimport_why_no_memory));
        bad = 1;
    }
    if (!bad) {
        mutex_lock(&x->m);
        x->all = whole_size(w);
        mutex_unlock(&x->m);
        bad = (w->kind == NVI_XPLANE ? read_xplane(x, o->no, w, zip, why) : read_arinc(x, o->no, w, zip, about, why)) != 0;
    }
    if (zip != NULL)
        fclose(zip);
    if (bad) {
        char dir[FL_PATH];
        if (w->wrong && xpd_look_at(o->path, &size, &w->time) == 0 && fl_parent(o->path, plat_is_windows(), dir, sizeof dir) == 0 &&
            nvi_zip_in(dir, right) && strcmp(right, o->path) != 0) {
            gw_copy(about->at, sizeof about->at, right); /* nvi_beside */
            (void)text_snprintf(why, NVI_WHY, T(gui_navimport_why_beside), fl_leaf(right, plat_is_windows()));
        }
        world_free(w);
        return NULL;
    }
    if (w->kind == NVI_XPLANE) {
        const sbx_nav_got *g = sbx_navxp_got(w->xp);
        sbx_navxp_about a;
        sbx_navxp_get_about(w->xp, &a);
        about->points = g->points;
        about->airways = g->airways;
        gw_copy(about->source, sizeof about->source, a.source);
        gw_copy(about->cycle, sizeof about->cycle, a.cycle);
        gw_copy(about->from, sizeof about->from, a.from);
        gw_copy(about->to, sizeof about->to, a.to);
    }
    about->kind = w->kind;
    about->zip = w->zip;
    gw_copy(about->at, sizeof about->at, w->at);
    return w;
}

/* ---- the thread: an airport -------------------------------------------------------------------------------- */

static void result_free(nvi_result *r)
{
    if (r == NULL)
        return;
    sbx_nav_drop(r->nav);
    buf_free(&r->file);
    sbx_issues_free(&r->notes);
    free(r);
}

/* The procedures of an airport. 0, or -1: no memory. */
static int read_airport(world *w, FILE *zip, const char *icao, size_t *budget, sbx_issues *notes)
{
    char name[16], path[FL_PATH];
    uint8_t *p = NULL;
    size_t n = 0, most = *budget < CIFP_MAX ? *budget : CIFP_MAX;
    int rc = NOT_THERE;
    gm_str s;
    if (sbx_navxp_has(w->xp, icao))
        return 0;
    if (w->zip) {
        member key;
        const member *m;
        memset(&key, 0, sizeof key);
        gw_copy(key.id, sizeof key.id, icao);
        m = w->ncifp > 0 ? bsearch(&key, w->cifp, w->ncifp, sizeof *w->cifp, by_id) : NULL;
        if (m != NULL)
            rc = read_member(zip, w->size, &m->z, most, &p, &n);
    } else {
        gm_str_init(&s, name, sizeof name);
        gm_str_puts(&s, icao); /* letters and digits: navc_name */
        gm_str_puts(&s, ".dat");
        if (fl_name_ok(name) && fl_join(w->at, "CIFP", plat_is_windows(), path, sizeof path) == 0 &&
            fl_join(path, name, plat_is_windows(), path, sizeof path) == 0)
            rc = read_file(path, most, &p, &n);
    }
    if (rc != GOT && rc != NOT_THERE)
        sbx_issue_add(notes, SBX_WARN, 0, -1, -1, T(gui_navimport_airport_not_read), icao);
    *budget -= n < *budget ? n : *budget;
    rc = sbx_navxp_airport(w->xp, icao, slice_make(rc == GOT ? (const char *)p : "", rc == GOT ? n : 0));
    free(p);
    return rc < 0 ? -1 : 0;
}

/* Is there another order already? done of all is what this one has done. */
static int not_wanted(nvi *x, unsigned no, size_t done, size_t all)
{
    int stop;
    mutex_lock(&x->m);
    while (x->held && !x->quit && x->open.no == x->opened)
        cond_wait(&x->c, &x->m);
    stop = x->quit || x->make.no != no || x->open.no != x->opened;
    if (!stop) {
        x->fed = done;
        x->all = all;
    }
    mutex_unlock(&x->m);
    return stop;
}

/* X-Plane's files have the procedures of each airport in one of its own. 0, or -1 with why. */
static int read_airports(nvi *x, world *w, const make_order *o, nvi_result *r, int *stale)
{
    char (*names)[5] = NULL;
    size_t budget = CIFP_ALL, n, i;
    uint64_t size = 0;
    int64_t time = 0;
    FILE *zip = NULL;
    int rc = 0;
    if (xpd_look_at(w->stamp_of, &size, &time) != 0 || size != w->size || time != w->time || (w->zip && (zip = plat_fopen(w->at, "rb")) == NULL)) {
        *stale = 1; /* its airports would be of another cycle than the points in memory */
        say(r->why, T(gui_navimport_why_changed));
        return -1;
    }
    names = malloc(AIRPORTS_MAX * sizeof *names);
    rc = names == NULL ? -1 : 0;
    if (rc == 0 && o->icao[0] != '\0' && !sbx_navxp_has(w->xp, o->icao))
        for (i = 0; i < o->nown && rc == 0; i++)
            rc = sbx_navxp_runway(w->xp, o->icao, o->own[i].id, o->own[i].at, o->own[i].displaced_ft, o->elev_ft);
    n = rc == 0 ? sbx_navxp_airports(w->xp, names, AIRPORTS_MAX) : 0;
    for (i = 0; i < n && rc == 0 && !not_wanted(x, o->no, i, n + n / 3u); i++) /* and the set itself, a quarter of the time */
        rc = read_airport(w, zip, names[i], &budget, &r->notes);
    if (rc == 0)
        rc = sbx_navxp_done(w->xp);
    if (rc != 0) {
        *stale = 1; /* part of an airport may be missing now */
        say(r->why, T(gui_navimport_why_no_memory));
    }
    if (zip != NULL)
        fclose(zip);
    free(names);
    return rc;
}

/* NULL: no memory. */
static nvi_result *make_set(nvi *x, world *w, const make_order *o, int *stale)
{
    nvi_result *r = calloc(1, sizeof *r);
    sbx_navb_cut cut;
    *stale = 0;
    if (r == NULL)
        return NULL;
    buf_init(&r->file, SBX_NAV_FILE_MAX);
    sbx_issues_init(&r->notes);
    if (w == NULL) {
        say(r->why, T(gui_navimport_why_gone));
        return r;
    }
    if (w->kind == NVI_XPLANE && read_airports(x, w, o, r, stale) != 0)
        return r;
    if (not_wanted(x, o->no, 3, 4))
        return r;
    memset(&cut, 0, sizeof cut);
    if (sbx_navb_make(w->b, &cut, &r->nav, &r->notes, r->notes.lang, r->why, sizeof r->why) != 0) {
        r->nav = NULL;
        return r;
    }
    if (sbx_nav_write(r->nav, &r->file) != 0 || r->file.err) {
        sbx_nav_drop(r->nav);
        r->nav = NULL;
        say(r->why, T(gui_navimport_why_no_memory));
        return r;
    }
    sbx_nav_get_about(r->nav, &r->about);
    if (r->about.routes == 0)
        sbx_issue_add(&r->notes, SBX_WARN, 0, -1, -1, T(gui_navimport_no_procedures));
    return r;
}

static void work(void *arg)
{
    nvi *x = arg;
    open_order *o = malloc(sizeof *o);
    make_order *k = malloc(sizeof *k);
    nvi_about *about = malloc(sizeof *about);
    mutex_lock(&x->m);
    while (!x->quit) {
        if (x->open.no == x->opened && x->make.no == x->made_no) {
            cond_wait(&x->c, &x->m);
            continue;
        }
        if (o == NULL || k == NULL || about == NULL) {
            x->opened = x->open.no;
            x->made_no = x->make.no;
            x->got = 0;
            say(x->got_why, T(gui_navimport_why_no_memory));
        } else if (x->open.no != x->opened) {
            char why[NVI_WHY] = "";
            *o = x->open;
            x->fed = x->all = 0;
            mutex_unlock(&x->m);
            world_free(x->w);
            x->w = o->path[0] ? read_world(x, o, about, why) : NULL;
            if (o->path[0] == '\0')
                say(why, T(gui_navimport_why_gone));
            mutex_lock(&x->m);
            x->got = x->w != NULL;
            if (o->path[0])
                x->got_about = *about; /* of a failure: nvi_beside */
            else
                memset(&x->got_about, 0, sizeof x->got_about);
            say(x->got_why, why);
            x->opened = o->no;
        } else {
            nvi_result *r;
            int stale;
            *k = x->make;
            mutex_unlock(&x->m);
            r = make_set(x, x->w, k, &stale);
            if (r != NULL && r->nav != NULL) { /* nobody needs it again */
                world_free(x->w);
                x->w = NULL;
            }
            mutex_lock(&x->m);
            result_free(x->got_made);
            x->got_made = r;
            x->stale = stale;
            x->made_no = k->no;
        }
    }
    mutex_unlock(&x->m);
    free(o);
    free(k);
    free(about);
}

/* ---- the window's side ---------------------------------------------------------------------------------------- */

nvi *nvi_new(void)
{
    nvi *x = calloc(1, sizeof *x);
    if (x == NULL)
        return NULL;
    mutex_init(&x->m);
    cond_init(&x->c);
    return x;
}

void nvi_free(nvi *x)
{
    if (x == NULL)
        return;
    if (x->started) {
        mutex_lock(&x->m);
        x->quit = 1;
        cond_signal(&x->c);
        mutex_unlock(&x->m);
        thread_join(x->thread);
    }
    world_free(x->w);
    result_free(x->made);
    result_free(x->got_made);
    cond_destroy(&x->c);
    mutex_destroy(&x->m);
    free(x);
}

void nvi_open(nvi *x, const char *path)
{
    char copy[FL_PATH];
    gw_copy(copy, sizeof copy, path); /* it can be x->path */
    gw_copy(x->path, sizeof x->path, copy);
    x->why[0] = '\0';
    x->percent = 0;
    x->answered = x->make.no; /* the window alone writes make.no */
    if (!x->started)
        x->started = thread_start(&x->thread, work, x) == 0;
    if (!x->started) {
        x->state = NVI_FAILED;
        x->about.at[0] = '\0';
        say(x->why, T(gui_navimport_why_no_memory));
        return;
    }
    x->state = NVI_READING;
    mutex_lock(&x->m);
    x->open.no++;
    gw_copy(x->open.path, sizeof x->open.path, copy);
    x->stale = 0;
    cond_signal(&x->c);
    mutex_unlock(&x->m);
}

void nvi_stop(nvi *x)
{
    if (x->state != NVI_READING)
        return;
    x->state = NVI_NONE;
    mutex_lock(&x->m);
    x->open.no++; /* the thread sees that by the next piece */
    x->open.path[0] = '\0';
    cond_signal(&x->c);
    mutex_unlock(&x->m);
}

void nvi_hold(nvi *x, int on)
{
    mutex_lock(&x->m);
    x->held = on;
    cond_signal(&x->c);
    mutex_unlock(&x->m);
}

/* Both ends of each runway, as the window's airport has them. */
static void own_runways(make_order *o, const sbx_apt *a)
{
    size_t i;
    int e;
    o->nown = 0;
    if (a == NULL || !same_text(a->icao, strlen(a->icao), o->icao))
        return;
    o->elev_ft = a->field_ft;
    for (i = 0; i < a->ns; i++) {
        const sbx_surface *s = &a->s[i];
        if (s->kind != SBX_RUNWAY || s->npt < 2)
            continue;
        for (e = 0; e < 2 && o->nown < OWN_MAX; e++) {
            own_end *w = &o->own[o->nown];
            sbx_pt from = s->pt[e == 0 ? 0 : s->npt - 1u], to = s->pt[e == 0 ? s->npt - 1u : 0];
            if (navc_runway(slice_cstr(e == 0 ? s->name : s->name2), w->id) != 1)
                continue;
            w->displaced_ft = s->have_displaced && s->displaced_ft[e] > 0 ? (double)s->displaced_ft[e] : 0.0;
            w->at = w->displaced_ft > 0 ? sbx_offset(from, sbx_bearing(from, to), w->displaced_ft / FT_PER_NM) : from;
            o->nown++;
        }
    }
}

void nvi_make(nvi *x, const sbx_apt *own)
{
    char name[8] = "";
    if (x->state != NVI_READY || !x->started || nvi_busy(x))
        return;
    if (own != NULL)
        gw_copy(name, sizeof name, own->icao);
    gw_upper(name);
    x->percent = 0;
    mutex_lock(&x->m);
    x->make.no++;
    x->fed = 0;
    gw_copy(x->make.icao, sizeof x->make.icao, name);
    own_runways(&x->make, own);
    cond_signal(&x->c);
    mutex_unlock(&x->m);
}

int nvi_poll(nvi *x)
{
    int changed = 0, stale = 0, percent;
    if (!x->started)
        return 0;
    mutex_lock(&x->m);
    if (x->state == NVI_READING || x->answered != x->make.no) {
        percent = x->all > 0 ? (int)(x->fed * 100u / x->all) : 0;
        percent = percent > 100 ? 100 : percent;
        changed = percent != x->percent;
        x->percent = percent;
        if (x->state == NVI_READING && x->opened == x->open.no) {
            x->state = x->got ? NVI_READY : NVI_FAILED;
            x->about = x->got_about;
            say(x->why, x->got_why);
            changed = 1;
        }
    }
    if (x->made_no == x->make.no && x->answered != x->make.no) {
        x->answered = x->make.no;
        result_free(x->made);
        x->made = x->got_made;
        x->got_made = NULL;
        if (x->made != NULL)
            x->made->gen = ++x->gen;
        if (x->made != NULL && x->made->nav != NULL && x->state == NVI_READY)
            x->state = NVI_NONE;
        stale = x->stale;
        changed = 1;
    }
    mutex_unlock(&x->m);
    if (stale)
        nvi_open(x, x->path);
    return changed;
}

int nvi_state(const nvi *x) { return x->state; }
int nvi_percent(const nvi *x) { return x->percent; }
const char *nvi_path(const nvi *x) { return x->path; }
const char *nvi_why(const nvi *x) { return x->why; }
const char *nvi_beside(const nvi *x) { return x->state == NVI_FAILED ? x->about.at : ""; }
const nvi_about *nvi_get_about(const nvi *x) { return x->state == NVI_READY ? &x->about : NULL; }
int nvi_busy(const nvi *x) { return x->answered != x->make.no; }
const nvi_result *nvi_made(const nvi *x) { return x->made; }

int nvi_take(nvi *x, const sbx_nav **nav, buf *file)
{
    if (x->made == NULL || x->made->nav == NULL)
        return -1;
    if (nav != NULL) {
        *nav = x->made->nav;
        x->made->nav = NULL;
    }
    if (file != NULL) {
        *file = x->made->file;
        buf_init(&x->made->file, SBX_NAV_FILE_MAX);
    }
    result_free(x->made);
    x->made = NULL;
    return 0;
}
