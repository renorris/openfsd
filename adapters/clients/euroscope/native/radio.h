/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The radios: the program's own list of frequencies is what voice is tuned to (voice.h). */
#ifndef ES_RADIO_H
#define ES_RADIO_H

#include <stddef.h>
#include <stdint.h>

#include "voicelist.h"

#define ES_ROWS_MAX 500

/* radio.c */
void es_radio_start(void);

/* radio_rows.c */
uint32_t es_radio_khz(double mhz);              /* 0: none */
/* The list's rows, as they lie in the program's memory. name copies the text at an address, UTF-8. Returns how many. */
size_t es_radio_rows(const uint8_t *rows, int32_t count, void (*name)(uint32_t at, char *out, size_t cap), vl_row *out, size_t cap);

#endif
