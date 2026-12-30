/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Finding a function in the vDSO: a small shared library, an ELF image, that
 * the Linux kernel maps into every program, for what needs no system call.
 * clock.c takes the kernel's clock from it. Pure: no I/O, no globals, nothing
 * of the system's, so the tests try it with images of their own. Whatever the
 * bytes are, nothing is read outside of them, and nothing goes on for ever.
 *
 * What it understands is what kernels of 64-bit little-endian machines have:
 * one segment to load, with everything in it. Anything else is no image, and
 * the caller does without. */
#ifndef OPENFSD_NET_VDSO_H
#define OPENFSD_NET_VDSO_H

#include <stddef.h>
#include <stdint.h>

#define VDSO_LEN_MAX (1024u * 1024u) /* they have some 10 KB */

/* How long the image is that begins with these n bytes, by its own headers,
 * which have to be among them. 0: it is none. */
size_t vdso_length(const uint8_t *p, size_t n);

/* Where in an image of len bytes a function begins, looked up by its name and
 * the version it has to have, in the hash table that is there: DT_GNU_HASH or
 * DT_HASH. 0: there is no such function, or something is wrong with the image. */
size_t vdso_find(const uint8_t *image, size_t len, const char *name, const char *version);

#endif
