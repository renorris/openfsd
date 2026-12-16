/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's updates: checks, downloads, install (updater.h). */
#include "gui/updater.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/buf.h"
#include "core/log.h"
#include "core/slice.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "gui/platform.h"
#include "gui/update_key.h"

#ifndef OPENFSD_UPDATE_REPO
#define OPENFSD_UPDATE_REPO "renorris/openfsd"
#endif

#define FIRST_CHECK_S 20.0
#define CHECK_EVERY_S (6.0 * 3600.0)
#define RETRY_S 3600.0
#define LIST_MAX ((size_t)16 << 20)
#define DOWNLOAD_MAX ((uint64_t)512 << 20)
#define PATH_CAP 1024u

/* steps of the machine; the view's state follows from them */
enum { S_OFF, S_IDLE, S_LIST, S_MANIFEST, S_DOWNLOAD, S_UNPACK, S_READY, S_FAILED };
/* how this build is installed */
enum { K_EXE, K_APP };

struct gupd {
    int step;
    int channel;
    char version[GUP_VERSION_MAX];
    char skip[GUP_VERSION_MAX];
    const char *platform;
    int kind;
    char self[PATH_CAP];   /* the running binary */
    char target[PATH_CAP]; /* what an update replaces: the binary, or the .app */
    char staged[PATH_CAP]; /* the new binary or .app once it is checked */
    char dl[PATH_CAP];     /* where the download goes */
    char unpack[PATH_CAP]; /* macOS: the directory the .app is unpacked into */
    char dir[PATH_CAP];    /* work directory: lists, manifests, curl's messages */
    char base[256];        /* test override: http(s)://host:port serving /releases and /download/TAG/NAME */
    uint8_t key[32];
    plat_proc *proc;
    double next_check, now;
    char tag[GUP_VERSION_MAX];
    gup_manifest man;
    char why[200];
    unsigned serial;
};

const char *gupd_platform(void)
{
#if defined(__APPLE__)
    return "macos";
#elif defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
    return "windows-x86_64";
#elif defined(__linux__) && defined(__x86_64__)
    return "linux-x86_64";
#elif defined(__linux__) && defined(__aarch64__)
    return "linux-aarch64";
#else
    return NULL;
#endif
}

#ifdef _WIN32
#define SEP "\\"
#else
#define SEP "/"
#endif

static int join(char *out, size_t cap, const char *a, const char *b, const char *c)
{
    int n = snprintf(out, cap, "%s%s%s", a, b, c);
    return n < 0 || (size_t)n >= cap ? -1 : 0;
}

static void set_step(gupd *u, int step)
{
    u->step = step;
    u->serial++;
}

static void fail(gupd *u, const char *why)
{
    snprintf(u->why, sizeof u->why, "%s", why);
    log_msg(LOG_WARN, "client: update to %s: %s", u->tag, why);
    set_step(u, S_FAILED);
}

/* A check that did not work: say so in the log only, and try later. */
static void check_failed(gupd *u, const char *what)
{
    log_msg(LOG_INFO, "client: update check: %s; trying again in an hour", what);
    u->next_check = u->now + RETRY_S;
    set_step(u, S_IDLE);
}

/* The first line curl wrote to stderr, for the log. */
static void curl_error(const gupd *u, char *out, size_t cap)
{
    char p[PATH_CAP];
    FILE *f;
    out[0] = '\0';
    if (join(p, sizeof p, u->dir, SEP, "curl.err") != 0 || (f = plat_fopen(p, "rb")) == NULL)
        return;
    if (fgets(out, (int)cap, f) == NULL)
        out[0] = '\0';
    fclose(f);
    out[strcspn(out, "\r\n")] = '\0';
}

static int read_file(const char *path, size_t max, buf *out)
{
    FILE *f = plat_fopen(path, "rb");
    char tmp[16384];
    size_t n;
    if (f == NULL)
        return -1;
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) {
        if (out->len + n > max) {
            fclose(f);
            return -1;
        }
        buf_put(out, tmp, n);
    }
    fclose(f);
    return out->err ? -1 : 0;
}

/* curl -fsSL ... -o file url [-o file url]: the pairs end at NULL. */
static int curl(gupd *u, long max_time, const char *const *pairs)
{
    const char *argv[32];
    char tmo[24], maxsz[24], err[PATH_CAP];
    size_t n = 0, i;
    snprintf(tmo, sizeof tmo, "%ld", max_time);
    snprintf(maxsz, sizeof maxsz, "%llu", (unsigned long long)DOWNLOAD_MAX);
    if (join(err, sizeof err, u->dir, SEP, "curl.err") != 0)
        return -1;
    argv[n++] = plat_curl();
    argv[n++] = "-fsSL";
    argv[n++] = "--proto";
    argv[n++] = u->base[0] ? "=http,https" : "=https";
    argv[n++] = "--proto-redir";
    argv[n++] = u->base[0] ? "=http,https" : "=https";
    argv[n++] = "--connect-timeout";
    argv[n++] = "15";
    argv[n++] = "--max-time";
    argv[n++] = tmo;
    argv[n++] = "--max-filesize";
    argv[n++] = maxsz;
    argv[n++] = "-A";
    argv[n++] = "openfsd-client";
    for (i = 0; pairs[i] != NULL && pairs[i + 1] != NULL && n + 4 < sizeof argv / sizeof argv[0]; i += 2) {
        argv[n++] = "-o";
        argv[n++] = pairs[i];
        argv[n++] = pairs[i + 1];
    }
    argv[n] = NULL;
    u->proc = plat_spawn(argv, NULL, err);
    return u->proc != NULL ? 0 : -1;
}

static void release_url(const gupd *u, const char *name, char *out, size_t cap)
{
    if (u->base[0])
        snprintf(out, cap, "%s/download/%s/%s", u->base, u->tag, name);
    else
        snprintf(out, cap, "https://github.com/" OPENFSD_UPDATE_REPO "/releases/download/%s/%s", u->tag, name);
}

void gupd_page_url(const gupd *u, char *out, size_t cap)
{
    if (u->tag[0])
        snprintf(out, cap, "https://github.com/" OPENFSD_UPDATE_REPO "/releases/tag/%s", u->tag);
    else
        snprintf(out, cap, "https://github.com/" OPENFSD_UPDATE_REPO "/releases");
}

/* ---- the steps ------------------------------------------------------------------ */

static void start_check(gupd *u)
{
    char list[PATH_CAP], url[512];
    const char *pairs[3];
    if (join(list, sizeof list, u->dir, SEP, "releases.json") != 0)
        return;
    if (u->base[0])
        snprintf(url, sizeof url, "%s/releases", u->base);
    else
        snprintf(url, sizeof url, "https://api.github.com/repos/" OPENFSD_UPDATE_REPO "/releases?per_page=50");
    pairs[0] = list;
    pairs[1] = url;
    pairs[2] = NULL;
    if (curl(u, 60, pairs) != 0) {
        check_failed(u, "cannot run curl");
        return;
    }
    set_step(u, S_LIST);
}

static void listed(gupd *u)
{
    char list[PATH_CAP], mpath[PATH_CAP], spath[PATH_CAP], mname[GUP_NAME_MAX], sname[GUP_NAME_MAX];
    char murl[512], surl[512];
    const char *pairs[5];
    buf b;
    int r;
    buf_init(&b, LIST_MAX);
    if (join(list, sizeof list, u->dir, SEP, "releases.json") != 0 || read_file(list, LIST_MAX, &b) != 0) {
        buf_free(&b);
        check_failed(u, "cannot read the release list");
        return;
    }
    r = gup_pick(slice_make(b.p, b.len), u->channel, u->version, u->skip, u->platform, u->tag);
    buf_free(&b);
    (void)plat_remove(list);
    if (r < 0) {
        check_failed(u, "GitHub's answer is not a release list");
        return;
    }
    if (r == 0) {
        log_msg(LOG_INFO, "client: openfsd client %s is the newest on the %s channel", u->version,
                gup_channel_name(u->channel));
        u->next_check = u->now + CHECK_EVERY_S;
        set_step(u, S_IDLE);
        return;
    }
    log_msg(LOG_INFO, "client: openfsd client %s is out", u->tag);
    if (gup_manifest_names(u->platform, mname, sname) != 0 || join(mpath, sizeof mpath, u->dir, SEP, mname) != 0 ||
        join(spath, sizeof spath, u->dir, SEP, sname) != 0) {
        check_failed(u, "bad paths");
        return;
    }
    release_url(u, mname, murl, sizeof murl);
    release_url(u, sname, surl, sizeof surl);
    pairs[0] = mpath;
    pairs[1] = murl;
    pairs[2] = spath;
    pairs[3] = surl;
    pairs[4] = NULL;
    if (curl(u, 60, pairs) != 0) {
        check_failed(u, "cannot run curl");
        return;
    }
    set_step(u, S_MANIFEST);
}

static int file_matches(const char *path, const gup_manifest *m)
{
    FILE *f;
    sha256_ctx c;
    unsigned char h[32], tmp[65536];
    uint64_t size = 0, total = 0;
    size_t n;
    if (!plat_exists(path, &size) || size != m->size || (f = plat_fopen(path, "rb")) == NULL)
        return 0;
    sha256_init(&c);
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) {
        sha256_update(&c, tmp, n);
        total += n;
    }
    fclose(f);
    sha256_final(&c, h);
    return total == m->size && crypto_ct_equal(h, m->sha256, 32);
}

static void downloaded(gupd *u);

static void start_download(gupd *u)
{
    char url[512];
    const char *pairs[3];
    FILE *f;
    int bad = u->kind == K_EXE ? join(u->dl, sizeof u->dl, u->self, ".new", "")
                               : join(u->dl, sizeof u->dl, u->dir, SEP, u->man.name);
    if (bad) {
        fail(u, "the path is too long");
        return;
    }
    if (file_matches(u->dl, &u->man)) { /* downloaded before (a check since) */
        downloaded(u);
        return;
    }
    /* Can the new build be put where this one is? Say so now, not after the download. */
    f = plat_fopen(u->dl, "wb");
    if (f == NULL) {
        fail(u, "no permission to replace the app");
        return;
    }
    fclose(f);
    release_url(u, u->man.name, url, sizeof url);
    pairs[0] = u->dl;
    pairs[1] = url;
    pairs[2] = NULL;
    if (curl(u, 900, pairs) != 0) {
        fail(u, "cannot run curl");
        return;
    }
    set_step(u, S_DOWNLOAD);
}

static void manifest_fetched(gupd *u)
{
    char mpath[PATH_CAP], spath[PATH_CAP], mname[GUP_NAME_MAX], sname[GUP_NAME_MAX], why[160];
    buf m, s;
    int ok;
    buf_init(&m, GUP_MANIFEST_MAX);
    buf_init(&s, 1024);
    ok = gup_manifest_names(u->platform, mname, sname) == 0 && join(mpath, sizeof mpath, u->dir, SEP, mname) == 0 &&
         join(spath, sizeof spath, u->dir, SEP, sname) == 0 && read_file(mpath, GUP_MANIFEST_MAX, &m) == 0 &&
         read_file(spath, 1024, &s) == 0;
    if (ok && gup_manifest_read(slice_make(m.p, m.len), slice_make(s.p, s.len), u->key, u->platform, &u->man, why,
                                sizeof why) != 0) {
        log_msg(LOG_ERROR, "client: the manifest of openfsd client %s fails its check (%s): not updating", u->tag,
                why);
        ok = 0;
    } else if (ok && strcmp(u->man.version, u->tag) != 0) {
        log_msg(LOG_ERROR, "client: the manifest of %s names %s: not updating", u->tag, u->man.version);
        ok = 0;
    } else if (ok && (u->man.size == 0 || u->man.size > DOWNLOAD_MAX)) {
        ok = 0;
    }
    buf_free(&m);
    buf_free(&s);
    (void)plat_remove(mpath);
    (void)plat_remove(spath);
    if (!ok) {
        u->next_check = u->now + CHECK_EVERY_S;
        u->tag[0] = '\0';
        set_step(u, S_IDLE);
        return;
    }
    start_download(u);
}

static void downloaded(gupd *u)
{
    if (!file_matches(u->dl, &u->man)) {
        (void)plat_remove(u->dl);
        fail(u, "the download was damaged"); /* not what the signed manifest names */
        return;
    }
    if (u->kind == K_EXE) {
        (void)plat_make_exec(u->dl);
        memcpy(u->staged, u->dl, sizeof u->staged);
        log_msg(LOG_INFO, "client: openfsd client %s is ready: it starts next time", u->tag);
        set_step(u, S_READY);
        return;
    }
    {
        /* macOS: unpack the .app beside the running one (same volume: the swap is a rename) */
        const char *argv[] = {"/bin/sh", "-c", "rm -rf \"$1\" && mkdir -p \"$1\" && /usr/bin/ditto -x -k \"$2\" \"$1\"",
                              "sh", u->unpack, u->dl, NULL};
        u->proc = plat_spawn(argv, NULL, NULL);
        if (u->proc == NULL) {
            fail(u, "cannot unpack the download");
            return;
        }
        set_step(u, S_UNPACK);
    }
}

static void unpacked(gupd *u, int code)
{
    char bin[PATH_CAP];
    if (code != 0 || join(u->staged, sizeof u->staged, u->unpack, SEP, "openfsd-client.app") != 0 ||
        join(bin, sizeof bin, u->staged, "/Contents/MacOS/openfsd-client", "") != 0 || !plat_exists(bin, NULL)) {
        fail(u, "no permission to replace the app");
        return;
    }
    (void)plat_remove(u->dl);
    log_msg(LOG_INFO, "client: openfsd client %s is ready: it starts next time", u->tag);
    set_step(u, S_READY);
}

void gupd_step(gupd *u, double now)
{
    int code;
    u->now = now;
    if (u->next_check < 0.0)
        u->next_check = now + FIRST_CHECK_S;
    if (u->step == S_IDLE && now >= u->next_check) {
        start_check(u);
        return;
    }
    if (u->proc == NULL)
        return;
    if (plat_poll(u->proc, &code) == 0) {
        if (u->step == S_DOWNLOAD)
            u->serial++; /* progress */
        return;
    }
    u->proc = NULL;
    if (u->step == S_UNPACK) {
        unpacked(u, code);
        return;
    }
    if (code != 0) {
        char e[160], line[200];
        curl_error(u, e, sizeof e);
        snprintf(line, sizeof line, "download failed%s%s", e[0] ? ": " : "", e);
        if (u->step == S_DOWNLOAD) {
            /* the network, most likely: no banner, just try again later */
            (void)plat_remove(u->dl);
            u->tag[0] = '\0';
        }
        check_failed(u, line);
        return;
    }
    switch (u->step) {
    case S_LIST:
        listed(u);
        break;
    case S_MANIFEST:
        manifest_fetched(u);
        break;
    case S_DOWNLOAD:
        downloaded(u);
        break;
    default:
        break;
    }
}

int gupd_busy(const gupd *u) { return u->proc != NULL || u->step == S_DOWNLOAD; }

void gupd_view_get(const gupd *u, gupd_view *v)
{
    memset(v, 0, sizeof *v);
    v->serial = u->serial;
    v->percent = -1;
    switch (u->step) {
    case S_OFF:
        v->state = GUPD_OFF;
        break;
    case S_LIST:
    case S_MANIFEST:
        v->state = GUPD_CHECKING;
        break;
    case S_DOWNLOAD:
    case S_UNPACK:
        v->state = GUPD_DOWNLOADING;
        if (u->step == S_DOWNLOAD) {
            uint64_t got = 0;
            if (plat_exists(u->dl, &got) && u->man.size > 0)
                v->percent = (int)(got >= u->man.size ? 100 : got * 100 / u->man.size);
        } else {
            v->percent = 100;
        }
        break;
    case S_READY:
        v->state = GUPD_READY;
        break;
    case S_FAILED:
        v->state = GUPD_FAILED;
        memcpy(v->why, u->why, sizeof v->why);
        break;
    default:
        v->state = GUPD_IDLE;
        break;
    }
    if (v->state >= GUPD_DOWNLOADING)
        memcpy(v->version, u->tag, sizeof v->version);
}

static void remove_tree(const char *path)
{
#ifndef _WIN32
    const char *argv[] = {"/bin/rm", "-rf", path, NULL};
    if (plat_exists(path, NULL))
        (void)plat_detach(argv);
#else
    (void)path;
#endif
}

void gupd_skip(gupd *u)
{
    if (u->proc != NULL) {
        plat_kill(u->proc);
        u->proc = NULL;
    }
    if (u->dl[0])
        (void)plat_remove(u->dl);
    if (u->kind == K_APP)
        remove_tree(u->unpack);
    memcpy(u->skip, u->tag, sizeof u->skip);
    u->tag[0] = u->dl[0] = u->staged[0] = '\0';
    u->next_check = u->now + CHECK_EVERY_S;
    set_step(u, S_IDLE);
}

static int install_files(gupd *u, char *why, size_t cap)
{
    char old[PATH_CAP];
    if (u->step != S_READY) {
        snprintf(why, cap, "no update is ready");
        return -1;
    }
    if (join(old, sizeof old, u->target, ".old", "") != 0) {
        snprintf(why, cap, "the path is too long");
        return -1;
    }
#ifdef _WIN32
    /* A running .exe may be renamed but not replaced: move it aside first
     * (removed at the next start). */
    (void)plat_remove(old);
    if (plat_rename(u->target, old) != 0) {
        snprintf(why, cap, "cannot move the old version aside");
        return -1;
    }
#else
    if (u->kind == K_APP) {
        if (plat_exists(old, NULL)) {
            snprintf(why, cap, "an earlier update is being tidied up: try again");
            remove_tree(old);
            return -1;
        }
        if (plat_rename(u->target, old) != 0) {
            snprintf(why, cap, "cannot move the old version aside");
            return -1;
        }
    }
#endif
    if (plat_rename(u->staged, u->target) != 0) {
#ifdef _WIN32
        (void)plat_rename(old, u->target);
#else
        if (u->kind == K_APP)
            (void)plat_rename(old, u->target);
#endif
        snprintf(why, cap, "cannot put the new version in place");
        return -1;
    }
    if (u->kind == K_APP) {
        remove_tree(old);
        remove_tree(u->unpack);
    }
    log_msg(LOG_INFO, "client: installed openfsd client %s", u->tag);
    set_step(u, S_IDLE);
    u->next_check = u->now + CHECK_EVERY_S;
    return 0;
}

int gupd_install(gupd *u, char *why, size_t cap)
{
    if (install_files(u, why, cap) == 0)
        return 0;
    if (u->step == S_READY)
        fail(u, why); /* the banner says why; the running build is untouched */
    return -1;
}

int gupd_relaunch(gupd *u)
{
    if (u->kind == K_APP) {
        const char *argv[] = {"/usr/bin/open", "-n", u->target, NULL};
        return plat_detach(argv);
    } else {
        const char *argv[] = {u->target, NULL};
        return plat_detach(argv);
    }
}

/* ---- setup ---------------------------------------------------------------------- */

static int ends_with(const char *s, const char *suffix)
{
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && strcmp(s + a - b, suffix) == 0;
}

/* Where the running build lives: a macOS .app, or a plain binary. */
static int locate(gupd *u)
{
    char *p;
    if (plat_self_path(u->self, sizeof u->self) != 0)
        return -1;
    memcpy(u->target, u->self, sizeof u->target);
    u->kind = K_EXE;
#ifdef __APPLE__
    p = strstr(u->target, ".app/Contents/MacOS/");
    if (p == NULL)
        return -1; /* macOS builds are published as an app */
    p[4] = '\0';
    u->kind = K_APP;
    {
        char parent[PATH_CAP];
        char *slash;
        memcpy(parent, u->target, sizeof parent);
        slash = strrchr(parent, '/');
        if (slash == NULL)
            return -1;
        *slash = '\0';
        if (join(u->unpack, sizeof u->unpack, parent, "/.openfsd-client-update", "") != 0)
            return -1;
    }
#else
    (void)p;
#endif
    return 0;
}

/* What an earlier update left behind. */
static void tidy(gupd *u)
{
    char old[PATH_CAP], fresh[PATH_CAP];
    if (join(old, sizeof old, u->target, ".old", "") != 0)
        return;
    if (u->kind == K_APP) {
        remove_tree(old);
        remove_tree(u->unpack);
        return;
    }
    if (plat_exists(old, NULL) && plat_remove(old) != 0)
        log_msg(LOG_INFO, "client: cannot remove %s yet", old);
    if (join(fresh, sizeof fresh, u->self, ".new", "") == 0 && plat_exists(fresh, NULL))
        (void)plat_remove(fresh);
}

static int default_channel(const char *version)
{
    if (gup_is_dev(version))
        return GUP_DEV;
    return strchr(version, '-') != NULL ? GUP_BETA : GUP_STABLE;
}

gupd *gupd_new(const gupd_config *c)
{
    gupd *u;
    const char *test = getenv("OPENFSD_CLIENT_UPDATE_URL");
    if (!gup_is_version(c->version)) {
        log_msg(LOG_INFO, "client: %s is not a release build: no updates", c->version);
        return NULL;
    }
    if (gupd_platform() == NULL || c->work_dir == NULL || c->work_dir[0] == '\0')
        return NULL;
    u = calloc(1, sizeof *u);
    if (u == NULL)
        return NULL;
    u->platform = gupd_platform();
    u->channel = c->channel >= 0 ? c->channel : default_channel(c->version);
    snprintf(u->version, sizeof u->version, "%s", c->version);
    if (c->skip != NULL)
        snprintf(u->skip, sizeof u->skip, "%s", c->skip);
    memcpy(u->key, gup_release_key, sizeof u->key);
    if (test != NULL && test[0] != '\0') {
        /* tests: a local release server and its own key */
        const char *k = getenv("OPENFSD_CLIENT_UPDATE_KEY");
        snprintf(u->base, sizeof u->base, "%s", test);
        if (k == NULL || base64_decode(slice_cstr(k), u->key, sizeof u->key) != 32) {
            free(u);
            return NULL;
        }
    }
    if (join(u->dir, sizeof u->dir, c->work_dir, SEP, "update") != 0 || plat_mkdir(c->work_dir) != 0 ||
        plat_mkdir(u->dir) != 0 || locate(u) != 0) {
        log_msg(LOG_INFO, "client: updates are off (cannot find where openfsd client is installed)");
        free(u);
        return NULL;
    }
    if (ends_with(u->self, ".new"))
        u->self[strlen(u->self) - 4] = '\0';
    tidy(u);
    u->step = S_IDLE;
    u->next_check = -1.0; /* set on the first step */
    return u;
}

void gupd_free(gupd *u)
{
    if (u == NULL)
        return;
    if (u->proc != NULL) {
        plat_kill(u->proc);
        if (u->step == S_DOWNLOAD)
            (void)plat_remove(u->dl); /* a part */
    }
    free(u);
}
