/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What replaces a method of a .NET client on macOS (adapters/coreclr/il.h): signatures and method bodies, byte for
 * byte. The numbers are the examples of ECMA-335, II.23.2. */
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "../../adapters/coreclr/il.h"

#define BYTES(...) (const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__})

static int same(buf *b, const uint8_t *want, size_t n)
{
    int ok = !b->err && b->len == n && (n == 0 || memcmp(b->p, want, n) == 0);
    buf_free(b);
    buf_init(b, 256);
    return ok;
}

static void test_signatures(void)
{
    buf b;
    int self, nothing;
    size_t i;
    buf_init(&b, 256);
    T_CASE("adapter_il signatures");
    /* static void () */
    T_EQ_INT(ocr_sig_args(BYTES(0x00, 0x00, 0x01), &self, &nothing), 0);
    T_ASSERT(!self && nothing);
    /* void (this) */
    T_EQ_INT(ocr_sig_args(BYTES(0x20, 0x00, 0x01), &self, &nothing), 1);
    T_ASSERT(self && nothing);
    T_EQ_INT(ocr_sig_static(&b, BYTES(0x20, 0x00, 0x01)), 0);
    T_ASSERT(same(&b, BYTES(0x00, 0x01, 0x01, 0x1c)));
    /* bool (this, string, int32&, a value type, a class) */
    T_EQ_INT(ocr_sig_args(BYTES(0x20, 0x04, 0x02, 0x0e, 0x10, 0x08, 0x11, 0x49, 0x12, 0x80, 0x81), &self, &nothing), 5);
    T_ASSERT(self && !nothing);
    T_EQ_INT(ocr_sig_static(&b, BYTES(0x20, 0x04, 0x02, 0x0e, 0x10, 0x08, 0x11, 0x49, 0x12, 0x80, 0x81)), 0);
    T_ASSERT(same(&b, BYTES(0x00, 0x05, 0x02, 0x1c, 0x0e, 0x10, 0x08, 0x11, 0x49, 0x12, 0x80, 0x81)));
    /* a static one stays as it is: List<string>[] (Dictionary<int, byte[]>, int[2,3]) */
    T_EQ_INT(ocr_sig_static(&b, BYTES(0x00, 0x02, 0x1d, 0x15, 0x12, 0x05, 0x01, 0x0e, 0x15, 0x12, 0x09, 0x02, 0x08, 0x1d, 0x05,
                                      0x14, 0x08, 0x02, 0x02, 0x02, 0x03, 0x00)), 0);
    T_ASSERT(same(&b, BYTES(0x00, 0x02, 0x1d, 0x15, 0x12, 0x05, 0x01, 0x0e, 0x15, 0x12, 0x09, 0x02, 0x08, 0x1d, 0x05,
                            0x14, 0x08, 0x02, 0x02, 0x02, 0x03, 0x00)));
    /* an init-only setter: void modreq(IsExternalInit) (this, bool). It does return nothing, but not plainly */
    T_EQ_INT(ocr_sig_args(BYTES(0x20, 0x01, 0x1f, 0x09, 0x01, 0x02), &self, &nothing), 2);
    T_ASSERT(self && !nothing);

    T_CASE("adapter_il signatures that are refused");
    T_EQ_INT(ocr_sig_args(BYTES(0x30, 0x01, 0x00, 0x01), &self, &nothing), -1); /* a generic method */
    T_EQ_INT(ocr_sig_args(BYTES(0x20, 0x01, 0x01, 0x13, 0x00), &self, &nothing), -1); /* a type's parameter */
    T_EQ_INT(ocr_sig_args(BYTES(0x20, 0x01, 0x01, 0x1b, 0x00), &self, &nothing), -1); /* a function pointer */
    T_EQ_INT(ocr_sig_args(BYTES(0x05, 0x00, 0x01), &self, &nothing), -1); /* another kind of call */
    T_EQ_INT(ocr_sig_args(BYTES(0x20, 0x00, 0x01, 0x01), &self, &nothing), -1); /* more than it says */
    T_EQ_INT(ocr_sig_args(BYTES(0x20, 0x10, 0x01), &self, &nothing), -1); /* too many */
    {
        static const uint8_t whole[] = {0x20, 0x04, 0x02, 0x0e, 0x10, 0x08, 0x15, 0x12, 0x49, 0x01, 0x0e, 0x12, 0x80, 0x81};
        T_EQ_INT(ocr_sig_args(whole, sizeof whole, &self, &nothing), 5);
        for (i = 0; i < sizeof whole; i++)
            T_EQ_INT(ocr_sig_args(whole, i, &self, &nothing), -1); /* cut off anywhere */
    }
    {
        uint8_t deep[40];
        memset(deep, 0x1d, sizeof deep); /* an array of arrays of arrays... */
        deep[0] = 0;
        deep[1] = 0;
        deep[sizeof deep - 1] = 0x08;
        T_EQ_INT(ocr_sig_args(deep, sizeof deep, &self, &nothing), -1);
    }
    buf_free(&b);
}

static void test_types(void)
{
    buf b;
    buf_init(&b, 256);
    T_CASE("adapter_il types");
    T_EQ_INT(ocr_sig_class(&b, 0x01000012u), 0); /* the standard's own example: TypeRef 0x12 is 0x49 */
    T_ASSERT(same(&b, BYTES(0x12, 0x49)));
    T_EQ_INT(ocr_sig_class(&b, 0x0200001fu), 0);
    T_ASSERT(same(&b, BYTES(0x12, 0x7c)));
    T_EQ_INT(ocr_sig_class(&b, 0x02000020u), 0);
    T_ASSERT(same(&b, BYTES(0x12, 0x80, 0x80)));
    T_EQ_INT(ocr_sig_class(&b, 0x1b000fffu), 0);
    T_ASSERT(same(&b, BYTES(0x12, 0xbf, 0xfe)));
    T_EQ_INT(ocr_sig_class(&b, 0x02001000u), 0);
    T_ASSERT(same(&b, BYTES(0x12, 0xc0, 0x00, 0x40, 0x00)));
    T_EQ_INT(ocr_sig_class(&b, 0x06000001u), -1); /* a method */
    buf_free(&b);
}

static void test_bodies(void)
{
    buf b;
    buf_init(&b, 256);
    T_CASE("adapter_il bodies");
    T_EQ_INT(ocr_body_forward(&b, 0, 0, 0x0a000001u), 0); /* call, ret */
    T_ASSERT(same(&b, BYTES(6 << 2 | 2, 0x28, 0x01, 0x00, 0x00, 0x0a, 0x2a)));
    T_EQ_INT(ocr_body_forward(&b, 5, 0, 0x0a000203u), 0);
    T_ASSERT(same(&b, BYTES(12 << 2 | 2, 0x02, 0x03, 0x04, 0x05, 0x0e, 0x04, 0x28, 0x03, 0x02, 0x00, 0x0a, 0x2a)));
    T_EQ_INT(ocr_body_forward(&b, 1, 0x0a000007u, 0x0a000001u), 0); /* a constructor: its base's first */
    T_ASSERT(same(&b, BYTES(13 << 2 | 2, 0x02, 0x28, 0x07, 0x00, 0x00, 0x0a, 0x02, 0x28, 0x01, 0x00, 0x00, 0x0a, 0x2a)));
    /* nine values at once do not fit the short header */
    T_EQ_INT(ocr_body_forward(&b, 9, 0, 0x0a000001u), 0);
    T_ASSERT(same(&b, BYTES(0x03, 0x30, 9, 0, 20, 0, 0, 0, 0, 0, 0, 0, 0x02, 0x03, 0x04, 0x05, 0x0e, 4, 0x0e, 5, 0x0e, 6, 0x0e, 7,
                            0x0e, 8, 0x28, 0x01, 0x00, 0x00, 0x0a, 0x2a)));
    T_EQ_INT(ocr_body_forward(&b, OCR_ARGS_MAX, 0x0a000002u, 0x0a000001u), 0);
    T_ASSERT(b.len == 12u + 6u + 4u + 24u + 5u + 1u);
    T_ASSERT(b.len > 4 && (uint8_t)b.p[4] == b.len - 12u);
    buf_free(&b);
    buf_init(&b, 256);
    T_EQ_INT(ocr_body_entry(&b, 1, 0x0a000001u, 0x70000002u, 0x0a000003u, 0x0a000004u, 0x06000005u), 0);
    T_ASSERT(same(&b, BYTES(28 << 2 | 2, 0x28, 1, 0, 0, 0x0a, 0x72, 2, 0, 0, 0x70, 0x6f, 3, 0, 0, 0x0a, 0x26, 0x28, 4, 0, 0, 0x0a,
                            0x02, 0x28, 5, 0, 0, 0x06, 0x2a)));
    T_EQ_INT(ocr_body_forward(&b, OCR_ARGS_MAX + 1, 0, 1), -1);
    T_EQ_INT(ocr_body_forward(&b, 0, 0x0a000007u, 1), -1); /* a base's constructor needs `this` */
    T_EQ_INT(ocr_body_entry(&b, -1, 1, 1, 1, 1, 1), -1);
    buf_free(&b);
}

void suite_adapter_il(void)
{
    test_signatures();
    test_types();
    test_bodies();
}
