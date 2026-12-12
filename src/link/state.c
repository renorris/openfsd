/* The link's state directory (see state.h). */
#include "link/state.h"

#include <stdio.h>
#include <string.h>

#include "app/keys.h"
#include "core/buf.h"
#include "core/log.h"
#include "core/slice.h"
#include "core/thread.h"
#include "net/fs.h"
#include "v2/msg.h"

static int path_of(const lnk_state *s, const char *name, char *out, size_t cap)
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

int lnk_p2p_parse(const char *s)
{
    if (strcmp(s, "off") == 0)
        return V2_P2P_OFF;
    if (strcmp(s, "group") == 0)
        return V2_P2P_GROUP;
    if (strcmp(s, "nearby") == 0)
        return V2_P2P_NEARBY;
    return -1;
}

const char *lnk_p2p_name(int p2p)
{
    switch (p2p) {
    case V2_P2P_OFF: return "off";
    case V2_P2P_GROUP: return "group";
    case V2_P2P_NEARBY: return "nearby";
    default: return "unset";
    }
}

static void add_line(lnk_state *s, slice line)
{
    if (s->n + line.n + 1u > sizeof s->text)
        return;
    memcpy(s->text + s->n, line.p, line.n);
    s->n += line.n;
    s->text[s->n++] = '\n';
}

int lnk_state_load(lnk_state *s, const char *dir)
{
    char path[600], data[LNK_STATE_MAX];
    size_t n, off = 0;
    FILE *f;
    memset(s, 0, sizeof *s);
    s->p2p = LNK_P2P_UNSET;
    n = strlen(dir);
    if (n == 0 || n >= sizeof s->dir)
        return -1;
    memcpy(s->dir, dir, n + 1u);
    if (path_of(s, "link.conf", path, sizeof path) != 0)
        return -1;
    f = fopen(path, "rb");
    if (f == NULL)
        return 0;
    n = fread(data, 1, sizeof data, f);
    fclose(f);
    if (n == sizeof data) {
        log_error("link: %s is too long", path);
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
                s->p2p = lnk_p2p_parse(v);
            }
            continue;
        }
        if (line.n > 0)
            add_line(s, line);
    }
    return 0;
}

int lnk_state_save(const lnk_state *s)
{
    char path[600], tmp[620];
    FILE *f;
    int ok;
    if (fs_mkdir(s->dir) != 0 || path_of(s, "link.conf", path, sizeof path) != 0 ||
        path_of(s, "link.conf.new", tmp, sizeof tmp) != 0)
        return -1;
    f = fopen(tmp, "wb");
    if (f == NULL) {
        log_error("link: cannot write %s", tmp);
        return -1;
    }
    ok = fputs("# openfsd link settings\n", f) >= 0;
    if (s->p2p != LNK_P2P_UNSET)
        ok = ok && fputs("p2p ", f) >= 0 && fputs(lnk_p2p_name(s->p2p), f) >= 0 && fputs("\n", f) >= 0;
    if (s->p2p_group[0])
        ok = ok && fputs("p2p-group ", f) >= 0 && fputs(s->p2p_group, f) >= 0 && fputs("\n", f) >= 0;
    if (s->n > 0)
        ok = ok && fwrite(s->text, 1, s->n, f) == s->n;
    ok = ok && file_sync(f) == 0;
    if (fclose(f) != 0)
        ok = 0;
    if (!ok || file_replace(tmp, path) != 0) {
        log_error("link: cannot write %s", path);
        (void)remove(tmp);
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
static long find_line(const lnk_state *s, slice want)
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

int lnk_state_device_registered(const lnk_state *s, const char *network, uint32_t cid)
{
    buf b;
    int r;
    buf_init(&b, 512);
    device_line(&b, network, cid);
    r = !b.err && find_line(s, buf_slice(&b)) >= 0;
    buf_free(&b);
    return r;
}

int lnk_state_set_device(lnk_state *s, const char *network, uint32_t cid, int registered)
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

int lnk_state_device_key(const lnk_state *s, uint8_t secret[64])
{
    char path[600];
    uint8_t pub[32];
    int created = 0;
    if (fs_mkdir(s->dir) != 0) {
        log_error("link: cannot create %s", s->dir);
        return -1;
    }
    if (path_of(s, "device.key", path, sizeof path) != 0)
        return -1;
    if (keys_load_or_create_identity(path, pub, secret, &created) != 0)
        return -1;
    if (created)
        log_info("link: new device key in %s", path);
    return 0;
}
