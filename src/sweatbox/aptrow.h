/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Inside src/sweatbox/ only: rows of an apt.dat, for its index and the parser
 * of an airport (aptdat.c). PURE. */
#ifndef OPENFSD_SWEATBOX_APTROW_H
#define OPENFSD_SWEATBOX_APTROW_H

#include "core/slice.h"
#include "sweatbox/aptdat.h"

/* The number a row begins with, and the rest of it; -1: none. */
int aptrow_code(slice *s);
/* The next word, without the blanks around it. 0: there is none. */
int aptrow_word(slice *rest, slice *w);
/* Up to max words; returns how many. */
size_t aptrow_words(slice s, slice *w, size_t max);
/* Text of the file into dst: UTF-8 whatever it was, cut to fit. */
void aptrow_text(char *dst, size_t cap, slice s);
/* 0, or -1: not a place on earth. */
int aptrow_point(slice lat, slice lon, sbx_pt *out);
/* An airport's first row, after its code. 0, or -1: not one. */
int aptrow_header(int code, slice s, aptdat_entry *out);
/* A row 1302 that has one of its identifiers. */
void aptrow_meta(slice s, aptdat_entry *e);

#endif
