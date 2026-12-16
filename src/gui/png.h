/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A minimal PNG writer for screenshots: 8-bit RGBA, no compression (stored
 * deflate blocks), so it needs no zlib. Pure: the caller writes the bytes. */
#ifndef OPENFSD_GUI_PNG_H
#define OPENFSD_GUI_PNG_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"

/* Append the PNG of a w x h RGBA image to out. Rows are top to bottom, or
 * bottom to top with flip (what glReadPixels returns). 0, or -1 (empty or
 * too large an image, or out hit its limit). */
int gpng_encode(buf *out, const uint8_t *rgba, uint32_t w, uint32_t h, int flip);

/* CRC-32 (ISO 3309, as PNG chunks use) of p[0..n). */
uint32_t gpng_crc32(uint32_t crc, const uint8_t *p, size_t n);

#endif
