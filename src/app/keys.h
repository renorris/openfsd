/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Long-lived private keys on disk: the server's Noise static key (X25519)
 * and device identity keys (Ed25519). Generated on first use.
 *
 * File format (text, one key per file):
 *
 *   # openfsd <kind> key. Keep this file secret.
 *   # public: <base64url public key>
 *   openfsd-x25519-v1 <base64url 32-byte private key>      (or)
 *   openfsd-ed25519-v1 <base64url 32-byte seed>
 *
 * Comment lines and blank lines are ignored; the public key comment is for
 * people and is not trusted (the public key is always derived). New files
 * are written to <path>.<random>.new, flushed, and then linked into place
 * without replacing an existing file, so a crash never leaves a half-written
 * key and two processes starting at once agree on one key. (Killed in between,
 * a process leaves that file behind, as private as the key. Nothing reads it.)
 *
 * POSIX: files are created 0600, and a key file that group or others can
 * access is refused (like ssh). Windows: the file inherits the directory's
 * ACL, so keep the data directory private.
 */
#ifndef OPENFSD_APP_KEYS_H
#define OPENFSD_APP_KEYS_H

#include <stddef.h>
#include <stdint.h>

#include "crypto/noise.h"

#define KEYS_FILE_MAX 4096

/* Load the X25519 key at path, or create it if the file does not exist.
 * *created (may be NULL) is set to 1 if a new key was written. 0 ok, -1 on
 * any error (logged): unreadable, malformed, too open, or no randomness. */
int keys_load_or_create_static(const char *path, noise_keypair *kp, int *created);
/* The same for an Ed25519 identity key (secret = seed || pub). */
int keys_load_or_create_identity(const char *path, uint8_t pub[32], uint8_t secret[64], int *created);

/* Parse/format the file contents (pure; used by the above and by tests).
 * kind is "x25519" or "ed25519"; key is the 32-byte private key or seed.
 * keys_format returns the length written (excluding the NUL) or -1. */
int keys_format(char *out, size_t cap, const char *kind, const uint8_t key[32], const uint8_t pub[32]);
int keys_parse(const char *text, size_t n, const char *kind, uint8_t key[32]);

/* Paths on Windows. The server's (the static key) are text in the computer's
 * code page, as its command line and environment have them. Those of the
 * device key and the private files are UTF-8: they come from the GUI client
 * and the adapter library. Releases up to 2.0.0-rc.1 took them in the code page
 * all the same, so with an accent in the path a file may lie under another
 * name. keys_names (pure; for tests) says how to look for path, best first,
 * and returns how many ways there are: a new file gets the first name whose
 * folder is there, and one that lies under the second counts, so nobody gets a
 * new key. What
 * is not valid UTF-8 can only be in the code page. Known limit: a path in the
 * code page that happens to be valid UTF-8 is read as UTF-8 first. */
typedef enum { KEYS_UTF8, KEYS_CODE_PAGE } keys_name;
size_t keys_names(const char *path, keys_name out[2]);

/* Small private files beside the keys (an adapter's resume state): the same
 * owner-only rules. read: 0 and *n, 1 if the file does not exist, -1 on
 * error (logged; also too open, or n would reach cap). write: replaces the
 * file atomically (written beside it, flushed, renamed over it), 0 or
 * -1. remove: overwrites the file with zeros, flushes, deletes it; 0, also
 * when there was none, or -1.
 * write and remove wait for the disk, seconds if it is busy: not for a thread
 * that has something else to do. write_cached replaces the file atomically
 * too, but does not wait until it is on the disk: after a power cut there may be
 * the file from before, or one that is empty or damaged, so it is for what is
 * checked when it is read and can be done without. */
int keys_private_read(const char *path, char *buf, size_t cap, size_t *n);
int keys_private_write(const char *path, const char *data, size_t n);
int keys_private_write_cached(const char *path, const char *data, size_t n);
int keys_private_remove(const char *path);

#endif
