#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "crypto/crypto.h"

static void check_hex(const unsigned char *d, size_t n, const char *want)
{
    char hex[64];
    hex_encode(d, n, hex);
    T_EQ_MEM(hex, 2 * n, want);
}

static void test_md5(void)
{
    unsigned char d[16];
    md5_ctx c;
    size_t i;
    T_CASE("md5 RFC 1321");
    md5("", 0, d);
    check_hex(d, 16, "d41d8cd98f00b204e9800998ecf8427e");
    md5("abc", 3, d);
    check_hex(d, 16, "900150983cd24fb0d6963f7d28e17f72");
    md5("message digest", 14, d);
    check_hex(d, 16, "f96b697d7cb7938d525a2f31aaf161d0");
    T_CASE("md5 incremental");
    md5_init(&c);
    for (i = 0; i < 8; i++)
        md5_update(&c, "1234567890", 10);
    md5_final(&c, d);
    check_hex(d, 16, "57edf4a22be3c955ac49da2e2107b67a");
}

static void test_sha256(void)
{
    unsigned char d[32];
    sha256_ctx c;
    char *mil;
    size_t i;
    T_CASE("sha256 FIPS 180");
    sha256("", 0, d);
    check_hex(d, 32, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    sha256("abc", 3, d);
    check_hex(d, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, d);
    check_hex(d, 32, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    T_CASE("sha256 million a, odd chunks");
    mil = malloc(1000000);
    T_ASSERT(mil != NULL);
    if (mil) {
        memset(mil, 'a', 1000000);
        sha256_init(&c);
        for (i = 0; i < 1000000; i += 997)
            sha256_update(&c, mil + i, 1000000 - i < 997 ? 1000000 - i : 997);
        sha256_final(&c, d);
        check_hex(d, 32, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
        free(mil);
    }

    T_CASE("hmac-sha256 RFC 4231");
    {
        unsigned char k1[20], k6[131];
        memset(k1, 0x0b, sizeof k1);
        memset(k6, 0xaa, sizeof k6);
        hmac_sha256(k1, sizeof k1, "Hi There", 8, d);
        check_hex(d, 32, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
        hmac_sha256("Jefe", 4, "what do ya want for nothing?", 28, d);
        check_hex(d, 32, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
        hmac_sha256(k6, sizeof k6, "Test Using Larger Than Block-Size Key - Hash Key First", 54, d);
        check_hex(d, 32, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
    }
}

static void test_base64(void)
{
    static const struct {
        const char *in, *std, *url;
    } V[] = {
        {"", "", ""},
        {"f", "Zg==", "Zg"},
        {"fo", "Zm8=", "Zm8"},
        {"foo", "Zm9v", "Zm9v"},
        {"foob", "Zm9vYg==", "Zm9vYg"},
        {"fooba", "Zm9vYmE=", "Zm9vYmE"},
        {"foobar", "Zm9vYmFy", "Zm9vYmFy"},
        {"\xfb\xff", "+/8=", "-_8"},
    };
    char out[16];
    unsigned char dec[16];
    size_t i, n;
    T_CASE("base64 RFC 4648");
    for (i = 0; i < sizeof V / sizeof V[0]; i++) {
        size_t len = strlen(V[i].in);
        n = base64_encode((const unsigned char *)V[i].in, len, out, 0);
        T_EQ_MEM(out, n, V[i].std);
        T_EQ_INT(n, base64_encoded_len(len, 0));
        n = base64_encode((const unsigned char *)V[i].in, len, out, 1);
        T_EQ_MEM(out, n, V[i].url);
        T_EQ_INT(n, base64_encoded_len(len, 1));
        T_EQ_INT(base64_decode(slice_cstr(V[i].std), dec, sizeof dec), len);
        T_EQ_MEM(dec, len, V[i].in);
        T_EQ_INT(base64_decode(slice_cstr(V[i].url), dec, sizeof dec), len);
        T_EQ_MEM(dec, len, V[i].in);
    }
    T_CASE("base64 rejects malformed");
    T_ASSERT(base64_decode(slice_cstr("Zg="), dec, sizeof dec) == 1);
    T_ASSERT(base64_decode(slice_cstr("Z"), dec, sizeof dec) == (size_t)-1);
    T_ASSERT(base64_decode(slice_cstr("Zh=="), dec, sizeof dec) == (size_t)-1); /* stray bits */
    T_ASSERT(base64_decode(slice_cstr("Zm9v!"), dec, sizeof dec) == (size_t)-1);
    T_ASSERT(base64_decode(slice_cstr("Zg==="), dec, sizeof dec) == (size_t)-1);
    T_ASSERT(base64_decode(slice_cstr("Zm9vYmFy"), dec, 5) == (size_t)-1);
}

static void test_misc(void)
{
    unsigned char a[32], b[32];
    T_CASE("crypto_equal");
    T_ASSERT(crypto_equal("abc", "abc", 3));
    T_ASSERT(!crypto_equal("abc", "abd", 3));
    T_ASSERT(crypto_equal("", "", 0));
    T_CASE("crypto_random");
    T_EQ_INT(crypto_random(a, sizeof a), 0);
    T_EQ_INT(crypto_random(b, sizeof b), 0);
    T_ASSERT(memcmp(a, b, sizeof a) != 0);
}

static void test_bcrypt(void)
{
    /* $2a$ hashes made by golang.org/x/crypto/bcrypt (the library every legacy
     * openfsd deployment used); $2y$ by Apache htpasswd; the two $2a$05$ vectors
     * are the classic crypt_blowfish ones, confirmed with x/crypto. */
    static const struct {
        const char *pw, *hash;
    } V[] = {
        {"", "$2a$04$v/Rr4wNgNlSwb6.c1/wWU.urwwbZl5.KgyRarSQoBm23JYHJN7TBi"},
        {"a", "$2a$04$x2LrSdFI7NBKrDXLiTCsA.mvhb6xsparqCZRlj5Ya5vE9AOQOdDcK"},
        {"U*U", "$2a$04$BUunlV8y3JK8F.G/gzbTMuBNTJrN9SYKhKi3dUUhpMYubm0TXuBsS"},
        {"password", "$2a$10$5CzX0Othe756fUPKbUywzOI6a.XMFpnAhbrNFGkJcKR5dxEqhLSGC"},
        {"hunter2:colon", "$2a$04$fZghpIAYT7.0A3PMoSb5b./MhYx4nYCs.9.MOGP8WAAMajMLSn5DO"},
        {"\xe2\x82\xac uni", "$2a$04$snUBjIF81sp0NOFw1Mj6zO3mztCt6o.duqcm2zHze0IaGp3EZhSmG"},
        {"openfsd-y", "$2y$06$ml2CVT3PPuJltWvkWDINa.te19XTg/rUQwQFwt3LPcUcuG5rN9pAO"},
        {"U*U", "$2a$05$CCCCCCCCCCCCCCCCCCCCC.E5YPO9kmyuRGyh0XouQYb4YMJKvyOeW"},
        {"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789chars after 72 are ignored",
         "$2a$05$abcdefghijklmnopqrstuu5s2v8.iXieOjg/.AySBTTZIIVFJeBui"},
        {"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789",
         "$2a$05$abcdefghijklmnopqrstuu5s2v8.iXieOjg/.AySBTTZIIVFJeBui"},
    };
    char h[BCRYPT_HASH_LEN + 1];
    size_t i;
    T_CASE("bcrypt known vectors");
    for (i = 0; i < sizeof V / sizeof V[0]; i++) {
        if (!bcrypt_verify(slice_cstr(V[i].pw), slice_cstr(V[i].hash)))
            t_fail(__FILE__, __LINE__, "bcrypt vector %u did not verify", (unsigned)i);
    }
    T_CASE("bcrypt rejects wrong password and bad hashes");
    T_ASSERT(!bcrypt_verify(slice_cstr("passwore"), slice_cstr(V[3].hash)));
    T_ASSERT(!bcrypt_verify(slice_cstr("U*U*"), slice_cstr(V[7].hash)));
    T_ASSERT(!bcrypt_verify(slice_cstr("x"), slice_cstr("")));
    T_ASSERT(!bcrypt_verify(slice_cstr("x"), slice_cstr("$2x$04$v/Rr4wNgNlSwb6.c1/wWU.urwwbZl5.KgyRarSQoBm23JYHJN7TBi")));
    T_ASSERT(!bcrypt_verify(slice_cstr(""), slice_cstr("$2a$03$v/Rr4wNgNlSwb6.c1/wWU.urwwbZl5.KgyRarSQoBm23JYHJN7TBi")));
    T_ASSERT(!bcrypt_verify(slice_cstr(""), slice_cstr("$2a$04$v/Rr4wNgNlSwb6.c1/wWU!urwwbZl5.KgyRarSQoBm23JYHJN7TBi")));
    T_ASSERT(!bcrypt_verify(slice_cstr(""), slice_cstr("$2a$04$v/Rr4wNgNlSwb6.c1/wWU.urwwbZl5.KgyRarSQoBm23JYHJN7TB")));

    T_CASE("bcrypt refuses stored hashes above the verify cost cap (DoS)");
    /* Same salt and checksum as V[0], with cost 17 and 31. Uncapped, cost 31
     * is 2^27 times the cost-4 work: about a day of CPU per login attempt. */
    T_EQ_INT(bcrypt_cost(slice_cstr("$2a$31$v/Rr4wNgNlSwb6.c1/wWU.urwwbZl5.KgyRarSQoBm23JYHJN7TBi")), 31);
    T_EQ_INT(bcrypt_cost(slice_cstr(V[3].hash)), 10);
    T_EQ_INT(bcrypt_cost(slice_cstr("nope")), -1);
    T_ASSERT(!bcrypt_verify(slice_cstr(""), slice_cstr("$2a$31$v/Rr4wNgNlSwb6.c1/wWU.urwwbZl5.KgyRarSQoBm23JYHJN7TBi")));
    T_ASSERT(!bcrypt_verify(slice_cstr(""), slice_cstr("$2b$17$v/Rr4wNgNlSwb6.c1/wWU.urwwbZl5.KgyRarSQoBm23JYHJN7TBi")));
    T_ASSERT(!bcrypt_verify(slice_cstr(""), slice_cstr("$2y$39$v/Rr4wNgNlSwb6.c1/wWU.urwwbZl5.KgyRarSQoBm23JYHJN7TBi")));

    T_CASE("bcrypt hash roundtrip");
    T_EQ_INT(bcrypt_hash(slice_cstr("s3cret"), 4, h), 0);
    T_EQ_INT(strlen(h), BCRYPT_HASH_LEN);
    T_ASSERT(memcmp(h, "$2b$04$", 7) == 0);
    T_ASSERT(bcrypt_verify(slice_cstr("s3cret"), slice_cstr(h)));
    T_ASSERT(!bcrypt_verify(slice_cstr("s3cre"), slice_cstr(h)));
    T_EQ_INT(bcrypt_hash(slice_cstr("x"), 3, h), -1);
}

static void test_vatsim_auth(void)
{
    vatsim_auth a;
    char r[32];
    /* Vectors from main's fsd/vatsimauth_test.go. */
    T_CASE("vatsim auth vPilot");
    T_ASSERT(vatsim_auth_known_client(35044));
    T_ASSERT(!vatsim_auth_known_client(1));
    T_EQ_INT(vatsim_auth_init(&a, 35044, slice_cstr("30984979d8caed23")), 0);
    vatsim_auth_respond(&a, slice_cstr("de6acb8e"), r);
    T_EQ_MEM(r, 32, "f8ee97157f66455ed6108fccef6ccf5f");
    vatsim_auth_respond(&a, slice_cstr("65b479573b0e"), r);
    T_EQ_MEM(r, 32, "8953f545c4e0ffd20943ad89b8ddd087");
    T_CASE("vatsim auth TWRTrainer");
    T_EQ_INT(vatsim_auth_init(&a, 48312, slice_cstr("3ae3baf4")), 0);
    vatsim_auth_respond(&a, slice_cstr("abcdef"), r);
    T_EQ_MEM(r, 32, "60ef113425658b09a1e555279d27f64a");
    T_EQ_INT(vatsim_auth_init(&a, 12345, slice_cstr("00")), -1);
}

void suite_crypto(void)
{
    test_md5();
    test_sha256();
    test_base64();
    test_misc();
    test_bcrypt();
    test_vatsim_auth();
}
