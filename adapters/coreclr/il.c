/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* See il.h. */
#include "il.h"

enum {
    T_VOID = 0x01, T_STRING = 0x0e, T_PTR = 0x0f, T_BYREF = 0x10, T_VALUETYPE = 0x11, T_CLASS = 0x12, T_ARRAY = 0x14,
    T_GENERICINST = 0x15, T_TYPEDBYREF = 0x16, T_I = 0x18, T_U = 0x19, T_OBJECT = 0x1c, T_SZARRAY = 0x1d,
    T_CMOD_REQD = 0x1f, T_CMOD_OPT = 0x20
};
enum { SIG_GENERIC = 0x10, SIG_HASTHIS = 0x20, SIG_EXPLICIT = 0x40, SIG_KIND = 0x0f };
enum { OP_LDARG_0 = 0x02, OP_LDARG_S = 0x0e, OP_POP = 0x26, OP_CALL = 0x28, OP_RET = 0x2a, OP_CALLVIRT = 0x6f, OP_LDSTR = 0x72 };

typedef struct {
    const uint8_t *p;
    size_t n, at;
} reader;

/* A compressed number. 0, or -1. */
static int number(reader *r, uint32_t *v)
{
    const uint8_t *p = r->p + r->at;
    size_t left = r->n - r->at;
    if (left >= 1 && (p[0] & 0x80) == 0) {
        *v = p[0];
        r->at += 1;
    } else if (left >= 2 && (p[0] & 0xc0) == 0x80) {
        *v = (uint32_t)(p[0] & 0x3f) << 8 | p[1];
        r->at += 2;
    } else if (left >= 4 && (p[0] & 0xe0) == 0xc0) {
        *v = (uint32_t)(p[0] & 0x1f) << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
        r->at += 4;
    } else {
        return -1;
    }
    return 0;
}

static void put_number(buf *b, uint32_t v)
{
    if (v < 0x80u) {
        buf_putc(b, (char)v);
    } else if (v < 0x4000u) {
        buf_putc(b, (char)(v >> 8 | 0x80u));
        buf_putc(b, (char)v);
    } else {
        buf_putc(b, (char)(v >> 24 | 0xc0u));
        buf_putc(b, (char)(v >> 16));
        buf_putc(b, (char)(v >> 8));
        buf_putc(b, (char)v);
    }
}

/* One type: goes past it. */
static int type(reader *r, int depth)
{
    uint32_t v, i, n;
    int t;
    if (depth > 16 || r->at >= r->n)
        return -1;
    t = r->p[r->at++];
    if ((t >= T_VOID && t <= T_STRING) || t == T_TYPEDBYREF || t == T_I || t == T_U || t == T_OBJECT)
        return 0;
    switch (t) {
    case T_VALUETYPE:
    case T_CLASS: return number(r, &v);
    case T_PTR:
    case T_BYREF:
    case T_SZARRAY: return type(r, depth + 1);
    case T_CMOD_REQD:
    case T_CMOD_OPT: return number(r, &v) != 0 ? -1 : type(r, depth + 1);
    case T_GENERICINST:
        if (r->at >= r->n || (r->p[r->at] != T_CLASS && r->p[r->at] != T_VALUETYPE))
            return -1;
        r->at++;
        if (number(r, &v) != 0 || number(r, &n) != 0)
            return -1;
        for (i = 0; i < n; i++)
            if (type(r, depth + 1) != 0)
                return -1;
        return 0;
    case T_ARRAY: { /* type, rank, sizes, lower bounds */
        int part;
        if (type(r, depth + 1) != 0 || number(r, &v) != 0)
            return -1;
        for (part = 0; part < 2; part++) {
            if (number(r, &n) != 0)
                return -1;
            for (i = 0; i < n; i++)
                if (number(r, &v) != 0)
                    return -1;
        }
        return 0;
    }
    default: return -1; /* type parameters, function pointers: nothing that is replaced has them */
    }
}

/* Reads all of it: where the parameters begin, and how many there are. */
static int method(const uint8_t *sig, size_t n, uint32_t *count, size_t *ret, size_t *params)
{
    reader r;
    uint32_t i;
    r.p = sig;
    r.n = n;
    r.at = 1;
    if (n < 3 || (sig[0] & (SIG_GENERIC | SIG_EXPLICIT | SIG_KIND)) != 0 || number(&r, count) != 0 ||
        *count >= OCR_ARGS_MAX)
        return -1;
    *ret = r.at;
    if (type(&r, 0) != 0)
        return -1;
    *params = r.at;
    for (i = 0; i < *count; i++)
        if (type(&r, 0) != 0)
            return -1;
    return r.at == n ? 0 : -1;
}

int ocr_sig_args(const uint8_t *sig, size_t n, int *has_this, int *is_void)
{
    uint32_t count;
    size_t ret, params;
    if (method(sig, n, &count, &ret, &params) != 0)
        return -1;
    *has_this = (sig[0] & SIG_HASTHIS) != 0;
    *is_void = params - ret == 1u && sig[ret] == T_VOID;
    return (int)count + *has_this;
}

int ocr_sig_static(buf *out, const uint8_t *sig, size_t n)
{
    uint32_t count;
    size_t ret, params;
    int self;
    if (method(sig, n, &count, &ret, &params) != 0)
        return -1;
    self = (sig[0] & SIG_HASTHIS) != 0;
    buf_putc(out, 0);
    put_number(out, count + (uint32_t)self);
    buf_put(out, sig + ret, params - ret);
    if (self)
        buf_putc(out, T_OBJECT);
    buf_put(out, sig + params, n - params);
    return out->err ? -1 : 0;
}

int ocr_sig_class(buf *out, uint32_t type_token)
{
    uint32_t table = type_token >> 24, row = type_token & 0xffffffu, tag;
    switch (table) {
    case 0x02: tag = 0; break; /* TypeDef */
    case 0x01: tag = 1; break; /* TypeRef */
    case 0x1b: tag = 2; break; /* TypeSpec */
    default: return -1;
    }
    buf_putc(out, T_CLASS);
    put_number(out, row << 2 | tag);
    return out->err ? -1 : 0;
}

/* ---- bodies -------------------------------------------------------------- */

static void le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

typedef struct {
    uint8_t p[128]; /* OCR_ARGS_MAX arguments of 2 bytes, and a few calls */
    size_t n;
} code;

static void op(code *c, int o) { c->p[c->n++] = (uint8_t)o; }
static void op_token(code *c, int o, uint32_t token)
{
    op(c, o);
    le32(c->p + c->n, token);
    c->n += 4;
}
static void op_args(code *c, int args)
{
    int i;
    for (i = 0; i < args; i++) {
        if (i < 4) {
            op(c, OP_LDARG_0 + i);
        } else {
            op(c, OP_LDARG_S);
            op(c, i);
        }
    }
}

/* The header, and the code after it. */
static int body(buf *out, const code *c, int stack)
{
    if (c->n < 64 && stack <= 8) {
        buf_putc(out, (char)(c->n << 2 | 0x2u));
    } else {
        uint8_t h[12] = {0x03, 0x30, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}; /* fat, 3 words, no locals */
        h[2] = (uint8_t)stack;
        le32(h + 4, (uint32_t)c->n);
        buf_put(out, h, sizeof h);
    }
    buf_put(out, c->p, c->n);
    return out->err ? -1 : 0;
}

int ocr_body_forward(buf *out, int args, uint32_t base, uint32_t target)
{
    code c;
    c.n = 0;
    if (args < 0 || args > OCR_ARGS_MAX || (base != 0 && args < 1))
        return -1;
    if (base != 0) {
        op(&c, OP_LDARG_0);
        op_token(&c, OP_CALL, base);
    }
    op_args(&c, args);
    op_token(&c, OP_CALL, target);
    op(&c, OP_RET);
    return body(out, &c, args > 1 ? args : 1);
}

int ocr_body_entry(buf *out, int args, uint32_t get_default, uint32_t path, uint32_t load, uint32_t start,
                   uint32_t original)
{
    code c;
    c.n = 0;
    if (args < 0 || args > OCR_ARGS_MAX)
        return -1;
    op_token(&c, OP_CALL, get_default);
    op_token(&c, OP_LDSTR, path);
    op_token(&c, OP_CALLVIRT, load);
    op(&c, OP_POP);
    op_token(&c, OP_CALL, start);
    op_args(&c, args);
    op_token(&c, OP_CALL, original);
    op(&c, OP_RET);
    return body(out, &c, args > 2 ? args : 2);
}
