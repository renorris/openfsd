/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Key files. The file I/O at the bottom is the one place outside core/,
 * crypto/encode.c and net/ with POSIX/Win32 branches (AGENTS.md): creating
 * a file owner-only and moving it into place without clobbering has no
 * portable C99 spelling. */
#include "app/keys.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "core/log.h"
#include "core/slice.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "crypto/keytext.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define PATH_CAP 1024

/* ---- contents (pure) ----------------------------------------------------------- */

static int put(char *out, size_t cap, size_t *o, const char *s)
{
    size_t n = strlen(s);
    if (cap - *o <= n)
        return -1;
    memcpy(out + *o, s, n);
    *o += n;
    out[*o] = '\0';
    return 0;
}

static int kind_valid(const char *kind)
{
    return kind != NULL && (strcmp(kind, "x25519") == 0 || strcmp(kind, "ed25519") == 0);
}

int keys_format(char *out, size_t cap, const char *kind, const uint8_t key[32], const uint8_t pub[32])
{
    char k[KEY_TEXT_LEN + 1], p[KEY_TEXT_LEN + 1];
    size_t o = 0;
    int r = 0;
    if (out == NULL || cap == 0 || !kind_valid(kind))
        return -1;
    out[0] = '\0';
    key_text_format(k, key);
    key_text_format(p, pub);
    r |= put(out, cap, &o, "# openfsd ");
    r |= put(out, cap, &o, kind);
    r |= put(out, cap, &o, " key. Keep this file secret.\n# public: ");
    r |= put(out, cap, &o, p);
    r |= put(out, cap, &o, "\nopenfsd-");
    r |= put(out, cap, &o, kind);
    r |= put(out, cap, &o, "-v1 ");
    r |= put(out, cap, &o, k);
    r |= put(out, cap, &o, "\n");
    crypto_wipe_mem(k, sizeof k);
    if (r != 0) {
        crypto_wipe_mem(out, cap);
        return -1;
    }
    return (int)o;
}

int keys_parse(const char *text, size_t n, const char *kind, uint8_t key[32])
{
    char tag[32];
    size_t i = 0, tn = 0;
    int found = 0;
    if (text == NULL || !kind_valid(kind))
        return -1;
    tn = strlen("openfsd-") + strlen(kind) + strlen("-v1 ");
    memcpy(tag, "openfsd-", 8);
    memcpy(tag + 8, kind, strlen(kind));
    memcpy(tag + 8 + strlen(kind), "-v1 ", 4);

    while (i < n) {
        const char *nl = memchr(text + i, '\n', n - i);
        size_t end = nl ? (size_t)(nl - text) : n, len = end - i;
        slice line = slice_make(text + i, len);
        i = end + 1;
        while (line.n > 0 && (line.p[line.n - 1] == '\r' || line.p[line.n - 1] == ' ' || line.p[line.n - 1] == '\t'))
            line.n--;
        if (line.n == 0 || line.p[0] == '#')
            continue;
        if (found || line.n != tn + KEY_TEXT_LEN || memcmp(line.p, tag, tn) != 0 ||
            key_text_parse(slice_drop(line, tn), key) != 0) {
            crypto_wipe_mem(key, 32);
            return -1;
        }
        found = 1;
    }
    return found ? 0 : -1;
}

/* ---- file I/O (platform) ------------------------------------------------------- */

/* 0 read, 1 no such file, -1 error (logged). */
static int read_file(const char *path, char *buf, size_t cap, size_t *n)
{
#ifdef _WIN32
    FILE *f = fopen(path, "rb");
    size_t got;
    if (f == NULL) {
        if (errno == ENOENT)
            return 1;
        log_error("keys: cannot open %s", path);
        return -1;
    }
    got = fread(buf, 1, cap, f);
    if (ferror(f) || got == cap) {
        fclose(f);
        log_error("keys: cannot read %s (or it is larger than %u bytes)", path, (unsigned)cap - 1u);
        return -1;
    }
    fclose(f);
    *n = got;
    return 0;
#else
    struct stat st;
    size_t got = 0;
    int fd;
    do
        fd = open(path, O_RDONLY | O_CLOEXEC);
    while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        if (errno == ENOENT)
            return 1;
        log_error("keys: cannot open %s: %s", path, strerror(errno));
        return -1;
    }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        log_error("keys: %s is not a regular file", path);
        return -1;
    }
    if ((st.st_mode & 077) != 0) {
        close(fd);
        log_error("keys: %s is accessible by group or others (mode %03o); run chmod 600 on it", path,
                  (unsigned)(st.st_mode & 0777));
        return -1;
    }
    for (;;) {
        ssize_t r = read(fd, buf + got, cap - got);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0) {
            close(fd);
            log_error("keys: cannot read %s: %s", path, strerror(errno));
            return -1;
        }
        if (r == 0)
            break;
        got += (size_t)r;
        if (got == cap) {
            close(fd);
            log_error("keys: %s is larger than %u bytes", path, (unsigned)cap - 1u);
            return -1;
        }
    }
    close(fd);
    *n = got;
    return 0;
#endif
}

/* Write data to path only if path does not exist: 0 written, 1 path already
 * existed (nothing written), -1 error (logged). */
static int write_new(const char *path, const char *data, size_t n)
{
    char tmp[PATH_CAP];
    size_t pn = strlen(path);
    if (pn + 5u > sizeof tmp) {
        log_error("keys: path too long: %s", path);
        return -1;
    }
    memcpy(tmp, path, pn);
    memcpy(tmp + pn, ".new", 5);
#ifdef _WIN32
    {
        HANDLE h = CreateFileA(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        DWORD wrote = 0, err;
        BOOL ok;
        if (h == INVALID_HANDLE_VALUE) {
            log_error("keys: cannot create %s (error %lu)", tmp, (unsigned long)GetLastError());
            return -1;
        }
        ok = n <= 0xffffffffu && WriteFile(h, data, (DWORD)n, &wrote, NULL) && wrote == (DWORD)n &&
             FlushFileBuffers(h);
        CloseHandle(h);
        if (!ok) {
            DeleteFileA(tmp);
            log_error("keys: cannot write %s", tmp);
            return -1;
        }
        if (MoveFileExA(tmp, path, MOVEFILE_WRITE_THROUGH))
            return 0;
        err = GetLastError();
        DeleteFileA(tmp);
        if (err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS)
            return 1;
        log_error("keys: cannot move %s into place (error %lu)", tmp, (unsigned long)err);
        return -1;
    }
#else
    {
        size_t done = 0;
        int fd, e;
        if (unlink(tmp) != 0 && errno != ENOENT) {
            log_error("keys: cannot remove stale %s: %s", tmp, strerror(errno));
            return -1;
        }
        do
            fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        while (fd < 0 && errno == EINTR);
        if (fd < 0) {
            log_error("keys: cannot create %s: %s", tmp, strerror(errno));
            return -1;
        }
        while (done < n) {
            ssize_t r = write(fd, data + done, n - done);
            if (r < 0 && errno == EINTR)
                continue;
            if (r <= 0)
                break;
            done += (size_t)r;
        }
        if (done != n || fsync(fd) != 0) {
            e = errno;
            close(fd);
            unlink(tmp);
            log_error("keys: cannot write %s: %s", tmp, strerror(e));
            return -1;
        }
        if (close(fd) != 0) {
            e = errno;
            unlink(tmp);
            log_error("keys: cannot write %s: %s", tmp, strerror(e));
            return -1;
        }
        /* link() never replaces an existing file, so of two processes
         * creating the key at once exactly one wins. */
        if (link(tmp, path) == 0) {
            unlink(tmp);
            return 0;
        }
        e = errno;
        if (e == EEXIST) {
            unlink(tmp);
            return 1;
        }
        /* Filesystems without hard links: fall back to rename. */
        if ((e == EPERM || e == ENOTSUP || e == EOPNOTSUPP || e == ENOSYS || e == EMLINK) &&
            access(path, F_OK) != 0 && rename(tmp, path) == 0)
            return 0;
        unlink(tmp);
        log_error("keys: cannot move %s into place: %s", tmp, strerror(e));
        return -1;
    }
#endif
}

/* Write data to path.new and move it over path (replacing it). 0 or -1. */
static int write_replace(const char *path, const char *data, size_t n)
{
    char tmp[PATH_CAP];
    size_t pn = strlen(path);
    if (pn + 5u > sizeof tmp) {
        log_error("keys: path too long: %s", path);
        return -1;
    }
    memcpy(tmp, path, pn);
    memcpy(tmp + pn, ".new", 5);
#ifdef _WIN32
    {
        HANDLE h = CreateFileA(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        DWORD wrote = 0;
        BOOL ok;
        if (h == INVALID_HANDLE_VALUE) {
            log_error("keys: cannot create %s (error %lu)", tmp, (unsigned long)GetLastError());
            return -1;
        }
        ok = n <= 0xffffffffu && WriteFile(h, data, (DWORD)n, &wrote, NULL) && wrote == (DWORD)n &&
             FlushFileBuffers(h);
        CloseHandle(h);
        if (!ok || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            log_error("keys: cannot write %s (error %lu)", path, (unsigned long)GetLastError());
            DeleteFileA(tmp);
            return -1;
        }
        return 0;
    }
#else
    {
        size_t done = 0;
        int fd, e;
        if (unlink(tmp) != 0 && errno != ENOENT) {
            log_error("keys: cannot remove stale %s: %s", tmp, strerror(errno));
            return -1;
        }
        do
            fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        while (fd < 0 && errno == EINTR);
        if (fd < 0) {
            log_error("keys: cannot create %s: %s", tmp, strerror(errno));
            return -1;
        }
        while (done < n) {
            ssize_t r = write(fd, data + done, n - done);
            if (r < 0 && errno == EINTR)
                continue;
            if (r <= 0)
                break;
            done += (size_t)r;
        }
        if (done != n || fsync(fd) != 0) {
            e = errno;
            close(fd);
            unlink(tmp);
            log_error("keys: cannot write %s: %s", tmp, strerror(e));
            return -1;
        }
        if (close(fd) != 0 || rename(tmp, path) != 0) {
            e = errno;
            unlink(tmp);
            log_error("keys: cannot write %s: %s", path, strerror(e));
            return -1;
        }
        return 0;
    }
#endif
}

int keys_private_read(const char *path, char *buf, size_t cap, size_t *n)
{
    if (path == NULL || path[0] == '\0' || buf == NULL || cap == 0)
        return -1;
    return read_file(path, buf, cap, n);
}

int keys_private_write(const char *path, const char *data, size_t n)
{
    if (path == NULL || path[0] == '\0')
        return -1;
    return write_replace(path, data, n);
}

int keys_private_remove(const char *path)
{
    static const char zeros[512];
    if (path == NULL || path[0] == '\0')
        return -1;
#ifdef _WIN32
    {
        HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            DWORD err = GetLastError();
            if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
                return 0;
            log_error("keys: cannot open %s (error %lu)", path, (unsigned long)err);
            return -1;
        }
        {
            LARGE_INTEGER sz;
            DWORD wrote;
            long long left = GetFileSizeEx(h, &sz) ? (long long)sz.QuadPart : 0;
            while (left > 0) {
                DWORD k = left > (long long)sizeof zeros ? (DWORD)sizeof zeros : (DWORD)left;
                if (!WriteFile(h, zeros, k, &wrote, NULL) || wrote != k)
                    break;
                left -= (long long)k;
            }
            (void)FlushFileBuffers(h);
        }
        CloseHandle(h);
        if (!DeleteFileA(path)) {
            log_error("keys: cannot delete %s (error %lu)", path, (unsigned long)GetLastError());
            return -1;
        }
        return 0;
    }
#else
    {
        struct stat st;
        int fd = -1;
        /* Zeros only into a regular file of ours, never through a link. */
        if (lstat(path, &st) != 0) {
            if (errno == ENOENT)
                return 0;
            log_error("keys: cannot read %s: %s", path, strerror(errno));
            return -1;
        }
        if (S_ISREG(st.st_mode)) {
            do
                fd = open(path, O_WRONLY | O_CLOEXEC);
            while (fd < 0 && errno == EINTR);
        } else {
            errno = EEXIST;
        }
        if (fd < 0 && errno == ENOENT)
            return 0;
        if (fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
            off_t left = st.st_size;
            while (left > 0) {
                size_t k = left > (off_t)sizeof zeros ? sizeof zeros : (size_t)left;
                ssize_t r = write(fd, zeros, k);
                if (r < 0 && errno == EINTR)
                    continue;
                if (r <= 0)
                    break;
                left -= (off_t)r;
            }
            (void)fsync(fd);
        }
        if (fd >= 0)
            close(fd);
        if (unlink(path) != 0 && errno != ENOENT) {
            log_error("keys: cannot delete %s: %s", path, strerror(errno));
            return -1;
        }
        return 0;
    }
#endif
}

/* ---- load or create -------------------------------------------------------------- */

typedef void (*pub_fn)(uint8_t pub[32], const uint8_t key[32]);

static void x25519_pub(uint8_t pub[32], const uint8_t key[32]) { x25519_public(pub, key); }

static void ed25519_pub(uint8_t pub[32], const uint8_t key[32])
{
    uint8_t secret[64];
    ed25519_keypair(pub, secret, key);
    crypto_wipe_mem(secret, sizeof secret);
}

static int load_or_create(const char *path, const char *kind, pub_fn pub_of, uint8_t key[32], int *created)
{
    char text[KEYS_FILE_MAX];
    uint8_t pub[32];
    size_t n = 0;
    int attempt, r;
    if (created)
        *created = 0;
    if (path == NULL || path[0] == '\0')
        return -1;
    for (attempt = 0; attempt < 2; attempt++) {
        r = read_file(path, text, sizeof text, &n);
        if (r == 0) {
            r = keys_parse(text, n, kind, key);
            crypto_wipe_mem(text, sizeof text);
            if (r != 0)
                log_error("keys: %s is not an openfsd %s key file", path, kind);
            return r;
        }
        if (r < 0)
            return -1;
        if (crypto_random(key, 32) != 0) {
            log_error("keys: no randomness for a new %s key", kind);
            return -1;
        }
        pub_of(pub, key);
        r = keys_format(text, sizeof text, kind, key, pub);
        if (r > 0)
            r = write_new(path, text, (size_t)r);
        else
            r = -1;
        crypto_wipe_mem(text, sizeof text);
        if (r == 0) {
            if (created)
                *created = 1;
            return 0;
        }
        crypto_wipe_mem(key, 32);
        if (r < 0)
            return -1;
        /* Another process created it first: use theirs. */
    }
    return -1;
}

int keys_load_or_create_static(const char *path, noise_keypair *kp, int *created)
{
    uint8_t priv[32];
    if (kp == NULL || load_or_create(path, "x25519", x25519_pub, priv, created) != 0)
        return -1;
    noise_keypair_from_private(kp, priv);
    crypto_wipe_mem(priv, sizeof priv);
    return 0;
}

int keys_load_or_create_identity(const char *path, uint8_t pub[32], uint8_t secret[64], int *created)
{
    uint8_t seed[32];
    if (pub == NULL || secret == NULL || load_or_create(path, "ed25519", ed25519_pub, seed, created) != 0)
        return -1;
    ed25519_keypair(pub, secret, seed);
    crypto_wipe_mem(seed, sizeof seed);
    return 0;
}
