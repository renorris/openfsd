/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* hex, base64, constant-time compare, OS randomness. */
#include "crypto/crypto.h"

#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#endif

void hex_encode(const unsigned char *in, size_t n, char *out)
{
    static const char HEX[] = "0123456789abcdef";
    size_t i;
    for (i = 0; i < n; i++) {
        out[2 * i] = HEX[in[i] >> 4];
        out[2 * i + 1] = HEX[in[i] & 15u];
    }
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static const char B64URL[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

size_t base64_encoded_len(size_t n, int url)
{
    return url ? (n / 3u) * 4u + (n % 3u ? n % 3u + 1u : 0u) : ((n + 2u) / 3u) * 4u;
}

size_t base64_encode(const unsigned char *in, size_t n, char *out, int url)
{
    const char *A = url ? B64URL : B64;
    size_t i, o = 0;
    for (i = 0; i + 3u <= n; i += 3u) {
        uint32_t v = (uint32_t)in[i] << 16 | (uint32_t)in[i + 1] << 8 | in[i + 2];
        out[o++] = A[v >> 18];
        out[o++] = A[(v >> 12) & 63u];
        out[o++] = A[(v >> 6) & 63u];
        out[o++] = A[v & 63u];
    }
    if (n - i == 1u) {
        uint32_t v = (uint32_t)in[i] << 16;
        out[o++] = A[v >> 18];
        out[o++] = A[(v >> 12) & 63u];
        if (!url) {
            out[o++] = '=';
            out[o++] = '=';
        }
    } else if (n - i == 2u) {
        uint32_t v = (uint32_t)in[i] << 16 | (uint32_t)in[i + 1] << 8;
        out[o++] = A[v >> 18];
        out[o++] = A[(v >> 12) & 63u];
        out[o++] = A[(v >> 6) & 63u];
        if (!url)
            out[o++] = '=';
    }
    return o;
}

static int b64_value(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

size_t base64_decode(slice in, unsigned char *out, size_t out_cap)
{
    uint32_t acc = 0;
    unsigned bits = 0;
    size_t i, o = 0, n = in.n;
    while (n > 0 && in.p[n - 1] == '=')
        n--;
    if (in.n - n > 2u || n % 4u == 1u)
        return (size_t)-1;
    for (i = 0; i < n; i++) {
        int v = b64_value(in.p[i]);
        if (v < 0)
            return (size_t)-1;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6u;
        if (bits >= 8u) {
            bits -= 8u;
            if (o >= out_cap)
                return (size_t)-1;
            out[o++] = (unsigned char)(acc >> bits);
            acc &= (1u << bits) - 1u;
        }
    }
    if (acc != 0) /* non-canonical trailing bits */
        return (size_t)-1;
    return o;
}

int crypto_equal(const void *a, const void *b, size_t n)
{
    const volatile unsigned char *x = a, *y = b;
    unsigned char d = 0;
    size_t i;
    for (i = 0; i < n; i++)
        d = (unsigned char)(d | (x[i] ^ y[i]));
    return d == 0;
}

int crypto_random(void *out, size_t n)
{
#ifdef _WIN32
    if (n > 0xffffffffu)
        return -1;
    return BCryptGenRandom(NULL, out, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0 ? 0 : -1;
#else
    /* Fails closed: any error other than EINTR returns -1 and callers refuse
     * to mint secrets. There is no fallback to a weaker source. */
    unsigned char *p = out;
    int fd;
    do
        fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    while (fd < 0 && errno == EINTR);
    if (fd < 0)
        return -1;
    while (n > 0) {
        ssize_t r = read(fd, p, n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0) {
            close(fd);
            return -1;
        }
        p += r;
        n -= (size_t)r;
    }
    close(fd);
    return 0;
#endif
}
