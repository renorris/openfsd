/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The records of SWEATBOX_STATE: one const field table a kind, one writer
 * and one reader, like the message catalog (msg.c). See sweatbox.h and
 * docs/protocol-v2.md, "Sweatbox records". */
#include <stddef.h>
#include <string.h>

#include "v2/msg.h"
#include "v2/sweatbox.h"

enum {
    R_U8,  /* uint8_t */
    R_VU,  /* uint32_t varint */
    R_VU64,/* uint64_t varint */
    R_U64, /* uint64_t, eight bytes */
    R_I32, /* int32_t, four bytes */
    R_STR, /* char[size]: at most size - 1 bytes */
    R_PTS, /* v2_sbx_point[size], how many in the uint32_t before it: varint, then two times four bytes each */
    R_HOLDS /* v2_sbx_hold[size], the same: varint, then varint and text each */
};

typedef struct {
    unsigned char kind;
    unsigned short off, size;
} field;

#define F_U8(s, m) {R_U8, (unsigned short)offsetof(s, m), 1}
#define F_VU(s, m) {R_VU, (unsigned short)offsetof(s, m), 4}
#define F_VU64(s, m) {R_VU64, (unsigned short)offsetof(s, m), 8}
#define F_U64(s, m) {R_U64, (unsigned short)offsetof(s, m), 8}
#define F_I32(s, m) {R_I32, (unsigned short)offsetof(s, m), 4}
#define F_STR(s, m) {R_STR, (unsigned short)offsetof(s, m), (unsigned short)sizeof(((s *)0)->m)}
#define F_LIST(k, s, m) {k, (unsigned short)offsetof(s, m), (unsigned short)NF(((s *)0)->m)}
#define NF(a) (sizeof(a) / sizeof((a)[0]))

static const field f_server[] = {
    F_U8(v2_sbx_server, enabled),       F_U8(v2_sbx_server, forced),
    F_U8(v2_sbx_server, may_operate),   F_U8(v2_sbx_server, may_admin),
    F_U8(v2_sbx_server, min_rating),    F_VU(v2_sbx_server, max_sessions),
    F_VU(v2_sbx_server, max_aircraft),
};
static const field f_session[] = {
    F_VU(v2_sbx_session, id),           F_STR(v2_sbx_session, name),
    F_STR(v2_sbx_session, icao),        F_STR(v2_sbx_session, airport),
    F_STR(v2_sbx_session, owner),       F_VU(v2_sbx_session, owner_cid),
    F_U8(v2_sbx_session, paused),       F_U8(v2_sbx_session, mine),
    F_U8(v2_sbx_session, delete_parked), F_U8(v2_sbx_session, spacing),
    F_U8(v2_sbx_session, reports),      F_VU(v2_sbx_session, elapsed_s),
    F_VU(v2_sbx_session, arrivals),     F_VU(v2_sbx_session, departures),
    F_VU(v2_sbx_session, aircraft),     F_VU(v2_sbx_session, waiting),
    F_VU(v2_sbx_session, next_s),       F_VU(v2_sbx_session, freq_khz),
    F_VU(v2_sbx_session, rewind_s),     F_STR(v2_sbx_session, operators),
};
static const field f_aircraft[] = {
    F_U64(v2_sbx_aircraft, session),    F_STR(v2_sbx_aircraft, callsign),
    F_STR(v2_sbx_aircraft, type),       F_U8(v2_sbx_aircraft, engine),
    F_U8(v2_sbx_aircraft, weight),      F_U8(v2_sbx_aircraft, rules),
    F_STR(v2_sbx_aircraft, dep),        F_STR(v2_sbx_aircraft, arr),
    F_VU(v2_sbx_aircraft, cruise_ft),   F_STR(v2_sbx_aircraft, route),
    F_STR(v2_sbx_aircraft, remarks),    F_VU(v2_sbx_aircraft, squawk),
    F_U8(v2_sbx_aircraft, xpdr),        F_I32(v2_sbx_aircraft, lat_e7),
    F_I32(v2_sbx_aircraft, lon_e7),     F_I32(v2_sbx_aircraft, alt_ft),
    F_I32(v2_sbx_aircraft, vs_fpm),     F_VU(v2_sbx_aircraft, gs_kt),
    F_VU(v2_sbx_aircraft, hdg),         F_VU(v2_sbx_aircraft, track),
    F_U8(v2_sbx_aircraft, on_ground),   F_U8(v2_sbx_aircraft, st),
    F_STR(v2_sbx_aircraft, status),     F_STR(v2_sbx_aircraft, todo),
    F_STR(v2_sbx_aircraft, runway),     F_STR(v2_sbx_aircraft, hold_short),
    F_STR(v2_sbx_aircraft, on),         F_I32(v2_sbx_aircraft, want_hdg),
    F_I32(v2_sbx_aircraft, want_alt),   F_I32(v2_sbx_aircraft, want_kt),
    F_U8(v2_sbx_aircraft, landing),     F_U8(v2_sbx_aircraft, cleared_takeoff),
    F_I32(v2_sbx_aircraft, traffic),    F_U8(v2_sbx_aircraft, helo),
    F_VU(v2_sbx_aircraft, way),         F_VU(v2_sbx_aircraft, way_ft),
    F_VU(v2_sbx_aircraft, way_held),
};
static const field f_route[] = {
    F_U64(v2_sbx_route, session),       F_VU(v2_sbx_route, way),
    F_VU(v2_sbx_route, length_ft),      F_VU(v2_sbx_route, back),
    F_LIST(R_PTS, v2_sbx_route, point), F_LIST(R_HOLDS, v2_sbx_route, hold),
};
/* The count of a list is right before it. */
typedef char points_after_count[offsetof(v2_sbx_route, point) == offsetof(v2_sbx_route, npoint) + 4u ? 1 : -1];
typedef char holds_after_count[offsetof(v2_sbx_route, hold) == offsetof(v2_sbx_route, nhold) + 4u ? 1 : -1];
static const field f_file[] = {
    F_U8(v2_sbx_file, kind),            F_STR(v2_sbx_file, name),
    F_STR(v2_sbx_file, icao),           F_STR(v2_sbx_file, owner),
    F_VU(v2_sbx_file, owner_cid),       F_U8(v2_sbx_file, mine),
    F_VU(v2_sbx_file, size),            F_VU(v2_sbx_file, aircraft),
    F_VU64(v2_sbx_file, changed),
};
static const field f_id[] = {{R_VU, 0, 4}};
static const field f_gone[] = {{R_U64, 0, 8}};

/* The fields of a kind (all of them from the start of the union), or NULL. */
static const field *fields_of(uint8_t kind, size_t *n)
{
    switch (kind) {
    case V2_SBX_K_SERVER: *n = NF(f_server); return f_server;
    case V2_SBX_K_SESSION: *n = NF(f_session); return f_session;
    case V2_SBX_K_CURRENT:
    case V2_SBX_K_SESSION_GONE: *n = NF(f_id); return f_id;
    case V2_SBX_K_AIRCRAFT: *n = NF(f_aircraft); return f_aircraft;
    case V2_SBX_K_GONE: *n = NF(f_gone); return f_gone;
    case V2_SBX_K_FILE: *n = NF(f_file); return f_file;
    case V2_SBX_K_FILE_GONE: *n = 2; return f_file; /* its kind and name */
    case V2_SBX_K_RESET: *n = 0; return f_id;
    case V2_SBX_K_ROUTE: *n = NF(f_route); return f_route;
    default: return NULL;
    }
}

/* ---- text ----------------------------------------------------------------- */

/* The length of the character at s.p[i], 0 if it is not one TEXT may hold. */
static size_t char_len(slice s, size_t i)
{
    size_t n;
    for (n = 1; n <= 4 && i + n <= s.n; n++)
        if (v2_text_valid(slice_make(s.p + i, n)))
            return n;
    return 0;
}

/* s as TEXT of at most max bytes, cut at a character; a byte that belongs to
 * none becomes '?'. */
static size_t clean(slice s, char *out, size_t max)
{
    size_t i = 0, n = 0;
    while (i < s.n) {
        size_t k = char_len(s, i);
        if (n + (k ? k : 1u) > max)
            break;
        if (k == 0) {
            out[n++] = '?';
            i++;
            continue;
        }
        memcpy(out + n, s.p + i, k);
        n += k;
        i += k;
    }
    return n;
}

/* ---- writing --------------------------------------------------------------- */

static void put_fixed(buf *b, uint64_t v, unsigned bytes)
{
    while (bytes-- > 0)
        buf_putc(b, (char)(unsigned char)(v >> (8u * bytes)));
}

static void put_text(buf *b, const char *z, size_t size)
{
    char t[256];
    const char *end = memchr(z, '\0', size);
    size_t k = clean(slice_make(z, end ? (size_t)(end - z) : size), t, size - 1u < sizeof t ? size - 1u : sizeof t);
    v2_msg_put_varint(b, k);
    buf_put(b, t, k);
}

static void put_list(buf *b, const field *f, const void *at)
{
    uint32_t n, i;
    memcpy(&n, (const char *)at - sizeof n, sizeof n);
    n = n > f->size ? f->size : n;
    v2_msg_put_varint(b, n);
    for (i = 0; i < n; i++)
        if (f->kind == R_PTS) {
            const v2_sbx_point *p = (const v2_sbx_point *)at + i;
            put_fixed(b, (uint32_t)p->lat_e7, 4);
            put_fixed(b, (uint32_t)p->lon_e7, 4);
        } else {
            const v2_sbx_hold *h = (const v2_sbx_hold *)at + i;
            v2_msg_put_varint(b, h->at);
            put_text(b, h->name, sizeof h->name);
        }
}

static void put_fields(buf *b, const field *f, size_t n, const char *base)
{
    size_t i;
    for (i = 0; i < n; i++) {
        const void *at = base + f[i].off;
        switch (f[i].kind) {
        case R_U8: buf_putc(b, (char)*(const uint8_t *)at); break;
        case R_VU: v2_msg_put_varint(b, *(const uint32_t *)at); break;
        case R_VU64: v2_msg_put_varint(b, *(const uint64_t *)at); break;
        case R_U64: put_fixed(b, *(const uint64_t *)at, 8); break;
        case R_I32: put_fixed(b, (uint32_t)*(const int32_t *)at, 4); break;
        case R_PTS:
        case R_HOLDS: put_list(b, &f[i], at); break;
        default: put_text(b, at, f[i].size); break;
        }
    }
}

int v2_sbx_put(buf *b, const v2_sbx_record *r)
{
    size_t n, len;
    const field *f = fields_of(r->kind, &n);
    buf t;
    int rc = -1;
    if (f == NULL || b->err)
        return -1;
    buf_init(&t, V2_SBX_BODY_MAX);
    put_fields(&t, f, n, (const char *)&r->u);
    len = 1u + v2_msg_varint_len(t.len) + t.len;
    if (!t.err && b->len + len <= V2_SBX_BODY_MAX && buf_reserve(b, len) == 0) {
        buf_putc(b, (char)r->kind);
        v2_msg_put_varint(b, t.len);
        buf_put(b, t.p, t.len);
        rc = 0;
    }
    b->err = rc == 0 ? b->err : 0; /* as before: the caller sends what is there */
    buf_free(&t);
    return rc;
}

/* ---- reading ---------------------------------------------------------------- */

static int get_fixed(slice s, size_t *i, unsigned bytes, uint64_t *out)
{
    uint64_t v = 0;
    if (s.n - *i < bytes)
        return -1;
    while (bytes-- > 0)
        v = v << 8 | (unsigned char)s.p[(*i)++];
    *out = v;
    return 0;
}

static int32_t signed32(uint64_t v)
{
    return v >= 0x80000000u ? (int32_t)((int64_t)v - 0x100000000LL) : (int32_t)v;
}

/* v bytes of text at *at. 0 or -1. */
static int get_text(slice s, size_t *at, uint64_t v, char *to, size_t size)
{
    slice t;
    size_t k;
    if (v > s.n - *at)
        return -1;
    t = slice_make(s.p + *at, (size_t)v);
    *at += (size_t)v;
    if (!v2_text_valid(t))
        return -1;
    k = clean(t, to, size - 1u); /* longer than we know it: a newer writer's */
    to[k] = '\0';
    return 0;
}

/* n things of a list; those there is no room for are passed over. */
static int get_list(slice s, size_t *at, uint64_t n, const field *f, char *to)
{
    uint32_t have = 0;
    uint64_t v, w;
    if (n > s.n - *at) /* each takes more than a byte */
        return -1;
    for (; n > 0; n--)
        if (f->kind == R_PTS) {
            v2_sbx_point *p = (v2_sbx_point *)(void *)to + have;
            if (get_fixed(s, at, 4, &v) != 0 || get_fixed(s, at, 4, &w) != 0)
                return -1;
            if (have == f->size)
                continue;
            p->lat_e7 = signed32(v);
            p->lon_e7 = signed32(w);
            have++;
        } else {
            v2_sbx_hold h;
            memset(&h, 0, sizeof h);
            if (v2_msg_get_varint((const unsigned char *)s.p, s.n, at, &v) != V2_MSG_OK || v > 0xFFFFFFFFu ||
                v2_msg_get_varint((const unsigned char *)s.p, s.n, at, &w) != V2_MSG_OK ||
                get_text(s, at, w, h.name, sizeof h.name) != 0)
                return -1;
            if (have == f->size)
                continue;
            h.at = (uint32_t)v;
            memcpy((v2_sbx_hold *)(void *)to + have++, &h, sizeof h);
        }
    memcpy(to - sizeof have, &have, sizeof have);
    return 0;
}

/* The fields present; those missing at the end stay zero. 0 or -1. */
static int get_fields(slice s, const field *f, size_t n, char *base)
{
    size_t i, at = 0;
    for (i = 0; i < n && at < s.n; i++) {
        void *to = base + f[i].off;
        uint64_t v;
        if (f[i].kind == R_U8 || f[i].kind == R_U64 || f[i].kind == R_I32) {
            if (get_fixed(s, &at, f[i].size, &v) != 0)
                return -1;
        } else if (v2_msg_get_varint((const unsigned char *)s.p, s.n, &at, &v) != V2_MSG_OK) {
            return -1;
        }
        switch (f[i].kind) {
        case R_U8: *(uint8_t *)to = (uint8_t)v; break;
        case R_U64:
        case R_VU64: *(uint64_t *)to = v; break;
        case R_I32: *(int32_t *)to = signed32(v); break;
        case R_VU:
            if (v > 0xFFFFFFFFu)
                return -1;
            *(uint32_t *)to = (uint32_t)v;
            break;
        case R_PTS:
        case R_HOLDS:
            if (get_list(s, &at, v, &f[i], to) != 0)
                return -1;
            break;
        default:
            if (get_text(s, &at, v, to, f[i].size) != 0)
                return -1;
            break;
        }
    }
    return 0;
}

int v2_sbx_next(slice body, size_t *at, v2_sbx_record *out)
{
    while (*at < body.n) {
        uint8_t kind = (uint8_t)body.p[*at];
        size_t i = *at + 1u, n;
        const field *f = fields_of(kind, &n);
        uint64_t len;
        slice s;
        if (v2_msg_get_varint((const unsigned char *)body.p, body.n, &i, &len) != V2_MSG_OK || len > body.n - i)
            return -1;
        s = slice_make(body.p + i, (size_t)len);
        *at = i + (size_t)len;
        if (f == NULL)
            continue;
        memset(out, 0, sizeof *out);
        out->kind = kind;
        return get_fields(s, f, n, (char *)&out->u) == 0 ? 1 : -1;
    }
    return 0;
}

int v2_sbx_filename_ok(slice name)
{
    size_t i;
    if (name.n < 1 || name.n > V2_SBX_FILENAME_MAX)
        return 0;
    for (i = 0; i < name.n; i++) {
        char c = name.p[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '.' ||
              c == '_' || c == '-' || c == '(' || c == ')'))
            return 0;
    }
    return name.p[0] != ' ' && name.p[0] != '.' && name.p[name.n - 1u] != ' ' && name.p[name.n - 1u] != '.';
}
