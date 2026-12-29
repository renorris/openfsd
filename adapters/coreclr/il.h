/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Method bodies and signatures of .NET code (ECMA-335, II.23.2 and II.25.4), as far as prof.c writes them. Pure. */
#ifndef OPENFSD_ADAPTERS_CORECLR_IL_H
#define OPENFSD_ADAPTERS_CORECLR_IL_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"

#define OCR_ARGS_MAX 16

/* Of a method's signature: how many arguments its code sees, `this` included. -1: not a signature, or one with
 * something in it that is not written here (generic methods, type parameters, function pointers). */
int ocr_sig_args(const uint8_t *sig, size_t n, int *has_this, int *is_void);
/* The signature of a static method that takes the same, `this` first and as object, and returns the same. Its tokens
 * are those of the module the signature is from. 0, or -1. */
int ocr_sig_static(buf *out, const uint8_t *sig, size_t n);

/* A token as signatures hold it (TypeDefOrRef): class, or -1 when it is no type. */
int ocr_sig_class(buf *out, uint32_t type_token);

/* A whole method body: hand the arguments to `target`, return what it returns. base: 0, or the constructor of
 * the base class, called first: what a constructor must do. */
int ocr_body_forward(buf *out, int args, uint32_t base, uint32_t target);
/* For the program's entry point: load the assembly at `path` (a string token) through `get_default` and `load`, call
 * `start`, then `original` with the arguments. */
int ocr_body_entry(buf *out, int args, uint32_t get_default, uint32_t path, uint32_t load, uint32_t start,
                   uint32_t original);

#endif
