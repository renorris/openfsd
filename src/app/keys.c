/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Key files. The file I/O at the bottom is the one place outside core/,
 * crypto/encode.c and net/ with POSIX/Win32 branches (AGENTS.md): creating
 * a file owner-only and moving it into place without clobbering has no
 * portable C99 spelling. */
#include "app/keys.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/slice.h"
#include "core/thread.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "crypto/keytext.h"
#include "text/common.h"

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
    char k[KEY_TEXT_LEN + 1], p[KEY_TEXT_LEN + 1], note[512];
    size_t o = 0;
    int r = 0;
    if (out == NULL || cap == 0 || !kind_valid(kind))
        return -1;
    out[0] = '\0';
    key_text_format(k, key);
    key_text_format(p, pub);
    text_snprintf(note, sizeof note, T(common_keys_file_note), kind);
    r |= put(out, cap, &o, "# ");
    r |= put(out, cap, &o, note);
    r |= put(out, cap, &o, "\n# public: ");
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

/* ---- names of files on Windows --------------------------------------------------- */

/* Valid UTF-8: no overlong forms, no surrogates, nothing above U+10FFFF. */
static int is_utf8(const unsigned char *p)
{
    while (*p != 0) {
        unsigned c = *p++, more = c < 0x80u ? 0u : c < 0xe0u ? 1u : c < 0xf0u ? 2u : 3u, low = 0x80, high = 0xbf;
        if (c >= 0x80u && (c < 0xc2u || c > 0xf4u))
            return 0;
        if (c == 0xe0u)
            low = 0xa0;
        else if (c == 0xedu)
            high = 0x9f;
        else if (c == 0xf0u)
            low = 0x90;
        else if (c == 0xf4u)
            high = 0x8f;
        for (; more > 0; more--, low = 0x80, high = 0xbf)
            if (*p < low || *p++ > high)
                return 0;
    }
    return 1;
}

size_t keys_names(const char *path, keys_name out[2])
{
    const char *p = path;
    while (*p != '\0' && (unsigned char)*p < 0x80u)
        p++;
    out[0] = KEYS_UTF8;
    out[1] = KEYS_CODE_PAGE;
    if (*p == '\0') /* the same either way */
        return 1;
    if (is_utf8((const unsigned char *)path))
        return 2;
    out[0] = KEYS_CODE_PAGE;
    return 1;
}

/* The ways to look for path here. One where both are the same: on other
 * systems, and in a program whose code page is UTF-8 (the GUI client). */
static size_t names_of(const char *path, keys_name out[2])
{
#ifdef _WIN32
    size_t n = keys_names(path, out);
    return GetACP() == CP_UTF8 ? 1 : n;
#else
    (void)path;
    out[0] = out[1] = KEYS_UTF8;
    return 1;
#endif
}

/* path as UTF-8, which is what everything below takes: path itself or in
 * tmp. NULL (logged) when it cannot be converted or does not fit. */
static const char *utf8_path(const char *path, keys_name as, char tmp[PATH_CAP])
{
#ifdef _WIN32
    wchar_t w[PATH_CAP];
    if (as == KEYS_UTF8)
        return path;
    if (MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, path, -1, w, PATH_CAP) > 0 &&
        WideCharToMultiByte(CP_UTF8, 0, w, -1, tmp, PATH_CAP, NULL, NULL) > 0)
        return tmp;
    log_error(TE(common_keys_log_cannot_use_path), path);
    return NULL;
#else
    (void)as;
    (void)tmp;
    return path;
#endif
}

/* ---- file I/O (platform) ------------------------------------------------------- */

#ifdef _WIN32
/* Both leave GetLastError as Windows set it. */
static HANDLE open_file(const char *path, DWORD access, DWORD share, DWORD how)
{
    wchar_t *w = file_wide(path);
    HANDLE h = w == NULL ? INVALID_HANDLE_VALUE : CreateFileW(w, access, share, NULL, how, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD err = GetLastError();
    /* Windows calls a path that is too long "not found". */
    if (h == INVALID_HANDLE_VALUE && w != NULL && err == ERROR_PATH_NOT_FOUND && wcslen(w) >= MAX_PATH)
        err = ERROR_FILENAME_EXCED_RANGE;
    free(w);
    SetLastError(err);
    return h;
}

static BOOL move_to(const char *from, const char *to, DWORD flags)
{
    wchar_t *a = file_wide(from), *b = file_wide(to);
    BOOL ok = a != NULL && b != NULL && MoveFileExW(a, b, flags);
    DWORD err = GetLastError();
    free(a);
    free(b);
    SetLastError(err);
    return ok;
}
#endif

/* 0 read, 1 no such file, -1 error (logged). */
static int read_file(const char *path, char *buf, size_t cap, size_t *n)
{
#ifdef _WIN32
    /* Shared for deletion too, which fopen does not do: another process may
     * be moving the file into place at this moment. */
    HANDLE h = open_file(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, OPEN_EXISTING);
    size_t got = 0;
    DWORD k = 0;
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
            return 1;
        log_error(TE(common_keys_log_cannot_open_windows), path, (unsigned long)err);
        return -1;
    }
    while (got < cap) {
        if (!ReadFile(h, buf + got, cap - got > 65536u ? 65536u : (DWORD)(cap - got), &k, NULL)) {
            log_error(TE(common_keys_log_cannot_read_windows), path, (unsigned long)GetLastError());
            CloseHandle(h);
            return -1;
        }
        if (k == 0)
            break;
        got += k;
    }
    CloseHandle(h);
    if (got == cap) {
        log_error(TE(common_keys_log_too_large), path, (unsigned)cap - 1u);
        return -1;
    }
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
        log_error(TE(common_keys_log_cannot_open), path, strerror(errno));
        return -1;
    }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        log_error(TE(common_keys_log_not_a_file), path);
        return -1;
    }
    if ((st.st_mode & 077) != 0) {
        char mode[8];
        close(fd);
        snprintf(mode, sizeof mode, "%03o", (unsigned)(st.st_mode & 0777));
        log_error(TE(common_keys_log_readable_by_others), path, mode);
        return -1;
    }
    for (;;) {
        ssize_t r = read(fd, buf + got, cap - got);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0) {
            close(fd);
            log_error(TE(common_keys_log_cannot_read), path, strerror(errno));
            return -1;
        }
        if (r == 0)
            break;
        got += (size_t)r;
        if (got == cap) {
            close(fd);
            log_error(TE(common_keys_log_too_large), path, (unsigned)cap - 1u);
            return -1;
        }
    }
    close(fd);
    *n = got;
    return 0;
#endif
}

/* Write data to a new file beside path (durable: flushed), and put its name in tmp. The
 * name is this writer's alone: with one that two processes share, each could
 * delete the other's file, or move it into place half-written. 0, or -1
 * (logged) and no file. */
static int write_tmp(char tmp[PATH_CAP], const char *path, const char *data, size_t n, int durable)
{
    uint8_t id[8];
    size_t o = strlen(path);
    if (o + 1u + 2u * sizeof id + sizeof ".new" > PATH_CAP) {
        log_error(TE(common_keys_log_path_too_long), path);
        return -1;
    }
    if (crypto_random(id, sizeof id) != 0) {
        log_error(TE(common_keys_log_no_random_name));
        return -1;
    }
    memcpy(tmp, path, o);
    tmp[o++] = '.';
    hex_encode(id, sizeof id, tmp + o);
    memcpy(tmp + o + 2u * sizeof id, ".new", sizeof ".new");
#ifdef _WIN32
    {
        HANDLE h = open_file(tmp, GENERIC_WRITE, 0, CREATE_NEW);
        DWORD wrote = 0;
        BOOL ok;
        if (h == INVALID_HANDLE_VALUE) {
            log_error(TE(common_keys_log_cannot_create_windows), tmp, (unsigned long)GetLastError());
            return -1;
        }
        ok = n <= 0xffffffffu && WriteFile(h, data, (DWORD)n, &wrote, NULL) && wrote == (DWORD)n &&
             (!durable || FlushFileBuffers(h));
        CloseHandle(h);
        if (!ok) {
            (void)file_remove(tmp);
            log_error(TE(common_keys_log_cannot_write_file), tmp);
            return -1;
        }
        return 0;
    }
#else
    {
        size_t done = 0;
        int fd, e, ok;
        do
            fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        while (fd < 0 && errno == EINTR);
        if (fd < 0) {
            log_error(TE(common_keys_log_cannot_create), tmp, strerror(errno));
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
        ok = done == n && (!durable || fsync(fd) == 0);
        e = errno;
        if (close(fd) != 0 && ok) {
            e = errno;
            ok = 0;
        }
        if (!ok) {
            unlink(tmp);
            log_error(TE(common_keys_log_cannot_write), tmp, strerror(e));
            return -1;
        }
        return 0;
    }
#endif
}

/* Write data to path only if path does not exist: 0 written, 1 path already
 * existed (nothing written), -1 error (logged). */
static int write_new(const char *path, const char *data, size_t n)
{
    char tmp[PATH_CAP];
    if (write_tmp(tmp, path, data, n, 1) != 0)
        return -1;
#ifdef _WIN32
    {
        DWORD err;
        if (move_to(tmp, path, MOVEFILE_WRITE_THROUGH))
            return 0;
        err = GetLastError();
        (void)file_remove(tmp);
        if (err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS)
            return 1;
        log_error(TE(common_keys_log_cannot_move_windows), tmp, (unsigned long)err);
        return -1;
    }
#else
    {
        int e;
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
        log_error(TE(common_keys_log_cannot_move), tmp, strerror(e));
        return -1;
    }
#endif
}

/* Write data to a file beside path and move it over path (replacing it).
 * durable: and wait until it is on the disk. 0 or -1. */
static int write_replace(const char *path, const char *data, size_t n, int durable)
{
    char tmp[PATH_CAP];
    if (write_tmp(tmp, path, data, n, durable) != 0)
        return -1;
#ifdef _WIN32
    if (!move_to(tmp, path, MOVEFILE_REPLACE_EXISTING | (durable ? MOVEFILE_WRITE_THROUGH : 0u))) {
        log_error(TE(common_keys_log_cannot_write_windows), path, (unsigned long)GetLastError());
        (void)file_remove(tmp);
        return -1;
    }
#else
    if (rename(tmp, path) != 0) {
        int e = errno;
        unlink(tmp);
        log_error(TE(common_keys_log_cannot_write), path, strerror(e));
        return -1;
    }
#endif
    return 0;
}

/* Under each name until it is found; as read_file. */
static int find_and_read(const char *path, const keys_name *as, size_t k, char *buf, size_t cap, size_t *n)
{
    char tmp[PATH_CAP];
    size_t i;
    int r = 1;
    for (i = 0; i < k && r == 1; i++) {
        const char *p = utf8_path(path, as[i], tmp);
        r = p != NULL ? read_file(p, buf, cap, n) : -1;
    }
    return r;
}

int keys_private_read(const char *path, char *buf, size_t cap, size_t *n)
{
    keys_name as[2];
    if (path == NULL || path[0] == '\0' || buf == NULL || cap == 0)
        return -1;
    return find_and_read(path, as, names_of(path, as), buf, cap, n);
}

static int write_private(const char *path, const char *data, size_t n, int durable)
{
    char tmp[PATH_CAP];
    keys_name as[2];
    size_t i, k;
    int r = -1;
    if (path == NULL || path[0] == '\0')
        return -1;
    k = names_of(path, as);
    for (i = 0; i < k && r != 0; i++) {
        const char *p = utf8_path(path, as[i], tmp);
        r = p != NULL ? write_replace(p, data, n, durable) : -1;
    }
    return r;
}

int keys_private_write(const char *path, const char *data, size_t n) { return write_private(path, data, n, 1); }
int keys_private_write_cached(const char *path, const char *data, size_t n) { return write_private(path, data, n, 0); }

static int remove_file(const char *path)
{
    static const char zeros[512];
#ifdef _WIN32
    {
        HANDLE h = open_file(path, GENERIC_WRITE, 0, OPEN_EXISTING);
        if (h == INVALID_HANDLE_VALUE) {
            DWORD err = GetLastError();
            if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
                return 0;
            log_error(TE(common_keys_log_cannot_open_windows), path, (unsigned long)err);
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
        if (file_remove(path) != 0) {
            log_error(TE(common_keys_log_cannot_delete_windows), path);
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
            log_error(TE(common_keys_log_cannot_read), path, strerror(errno));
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
            log_error(TE(common_keys_log_cannot_delete), path, strerror(errno));
            return -1;
        }
        return 0;
    }
#endif
}

int keys_private_remove(const char *path)
{
    char tmp[PATH_CAP];
    keys_name as[2];
    size_t i, k;
    int r = 0;
    if (path == NULL || path[0] == '\0')
        return -1;
    k = names_of(path, as);
    for (i = 0; i < k; i++) {
        const char *p = utf8_path(path, as[i], tmp);
        if (p == NULL || remove_file(p) != 0)
            r = -1;
    }
    return r;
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

/* as, k: the names to look for it under. A new one gets the first it can be
 * made with (only one of the folders may be there). */
static int load_or_create(const char *path, const keys_name *as, size_t k, const char *kind, pub_fn pub_of,
                          uint8_t key[32], int *created)
{
    char text[KEYS_FILE_MAX], tmp[PATH_CAP];
    uint8_t pub[32];
    size_t n = 0;
    int attempt, r;
    if (created)
        *created = 0;
    for (attempt = 0; attempt < 2; attempt++) {
        r = find_and_read(path, as, k, text, sizeof text, &n);
        if (r == 0) {
            r = keys_parse(text, n, kind, key);
            crypto_wipe_mem(text, sizeof text);
            if (r != 0)
                log_error(TE(common_keys_log_not_a_key), path, kind);
            return r;
        }
        if (r < 0)
            return -1;
        if (crypto_random(key, 32) != 0) {
            log_error(TE(common_keys_log_no_random_key), kind);
            return -1;
        }
        pub_of(pub, key);
        r = keys_format(text, sizeof text, kind, key, pub);
        if (r > 0) {
            size_t len = (size_t)r, i;
            for (i = 0, r = -1; i < k && r < 0; i++) {
                const char *p = utf8_path(path, as[i], tmp);
                r = p != NULL ? write_new(p, text, len) : -1;
            }
        } else {
            r = -1;
        }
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
    static const keys_name as[1] = {KEYS_CODE_PAGE}; /* the server's */
    uint8_t priv[32];
    if (kp == NULL || path == NULL || path[0] == '\0' ||
        load_or_create(path, as, 1, "x25519", x25519_pub, priv, created) != 0)
        return -1;
    noise_keypair_from_private(kp, priv);
    crypto_wipe_mem(priv, sizeof priv);
    return 0;
}

int keys_load_or_create_identity(const char *path, uint8_t pub[32], uint8_t secret[64], int *created)
{
    keys_name as[2];
    uint8_t seed[32];
    if (pub == NULL || secret == NULL || path == NULL || path[0] == '\0' ||
        load_or_create(path, as, names_of(path, as), "ed25519", ed25519_pub, seed, created) != 0)
        return -1;
    ed25519_keypair(pub, secret, seed);
    crypto_wipe_mem(seed, sizeof seed);
    return 0;
}
