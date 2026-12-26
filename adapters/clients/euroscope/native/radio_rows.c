/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The program's list of frequencies as voice takes it. Pure: bytes in, tested without Windows (../tests/radio_test.c). */
#include "radio.h"

#include <string.h>

enum { ROW = 24, R_NAME = 4, R_MHZ = 8, R_PRIMARY = 0x10, R_RECEIVE = 0x11, R_TRANSMIT = 0x12 };

uint32_t es_radio_khz(double mhz)
{
    /* 199.998 is none; a number that is none fails both */
    return mhz > 2.0 && mhz < 199.99 ? (uint32_t)(mhz * 1000.0 + 0.5) : 0;
}

size_t es_radio_rows(const uint8_t *rows, int32_t count, void (*name)(uint32_t at, char *out, size_t cap), vl_row *out, size_t cap)
{
    size_t n = 0;
    int32_t i;
    if (rows == NULL || count < 0 || count > ES_ROWS_MAX)
        return 0;
    for (i = 0; i < count && n < cap; i++, rows += ROW) {
        double mhz;
        uint32_t at, khz;
        memcpy(&mhz, rows + R_MHZ, sizeof mhz);
        memcpy(&at, rows + R_NAME, sizeof at);
        khz = es_radio_khz(mhz);
        if (khz == 0)
            continue;
        memset(&out[n], 0, sizeof out[n]);
        out[n].row = (int)i;
        out[n].khz = khz;
        out[n].rx = rows[R_RECEIVE] != 0 || rows[R_PRIMARY] != 0;
        out[n].tx = rows[R_TRANSMIT] != 0 || rows[R_PRIMARY] != 0;
        if (at != 0)
            name(at, out[n].name, sizeof out[n].name);
        n++;
    }
    return n;
}
