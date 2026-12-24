/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Downloads through curl, and checking them (fetch.h). */
#include "gui/fetch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/slice.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "gui/update_key.h"

int gft_source_get(gft_source *s)
{
    const char *test = getenv("OPENFSD_CLIENT_UPDATE_URL"), *k = getenv("OPENFSD_CLIENT_UPDATE_KEY");
    memset(s, 0, sizeof *s);
    memcpy(s->key, gup_release_key, sizeof s->key);
    if (test == NULL || test[0] == '\0')
        return 0;
    if (gft_join(s->base, sizeof s->base, test, "", "") != 0 || k == NULL ||
        base64_decode(slice_cstr(k), s->key, sizeof s->key) != 32)
        return -1;
    return 0;
}

void gft_url(const gft_source *s, const char *tag, const char *name, char *out, size_t cap)
{
    if (s->base[0])
        snprintf(out, cap, "%s/download/%s/%s", s->base, tag, name);
    else
        snprintf(out, cap, "https://github.com/" OPENFSD_UPDATE_REPO "/releases/download/%s/%s", tag, name);
}

int gft_join(char *out, size_t cap, const char *a, const char *b, const char *c)
{
    int n = snprintf(out, cap, "%s%s%s", a, b, c);
    return n < 0 || (size_t)n >= cap ? -1 : 0;
}

plat_proc *gft_curl(const gft_source *s, long max_time, const char *err_path, const char *const *pairs)
{
    const char *argv[32], *proto = s->base[0] ? "=http,https" : "=https";
    char tmo[24], maxsz[24];
    size_t n = 0, i;
    snprintf(tmo, sizeof tmo, "%ld", max_time);
    snprintf(maxsz, sizeof maxsz, "%llu", (unsigned long long)GFT_DOWNLOAD_MAX);
    argv[n++] = plat_curl();
    argv[n++] = "-fsSL";
    argv[n++] = "--proto";
    argv[n++] = proto;
    argv[n++] = "--proto-redir";
    argv[n++] = proto;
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
    return plat_spawn(argv, NULL, err_path);
}

void gft_curl_error(const char *err_path, char *out, size_t cap)
{
    FILE *f = plat_fopen(err_path, "rb");
    out[0] = '\0';
    if (f == NULL)
        return;
    if (fgets(out, (int)cap, f) == NULL)
        out[0] = '\0';
    fclose(f);
    out[strcspn(out, "\r\n")] = '\0';
}

int gft_read(const char *path, size_t max, buf *out)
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

int gft_matches(const char *path, const uint8_t sha[32], uint64_t want)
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

int gft_percent(const char *path, uint64_t want)
{
    uint64_t got = 0;
    if (want == 0 || !plat_exists(path, &got))
        return -1;
    return (int)(got >= want ? 100 : got * 100 / want);
}
