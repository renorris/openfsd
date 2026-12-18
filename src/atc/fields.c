/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Flight data fields (fields.h). */
#include "atc/fields.h"

#include <string.h>

static int dig(char c) { return c >= '0' && c <= '9'; }

static int digits_n(const char *s, size_t n)
{
    size_t i;
    if (strlen(s) != n)
        return 0;
    for (i = 0; i < n; i++)
        if (!dig(s[i]))
            return 0;
    return 1;
}

static void copy_n(char *dst, size_t cap, const char *src, size_t n)
{
    if (n >= cap)
        n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* ---- altitudes ----------------------------------------------------------------------------- */

static int num_at(const char *s, size_t *i, int *out)
{
    int v = 0, any = 0;
    while (dig(s[*i]) && v < 100000) {
        v = v * 10 + (s[*i] - '0');
        (*i)++;
        any = 1;
    }
    *out = v;
    return any;
}

/* Feet or hundreds: 35000 -> 350, 350 -> 350. */
static int hundreds(int v) { return v >= 1000 ? (v + 50) / 100 : v; }

void nas_alt_parse(const char *s, nas_alt *o)
{
    size_t i = 0;
    int v, w, flight_level = 0;
    memset(o, 0, sizeof *o);
    o->raw = s;
    while (s[i] == ' ')
        i++;
    if (strncmp(s + i, "VFR", 3) == 0 || strncmp(s + i, "OTP", 3) == 0) {
        if (s[i] == 'V')
            o->vfr = 1;
        else
            o->otp = 1;
        i += 3;
        if (s[i] != '/')
            return;
        i++;
    } else if (strncmp(s + i, "ABV", 3) == 0) {
        o->above = 1;
        i += 3;
        while (s[i] == ' ' || s[i] == '/')
            i++;
    }
    if (s[i] == 'F' && s[i + 1] == 'L') {
        i += 2;
        flight_level = 1;
    } else if (s[i] == 'F' || s[i] == 'A') {
        i += 1;
        flight_level = 1; /* F350, A050: hundreds already */
    }
    if (!num_at(s, &i, &v))
        return;
    if (s[i] == 'B') {
        i++;
        if (!num_at(s, &i, &w))
            return;
        o->has_low = o->has_alt = 1;
        o->low = hundreds(v);
        o->alt = hundreds(w);
        return;
    }
    if (s[i] != '\0' && s[i] != ' ')
        return; /* not a number we know: the raw text only */
    o->has_alt = 1;
    o->alt = flight_level ? v : hundreds(v);
}

/* ---- equipment and codes ------------------------------------------------------------------ */

static int has_ch(const char *s, char c) { return strchr(s, c) != NULL; }

/* The one-letter FAA suffix an ICAO equipment and surveillance pair comes
 * to (the inverse of the client's suffix table). */
static char suffix_of(const char *equip, const char *surv)
{
    int rvsm = has_ch(equip, 'W'), gnss = has_ch(equip, 'G'), dme = has_ch(equip, 'D');
    int alt = surv[0] != '\0' && strpbrk(surv, "CSEHLP") != NULL;
    int modea = !alt && surv[0] != '\0' && strpbrk(surv, "AIX") != NULL;
    if (rvsm)
        return gnss ? 'L' : 'W';
    if (gnss)
        return alt ? 'G' : modea ? 'S' : 'V';
    if (dme)
        return alt ? 'A' : modea ? 'B' : 'D';
    return alt ? 'U' : modea ? 'T' : 'X';
}

void nas_equip_parse(const char *s, nas_equip *o)
{
    const char *part[4];
    size_t len[4], np = 0, i, n = strlen(s);
    size_t start = 0;
    memset(o, 0, sizeof *o);
    for (i = 0; i <= n && np < 4; i++)
        if (s[i] == '/' || s[i] == '\0') {
            part[np] = s + start;
            len[np] = i - start;
            np++;
            start = i + 1u;
        }
    if (np == 0)
        return;
    if (np >= 2 && len[0] == 1 && len[1] >= 2) {
        /* FAA: W/TYPE[/S] */
        copy_n(o->wake, sizeof o->wake, part[0], 1);
        copy_n(o->type, sizeof o->type, part[1], len[1]);
        if (np >= 3)
            copy_n(o->faa_suffix, sizeof o->faa_suffix, part[2], len[2] > 0 ? 1 : 0);
    } else {
        copy_n(o->type, sizeof o->type, part[0], len[0]);
        if (np >= 2) {
            const char *dash = memchr(part[1], '-', len[1]);
            if (dash != NULL && dash - part[1] <= 1) {
                /* ICAO: TYPE/W-EQUIP/SURV */
                copy_n(o->wake, sizeof o->wake, part[1], (size_t)(dash - part[1]));
                copy_n(o->icao_equipment, sizeof o->icao_equipment, dash + 1, len[1] - (size_t)(dash - part[1]) - 1u);
                if (np >= 3)
                    copy_n(o->icao_surveillance, sizeof o->icao_surveillance, part[2], len[2]);
                o->faa_suffix[0] = suffix_of(o->icao_equipment, o->icao_surveillance);
                o->faa_suffix[1] = '\0';
            } else if (len[1] == 1) {
                copy_n(o->faa_suffix, sizeof o->faa_suffix, part[1], 1); /* TYPE/S */
            }
        }
    }
    o->rvsm = has_ch(o->icao_equipment, 'W') || strcmp(o->faa_suffix, "L") == 0 || strcmp(o->faa_suffix, "W") == 0 ||
              strcmp(o->faa_suffix, "Z") == 0;
}

int nas_code_decimal(uint16_t code)
{
    return (code >> 9 & 7) * 1000 + (code >> 6 & 7) * 100 + (code >> 3 & 7) * 10 + (code & 7);
}

int nas_code_from_decimal(int64_t v, uint16_t *out)
{
    unsigned d[4], i;
    if (v < 0 || v > 7777)
        return -1;
    for (i = 0; i < 4; i++) {
        d[i] = (unsigned)(v % 10);
        if (d[i] > 7)
            return -1;
        v /= 10;
    }
    *out = (uint16_t)(d[3] << 9 | d[2] << 6 | d[1] << 3 | d[0]);
    return 0;
}

/* ---- headings and speeds ------------------------------------------------------------------ */

int nas_heading_form(const char *s)
{
    size_t n = strlen(s), i;
    if (strcmp(s, "PH") == 0)
        return 1;
    if (n == 4 && s[0] == 'H' && digits_n(s + 1, 3)) {
        int v = (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
        return v >= 1 && v <= 360;
    }
    if (n >= 2 && n <= 4 && (s[n - 1] == 'L' || s[n - 1] == 'R')) {
        for (i = 0; i + 1 < n; i++)
            if (!dig(s[i]))
                return 0;
        return 1;
    }
    return 0;
}

/* A speed entry into its display form: knots ("250", "S250", with + or -)
 * -> "S250+"; Mach ("M79", "M.79", ".79", "0.79") -> "M79". bare: digits
 * alone are knots (an entry; a scratchpad's digits are text). */
int nas_speed_form(const char *s, int bare, char *out, size_t cap)
{
    size_t n = strlen(s), i = 0, d;
    char mod = '\0';
    char tmp[8];
    if (n > 0 && (s[n - 1] == '+' || s[n - 1] == '-')) {
        mod = s[n - 1];
        n--;
    }
    if (n == 0 || n > 5)
        return 0;
    if (s[0] == 'M' || s[0] == '.' || (s[0] == '0' && n > 1 && s[1] == '.')) {
        /* Mach */
        if (s[0] == 'M')
            i = 1;
        else if (s[0] == '0')
            i = 1;
        if (i < n && s[i] == '.')
            i++;
        else if (s[0] != 'M')
            return 0;
        d = n - i;
        if (d != 2 || !dig(s[i]) || !dig(s[i + 1]))
            return 0;
        tmp[0] = 'M';
        tmp[1] = s[i];
        tmp[2] = s[i + 1];
        tmp[3] = mod;
        tmp[4] = '\0';
    } else {
        if (s[0] == 'S')
            i = 1;
        else if (!bare)
            return 0;
        d = n - i;
        if (d < 2 || d > 3)
            return 0;
        tmp[0] = 'S';
        for (n = 0; n < d; n++) {
            if (!dig(s[i + n]))
                return 0;
            tmp[1 + n] = s[i + n];
        }
        tmp[1 + d] = mod;
        tmp[2 + d] = '\0';
    }
    copy_n(out, cap, tmp, strlen(tmp));
    return 1;
}

/* ---- the fourth line on a shared scratchpad ----------------------------------------------- */

int nas_eram_hsf_class(const char *s, char *out, size_t cap)
{
    if (out && cap)
        out[0] = '\0';
    if (s == NULL || s[0] == '\0')
        return NAS_HSF_TEXT;
    if (nas_heading_form(s)) {
        if (out)
            copy_n(out, cap, s, strlen(s));
        return NAS_HSF_HEADING;
    }
    {
        char tmp[8];
        if (nas_speed_form(s, 0, tmp, sizeof tmp)) {
            if (out)
                copy_n(out, cap, tmp, strlen(tmp));
            return NAS_HSF_SPEED;
        }
    }
    return NAS_HSF_TEXT;
}

void nas_eram_hsf_apply(nas_eram_hsf *h, const char *before, const char *after)
{
    char v[8];
    int k;
    if (after == NULL || after[0] == '\0') {
        switch (nas_eram_hsf_class(before, NULL, 0)) {
        case NAS_HSF_HEADING: h->heading[0] = '\0'; break;
        case NAS_HSF_SPEED: h->speed[0] = '\0'; break;
        default: h->text[0] = '\0'; break;
        }
        return;
    }
    k = nas_eram_hsf_class(after, v, sizeof v);
    if (k == NAS_HSF_HEADING)
        copy_n(h->heading, sizeof h->heading, v, strlen(v));
    else if (k == NAS_HSF_SPEED)
        copy_n(h->speed, sizeof h->speed, v, strlen(v));
    else
        copy_n(h->text, sizeof h->text, after, strlen(after));
}

void nas_eram_speed_wire(const char *display, char *out, size_t cap)
{
    char tmp[8];
    size_t n = strlen(display);
    if (n >= 3 && display[0] == 'M' && n <= 4) {
        tmp[0] = '0';
        tmp[1] = '.';
        tmp[2] = display[1];
        tmp[3] = display[2];
        tmp[4] = n == 4 ? display[3] : '\0';
        tmp[5] = '\0';
        copy_n(out, cap, tmp, strlen(tmp));
        return;
    }
    copy_n(out, cap, display, n);
}
