/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* native/radio_rows.c on a made-up list, laid out as in the program's memory. tests/run.sh runs it. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "radio.h"

static int checks, fails;
#define CHECK(x)                                              \
    do {                                                      \
        checks++;                                             \
        if (!(x)) {                                           \
            fails++;                                          \
            printf("FAIL line %d: %s\n", __LINE__, #x);       \
        }                                                     \
    } while (0)

static void name(uint32_t at, char *out, size_t cap) { (void)snprintf(out, cap, "name %u", (unsigned)at); }

static uint8_t list[ES_ROWS_MAX * 24];
static void set(int i, uint32_t at, double mhz, int prim, int rcv, int xmt)
{
    uint8_t *r = list + i * 24;
    memset(r, 0xcc, 24);
    memcpy(r + 4, &at, 4);
    memcpy(r + 8, &mhz, 8);
    r[16] = (uint8_t)prim;
    r[17] = (uint8_t)rcv;
    r[18] = (uint8_t)xmt;
}

int main(void)
{
    vl_row r[VL_MAX];
    vlist l;
    int i;
    CHECK(es_radio_khz(118.6) == 118600 && es_radio_khz(121.805) == 121805 && es_radio_khz(118.605) == 118605);
    CHECK(es_radio_khz(199.998) == 0 && es_radio_khz(0.0) == 0 && es_radio_khz(-5.0) == 0 && es_radio_khz(NAN) == 0 && es_radio_khz(INFINITY) == 0);
    set(0, 7, 118.6, 1, 1, 1);
    set(1, 8, 199.998, 0, 1, 1);
    set(2, 0, 121.8, 0, 1, 0);
    set(3, 9, 121.5, 0, 0, 0);
    set(4, 10, 119.55, 1, 0, 0); /* primary is both, whatever the others say */
    CHECK(es_radio_rows(list, 5, name, r, VL_MAX) == 4);
    CHECK(r[0].row == 0 && r[0].khz == 118600 && r[0].rx && r[0].tx && strcmp(r[0].name, "name 7") == 0);
    CHECK(r[1].row == 2 && r[1].khz == 121800 && r[1].rx && !r[1].tx && r[1].name[0] == '\0');
    CHECK(r[2].row == 3 && !r[2].rx && !r[2].tx && r[3].row == 4 && r[3].rx && r[3].tx);
    CHECK(es_radio_rows(NULL, 5, name, r, VL_MAX) == 0 && es_radio_rows(list, -1, name, r, VL_MAX) == 0 && es_radio_rows(list, 0, name, r, VL_MAX) == 0);
    CHECK(es_radio_rows(list, ES_ROWS_MAX + 1, name, r, VL_MAX) == 0); /* that is no list */
    for (i = 0; i < ES_ROWS_MAX; i++)
        set(i, 1, 118.0 + i * 0.01, 0, 1, 0);
    CHECK(es_radio_rows(list, ES_ROWS_MAX, name, r, VL_MAX) == VL_MAX && r[31].row == 31);
    vl_init(&l); /* and through to the radios */
    set(0, 7, 118.6, 1, 1, 1);
    set(1, 8, 121.8, 0, 1, 0);
    CHECK(vl_rows(&l, r, es_radio_rows(list, 2, name, r, VL_MAX), 118600) != 0 && l.s[0].tx && l.s[1].rx && !l.s[1].tx);
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
