/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Text forms of 32-byte public keys and v2 join links. Pure: no I/O, no
 * allocation, no globals.
 *
 *   key text:  43 characters of unpadded base64url (RFC 4648 section 5)
 *   join link: openfsd://<host>:<port>#<key text>
 *              host is a DNS name, an IPv4 address, or an IPv6 address in
 *              brackets; port 1-65535 is required; one optional "/" may
 *              precede the "#". The scheme is case-insensitive.
 *
 * The key in the fragment is the server's Noise static key, so a link pins
 * the server: a client that follows it cannot be handed a different key.
 */
#ifndef OPENFSD_CRYPTO_KEYTEXT_H
#define OPENFSD_CRYPTO_KEYTEXT_H

#include <stddef.h>
#include <stdint.h>

#include "core/slice.h"

#define KEY_TEXT_LEN 43
#define JOINLINK_SCHEME "openfsd://"
#define JOINLINK_HOST_MAX 253
/* scheme + [host] + :65535 + / + # + key */
#define JOINLINK_MAX (10 + 2 + JOINLINK_HOST_MAX + 6 + 1 + 1 + KEY_TEXT_LEN)

/* NUL-terminated. */
void key_text_format(char out[KEY_TEXT_LEN + 1], const uint8_t key[32]);
/* Exactly 43 base64url characters in canonical form (no padding, no
 * standard-alphabet '+' or '/', no stray low bits). 0 ok, -1 otherwise. */
int key_text_parse(slice text, uint8_t key[32]);

typedef struct {
    char host[JOINLINK_HOST_MAX + 1]; /* NUL-terminated, IPv6 without brackets */
    uint16_t port;
    uint8_t pub[32];
} joinlink;

/* Writes a NUL-terminated link. Returns its length, or -1 if host is not a
 * valid host (see above; IPv6 is given without brackets), port is 0, or
 * cap is too small. */
int joinlink_format(char *out, size_t cap, const char *host, uint16_t port, const uint8_t pub[32]);
/* 0 ok, -1 malformed (out is zeroed). */
int joinlink_parse(slice link, joinlink *out);

#endif
