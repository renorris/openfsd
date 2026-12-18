/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Flight data fields the NAS displays and the server's automation read the
 * same way: filed altitudes, and the headings and speeds controllers keep
 * in a scratchpad (the ERAM fourth line).
 *
 * Pure: no I/O, no globals.
 */
#ifndef OPENFSD_ATC_FIELDS_H
#define OPENFSD_ATC_FIELDS_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char *raw;
    int has_alt, has_low;
    int alt, low;                 /* hundreds of feet */
    int vfr, otp, above;
} nas_alt;

/* Altitude text as filed ("FL350", "35000", "VFR", "VFR/105", "OTP/105",
 * "170B190", "ABV 105") in hundreds of feet. */
void nas_alt_parse(const char *s, nas_alt *out);

/* What an equipment field says: "H/B772/L" (FAA), "B738/M-SDE2E3FGHIRWY/LB1"
 * (ICAO) or a bare type. */
typedef struct {
    char type[17];
    char wake[4];
    char icao_equipment[65];
    char icao_surveillance[17];
    char faa_suffix[4];
    int rvsm;
} nas_equip;

void nas_equip_parse(const char *s, nas_equip *out);

/* A beacon code (octal value) as the client writes it: the four digits read
 * as a decimal number (04602 -> 4602). */
int nas_code_decimal(uint16_t code);
/* And back: -1 if a digit is 8 or 9 or it is out of range. */
int nas_code_from_decimal(int64_t v, uint16_t *out);

/* A heading entry: "H270", "PH" (present heading), "20L"/"20R" (turn). */
int nas_heading_form(const char *s);
/* A speed entry into its display form: knots ("250", "S250", with + or -)
 * -> "S250+"; Mach ("M79", "M.79", ".79", "0.79") -> "M79". bare: digits
 * alone are knots (an entry; a scratchpad's digits are text). 1 and the
 * form in out, or 0. */
int nas_speed_form(const char *s, int bare, char *out, size_t cap);

/* Every controller client keeps one scratchpad per aircraft; headings and
 * speeds travel in it in the common forms ("H270", "S250", "0.79"). The
 * ERAM fourth line keeps the latest of each kind. */
enum { NAS_HSF_TEXT, NAS_HSF_HEADING, NAS_HSF_SPEED };

typedef struct {
    char heading[8], speed[8], text[65];
} nas_eram_hsf;

/* What a scratchpad text holds; for headings and speeds, the display form
 * in out ("H270", "20L", "PH", "S250+", "M79"). */
int nas_eram_hsf_class(const char *s, char *out, size_t cap);
/* The fourth line after the scratchpad went from before to after (an
 * empty one clears the item the scratchpad held). */
void nas_eram_hsf_apply(nas_eram_hsf *h, const char *before, const char *after);
/* The scratchpad text for a display-form speed ("M79" -> "0.79"). */
void nas_eram_speed_wire(const char *display, char *out, size_t cap);

#endif
