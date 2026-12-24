/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's updates and adapters: checks, downloads, installs (updater.h). */
#include "gui/updater.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/buf.h"
#include "core/log.h"
#include "core/slice.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "gui/adapters.h"
#include "gui/platform.h"
#include "gui/unzip.h"
#include "gui/update_key.h"

#ifndef OPENFSD_UPDATE_REPO
#define OPENFSD_UPDATE_REPO "renorris/openfsd"
#endif

#define FIRST_CHECK_S 20.0
#define CHECK_EVERY_S (6.0 * 3600.0)
#define RETRY_S 3600.0
#define LIST_MAX ((size_t)16 << 20)
#define DOWNLOAD_MAX ((uint64_t)512 << 20)
#define ZIP_MAX ((size_t)256 << 20)
#define PATH_CAP 1024u

/* steps of the machine; the view's state follows from them */
enum { S_OFF, S_IDLE, S_LIST, S_MANIFEST, S_DOWNLOAD, S_UNPACK, S_AD_DOWNLOAD, S_READY, S_FAILED };
/* what the machine is doing: the release check and client update, or an
 * adapter install the user asked for */
enum { J_CLIENT, J_ADAPTER };
/* how this build is installed */
enum { K_EXE, K_APP };

struct gupd {
    int step, job;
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
    char adroot[PATH_CAP]; /* <client's directory>/adapters */
    char base[256];        /* test override: http(s)://host:port serving /releases and /download/TAG/NAME */
    uint8_t key[32];
    plat_proc *proc;
    double next_check, now;
    char tag[GUP_VERSION_MAX];
    gup_manifest man;
    char why[200];
    char note[160];
    unsigned serial;
    /* adapters: a client update's queue (installed adapters of the new
     * release), those unpacked for it, and the one downloading now */
    char ad_queue[GUP_ADAPTERS][GUP_ADAPTER_ID_MAX];
    size_t ad_n, ad_i;
    char ad_staged[GUP_ADAPTERS][GUP_ADAPTER_ID_MAX];
    size_t ad_staged_n;
    char ad_id[GUP_ADAPTER_ID_MAX];
    gup_file ad_file;
    char ad_dl[PATH_CAP];
    /* by gad index: the last outcome of each adapter's work */
    int ad_state[GUP_ADAPTERS];
    char ad_why[GUP_ADAPTERS][160];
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

static void set_note(gupd *u, const char *note)
{
    snprintf(u->note, sizeof u->note, "%s", note);
    u->serial++;
}

static void fail(gupd *u, const char *why)
{
    snprintf(u->why, sizeof u->why, "%s", why);
    log_msg(LOG_WARN, "client: update to %s: %s", u->tag, why);
    set_note(u, "The last update could not be installed.");
    set_step(u, S_FAILED);
}

/* A check that did not work: say so in the log only, and try later. */
static void check_failed(gupd *u, const char *what)
{
    log_msg(LOG_INFO, "client: update check: %s; trying again in an hour", what);
    u->next_check = u->now + RETRY_S;
    set_note(u, "Could not reach GitHub to look for updates; trying again in an hour.");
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

static int file_matches(const char *path, const uint8_t sha[32], uint64_t want)
{
    FILE *f;
    sha256_ctx c;
    unsigned char h[32], tmp[65536];
    uint64_t size = 0, total = 0;
    size_t n;
    if (!plat_exists(path, &size) || size != want || (f = plat_fopen(path, "rb")) == NULL)
        return 0;
    sha256_init(&c);
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) {
        sha256_update(&c, tmp, n);
        total += n;
    }
    fclose(f);
    sha256_final(&c, h);
    return total == want && crypto_ct_equal(h, sha, 32);
}

/* ---- adapters on disk ------------------------------------------------------------ */

/* <client's directory>/adapters, from the running binary's path. */
const char *gupd_adapter_runner(void)
{
#ifdef _WIN32
    return NULL;
#else
    const char *w = getenv("OPENFSD_CLIENT_WINE");
    return w != NULL && w[0] ? w : NULL;
#endif
}

static int adapters_root(char *out, size_t cap)
{
    char self[PATH_CAP];
    char *a, *b;
    const char *env = getenv("OPENFSD_CLIENT_ADAPTERS");
    if (env != NULL && env[0])
        return join(out, cap, env, "", "");
    if (plat_self_path(self, sizeof self) != 0)
        return -1;
    a = strrchr(self, '/');
    b = strrchr(self, '\\');
    if (b != NULL && (a == NULL || b > a))
        a = b;
    if (a == NULL)
        return -1;
    *a = '\0';
    return join(out, cap, self, SEP, "adapters");
}

static int ad_path(const char *root, const char *id, const char *leaf, char *out, size_t cap)
{
    char d[PATH_CAP];
    if (join(d, sizeof d, root, SEP, id) != 0)
        return -1;
    return leaf != NULL ? join(out, cap, d, SEP, leaf) : join(out, cap, d, "", "");
}

/* The version in adapters/<id>/<which> ("current" or "previous"): 0, or -1 and "". */
static int ad_version(const char *root, const char *id, const char *which, char out[GUP_VERSION_MAX])
{
    char p[PATH_CAP], z[GUP_VERSION_MAX + 4];
    FILE *f;
    size_t n;
    out[0] = '\0';
    if (ad_path(root, id, which, p, sizeof p) != 0 || (f = plat_fopen(p, "rb")) == NULL)
        return -1;
    n = fread(z, 1, sizeof z - 1u, f);
    fclose(f);
    z[n] = '\0';
    z[strcspn(z, " \t\r\n")] = '\0';
    if (!gup_is_version(z))
        return -1;
    memcpy(out, z, strlen(z) + 1u);
    return 0;
}

static int ad_set_version(const char *root, const char *id, const char *which, const char *ver)
{
    char p[PATH_CAP], tmp[PATH_CAP];
    FILE *f;
    int bad;
    if (ad_path(root, id, which, p, sizeof p) != 0 || join(tmp, sizeof tmp, p, ".new", "") != 0 ||
        (f = plat_fopen(tmp, "wb")) == NULL)
        return -1;
    bad = fputs(ver, f) < 0 || fputc('\n', f) == EOF;
    bad |= fclose(f) != 0;
    if (bad || plat_rename(tmp, p) != 0) {
        (void)plat_remove(tmp);
        return -1;
    }
    return 0;
}

/* mkdir -p, as far as path's parents need */
static int mkdirs(const char *path)
{
    char p[PATH_CAP];
    size_t i, n = strlen(path);
    if (n == 0 || n >= sizeof p)
        return -1;
    memcpy(p, path, n + 1u);
    for (i = 1; i < n; i++) {
        if (p[i] == '/' || p[i] == '\\') {
            char c = p[i];
            if (p[i - 1u] == ':') /* C:\ */
                continue;
            p[i] = '\0';
            (void)plat_mkdir(p);
            p[i] = c;
        }
    }
    return plat_mkdir(p);
}

/* Unpack a stored zip (unzip.h) into dest. 0, or -1 with why set. */
static int unpack_zip(const char *zip, const char *dest, const char **why)
{
    buf b;
    size_t off = 0;
    guz_entry e;
    int r = 0, bad = 0;
    buf_init(&b, ZIP_MAX);
    if (read_file(zip, ZIP_MAX, &b) != 0) {
        buf_free(&b);
        *why = "cannot read the download";
        return -1;
    }
    if (mkdirs(dest) != 0) {
        buf_free(&b);
        *why = "cannot create its folder beside the client";
        return -1;
    }
    while (!bad && (r = guz_next((const uint8_t *)b.p, b.len, &off, &e, why)) == 1) {
        char path[PATH_CAP], rel[GUZ_NAME_MAX];
        size_t i;
        FILE *f;
        memcpy(rel, e.name, sizeof rel);
        for (i = 0; rel[i]; i++)
            if (rel[i] == '/')
                rel[i] = SEP[0];
        if (e.dir && rel[0])
            rel[strlen(rel) - 1u] = '\0';
        if (join(path, sizeof path, dest, SEP, rel) != 0) {
            *why = "a path in the zip is too long";
            bad = 1;
            break;
        }
        if (e.dir) {
            if (mkdirs(path) != 0) {
                *why = "cannot create a folder";
                bad = 1;
            }
            continue;
        }
        {
            char parent[PATH_CAP];
            char *s;
            memcpy(parent, path, sizeof parent);
            s = strrchr(parent, SEP[0]);
            if (s != NULL) {
                *s = '\0';
                (void)mkdirs(parent);
            }
        }
        f = plat_fopen(path, "wb");
        if (f == NULL || (e.size > 0 && fwrite(e.data, 1, e.size, f) != e.size)) {
            *why = "cannot write a file (is the adapter running?)";
            bad = 1;
        }
        if (f != NULL && fclose(f) != 0) {
            *why = "cannot write a file";
            bad = 1;
        }
    }
    buf_free(&b);
    return bad || r < 0 ? -1 : 0;
}

static int ad_index(const char *id)
{
    size_t i;
    for (i = 0; i < gad_count() && i < GUP_ADAPTERS; i++)
        if (strcmp(gad_at(i)->id, id) == 0)
            return (int)i;
    return -1;
}

static int for_us(const gad_info *a)
{
    const char *p = gupd_platform();
    if (gupd_adapter_runner() != NULL && strcmp(a->platform, "windows-x86_64") == 0)
        return 1; /* through Wine */
    return p != NULL && strcmp(a->platform, p) == 0;
}

/* `ver` becomes the adapter's version in use; the one before is remembered
 * for removal at the next start. */
static int ad_commit(const char *root, const char *id, const char *ver)
{
    char cur[GUP_VERSION_MAX];
    if (ad_version(root, id, "current", cur) == 0 && strcmp(cur, ver) != 0)
        (void)ad_set_version(root, id, "previous", cur);
    return ad_set_version(root, id, "current", ver);
}

/* ---- the steps ------------------------------------------------------------------ */

static void start_check(gupd *u)
{
    char list[PATH_CAP], url[512];
    const char *pairs[3];
    u->job = J_CLIENT;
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

/* Fetch u->tag's manifest and signature. 0 or -1. */
static int start_manifest(gupd *u)
{
    char mpath[PATH_CAP], spath[PATH_CAP], mname[GUP_NAME_MAX], sname[GUP_NAME_MAX];
    char murl[512], surl[512];
    const char *pairs[5];
    if (gup_manifest_names(u->platform, mname, sname) != 0 || join(mpath, sizeof mpath, u->dir, SEP, mname) != 0 ||
        join(spath, sizeof spath, u->dir, SEP, sname) != 0)
        return -1;
    release_url(u, mname, murl, sizeof murl);
    release_url(u, sname, surl, sizeof surl);
    pairs[0] = mpath;
    pairs[1] = murl;
    pairs[2] = spath;
    pairs[3] = surl;
    pairs[4] = NULL;
    if (curl(u, 60, pairs) != 0)
        return -1;
    set_step(u, S_MANIFEST);
    return 0;
}

static void listed(gupd *u)
{
    char list[PATH_CAP], note[160];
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
        snprintf(note, sizeof note, "Up to date: %s is the newest on the %s channel.", u->version,
                 gup_channel_name(u->channel));
        set_note(u, note);
        u->next_check = u->now + CHECK_EVERY_S;
        set_step(u, S_IDLE);
        return;
    }
    log_msg(LOG_INFO, "client: openfsd client %s is out", u->tag);
    if (start_manifest(u) != 0)
        check_failed(u, "cannot run curl");
}

static void ad_next(gupd *u);
static void ad_downloaded(gupd *u);

/* The adapter install the user asked for ends. */
static void ad_job_done(gupd *u, int ok, const char *why)
{
    int i = ad_index(u->ad_id);
    if (i >= 0) {
        u->ad_state[i] = ok ? GUPD_AD_INSTALLED : GUPD_AD_FAILED;
        snprintf(u->ad_why[i], sizeof u->ad_why[i], "%s", ok ? "" : why);
    }
    if (ok)
        log_msg(LOG_INFO, "client: installed the %s adapter %s", u->ad_id, u->tag);
    else
        log_msg(LOG_WARN, "client: cannot install the %s adapter: %s", u->ad_id, why);
    u->job = J_CLIENT;
    u->tag[0] = u->ad_id[0] = '\0';
    set_step(u, S_IDLE);
}

/* An adapter's download did not work out. */
static void ad_problem(gupd *u, const char *why)
{
    int i;
    if (u->job == J_ADAPTER) {
        ad_job_done(u, 0, why);
        return;
    }
    /* a client update: the adapter keeps its version; the client goes on */
    i = ad_index(u->ad_id);
    if (i >= 0) {
        u->ad_state[i] = GUPD_AD_FAILED;
        snprintf(u->ad_why[i], sizeof u->ad_why[i], "not updated to %s: %s", u->tag, why);
    }
    log_msg(LOG_WARN, "client: the %s adapter stays as it is (%s): %s", u->ad_id, u->tag, why);
    u->ad_i++;
    ad_next(u);
}

static void ad_start(gupd *u, const gup_file *f)
{
    char url[512];
    const char *pairs[3];
    u->ad_file = *f;
    if (join(u->ad_dl, sizeof u->ad_dl, u->dir, SEP, f->name) != 0) {
        ad_problem(u, "the path is too long");
        return;
    }
    if (file_matches(u->ad_dl, f->sha256, f->size)) {
        ad_downloaded(u);
        return;
    }
    release_url(u, f->name, url, sizeof url);
    pairs[0] = u->ad_dl;
    pairs[1] = url;
    pairs[2] = NULL;
    if (curl(u, 900, pairs) != 0) {
        ad_problem(u, "cannot run curl");
        return;
    }
    set_step(u, S_AD_DOWNLOAD);
}

/* The next installed adapter to bring along with a client update, or the
 * update is ready. */
static void ad_next(gupd *u)
{
    while (u->ad_i < u->ad_n) {
        const gup_adapter *a = gup_manifest_adapter(&u->man, u->ad_queue[u->ad_i]);
        if (a != NULL) {
            memcpy(u->ad_id, a->id, sizeof u->ad_id);
            ad_start(u, &a->file);
            return;
        }
        u->ad_i++;
    }
    u->ad_id[0] = '\0';
    log_msg(LOG_INFO, "client: openfsd client %s is ready: it starts next time", u->tag);
    set_step(u, S_READY);
}

/* The client's new build is downloaded and checked: now its adapters. */
static void client_ready(gupd *u)
{
    size_t i;
    char cur[GUP_VERSION_MAX];
    u->ad_n = u->ad_i = u->ad_staged_n = 0;
    for (i = 0; i < gad_count() && u->ad_n < GUP_ADAPTERS; i++) {
        const gad_info *a = gad_at(i);
        if (for_us(a) && ad_version(u->adroot, a->id, "current", cur) == 0 &&
            gup_manifest_adapter(&u->man, a->id) != NULL) {
            memcpy(u->ad_queue[u->ad_n], a->id, strlen(a->id) + 1u);
            u->ad_n++;
        }
    }
    ad_next(u);
}

static void ad_downloaded(gupd *u)
{
    char dest[PATH_CAP];
    const char *why = "";
    if (!file_matches(u->ad_dl, u->ad_file.sha256, u->ad_file.size)) {
        (void)plat_remove(u->ad_dl);
        ad_problem(u, "the download was damaged");
        return;
    }
    if (ad_path(u->adroot, u->ad_id, u->tag, dest, sizeof dest) != 0 || unpack_zip(u->ad_dl, dest, &why) != 0) {
        log_msg(LOG_WARN, "client: unpacking the %s adapter: %s", u->ad_id, why);
        ad_problem(u, why[0] ? why : "the path is too long");
        return;
    }
    (void)plat_remove(u->ad_dl);
    if (u->job == J_ADAPTER) {
        if (ad_commit(u->adroot, u->ad_id, u->tag) != 0) {
            ad_job_done(u, 0, "cannot write beside the client");
            return;
        }
        ad_job_done(u, 1, "");
        return;
    }
    memcpy(u->ad_staged[u->ad_staged_n], u->ad_id, sizeof u->ad_staged[0]);
    u->ad_staged_n++;
    u->ad_i++;
    ad_next(u);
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
    if (file_matches(u->dl, u->man.sha256, u->man.size)) { /* downloaded before (a check since) */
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
    if (u->job == J_ADAPTER) {
        const gup_adapter *a = ok ? gup_manifest_adapter(&u->man, u->ad_id) : NULL;
        if (!ok)
            ad_job_done(u, 0, "the release's manifest does not check out");
        else if (a == NULL)
            ad_job_done(u, 0, "this release has no such adapter for this computer");
        else
            ad_start(u, &a->file);
        return;
    }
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
    if (!file_matches(u->dl, u->man.sha256, u->man.size)) {
        (void)plat_remove(u->dl);
        fail(u, "the download was damaged"); /* not what the signed manifest names */
        return;
    }
    if (u->kind == K_EXE) {
        (void)plat_make_exec(u->dl);
        memcpy(u->staged, u->dl, sizeof u->staged);
        client_ready(u);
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
    client_ready(u);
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
        if (u->step == S_DOWNLOAD || u->step == S_AD_DOWNLOAD)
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
        if (u->step == S_AD_DOWNLOAD) {
            log_msg(LOG_WARN, "client: the %s adapter %s: %s", u->ad_id, u->tag, line);
            (void)plat_remove(u->ad_dl);
            ad_problem(u, "the download failed");
        } else if (u->job == J_ADAPTER) {
            log_msg(LOG_WARN, "client: the %s adapter %s: %s", u->ad_id, u->tag, line);
            ad_job_done(u, 0, "could not reach GitHub");
        } else {
            if (u->step == S_DOWNLOAD) {
                /* the network, most likely: no banner, just try again later */
                (void)plat_remove(u->dl);
                u->tag[0] = '\0';
            }
            check_failed(u, line);
        }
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
    case S_AD_DOWNLOAD:
        ad_downloaded(u);
        break;
    default:
        break;
    }
}

int gupd_busy(const gupd *u)
{
    return u->proc != NULL || u->step == S_DOWNLOAD || u->step == S_AD_DOWNLOAD;
}

static int percent_of(const char *path, uint64_t want)
{
    uint64_t got = 0;
    if (want == 0 || !plat_exists(path, &got))
        return -1;
    return (int)(got >= want ? 100 : got * 100 / want);
}

void gupd_view_get(const gupd *u, gupd_view *v)
{
    memset(v, 0, sizeof *v);
    v->serial = u->serial;
    v->percent = -1;
    memcpy(v->note, u->note, sizeof v->note);
    if (u->job == J_ADAPTER) {
        v->state = GUPD_IDLE; /* the launcher's updates page shows it */
        return;
    }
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
    case S_AD_DOWNLOAD:
        v->state = GUPD_DOWNLOADING;
        v->percent = u->step == S_DOWNLOAD      ? percent_of(u->dl, u->man.size)
                     : u->step == S_AD_DOWNLOAD ? percent_of(u->ad_dl, u->ad_file.size)
                                                : 100;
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
    if (plat_exists(path, NULL))
        (void)plat_remove_tree(path);
}

/* drop what a client update unpacked for adapters it will not install */
static void drop_staged(gupd *u)
{
    size_t i;
    char d[PATH_CAP];
    for (i = 0; i < u->ad_staged_n; i++)
        if (ad_path(u->adroot, u->ad_staged[i], u->tag, d, sizeof d) == 0)
            remove_tree(d);
    u->ad_staged_n = u->ad_n = u->ad_i = 0;
}

void gupd_skip(gupd *u)
{
    if (u->proc != NULL) {
        plat_kill(u->proc);
        u->proc = NULL;
    }
    if (u->dl[0])
        (void)plat_remove(u->dl);
    if (u->ad_dl[0])
        (void)plat_remove(u->ad_dl);
    if (u->kind == K_APP)
        remove_tree(u->unpack);
    drop_staged(u);
    memcpy(u->skip, u->tag, sizeof u->skip);
    u->tag[0] = u->dl[0] = u->staged[0] = u->ad_dl[0] = u->ad_id[0] = '\0';
    u->job = J_CLIENT;
    u->next_check = u->now + CHECK_EVERY_S;
    set_step(u, S_IDLE);
}

static int install_files(gupd *u, char *why, size_t cap)
{
    char old[PATH_CAP];
    size_t i;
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
    /* the adapters unpacked for this release take over too */
    for (i = 0; i < u->ad_staged_n; i++)
        if (ad_commit(u->adroot, u->ad_staged[i], u->tag) != 0)
            log_msg(LOG_WARN, "client: the %s adapter stays as it was (cannot write beside the client)",
                    u->ad_staged[i]);
    u->ad_staged_n = 0;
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

void gupd_check_now(gupd *u)
{
    if (u->step == S_FAILED) {
        u->tag[0] = '\0';
        set_step(u, S_IDLE);
    }
    if (u->step == S_IDLE && u->job == J_CLIENT) {
        u->next_check = u->now;
        set_note(u, "Looking for updates...");
    }
}

/* ---- adapters ---------------------------------------------------------------- */

size_t gupd_adapter_views(const gupd *u, gupd_adapter_view *out, size_t cap)
{
    char root[PATH_CAP];
    size_t i, n = 0;
    if (u != NULL)
        memcpy(root, u->adroot, sizeof root);
    else if (adapters_root(root, sizeof root) != 0)
        return 0;
    for (i = 0; i < gad_count() && i < GUP_ADAPTERS && n < cap; i++) {
        const gad_info *a = gad_at(i);
        gupd_adapter_view *v = &out[n];
        if (!for_us(a))
            continue;
        memset(v, 0, sizeof *v);
        v->id = a->id;
        v->title = a->title;
        v->about = a->about;
        v->percent = -1;
        (void)ad_version(root, a->id, "current", v->installed);
        v->state = v->installed[0] ? GUPD_AD_INSTALLED : GUPD_AD_NONE;
        if (u != NULL && strcmp(u->ad_id, a->id) == 0 &&
            ((u->job == J_ADAPTER && u->step != S_IDLE) || u->step == S_AD_DOWNLOAD)) {
            v->state = GUPD_AD_WORKING;
            if (u->step == S_AD_DOWNLOAD)
                v->percent = percent_of(u->ad_dl, u->ad_file.size);
        } else if (u != NULL && u->ad_state[i] == GUPD_AD_FAILED) {
            v->state = GUPD_AD_FAILED;
            memcpy(v->why, u->ad_why[i], sizeof v->why);
        }
        n++;
    }
    return n;
}

int gupd_adapter_install(gupd *u, const char *id, char *why, size_t cap)
{
    const gad_info *a = gad_find(id);
    int i = ad_index(id);
    if (a == NULL || i < 0 || !for_us(a)) {
        snprintf(why, cap, "there is no such adapter for this computer");
        return -1;
    }
    if (u->step == S_READY) {
        snprintf(why, cap, "restart the client first: its update is waiting");
        return -1;
    }
    if (u->step != S_IDLE && u->step != S_FAILED) {
        snprintf(why, cap, "the client is busy with an update: try again in a moment");
        return -1;
    }
    if (u->step == S_FAILED)
        set_step(u, S_IDLE);
    u->job = J_ADAPTER;
    memcpy(u->ad_id, a->id, strlen(a->id) + 1u);
    memcpy(u->tag, u->version, sizeof u->tag); /* the running client's own release */
    u->ad_state[i] = GUPD_AD_WORKING;
    u->ad_why[i][0] = '\0';
    log_msg(LOG_INFO, "client: installing the %s adapter %s", a->id, u->tag);
    if (start_manifest(u) != 0) {
        ad_job_done(u, 0, "cannot run curl");
        return -1;
    }
    return 0;
}

int gupd_adapter_remove(gupd *u, const char *id, char *why, size_t cap)
{
    char root[PATH_CAP], p[PATH_CAP];
    const gad_info *a = gad_find(id);
    if (a == NULL) {
        snprintf(why, cap, "there is no such adapter");
        return -1;
    }
    if (u != NULL && strcmp(u->ad_id, id) == 0 && (u->job == J_ADAPTER || u->step == S_AD_DOWNLOAD)) {
        snprintf(why, cap, "it is being installed: try again in a moment");
        return -1;
    }
    if (u != NULL) {
        memcpy(root, u->adroot, sizeof root);
    } else if (adapters_root(root, sizeof root) != 0) {
        snprintf(why, cap, "cannot find where the client is installed");
        return -1;
    }
    if (ad_path(root, id, "current", p, sizeof p) == 0)
        (void)plat_remove(p);
    if (ad_path(root, id, NULL, p, sizeof p) == 0 && plat_exists(p, NULL) && plat_remove_tree(p) != 0)
        log_msg(LOG_INFO, "client: some of the %s adapter's files are in use: they go at the next start", id);
    if (u != NULL) {
        int i = ad_index(id);
        if (i >= 0)
            u->ad_state[i] = GUPD_AD_NONE;
        u->serial++;
    }
    log_msg(LOG_INFO, "client: removed the %s adapter", id);
    return 0;
}

int gupd_adapter_program(const char *id, char *out, size_t out_cap, char *why, size_t cap)
{
    char root[PATH_CAP], ver[GUP_VERSION_MAX], dir[PATH_CAP];
    const gad_info *a = gad_find(id);
    if (a == NULL || !for_us(a)) {
        snprintf(why, cap, "there is no such adapter for this computer");
        return -1;
    }
    if (adapters_root(root, sizeof root) != 0 || ad_version(root, id, "current", ver) != 0) {
        snprintf(why, cap, "the %s is not installed", a->title);
        return -1;
    }
    if (ad_path(root, id, ver, dir, sizeof dir) != 0 || join(out, out_cap, dir, SEP, a->program) != 0 ||
        !plat_exists(out, NULL)) {
        snprintf(why, cap, "the %s is incomplete: install it again", a->title);
        return -1;
    }
    return 0;
}

int gupd_adapter_launch(const char *id, char *why, size_t cap)
{
    char prog[PATH_CAP], ver[GUP_VERSION_MAX], root[PATH_CAP];
    const char *argv[3];
    size_t k = 0;
    if (gupd_adapter_program(id, prog, sizeof prog, why, cap) != 0)
        return -1;
    if (adapters_root(root, sizeof root) != 0 || ad_version(root, id, "current", ver) != 0)
        ver[0] = '\0';
    if (gupd_adapter_runner() != NULL)
        argv[k++] = gupd_adapter_runner();
    argv[k++] = prog;
    argv[k] = NULL;
    if (plat_detach(argv) != 0) {
        snprintf(why, cap, "cannot start %s", prog);
        return -1;
    }
    log_msg(LOG_INFO, "client: started the %s adapter %s", id, ver);
    return 0;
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
    return adapters_root(u->adroot, sizeof u->adroot);
}

/* What an earlier update or removal left behind. */
static void tidy(gupd *u)
{
    char old[PATH_CAP], fresh[PATH_CAP], d[PATH_CAP], cur[GUP_VERSION_MAX], prev[GUP_VERSION_MAX];
    size_t i;
    for (i = 0; i < gad_count(); i++) {
        const gad_info *a = gad_at(i);
        if (!for_us(a) || ad_path(u->adroot, a->id, NULL, d, sizeof d) != 0 || !plat_exists(d, NULL))
            continue;
        if (ad_version(u->adroot, a->id, "current", cur) != 0) {
            remove_tree(d); /* removed while it ran */
            continue;
        }
        if (ad_version(u->adroot, a->id, "previous", prev) == 0 && strcmp(prev, cur) != 0 &&
            ad_path(u->adroot, a->id, prev, d, sizeof d) == 0) {
            if (!plat_exists(d, NULL) || plat_remove_tree(d) == 0) {
                if (ad_path(u->adroot, a->id, "previous", d, sizeof d) == 0)
                    (void)plat_remove(d);
            }
        }
    }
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
    u->job = J_CLIENT;
    u->next_check = -1.0; /* set on the first step */
    snprintf(u->note, sizeof u->note, "Looks for updates shortly after it starts, then every 6 hours.");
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
        if (u->step == S_AD_DOWNLOAD)
            (void)plat_remove(u->ad_dl);
    }
    free(u);
}
