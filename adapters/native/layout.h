/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The arithmetic of ui.h, without any window: closing the gaps in a dialog,
 * making room in it, and titles with something added. Pure. */
#ifndef OPENFSD_ADAPTERS_NATIVE_LAYOUT_H
#define OPENFSD_ADAPTERS_NATIVE_LAYOUT_H

#include <stddef.h>
#include <stdint.h>

#define OAN_BOXES 512u

typedef struct {
    int x, y, w, h;         /* in the dialog's client area, any unit */
    int hidden;
    int frame;              /* a group box: things are inside it, and it grows and shrinks with them */
} oan_box;

/* Moves everything up over the rows where only hidden boxes are, so that the
 * larger of the distances above and below them remains. height: of the client
 * area. Returns how much lower the dialog can be. n: at most OAN_BOXES. */
int oan_close_gaps(oan_box *b, size_t n, int height);
/* Moves everything that begins at y or below it down by h; frames around y grow. */
void oan_make_room(oan_box *b, size_t n, int y, int h);

/* title + " - " + add, in UTF-16, without repeating an addition that is there
 * already. The title is cut before the addition is. Returns the length. */
size_t oan_title_text(const uint16_t *title, const uint16_t *add, uint16_t *out, size_t cap);

#endif
