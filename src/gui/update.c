/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The client's updates, the pure half (update.h). */
#include "gui/update.h"

#include <stdlib.h>
#include <string.h>

#include "core/json.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"

/* ---- versions ------------------------------------------------------------- */

typedef struct {
    uint64_t core[3];
    slice pre; /* empty for a release */
} ver;

static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int is_alnum(char c) { return is_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

/* One dot-separated part of a version: digits, no leading zero (but "0"). */
static int num_part(slice s, uint64_t *out)
{
    size_t i;
    uint64_t v = 0;
    if (s.n == 0 || s.n > 9 || (s.n > 1 && s.p[0] == '0'))
        return -1;
    for (i = 0; i < s.n; i++) {
        if (!is_digit(s.p[i]))
            return -1;
        v = v * 10u + (uint64_t)(s.p[i] - '0');
    }
    *out = v;
    return 0;
}

static int ver_parse(const char *z, ver *v)
{
    slice s;
    size_t i, start = 0;
    int part = 0;
    if (z == NULL)
        return -1;
    s = slice_cstr(z);
    if (s.n > 0 && s.p[0] == 'v')
        s = slice_drop(s, 1);
    if (s.n == 0 || s.n >= GUP_VERSION_MAX)
        return -1;
    memset(v, 0, sizeof *v);
    for (i = 0; i <= s.n; i++) {
        if (i == s.n || s.p[i] == '.' || s.p[i] == '-') {
            if (part > 2 || num_part(slice_make(s.p + start, i - start), &v->core[part]) != 0)
                return -1;
            part++;
            if (i == s.n || s.p[i] == '-')
                break;
            start = i + 1u;
        }
    }
    if (part != 3)
        return -1;
    if (i < s.n) { /* "-" and the pre-release: [0-9A-Za-z]+ parts joined by dots */
        slice pre = slice_drop(s, i + 1u);
        size_t k, run = 0;
        if (pre.n == 0)
            return -1;
        for (k = 0; k < pre.n; k++) {
            if (pre.p[k] == '.') {
                if (run == 0)
                    return -1;
                run = 0;
            } else if (is_alnum(pre.p[k])) {
                run++;
            } else {
                return -1; /* a second "-" (git describe: -3-gabc123) or anything else */
            }
        }
        if (run == 0)
            return -1;
        v->pre = pre;
    }
    return 0;
}

int gup_is_version(const char *v)
{
    ver x;
    return ver_parse(v, &x) == 0;
}

static slice next_id(slice *rest)
{
    size_t i = 0;
    slice id;
    while (i < rest->n && rest->p[i] != '.')
        i++;
    id = slice_make(rest->p, i);
    *rest = slice_drop(*rest, i < rest->n ? i + 1u : i);
    return id;
}

static int all_digits(slice s)
{
    size_t i;
    if (s.n == 0)
        return 0;
    for (i = 0; i < s.n; i++)
        if (!is_digit(s.p[i]))
            return 0;
    return 1;
}

/* Semver pre-release order: numeric parts numerically and below letters,
 * others byte by byte, and a shorter list first when it is a prefix. */
static int pre_cmp(slice a, slice b)
{
    while (a.n > 0 && b.n > 0) {
        slice x = next_id(&a), y = next_id(&b);
        int dx = all_digits(x), dy = all_digits(y);
        if (dx && dy) {
            if (x.n != y.n)
                return x.n < y.n ? -1 : 1; /* no leading zeros: longer is larger */
            if (memcmp(x.p, y.p, x.n) != 0)
                return memcmp(x.p, y.p, x.n) < 0 ? -1 : 1;
        } else if (dx != dy) {
            return dx ? -1 : 1;
        } else {
            size_t n = x.n < y.n ? x.n : y.n;
            int c = memcmp(x.p, y.p, n);
            if (c != 0)
                return c < 0 ? -1 : 1;
            if (x.n != y.n)
                return x.n < y.n ? -1 : 1;
        }
    }
    if (a.n == b.n)
        return 0;
    return a.n == 0 ? -1 : 1;
}

int gup_ver_cmp(const char *a, const char *b)
{
    ver x, y;
    int ok_a = ver_parse(a, &x) == 0, ok_b = ver_parse(b, &y) == 0, i;
    if (!ok_a || !ok_b)
        return ok_a == ok_b ? 0 : ok_a ? 1 : -1;
    for (i = 0; i < 3; i++)
        if (x.core[i] != y.core[i])
            return x.core[i] < y.core[i] ? -1 : 1;
    if (x.pre.n == 0 || y.pre.n == 0)
        return x.pre.n == y.pre.n ? 0 : x.pre.n == 0 ? 1 : -1;
    return pre_cmp(x.pre, y.pre);
}

int gup_is_dev(const char *v)
{
    ver x;
    slice p;
    size_t i;
    if (ver_parse(v, &x) != 0 || x.pre.n < 5)
        return 0;
    /* ends in "dev.N", at the start or after a dot */
    p = x.pre;
    i = p.n;
    while (i > 0 && is_digit(p.p[i - 1u]))
        i--;
    if (i == p.n || i < 4u || memcmp(p.p + i - 4u, "dev.", 4) != 0)
        return 0;
    return i == 4u || p.p[i - 5u] == '.';
}

int gup_channel_parse(const char *z)
{
    if (z == NULL)
        return -1;
    if (strcmp(z, "stable") == 0)
        return GUP_STABLE;
    if (strcmp(z, "beta") == 0)
        return GUP_BETA;
    if (strcmp(z, "dev") == 0)
        return GUP_DEV;
    return -1;
}

const char *gup_channel_name(int ch)
{
    return ch == GUP_DEV ? "dev" : ch == GUP_BETA ? "beta" : "stable";
}

int gup_on_channel(int ch, const char *tag, int prerelease)
{
    if (!gup_is_version(tag))
        return 0;
    if (!prerelease)
        return 1;
    if (ch == GUP_DEV)
        return 1;
    return ch == GUP_BETA && !gup_is_dev(tag);
}

/* ---- the release list ----------------------------------------------------- */

static int has_asset(const json_tok *t, int rel, const char *name)
{
    int assets = json_get(t, rel, "assets"), i, a;
    char z[GUP_NAME_MAX];
    if (assets < 0 || t[assets].kind != JSON_ARRAY)
        return 0;
    for (i = 0; (a = json_at(t, assets, i)) >= 0; i++) {
        int n = t[a].kind == JSON_OBJECT ? json_get(t, a, "name") : -1;
        if (n >= 0 && json_string(&t[n], z, sizeof z) == 0 && strcmp(z, name) == 0)
            return 1;
    }
    return 0;
}

int gup_manifest_names(const char *platform, char name[GUP_NAME_MAX], char sig[GUP_NAME_MAX])
{
    static const char pre[] = "openfsd-client-", suf[] = ".manifest";
    size_t n = strlen(platform), i;
    if (n == 0 || n >= GUP_PLATFORM_MAX)
        return -1;
    for (i = 0; i < n; i++) {
        char c = platform[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return -1;
    }
    memcpy(name, pre, sizeof pre - 1u);
    memcpy(name + sizeof pre - 1u, platform, n);
    memcpy(name + sizeof pre - 1u + n, suf, sizeof suf);
    memcpy(sig, name, strlen(name));
    memcpy(sig + strlen(name), ".sig", 5);
    return 0;
}

int gup_pick(slice releases_json, int ch, const char *current, const char *skip, const char *platform,
             char tag_out[GUP_VERSION_MAX])
{
    /* GitHub lists up to 100 releases with their assets: room for all */
    enum { CAP = 200000 };
    json_tok *t;
    int n, i, r, found = 0;
    char best[GUP_VERSION_MAX] = "", mname[GUP_NAME_MAX], sname[GUP_NAME_MAX];
    if (gup_manifest_names(platform, mname, sname) != 0)
        return -1;
    t = malloc(sizeof *t * CAP);
    if (t == NULL)
        return -1;
    n = json_parse(releases_json, t, CAP);
    if (n <= 0 || t[0].kind != JSON_ARRAY) {
        free(t);
        return -1;
    }
    for (i = 0; (r = json_at(t, 0, i)) >= 0; i++) {
        char tag[GUP_VERSION_MAX];
        int k, pre = 0, draft = 0;
        if (t[r].kind != JSON_OBJECT)
            continue;
        k = json_get(t, r, "tag_name");
        if (k < 0 || json_string(&t[k], tag, sizeof tag) != 0)
            continue;
        k = json_get(t, r, "prerelease");
        if (k >= 0)
            (void)json_bool(&t[k], &pre);
        k = json_get(t, r, "draft");
        if (k >= 0)
            (void)json_bool(&t[k], &draft);
        if (draft || !gup_on_channel(ch, tag, pre))
            continue;
        if (gup_ver_cmp(tag, current) <= 0 || (skip != NULL && skip[0] != '\0' && strcmp(tag, skip) == 0))
            continue;
        if (!has_asset(t, r, mname) || !has_asset(t, r, sname))
            continue;
        if (!found || gup_ver_cmp(tag, best) > 0) {
            memcpy(best, tag, strlen(tag) + 1u);
            found = 1;
        }
    }
    free(t);
    if (found)
        memcpy(tag_out, best, strlen(best) + 1u);
    return found;
}

/* ---- the manifest --------------------------------------------------------- */

static void say(char *why, size_t cap, const char *s)
{
    size_t n = strlen(s);
    if (cap == 0)
        return;
    if (n >= cap)
        n = cap - 1u;
    memcpy(why, s, n);
    why[n] = '\0';
}

static slice word(slice *rest)
{
    size_t i = 0, j;
    while (i < rest->n && rest->p[i] == ' ')
        i++;
    j = i;
    while (j < rest->n && rest->p[j] != ' ')
        j++;
    *rest = slice_drop(*rest, j);
    return slice_make(rest->p - (j - i), j - i);
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

static int name_ok(slice s)
{
    size_t i;
    if (s.n == 0 || s.n >= GUP_NAME_MAX || s.p[0] == '.')
        return 0;
    for (i = 0; i < s.n; i++)
        if (!is_alnum(s.p[i]) && s.p[i] != '.' && s.p[i] != '-' && s.p[i] != '_')
            return 0;
    return 1;
}

static int id_ok(slice s)
{
    size_t i;
    if (s.n == 0 || s.n >= GUP_ADAPTER_ID_MAX)
        return 0;
    for (i = 0; i < s.n; i++)
        if (!((s.p[i] >= 'a' && s.p[i] <= 'z') || (s.p[i] >= '0' && s.p[i] <= '9') || s.p[i] == '-'))
            return 0;
    return 1;
}

int gup_adapter_id_ok(const char *id) { return id != NULL && id_ok(slice_cstr(id)); }

const gup_adapter *gup_manifest_adapter(const gup_manifest *m, const char *id)
{
    size_t i;
    for (i = 0; i < m->nadapters; i++)
        if (strcmp(m->adapters[i].id, id) == 0)
            return &m->adapters[i];
    return NULL;
}

/* "<name> <sha256 hex> <size>" into f. 0 or -1. */
static int file_words(slice *rest, gup_file *f)
{
    slice name = word(rest), hash = word(rest), size = word(rest);
    uint64_t sz;
    size_t k;
    if (!name_ok(name) || hash.n != 64u || slice_to_u64(size, 10, &sz) != 0 || sz == 0)
        return -1;
    for (k = 0; k < 32u; k++) {
        int hi = hex_nibble(hash.p[2u * k]), lo = hex_nibble(hash.p[2u * k + 1u]);
        if (hi < 0 || lo < 0)
            return -1;
        f->sha256[k] = (uint8_t)(hi << 4 | lo);
    }
    memcpy(f->name, name.p, name.n);
    f->name[name.n] = '\0';
    f->size = sz;
    return 0;
}

/* The signature over text under pub: 0, or -1 with why. */
static int signed_ok(slice text, size_t max, slice sig_b64, const uint8_t pub[32], char *why, size_t why_cap)
{
    unsigned char sig[66];
    while (sig_b64.n > 0 && (sig_b64.p[sig_b64.n - 1u] == '\n' || sig_b64.p[sig_b64.n - 1u] == '\r'))
        sig_b64.n--;
    if (text.n == 0 || text.n > max) {
        say(why, why_cap, "the release's manifest is missing or too long");
        return -1;
    }
    if (base64_decode(sig_b64, sig, sizeof sig) != 64u ||
        ed25519_verify(sig, pub, (const uint8_t *)text.p, text.n) != 0) {
        say(why, why_cap, "the release's signature does not check out");
        return -1;
    }
    return 0;
}

int gup_manifest_read(slice text, slice sig_b64, const uint8_t pub[32], const char *platform, gup_manifest *out,
                      char *why, size_t why_cap)
{
    size_t off = 0;
    int header = 0, have_asset = 0;
    memset(out, 0, sizeof *out);
    if (signed_ok(text, GUP_MANIFEST_MAX, sig_b64, pub, why, why_cap) != 0)
        return -1;
    while (off < text.n) {
        size_t e = off;
        slice line, rest, key;
        while (e < text.n && text.p[e] != '\n')
            e++;
        line = slice_make(text.p + off, e - off);
        off = e + 1u;
        rest = line;
        key = word(&rest);
        if (key.n == 0)
            continue;
        if (!header) {
            slice v = word(&rest);
            if (!slice_eq_cstr(key, "openfsd-client-manifest") || !slice_eq_cstr(v, "1")) {
                say(why, why_cap, "the release's manifest is of an unknown kind");
                return -1;
            }
            header = 1;
        } else if (slice_eq_cstr(key, "version")) {
            slice v = word(&rest);
            if (v.n == 0 || v.n >= sizeof out->version)
                break;
            memcpy(out->version, v.p, v.n);
            out->version[v.n] = '\0';
        } else if (slice_eq_cstr(key, "asset")) {
            slice plat = word(&rest);
            gup_file f;
            if (!slice_eq_cstr(plat, platform))
                continue;
            if (file_words(&rest, &f) != 0) {
                say(why, why_cap, "the release's manifest has a malformed line");
                return -1;
            }
            memcpy(out->name, f.name, sizeof out->name);
            memcpy(out->sha256, f.sha256, sizeof out->sha256);
            out->size = f.size;
            have_asset = 1;
        } else if (slice_eq_cstr(key, "adapter")) {
            slice id = word(&rest), plat = word(&rest);
            gup_adapter *a;
            if (!slice_eq_cstr(plat, platform))
                continue;
            if (!id_ok(id) || out->nadapters == GUP_ADAPTERS) {
                say(why, why_cap, "the release's manifest has a malformed line");
                return -1;
            }
            a = &out->adapters[out->nadapters];
            memcpy(a->id, id.p, id.n);
            a->id[id.n] = '\0';
            if (gup_manifest_adapter(out, a->id) != NULL || file_words(&rest, &a->file) != 0) {
                say(why, why_cap, "the release's manifest has a malformed line");
                return -1;
            }
            out->nadapters++;
        }
    }
    if (!header || !gup_is_version(out->version)) {
        say(why, why_cap, "the release's manifest has no version");
        return -1;
    }
    if (!have_asset) {
        say(why, why_cap, "the release has no client for this computer");
        return -1;
    }
    return 0;
}

/* ---- the adapter channel's list ------------------------------------------- */

const gup_listed *gup_list_find(const gup_list *l, const char *id)
{
    size_t i;
    for (i = 0; i < l->n; i++)
        if (strcmp(l->ad[i].id, id) == 0)
            return &l->ad[i];
    return NULL;
}

/* A version into out: 0, or -1 when it is not one. */
static int version_word(slice v, char out[GUP_VERSION_MAX])
{
    if (v.n == 0 || v.n >= GUP_VERSION_MAX)
        return -1;
    memcpy(out, v.p, v.n);
    out[v.n] = '\0';
    return gup_is_version(out) ? 0 : -1;
}

/* A client's own version, for people: digits, letters, dots, dashes. */
static int plain_word(slice s)
{
    size_t i;
    for (i = 0; i < s.n; i++)
        if (!is_alnum(s.p[i]) && s.p[i] != '.' && s.p[i] != '-')
            return 0;
    return s.n > 0;
}

/* "1.3.0=#5300000": a version, and how its program file is told. */
static int build_word(slice s)
{
    size_t i = 0;
    while (i < s.n && s.p[i] != '=')
        i++;
    if (i == s.n || !plain_word(slice_make(s.p, i)))
        return 0;
    i += i + 1u < s.n && s.p[i + 1u] == '#' ? 2u : 1u;
    return plain_word(slice_make(s.p + i, s.n - i));
}

/* The rest of a line into out, its words with one space between them; those
 * there is no room for are left out. 0, or -1 at a word that is not ok. */
static int words(slice rest, int (*ok)(slice), char *out, size_t cap)
{
    size_t i = 0;
    out[0] = '\0';
    for (;;) {
        slice v = word(&rest);
        if (v.n == 0)
            return 0;
        if (!ok(v))
            return -1;
        if (i + v.n + 2u > cap)
            return 0;
        if (i > 0)
            out[i++] = ' ';
        memcpy(out + i, v.p, v.n);
        i += v.n;
        out[i] = '\0';
    }
}

/* One line for this platform into l. 0, or -1 when it is malformed. */
static int list_line(gup_list *l, slice key, slice id, slice rest)
{
    gup_listed *a = NULL;
    size_t i;
    if (!id_ok(id))
        return -1;
    for (i = 0; i < l->n; i++)
        if (slice_eq_cstr(id, l->ad[i].id))
            a = &l->ad[i];
    if (slice_eq_cstr(key, "adapter")) {
        if (a != NULL || l->n == GUP_LISTED)
            return -1;
        a = &l->ad[l->n];
        memcpy(a->id, id.p, id.n);
        a->id[id.n] = '\0';
        if (version_word(word(&rest), a->version) != 0 || file_words(&rest, &a->file) != 0)
            return -1;
        l->n++;
        return 0;
    }
    if (a == NULL)
        return -1; /* what it speaks of comes first */
    if (slice_eq_cstr(key, "needs"))
        return version_word(word(&rest), a->needs);
    if (slice_eq_cstr(key, "builds"))
        return words(rest, build_word, a->builds, sizeof a->builds);
    return words(rest, plain_word, a->supports, sizeof a->supports);
}

int gup_list_read(slice text, slice sig_b64, const uint8_t pub[32], const char *platform, gup_list *out, char *why,
                  size_t why_cap)
{
    size_t off = 0;
    int header = 0;
    memset(out, 0, sizeof *out);
    if (signed_ok(text, GUP_LIST_MAX, sig_b64, pub, why, why_cap) != 0)
        return -1;
    while (off < text.n) {
        size_t e = off;
        slice rest, key;
        while (e < text.n && text.p[e] != '\n')
            e++;
        rest = slice_make(text.p + off, e - off);
        off = e + 1u;
        key = word(&rest);
        if (key.n == 0)
            continue;
        if (!header) {
            if (!slice_eq_cstr(key, "openfsd-adapters-manifest") || !slice_eq_cstr(word(&rest), "1")) {
                say(why, why_cap, "the list of adapters is of an unknown kind");
                return -1;
            }
            header = 1;
        } else if (slice_eq_cstr(key, "serial")) {
            if (slice_to_u64(word(&rest), 10, &out->serial) != 0)
                break;
        } else if (slice_eq_cstr(key, "adapter") || slice_eq_cstr(key, "needs") || slice_eq_cstr(key, "supports") ||
                   slice_eq_cstr(key, "builds")) {
            slice id = word(&rest), plat = word(&rest);
            if (!slice_eq_cstr(plat, platform))
                continue;
            if (list_line(out, key, id, rest) != 0) {
                memset(out, 0, sizeof *out);
                say(why, why_cap, "the list of adapters has a malformed line");
                return -1;
            }
        }
    }
    if (!header || out->serial == 0) {
        memset(out, 0, sizeof *out);
        say(why, why_cap, "the list of adapters has no serial");
        return -1;
    }
    return 0;
}
