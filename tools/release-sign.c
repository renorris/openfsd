/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* release-sign: the GUI client's signed release manifests (src/gui/update.h).
 *
 *   release-sign keygen
 *       a new release key: prints "secret BASE64" (keep it secret: the
 *       OPENFSD_RELEASE_SIGNING_KEY secret of the release workflow) and
 *       "public BASE64", and the C array for src/gui/update_key.h
 *   release-sign manifest VERSION PLATFORM FILE > openfsd-client-PLATFORM.manifest
 *       the manifest naming FILE (its base name, SHA-256 and size)
 *   release-sign adapters LINES [OLD-LIST] > openfsd-adapters.manifest
 *       the adapter channel's next list: OLD-LIST (none: the first one) with
 *       the adapters of LINES put in or replaced, one serial on. LINES is a
 *       file of "adapter", "supports", "builds", "needs" and "remove ID
 *       PLATFORM" lines (tools/adapters-release.sh prints them)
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
    fputs("usage: release-sign keygen | manifest VERSION PLATFORM FILE | adapters LINES [OLD-LIST] | sign MANIFEST |"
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

static int manifest(const char *version, const char *platform, const char *path)
{
    printf("openfsd-client-manifest 1\nversion %s\nasset %s", version, platform);
    return file_words(path) == 0 ? 0 : 1;
}

/* ---- the adapter channel's list ---------------------------------------------------- */

#define LIST_HEAD "openfsd-adapters-manifest 1"
#define ENTRIES 64u /* adapters and platforms */

typedef struct {
    slice id, platform;
    slice version, file, sha, size; /* the adapter line */
    slice supports, builds, needs;
    int gone;
} entry;

typedef struct {
    entry e[ENTRIES];
    size_t n;
    uint64_t serial;
} list;

static slice word(slice *line)
{
    size_t i = 0;
    slice w;
    while (line->n > 0 && line->p[0] == ' ')
        line->p++, line->n--;
    while (i < line->n && line->p[i] != ' ')
        i++;
    w = slice_make(line->p, i);
    line->p += i;
    line->n -= i;
    return w;
}

static slice trimmed(slice s)
{
    while (s.n > 0 && s.p[0] == ' ')
        s.p++, s.n--;
    while (s.n > 0 && (s.p[s.n - 1] == ' ' || s.p[s.n - 1] == '\r'))
        s.n--;
    return s;
}

/* Letters, digits and "._-", not starting with a dot or dash: safe as part
 * of a file name and of a list's line. */
static int plain(slice w)
{
    size_t i;
    if (w.n == 0 || w.n > 120 || w.p[0] == '.' || w.p[0] == '-')
        return 0;
    for (i = 0; i < w.n; i++) {
        char c = w.p[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
              c == '-'))
            return 0;
    }
    return 1;
}

static int hex64(slice w)
{
    size_t i;
    for (i = 0; i < w.n; i++)
        if (!((w.p[i] >= '0' && w.p[i] <= '9') || (w.p[i] >= 'a' && w.p[i] <= 'f')))
            return 0;
    return w.n == 64;
}

static entry *entry_of(list *l, slice id, slice platform, int add)
{
    size_t i;
    for (i = 0; i < l->n; i++)
        if (slice_eq(l->e[i].id, id) && slice_eq(l->e[i].platform, platform))
            return &l->e[i];
    if (!add || l->n == ENTRIES)
        return NULL;
    memset(&l->e[l->n], 0, sizeof l->e[0]);
    l->e[l->n].id = id;
    l->e[l->n].platform = platform;
    return &l->e[l->n++];
}

static int list_bad(const char *what, slice line)
{
    fprintf(stderr, "release-sign: %s: %.*s\n", what, (int)(line.n > 200 ? 200 : line.n), line.p);
    return -1;
}

/* Read a list (old: it has the head and a serial) or the lines to put in. */
static int list_read(list *l, const unsigned char *text, size_t n, int old)
{
    size_t at = 0, lineno = 0;
    while (at < n) {
        size_t e = at, i;
        slice line, whole, key, id, platform;
        entry *x;
        while (e < n && text[e] != '\n')
            e++;
        whole = line = trimmed(slice_make((const char *)text + at, e - at));
        at = e + 1u;
        lineno++;
        for (i = 0; i < line.n; i++)
            if ((unsigned char)line.p[i] < 0x20 || (unsigned char)line.p[i] > 0x7e)
                return list_bad("not plain text", slice_make("", 0));
        if (old && lineno == 1) {
            if (!slice_eq_cstr(line, LIST_HEAD))
                return list_bad("the old list does not start as one", whole);
            continue;
        }
        if (line.n == 0)
            continue;
        key = word(&line);
        if (old && slice_eq_cstr(key, "serial")) {
            if (slice_to_u64(trimmed(line), 10, &l->serial) != 0 || l->serial == 0)
                return list_bad("not a serial", whole);
            continue;
        }
        id = word(&line);
        platform = word(&line);
        if (!plain(id) || !plain(platform))
            return list_bad("needs an adapter and a platform", whole);
        if (slice_eq_cstr(key, "adapter")) {
            entry v;
            uint64_t size;
            memset(&v, 0, sizeof v);
            v.version = word(&line);
            v.file = word(&line);
            v.sha = word(&line);
            v.size = word(&line);
            if (!plain(v.version) || !plain(v.file) || !hex64(v.sha) || slice_to_u64(v.size, 10, &size) != 0 ||
                size == 0 || trimmed(line).n != 0)
                return list_bad("not an adapter line", whole);
            x = entry_of(l, id, platform, 1);
            if (x == NULL)
                return list_bad("too many adapters", whole);
            v.id = id;
            v.platform = platform;
            *x = v; /* what its last version supports and needs goes with it */
        } else if (slice_eq_cstr(key, "supports") || slice_eq_cstr(key, "builds") ||
                   slice_eq_cstr(key, "needs")) {
            x = entry_of(l, id, platform, 0);
            if (x == NULL || x->gone || trimmed(line).n == 0)
                return list_bad("comes after its adapter line, with a value", whole);
            if (slice_eq_cstr(key, "supports"))
                x->supports = trimmed(line);
            else if (slice_eq_cstr(key, "builds"))
                x->builds = trimmed(line);
            else
                x->needs = trimmed(line);
        } else if (!old && slice_eq_cstr(key, "remove")) {
            x = entry_of(l, id, platform, 0);
            if (x == NULL || trimmed(line).n != 0)
                return list_bad("not on the list", whole);
            x->gone = 1;
        } else {
            return list_bad("not a line of an adapter list", whole);
        }
    }
    return old && l->serial == 0 ? list_bad("the old list has no serial", slice_make("", 0)) : 0;
}

#define W(s) (int)(s).n, (s).p

static int adapters(const char *lines, const char *old)
{
    static list l;
    unsigned char *a = NULL, *b;
    size_t an = 0, bn = 0, i;
    int rc = 1;
    b = slurp(lines, &bn);
    if (old != NULL)
        a = slurp(old, &an);
    if (b == NULL || (old != NULL && a == NULL)) {
        fprintf(stderr, "release-sign: cannot read %s\n", b == NULL ? lines : old);
    } else if ((old == NULL || list_read(&l, a, an, 1) == 0) && list_read(&l, b, bn, 0) == 0) {
        printf(LIST_HEAD "\nserial %lu\n", (unsigned long)(l.serial + 1u));
        for (i = 0; i < l.n; i++) {
            const entry *e = &l.e[i];
            if (e->gone)
                continue;
            printf("adapter %.*s %.*s %.*s %.*s %.*s %.*s\n", W(e->id), W(e->platform), W(e->version), W(e->file),
                   W(e->sha), W(e->size));
            if (e->supports.n > 0)
                printf("supports %.*s %.*s %.*s\n", W(e->id), W(e->platform), W(e->supports));
            if (e->builds.n > 0)
                printf("builds %.*s %.*s %.*s\n", W(e->id), W(e->platform), W(e->builds));
            if (e->needs.n > 0)
                printf("needs %.*s %.*s %.*s\n", W(e->id), W(e->platform), W(e->needs));
        }
        rc = 0;
    }
    free(a);
    free(b);
    return rc;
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
    if (argc == 5 && strcmp(argv[1], "manifest") == 0)
        return manifest(argv[2], argv[3], argv[4]);
    if ((argc == 3 || argc == 4) && strcmp(argv[1], "adapters") == 0)
        return adapters(argv[2], argc == 4 ? argv[3] : NULL);
    if (argc == 3 && strcmp(argv[1], "sign") == 0)
        return sign(argv[2]);
    if (argc == 5 && strcmp(argv[1], "verify") == 0)
        return verify(argv[2], argv[3], argv[4]);
    return usage();
}
