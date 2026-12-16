/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* release-sign: the GUI client's signed release manifests (src/gui/update.h).
 *
 *   release-sign keygen
 *       a new release key: prints "secret BASE64" (keep it secret: the
 *       OPENFSD_RELEASE_SIGNING_KEY secret of the release workflow) and
 *       "public BASE64", and the C array for src/gui/update_key.h
 *   release-sign manifest VERSION PLATFORM FILE [ADAPTER-ID=ZIP]... > openfsd-client-PLATFORM.manifest
 *       the manifest naming FILE (its base name, SHA-256 and size), and an
 *       adapter line for each adapter zip of that platform
 *   release-sign sign MANIFEST > MANIFEST.sig
 *       the signature, with the secret key from $OPENFSD_RELEASE_SIGNING_KEY
 *   release-sign verify MANIFEST SIG PUBLIC-BASE64
 *       exit 0 if the signature holds
 *
 * Build: make build/release-sign.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/slice.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"

static int usage(void)
{
    fputs("usage: release-sign keygen | manifest VERSION PLATFORM FILE [ID=ZIP]... | sign MANIFEST |"
          " verify MANIFEST SIG PUBLIC\n",
          stderr);
    return 2;
}

static unsigned char *slurp(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    unsigned char *p = NULL, *q;
    size_t cap = 0, len = 0, k;
    if (f == NULL)
        return NULL;
    for (;;) {
        if (len == cap) {
            cap = cap ? cap * 2 : 65536;
            q = realloc(p, cap);
            if (q == NULL) {
                free(p);
                fclose(f);
                return NULL;
            }
            p = q;
        }
        k = fread(p + len, 1, cap - len, f);
        if (k == 0)
            break;
        len += k;
    }
    fclose(f);
    *n = len;
    return p;
}

static void put_b64(const char *label, const unsigned char *p, size_t n)
{
    char out[128];
    size_t k = base64_encode(p, n, out, 0);
    out[k] = '\0';
    printf("%s%s\n", label, out);
}

static int keygen(void)
{
    uint8_t seed[32], pub[32], secret[64];
    size_t i;
    if (crypto_random(seed, sizeof seed) != 0)
        return 1;
    ed25519_keypair(pub, secret, seed);
    put_b64("secret ", secret, sizeof secret);
    put_b64("public ", pub, sizeof pub);
    printf("static const uint8_t gup_release_key[32] = {");
    for (i = 0; i < 32; i++)
        printf("%s0x%02x", i ? (i % 12 ? ", " : ",\n    ") : "\n    ", pub[i]);
    printf("};\n");
    crypto_wipe_mem(seed, sizeof seed);
    crypto_wipe_mem(secret, sizeof secret);
    return 0;
}

/* "<base name> <sha256 hex> <size>" of a file, after a space */
static int file_words(const char *path)
{
    size_t n, i;
    unsigned char *p = slurp(path, &n), h[32];
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    if (p == NULL) {
        fprintf(stderr, "release-sign: cannot read %s\n", path);
        return -1;
    }
    sha256(p, n, h);
    free(p);
    printf(" %s ", base);
    for (i = 0; i < 32; i++)
        printf("%02x", h[i]);
    printf(" %lu\n", (unsigned long)n);
    return 0;
}

static int manifest(const char *version, const char *platform, const char *path, char **adapters, int nadapters)
{
    int i;
    printf("openfsd-client-manifest 1\nversion %s\nasset %s", version, platform);
    if (file_words(path) != 0)
        return 1;
    for (i = 0; i < nadapters; i++) {
        char *eq = strchr(adapters[i], '=');
        if (eq == NULL || eq == adapters[i]) {
            fprintf(stderr, "release-sign: an adapter is ID=ZIP, not %s\n", adapters[i]);
            return 1;
        }
        *eq = '\0';
        printf("adapter %s %s", adapters[i], platform);
        if (file_words(eq + 1) != 0)
            return 1;
    }
    return 0;
}

static int sign(const char *path)
{
    const char *k = getenv("OPENFSD_RELEASE_SIGNING_KEY");
    uint8_t secret[64], sig[64];
    size_t n;
    unsigned char *p;
    if (k == NULL || base64_decode(slice_cstr(k), secret, sizeof secret) != 64) {
        fputs("release-sign: OPENFSD_RELEASE_SIGNING_KEY does not hold a secret key\n", stderr);
        return 1;
    }
    p = slurp(path, &n);
    if (p == NULL) {
        fprintf(stderr, "release-sign: cannot read %s\n", path);
        crypto_wipe_mem(secret, sizeof secret);
        return 1;
    }
    ed25519_sign(sig, secret, p, n);
    crypto_wipe_mem(secret, sizeof secret);
    free(p);
    put_b64("", sig, sizeof sig);
    return 0;
}

static int verify(const char *mpath, const char *spath, const char *pub_b64)
{
    size_t n, sn;
    unsigned char *m = slurp(mpath, &n), *s = slurp(spath, &sn);
    uint8_t pub[32], sig[64];
    int ok = m != NULL && s != NULL && base64_decode(slice_cstr(pub_b64), pub, sizeof pub) == 32;
    while (ok && sn > 0 && (s[sn - 1] == '\n' || s[sn - 1] == '\r'))
        sn--;
    ok = ok && base64_decode(slice_make((const char *)s, sn), sig, sizeof sig) == 64 &&
         ed25519_verify(sig, pub, m, n) == 0;
    free(m);
    free(s);
    fputs(ok ? "release-sign: good signature\n" : "release-sign: BAD signature\n", stderr);
    return ok ? 0 : 1;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "keygen") == 0)
        return keygen();
    if (argc >= 5 && strcmp(argv[1], "manifest") == 0)
        return manifest(argv[2], argv[3], argv[4], argv + 5, argc - 5);
    if (argc == 3 && strcmp(argv[1], "sign") == 0)
        return sign(argv[2]);
    if (argc == 5 && strcmp(argv[1], "verify") == 0)
        return verify(argv[2], argv[3], argv[4]);
    return usage();
}
