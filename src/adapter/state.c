/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* An adapter's state directory (see state.h). */
#include "adapter/state.h"

#include <stdio.h>
#include <string.h>

#include "app/keys.h"
#include "core/buf.h"
#include "core/log.h"
#include "core/slice.h"
#include "core/thread.h"
#include "crypto/crypto.h"
#include "net/fs.h"
#include "v2/msg.h"

int astate_path(const astate *s, const char *name, char *out, size_t cap)
{
    buf b;
    buf_init(&b, cap - 1u);
    buf_puts(&b, s->dir);
#ifdef _WIN32
    buf_puts(&b, "\\");
#else
    buf_puts(&b, "/");
#endif
    buf_puts(&b, name);
    if (b.err || b.len >= cap) {
        buf_free(&b);
        return -1;
    }
    memcpy(out, b.p, b.len);
    out[b.len] = '\0';
    buf_free(&b);
    return 0;
}

int astate_p2p_parse(const char *s)
{
    if (strcmp(s, "off") == 0)
        return V2_P2P_OFF;
    if (strcmp(s, "group") == 0)
        return V2_P2P_GROUP;
    if (strcmp(s, "nearby") == 0)
        return V2_P2P_NEARBY;
    return -1;
}

const char *astate_p2p_name(int p2p)
{
    switch (p2p) {
    case V2_P2P_OFF: return "off";
    case V2_P2P_GROUP: return "group";
    case V2_P2P_NEARBY: return "nearby";
    default: return "unset";
    }
}

static void add_line(astate *s, slice line)
{
    if (s->n + line.n + 1u > sizeof s->text)
        return;
    memcpy(s->text + s->n, line.p, line.n);
    s->n += line.n;
    s->text[s->n++] = '\n';
}

int astate_load(astate *s, const char *dir)
{
    char path[600], data[ASTATE_MAX];
    size_t n, off = 0;
    FILE *f;
    memset(s, 0, sizeof *s);
    s->p2p = ASTATE_P2P_UNSET;
    n = strlen(dir);
    if (n == 0 || n >= sizeof s->dir)
        return -1;
    memcpy(s->dir, dir, n + 1u);
    if (astate_path(s, "link.conf", path, sizeof path) != 0)
        return -1;
    f = file_open(path, "rb");
    if (f == NULL)
        return 0;
    n = fread(data, 1, sizeof data, f);
    fclose(f);
    if (n == sizeof data) {
        log_error("adapter: %s is too long", path);
        return -1;
    }
    while (off < n) {
        const char *nl = memchr(data + off, '\n', n - off);
        size_t k = nl ? (size_t)(nl - (data + off)) : n - off;
        slice line = slice_make(data + off, k);
        off += k + 1u;
        if (line.n > 0 && line.p[line.n - 1] == '\r')
            line.n--;
        if (slice_has_prefix(line, "p2p-group ")) {
            slice val = slice_drop(line, 10);
            if (val.n < sizeof s->p2p_group) {
                memcpy(s->p2p_group, val.p, val.n);
                s->p2p_group[val.n] = '\0';
            }
            continue;
        }
        if (slice_has_prefix(line, "p2p ")) {
            char v[16];
            slice val = slice_drop(line, 4);
            if (val.n < sizeof v) {
                memcpy(v, val.p, val.n);
                v[val.n] = '\0';
                s->p2p = astate_p2p_parse(v);
            }
            continue;
        }
        if (line.n > 0)
            add_line(s, line);
    }
    return 0;
}

int astate_save(const astate *s)
{
    char path[600], tmp[620];
    FILE *f;
    int ok;
    if (fs_mkdir_utf8(s->dir) != 0 || astate_path(s, "link.conf", path, sizeof path) != 0 ||
        astate_path(s, "link.conf.new", tmp, sizeof tmp) != 0)
        return -1;
    f = file_open(tmp, "wb");
    if (f == NULL) {
        log_error("adapter: cannot write %s", tmp);
        return -1;
    }
    ok = fputs("# openfsd adapter settings\n", f) >= 0;
    if (s->p2p != ASTATE_P2P_UNSET)
        ok = ok && fputs("p2p ", f) >= 0 && fputs(astate_p2p_name(s->p2p), f) >= 0 && fputs("\n", f) >= 0;
    if (s->p2p_group[0])
        ok = ok && fputs("p2p-group ", f) >= 0 && fputs(s->p2p_group, f) >= 0 && fputs("\n", f) >= 0;
    if (s->n > 0)
        ok = ok && fwrite(s->text, 1, s->n, f) == s->n;
    ok = ok && file_sync(f) == 0;
    if (fclose(f) != 0)
        ok = 0;
    if (!ok || file_move(tmp, path) != 0) {
        log_error("adapter: cannot write %s", path);
        (void)file_remove(tmp);
        return -1;
    }
    return 0;
}

static void device_line(buf *b, const char *network, uint32_t cid)
{
    buf_puts(b, "device ");
    buf_puts(b, network);
    buf_puts(b, " ");
    buf_put_u64(b, cid);
}

/* Offset of the line equal to want, or -1. */
static long find_line(const astate *s, slice want)
{
    size_t off = 0;
    while (off < s->n) {
        const char *nl = memchr(s->text + off, '\n', s->n - off);
        size_t k = nl ? (size_t)(nl - (s->text + off)) : s->n - off;
        if (slice_eq(slice_make(s->text + off, k), want))
            return (long)off;
        off += k + 1u;
    }
    return -1;
}

int astate_device_registered(const astate *s, const char *network, uint32_t cid)
{
    buf b;
    int r;
    buf_init(&b, 512);
    device_line(&b, network, cid);
    r = !b.err && find_line(s, buf_slice(&b)) >= 0;
    buf_free(&b);
    return r;
}

int astate_set_device(astate *s, const char *network, uint32_t cid, int registered)
{
    buf b;
    long at;
    int r = 0;
    buf_init(&b, 512);
    device_line(&b, network, cid);
    if (b.err) {
        buf_free(&b);
        return -1;
    }
    at = find_line(s, buf_slice(&b));
    if (registered && at < 0) {
        if (s->n + b.len + 1u > sizeof s->text)
            r = -1;
        else
            add_line(s, buf_slice(&b));
    } else if (!registered && at >= 0) {
        size_t from = (size_t)at, k = b.len + 1u;
        if (from + k > s->n)
            k = s->n - from;
        memmove(s->text + from, s->text + from + k, s->n - from - k);
        s->n -= k;
    }
    buf_free(&b);
    return r;
}

int astate_device_key(const astate *s, uint8_t secret[64])
{
    char path[600];
    uint8_t pub[32];
    int created = 0;
    if (fs_mkdir_utf8(s->dir) != 0) {
        log_error("adapter: cannot create %s", s->dir);
        return -1;
    }
    if (astate_path(s, "device.key", path, sizeof path) != 0)
        return -1;
    if (keys_load_or_create_identity(path, pub, secret, &created) != 0)
        return -1;
    if (created)
        log_info("adapter: new device key in %s", path);
    return 0;
}

/* ---- the resume state --------------------------------------------------------------- */

#define RESUME_MAGIC "openfsd-resume-v1"

void astate_resume_check(const uint8_t salt[16], const char *pw, size_t n, uint8_t check[32])
{
    hmac_sha256(salt, 16, pw, n, check);
}

static void put_b64(buf *b, const uint8_t *p, size_t n)
{
    char tmp[256];
    size_t k;
    if (base64_encoded_len(n, 1) >= sizeof tmp) {
        b->err = 1;
        return;
    }
    k = base64_encode(p, n, tmp, 1);
    buf_put(b, tmp, k);
    crypto_wipe_mem(tmp, sizeof tmp);
}

int astate_resume_format(const astate_resume *x, char *out, size_t cap)
{
    buf b;
    char hex[33];
    int n;
    const v2c_resume *r = &x->r;
    if (r->len == 0 || r->len > sizeof r->token || cap == 0)
        return -1;
    buf_init(&b, cap - 1u);
    buf_puts(&b, "# openfsd resume state. Secret; expires by itself; deleted at logoff.\n" RESUME_MAGIC "\n");
    buf_puts(&b, "server ");
    buf_put_u64(&b, r->server.addr.family);
    buf_putc(&b, ' ');
    hex_encode(r->server.addr.ip, 16, hex);
    buf_put(&b, hex, 32);
    buf_putc(&b, ' ');
    buf_put_u64(&b, r->server.addr.port);
    buf_putc(&b, ' ');
    put_b64(&b, r->server.pub, 32);
    buf_puts(&b, "\nsession ");
    {
        uint8_t id[8];
        size_t i;
        for (i = 0; i < 8; i++)
            id[i] = (uint8_t)(r->session >> (56u - 8u * i));
        hex_encode(id, 8, hex);
        buf_put(&b, hex, 16);
    }
    buf_puts(&b, "\ncid ");
    buf_put_u64(&b, r->cid);
    buf_puts(&b, "\nrole ");
    buf_put_u64(&b, r->role);
    buf_puts(&b, "\nlabel ");
    buf_puts(&b, r->label);
    buf_puts(&b, "\nexpires ");
    buf_put_i64(&b, r->expires);
    buf_puts(&b, "\nseq ");
    buf_put_u64(&b, r->seq);
    buf_puts(&b, "\ncheck ");
    put_b64(&b, x->salt, sizeof x->salt);
    buf_putc(&b, ' ');
    put_b64(&b, x->check, sizeof x->check);
    buf_puts(&b, "\ntoken ");
    put_b64(&b, r->token, r->len);
    buf_puts(&b, "\n");
    if (b.err || b.len >= cap) {
        crypto_wipe_mem(b.p, b.cap);
        buf_free(&b);
        return -1;
    }
    memcpy(out, b.p, b.len);
    out[b.len] = '\0';
    n = (int)b.len;
    crypto_wipe_mem(b.p, b.cap);
    buf_free(&b);
    return n;
}

static int unhex(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static int hex_exact(slice s, uint8_t *out, size_t n)
{
    size_t i;
    if (s.n != 2u * n)
        return -1;
    for (i = 0; i < n; i++) {
        int a = unhex(s.p[2u * i]), b = unhex(s.p[2u * i + 1u]);
        if (a < 0 || b < 0)
            return -1;
        out[i] = (uint8_t)(a << 4 | b);
    }
    return 0;
}

static int b64_exact(slice s, uint8_t *out, size_t n)
{
    uint8_t tmp[256];
    size_t k = base64_decode(s, tmp, sizeof tmp);
    int ok = k == n;
    if (ok)
        memcpy(out, tmp, n);
    crypto_wipe_mem(tmp, sizeof tmp);
    return ok ? 0 : -1;
}

/* The next space-separated word of *s. */
static slice word(slice *s)
{
    size_t i = 0;
    slice w;
    while (i < s->n && s->p[i] != ' ')
        i++;
    w = slice_make(s->p, i);
    *s = slice_drop(*s, i < s->n ? i + 1u : i);
    return w;
}

int astate_resume_parse(const char *text, size_t n, astate_resume *x)
{
    size_t off = 0;
    unsigned seen = 0;
    int version = 0;
    memset(x, 0, sizeof *x);
    while (off < n) {
        const char *nl = memchr(text + off, '\n', n - off);
        size_t k = nl ? (size_t)(nl - (text + off)) : n - off;
        slice line = slice_make(text + off, k), key;
        off += k + (nl ? 1u : 0u);
        if (line.n > 0 && line.p[line.n - 1u] == '\r')
            line.n--;
        if (line.n == 0 || line.p[0] == '#')
            continue;
        if (!version) {
            if (!slice_eq_cstr(line, RESUME_MAGIC))
                goto bad;
            version = 1;
            continue;
        }
        key = word(&line);
        if (slice_eq_cstr(key, "server")) {
            int fam, port;
            if (slice_to_int(word(&line), 4, 6, &fam) != 0 || (fam != 4 && fam != 6) ||
                hex_exact(word(&line), x->r.server.addr.ip, 16) != 0 ||
                slice_to_int(word(&line), 1, 65535, &port) != 0 || b64_exact(word(&line), x->r.server.pub, 32) != 0 ||
                line.n != 0)
                goto bad;
            x->r.server.addr.family = (uint8_t)fam;
            x->r.server.addr.port = (uint16_t)port;
            seen |= 1u;
        } else if (slice_eq_cstr(key, "session")) {
            uint8_t id[8];
            size_t i;
            if (hex_exact(line, id, 8) != 0)
                goto bad;
            for (i = 0; i < 8; i++)
                x->r.session = x->r.session << 8 | id[i];
            if (x->r.session == 0)
                goto bad;
            seen |= 2u;
        } else if (slice_eq_cstr(key, "cid")) {
            int cid;
            if (slice_to_int(line, 1, 2147483647, &cid) != 0)
                goto bad;
            x->r.cid = (uint32_t)cid;
            seen |= 4u;
        } else if (slice_eq_cstr(key, "role")) {
            int role;
            if (slice_to_int(line, 0, 255, &role) != 0)
                goto bad;
            x->r.role = (uint8_t)role;
            seen |= 8u;
        } else if (slice_eq_cstr(key, "label")) {
            if (line.n == 0 || line.n >= sizeof x->r.label || !v2_label_valid(line))
                goto bad;
            memcpy(x->r.label, line.p, line.n);
            x->r.label[line.n] = '\0';
            seen |= 16u;
        } else if (slice_eq_cstr(key, "expires")) {
            int64_t e;
            if (slice_to_i64(line, &e) != 0)
                goto bad;
            x->r.expires = (long long)e;
            seen |= 32u;
        } else if (slice_eq_cstr(key, "seq")) {
            int seq;
            if (slice_to_int(line, 0, 65535, &seq) != 0)
                goto bad;
            x->r.seq = (uint16_t)seq;
            seen |= 256u;
        } else if (slice_eq_cstr(key, "check")) {
            if (b64_exact(word(&line), x->salt, sizeof x->salt) != 0 ||
                b64_exact(word(&line), x->check, sizeof x->check) != 0 || line.n != 0)
                goto bad;
            seen |= 64u;
        } else if (slice_eq_cstr(key, "token")) {
            uint8_t tmp[256];
            size_t k2 = base64_decode(line, tmp, sizeof tmp);
            if (k2 == (size_t)-1 || k2 < 16u || k2 > sizeof x->r.token) {
                crypto_wipe_mem(tmp, sizeof tmp);
                goto bad;
            }
            memcpy(x->r.token, tmp, k2);
            x->r.len = k2;
            crypto_wipe_mem(tmp, sizeof tmp);
            seen |= 128u;
        }
        /* unknown keys: a later version's additions */
    }
    if (version && seen == 511u)
        return 0;
bad:
    crypto_wipe_mem(x, sizeof *x);
    return -1;
}

void astate_resume_write(const char *path, const astate_resume *r)
{
    char text[ASTATE_RESUME_MAX];
    int n;
    if (r == NULL) {
        (void)keys_private_remove(path);
        return;
    }
    n = astate_resume_format(r, text, sizeof text);
    if (n > 0)
        (void)keys_private_write(path, text, (size_t)n);
    crypto_wipe_mem(text, sizeof text);
}

int astate_resume_read(const char *path, long long unix_now, astate_resume *out)
{
    char text[ASTATE_RESUME_MAX];
    size_t n = 0;
    int ok = 0;
    if (keys_private_read(path, text, sizeof text, &n) == 0) {
        ok = astate_resume_parse(text, n, out) == 0 && out->r.expires > unix_now;
        if (!ok) {
            log_info("adapter: the saved session in %s has expired or is unreadable; logging in afresh", path);
            crypto_wipe_mem(out, sizeof *out);
            (void)keys_private_remove(path);
        }
    }
    crypto_wipe_mem(text, sizeof text);
    return ok;
}

void astate_remember(astate *s, const char *network, uint32_t cid, int registered)
{
    if (astate_device_registered(s, network, cid) == registered)
        return;
    if (astate_set_device(s, network, cid, registered) == 0)
        (void)astate_save(s);
    if (registered)
        log_info("adapter: device key registered; the next logins send no password");
}
