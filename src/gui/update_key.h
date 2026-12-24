/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The public half of the release key the GUI client trusts for its
 * updates (update.h): release manifests must carry a signature by it.
 * Made with `release-sign keygen` (tools/release-sign.c); the secret half
 * is the release workflow's OPENFSD_RELEASE_SIGNING_KEY. Base64:
 * l7YkjccJPuSfqablrl8RBVasaCtjntQ3bk37e/hgpn4=
 *
 * Replacing the key strands clients built with the old one: they keep
 * refusing new releases until updated by hand. Keep the secret safe instead.
 */
#ifndef OPENFSD_GUI_UPDATE_KEY_H
#define OPENFSD_GUI_UPDATE_KEY_H

#include <stdint.h>

static const uint8_t gup_release_key[32] = {
    0x97, 0xb6, 0x24, 0x8d, 0xc7, 0x09, 0x3e, 0xe4, 0x9f, 0xa9, 0xa6, 0xe5,
    0xae, 0x5f, 0x11, 0x05, 0x56, 0xac, 0x68, 0x2b, 0x63, 0x9e, 0xd4, 0x37,
    0x6e, 0x4d, 0xfb, 0x7b, 0xf8, 0x60, 0xa6, 0x7e};

#endif
