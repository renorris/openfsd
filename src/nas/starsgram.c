/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The STARS command grammar (stars.h): what a command line and its clicks
 * say, before anything is looked up. Pure: no I/O, no globals.
 *
 * Text arrives upper case with single spaces; the delta key is '`'. Each
 * command type has its own forms (the STARS command reference); entries
 * that two forms share (a one-letter handoff id and a one-letter
 * scratchpad, an aircraft id and a scratchpad) come out as the first form
 * with `also_sp` set, and the engine falls back to the scratchpad when the
 * first form names nothing.
 */
#include "nas/stars.h"

#include <string.h>

static int dig(char c) { return c >= '0' && c <= '9'; }
static int alpha(char c) { return c >= 'A' && c <= 'Z'; }
static int alnum(char c) { return dig(c) || alpha(c); }

static void cpy(char *dst, size_t cap, const char *src, size_t n)
{
    if (n >= cap)
        n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* Split text into space-separated tokens (at most max). -1 if more. */
static int split(const char *s, char tok[][40], int max)
{
    int n = 0;
    while (*s) {
        const char *b;
        while (*s == ' ')
            s++;
        if (*s == '\0')
            break;
        b = s;
        while (*s && *s != ' ')
            s++;
        if (n == max || (size_t)(s - b) >= sizeof tok[0])
            return -1;
        cpy(tok[n++], sizeof tok[0], b, (size_t)(s - b));
    }
    return n;
}

static int all_digits(const char *s, size_t n)
{
    size_t i;
    if (n == 0)
        return 0;
    for (i = 0; i < n; i++)
        if (!dig(s[i]))
            return 0;
    return 1;
}

static int three(const char *s) { return strlen(s) == 3 && all_digits(s, 3); }

static int val3(const char *s) { return (s[0] - '0') * 100 + (s[1] - '0') * 10 + (s[2] - '0'); }

/* A four-digit transponder code: its octal value, else -1. */
static int code4(const char *s)
{
    int v = 0, i;
    if (strlen(s) != 4)
        return -1;
    for (i = 0; i < 4; i++) {
        if (s[i] < '0' || s[i] > '7')
            return -1;
        v = v << 3 | (s[i] - '0');
    }
    return v;
}

int nas_sx_scratchpad_ok(const char *s, int allow4)
{
    size_t n = strlen(s), i;
    int any = 0;
    if (n == 0 || n > (allow4 ? 4u : 3u))
        return 0;
    for (i = 0; i < n; i++) {
        if (!(alnum(s[i]) || s[i] == '+' || s[i] == '.' || s[i] == '*' || s[i] == '/' || s[i] == '`'))
            return 0;
        any |= alnum(s[i]);
    }
    return any; /* something besides marks */
}

/* An aircraft id: a letter, then letters and digits, 2..7. */
int nas_sx_aid_ok(const char *s)
{
    size_t n = strlen(s), i;
    if (n < 2 || n > 7 || !alpha(s[0]))
        return 0;
    for (i = 1; i < n; i++)
        if (!alnum(s[i]))
            return 0;
    return 1;
}

/* A TCP: an optional subset digit and a sector id (a letter or digit,
 * and for longer ids one more digit). */
int nas_sx_tcp(const char *s, int *subset, char *sector, size_t cap)
{
    size_t n = strlen(s), i = 0;
    *subset = -1;
    if (n >= 2 && dig(s[0]) && s[0] != '0' && alnum(s[1])) {
        *subset = s[0] - '0';
        i = 1;
    }
    if (n - i == 0 || n - i > 2 || !alnum(s[i]) || (n - i == 2 && !dig(s[i + 1])) || n - i + 1u > cap)
        return 0;
    if (*subset < 0 && dig(s[i]))
        return 0; /* a lone digit is a leader direction, not a TCP */
    cpy(sector, cap, s + i, n - i);
    return 1;
}

/* A handoff id: a TCP, an ARTCC letter and two digits, or delta, a
 * handoff number and a TCP. */
static int hand_id(const char *s, nas_sx *o)
{
    size_t n = strlen(s);
    o->ho_kind = NAS_HO_NONE;
    if (n >= 3 && s[0] == '`' && dig(s[1])) {
        o->ho_number = s[1] - '0';
        if (!nas_sx_tcp(s + 2, &o->subset, o->sector, sizeof o->sector))
            return 0;
        o->ho_kind = NAS_HO_STARS;
        return 1;
    }
    if (n == 3 && alpha(s[0]) && dig(s[1]) && dig(s[2])) {
        o->ho_kind = NAS_HO_ARTCC;
        o->ho_letter = s[0];
        cpy(o->sector, sizeof o->sector, s + 1, 2);
        return 1;
    }
    if (nas_sx_tcp(s, &o->subset, o->sector, sizeof o->sector)) {
        o->ho_kind = NAS_HO_TCP; /* a lone letter may also be an ARTCC's */
        if (n == 1)
            o->ho_letter = s[0];
        return 1;
    }
    return 0;
}

/* A controller callsign typed as a handoff id (a plaintext controller on
 * no STARS or ERAM position). */
static int callsign_id(const char *s)
{
    size_t n = strlen(s), i;
    int us = 0;
    if (n < 4 || n > 15 || !alpha(s[0]))
        return 0;
    for (i = 0; i < n; i++) {
        if (s[i] == '_')
            us = 1;
        else if (!alnum(s[i]))
            return 0;
    }
    return us;
}

static const char *const SPC_NAMES[] = {"HJ", "RF", "EM", "LL", "MI", "OD", "ME", "MF", "LN"};
static const unsigned SPC_BITS[] = {NAS_SPC_HJ, NAS_SPC_RF, NAS_SPC_EM, NAS_SPC_LL, NAS_SPC_MI,
                                    NAS_SPC_OD, NAS_SPC_ME, NAS_SPC_MF, NAS_SPC_LN};

unsigned nas_sx_spc(const char *s)
{
    size_t i;
    for (i = 0; i < sizeof SPC_NAMES / sizeof SPC_NAMES[0]; i++)
        if (strcmp(s, SPC_NAMES[i]) == 0)
            return SPC_BITS[i];
    return 0;
}

/* An aircraft type: four characters starting with a letter, letters and
 * digits, shorter types padded with '*'; an optional "/" and equipment
 * letter. 1 with the type (padding removed) and equipment in o. */
static int type_tok(const char *s, nas_sx *o)
{
    size_t n = strlen(s), i, k;
    const char *slash = strchr(s, '/');
    size_t tn = slash ? (size_t)(slash - s) : n;
    if (tn != 4 || !alpha(s[0]))
        return 0;
    for (i = 1, k = 4; i < 4; i++) {
        if (s[i] == '*') {
            if (k == 4)
                k = i;
        } else if (!alnum(s[i]) || k != 4) {
            return 0;
        }
    }
    if (slash && (n - tn != 2 || !alpha(slash[1])))
        return 0;
    cpy(o->type, sizeof o->type, s, k);
    o->equip[0] = slash ? slash[1] : '\0';
    o->equip[1] = '\0';
    return 1;
}

static int padded_type(const char *s) { return strchr(s, '*') != NULL || strchr(s, '/') != NULL; }

/* A FLID: an aircraft id, a code or a line number. */
static int flid_ok(const char *s)
{
    size_t n = strlen(s);
    return nas_sx_aid_ok(s) || code4(s) >= 0 || (n >= 1 && n <= 2 && all_digits(s, n));
}

/* ---- implied ------------------------------------------------------------------------------- */

static const char *implied_track(const nas_sx_in *in, char t[][40], int n, nas_sx *o)
{
    const char *s = t[0];
    size_t len = strlen(s);
    if (n == 0) {
        o->act = NAS_SX_CLICK;
        return NULL;
    }
    if (s[0] == '*' && s[1] == '*') {
        int i;
        if (s[2] == '\0' && n == 1) {
            o->act = NAS_SX_STARSTAR;
            return NULL;
        }
        o->act = NAS_SX_FQL;
        if (strcmp(s + 2, "ALL") == 0 && n == 1) {
            o->all = 1;
            return NULL;
        }
        /* "**1D 1A" or "** 1D": every TCP named */
        for (i = 0; i < n; i++) {
            const char *v = i == 0 ? s + 2 : t[i];
            int sub;
            char sec[8];
            if (v[0] == '\0' && i == 0)
                continue;
            if (o->ntcp == NAS_SX_TCPS || !nas_sx_tcp(v, &sub, sec, sizeof sec))
                return NAS_E_FORMAT;
            cpy(o->tcps[o->ntcp++], sizeof o->tcps[0], v, strlen(v));
        }
        return o->ntcp ? NULL : NAS_E_FORMAT;
    }
    if (n == 2) {
        /* AID and a code: force association */
        if (!nas_sx_aid_ok(s) || code4(t[1]) < 0)
            return NAS_E_FORMAT;
        o->act = NAS_SX_ASSOC;
        cpy(o->aid, sizeof o->aid, s, len);
        o->code = code4(t[1]);
        o->has_code = 1;
        return NULL;
    }
    if (n > 2)
        return NAS_E_FORMAT;
    if (strcmp(s, ".") == 0) {
        o->act = NAS_SX_SP1;
        return NULL;
    }
    if (strcmp(s, "+") == 0) {
        o->act = NAS_SX_SP2;
        return NULL;
    }
    if (strcmp(s, "UN") == 0) {
        o->act = NAS_SX_UNABLE;
        return NULL;
    }
    if (s[0] == '+' && s[1] == '+') {
        if (!three(s + 2))
            return NAS_E_FORMAT;
        o->act = NAS_SX_REQALT;
        o->alt = val3(s + 2);
        return NULL;
    }
    if (s[0] == '+') {
        if (three(s + 1)) {
            o->act = NAS_SX_TEMPALT;
            o->alt = val3(s + 1);
            return NULL;
        }
        if (!nas_sx_scratchpad_ok(s + 1, in->allow4))
            return NAS_E_FORMAT;
        o->act = NAS_SX_SP2;
        cpy(o->val, sizeof o->val, s + 1, len - 1u);
        return NULL;
    }
    if (three(s)) {
        o->act = NAS_SX_REPALT;
        o->alt = val3(s);
        return NULL;
    }
    if (len >= 2 && s[len - 1] == '*') {
        /* a point-out stays in the STARS system: a TCP (or a controller's
         * callsign); else a type padded with '*' */
        char id[40];
        cpy(id, sizeof id, s, len - 1u);
        if ((hand_id(id, o) && o->ho_kind == NAS_HO_TCP) || callsign_id(id)) {
            o->act = NAS_SX_POINTOUT;
            cpy(o->id, sizeof o->id, id, strlen(id));
            return NULL;
        }
        o->ho_kind = NAS_HO_NONE;
        o->subset = -1;
        o->sector[0] = '\0';
        o->ho_letter = '\0';
        if (type_tok(s, o)) {
            o->act = NAS_SX_TYPE;
            return NULL;
        }
        return NAS_E_FORMAT;
    }
    if (nas_sx_spc(s)) {
        o->act = NAS_SX_SPC;
        o->spc = nas_sx_spc(s);
        return NULL;
    }
    if (type_tok(s, o)) {
        if (!in->allow4 || padded_type(s)) {
            o->act = NAS_SX_TYPE;
            return NULL;
        }
        o->type[0] = o->equip[0] = '\0';
    }
    o->also_sp = nas_sx_scratchpad_ok(s, in->allow4);
    if (o->also_sp)
        cpy(o->val, sizeof o->val, s, len);
    if (hand_id(s, o) || callsign_id(s)) {
        o->act = NAS_SX_HANDOFF;
        cpy(o->id, sizeof o->id, s, len);
        return NULL;
    }
    if (nas_sx_aid_ok(s)) {
        o->act = NAS_SX_ASSOC;
        cpy(o->aid, sizeof o->aid, s, len);
        return NULL;
    }
    if (o->also_sp) {
        o->act = NAS_SX_SP1;
        o->also_sp = 0;
        return NULL;
    }
    return NAS_E_FORMAT;
}

/* The abbreviated flight plan fields, in any order. */
static const char *fdata_fields(const nas_sx_in *in, char t[][40], int from, int n, nas_sx *o)
{
    int i;
    for (i = from; i < n; i++) {
        const char *s = t[i];
        if (code4(s) >= 0 && !o->has_code) {
            o->code = code4(s);
            o->has_code = 1;
        } else if (s[0] == '`' && !o->has_sp1 && nas_sx_scratchpad_ok(s + 1, in->allow4)) {
            o->has_sp1 = 1;
            cpy(o->val, sizeof o->val, s + 1, strlen(s + 1));
        } else if (s[0] == '+' && !o->has_sp2 && nas_sx_scratchpad_ok(s + 1, in->allow4)) {
            o->has_sp2 = 1;
            cpy(o->val2, sizeof o->val2, s + 1, strlen(s + 1));
        } else if (three(s) && !o->has_alt) {
            o->has_alt = 1;
            o->alt = val3(s);
        } else if (s[0] == '.' && (s[1] == 'V' || s[1] == 'P' || s[1] == 'E') && s[2] == '\0' && !o->rules) {
            o->rules = s[1];
        } else if (!o->type[0] && type_tok(s, o)) {
            /* the type */
        } else {
            return NAS_E_FORMAT;
        }
    }
    return NULL;
}

static const char *implied_none(const nas_sx_in *in, char t[][40], int n, nas_sx *o)
{
    if (n == 0)
        return NAS_E_FORMAT;
    if (t[0][0] == '*' && t[0][1] == '*') {
        /* **FLID TCP... or **FLID ALL: forced quick look */
        int i;
        if (n < 2 || !flid_ok(t[0] + 2))
            return NAS_E_FORMAT;
        cpy(o->flid, sizeof o->flid, t[0] + 2, strlen(t[0] + 2));
        o->act = NAS_SX_FQL;
        if (n == 2 && strcmp(t[1], "ALL") == 0) {
            o->all = 1;
            return NULL;
        }
        for (i = 1; i < n; i++) {
            int sub;
            char sec[8];
            if (o->ntcp == NAS_SX_TCPS || !nas_sx_tcp(t[i], &sub, sec, sizeof sec))
                return NAS_E_FORMAT;
            cpy(o->tcps[o->ntcp++], sizeof o->tcps[0], t[i], strlen(t[i]));
        }
        return NULL;
    }
    if (!nas_sx_aid_ok(t[0]))
        return NAS_E_FORMAT;
    cpy(o->aid, sizeof o->aid, t[0], strlen(t[0]));
    /* the VFR plan form first: [DEP*]DEST TYPE[/EQ] [###] */
    if (n >= 3 && n <= 4) {
        nas_sx v = *o;
        const char *d = t[1], *star = strchr(d, '*');
        size_t dl;
        if (star != NULL) {
            cpy(v.dep, sizeof v.dep, d, (size_t)(star - d));
            d = star + 1;
        }
        dl = strlen(d);
        if (dl >= 3 && dl <= 4 && alnum(d[0]) && (star == NULL || (v.dep[0] && strlen(v.dep) <= 4)) &&
            strchr(d, '*') == NULL && nas_vfr_type(t[2], &v) && (n == 3 || three(t[3]))) {
            cpy(v.dest, sizeof v.dest, d, dl);
            if (n == 4) {
                v.has_alt = 1;
                v.alt = val3(t[3]);
            }
            v.act = NAS_SX_VFR;
            *o = v;
            return NULL;
        }
    }
    o->act = NAS_SX_FDATA;
    return fdata_fields(in, t, 1, n, o);
}

/* The VFR plan's type field: a type of 2..4 characters, optional /EQ. */
int nas_vfr_type(const char *s, nas_sx *o)
{
    const char *slash = strchr(s, '/');
    size_t tn = slash ? (size_t)(slash - s) : strlen(s), i;
    if (tn < 2 || tn > 4 || !alpha(s[0]))
        return 0;
    for (i = 1; i < tn; i++)
        if (!alnum(s[i]))
            return 0;
    if (slash && (strlen(slash) != 2 || !alpha(slash[1])))
        return 0;
    cpy(o->type, sizeof o->type, s, tn);
    o->equip[0] = slash ? slash[1] : '\0';
    o->equip[1] = '\0';
    return 1;
}

/* ---- multifunction --------------------------------------------------------------------------- */

/* <MF>Y and <MF>M: the value after the letter (clicked), or a FLID and a
 * value (entered). */
static const char *mf_value(const nas_sx_in *in, int letter, const char *v, nas_sx *o)
{
    size_t n = strlen(v);
    if (letter == 'Y') {
        if (n == 0 || strcmp(v, "+") == 0) {
            o->act = n ? NAS_SX_SP2 : NAS_SX_SP1; /* clear */
            return NULL;
        }
        if (v[0] == '+') {
            if (!nas_sx_scratchpad_ok(v + 1, in->allow4))
                return NAS_E_FORMAT;
            o->act = NAS_SX_SP2;
            cpy(o->val, sizeof o->val, v + 1, n - 1u);
            return NULL;
        }
        if (three(v)) {
            o->act = NAS_SX_REPALT;
            o->alt = val3(v);
            return NULL;
        }
        if (!nas_sx_scratchpad_ok(v, in->allow4))
            return NAS_E_FORMAT;
        o->act = NAS_SX_SP1;
        cpy(o->val, sizeof o->val, v, n);
        return NULL;
    }
    /* M */
    if (n == 0) {
        o->act = NAS_SX_MODEC;
        return NULL;
    }
    if (v[0] == '`') {
        if (three(v + 1)) {
            o->act = NAS_SX_TEMPALT;
            o->alt = val3(v + 1);
            return NULL;
        }
        if (!nas_sx_scratchpad_ok(v + 1, in->allow4))
            return NAS_E_FORMAT;
        o->act = NAS_SX_SP1;
        cpy(o->val, sizeof o->val, v + 1, n - 1u);
        return NULL;
    }
    if (v[0] == '+') {
        if (!nas_sx_scratchpad_ok(v + 1, in->allow4))
            return NAS_E_FORMAT;
        o->act = NAS_SX_SP2;
        cpy(o->val, sizeof o->val, v + 1, n - 1u);
        return NULL;
    }
    if (three(v)) {
        o->act = NAS_SX_REQALT;
        o->alt = val3(v);
        return NULL;
    }
    if (code4(v) >= 0) {
        o->act = NAS_SX_CODE;
        o->code = code4(v);
        o->has_code = 1;
        return NULL;
    }
    return NAS_E_FORMAT;
}

static const char *multifunc(const nas_sx_in *in, const char *text, nas_sx *o)
{
    char t[NAS_SX_TOKENS][40];
    int letter = text[0], n;
    const char *rest = text[0] ? text + 1 : text;
    if (letter == 'Y' || letter == 'M') {
        if (in->click_track) {
            if (strchr(rest, ' ') != NULL)
                return NAS_E_FORMAT;
            return mf_value(in, letter, rest, o);
        }
        if (in->click_loc)
            return NAS_E_FORMAT;
        /* <MF>Y FLID [value], <MF>Y+FLID, <MF>M FLID value */
        n = split(rest, t, NAS_SX_TOKENS);
        if (letter == 'Y' && n == 1 && t[0][0] == '+') {
            if (!flid_ok(t[0] + 1))
                return NAS_E_FORMAT;
            cpy(o->flid, sizeof o->flid, t[0] + 1, strlen(t[0] + 1));
            o->act = NAS_SX_SP2;
            return NULL;
        }
        if (n < 1 || n > 2 || !flid_ok(t[0]) || (letter == 'M' && n != 2))
            return NAS_E_FORMAT;
        cpy(o->flid, sizeof o->flid, t[0], strlen(t[0]));
        return mf_value(in, letter, n == 2 ? t[1] : "", o);
    }
    if (letter == 'L') {
        /* a doubled digit: the track's global leader direction */
        n = split(rest, t, NAS_SX_TOKENS);
        if (n < 1 || n > 2 || strlen(t[0]) != 2 || t[0][0] != t[0][1] || t[0][0] < '1' || t[0][0] > '9')
            return NAS_E_FORMAT;
        if ((n == 2) == (in->click_track != 0) || (n == 2 && !flid_ok(t[1])))
            return NAS_E_FORMAT;
        o->act = NAS_SX_GLEADER;
        o->leader = t[0][0] - '0';
        if (n == 2)
            cpy(o->flid, sizeof o->flid, t[1], strlen(t[1]));
        return NULL;
    }
    if (letter == 'C') {
        char s[40];
        size_t k = 0, i, sn;
        int sub;
        char sec[8];
        for (i = 0; rest[i] && k + 1 < sizeof s; i++)
            if (rest[i] != ' ')
                s[k++] = rest[i];
        s[k] = '\0';
        if (in->click_track || in->click_loc)
            return NAS_E_FORMAT;
        if (k == 0) {
            o->act = NAS_SX_CONSOL_SELF;
            return NULL;
        }
        sn = k;
        if (s[sn - 1] == '+') {
            o->all = 1;
            s[--sn] = '\0';
        }
        /* two TCPs, each a subset digit and a sector id */
        if (sn != 4)
            return NAS_E_FORMAT;
        cpy(o->tcps[0], sizeof o->tcps[0], s, 2);
        cpy(o->tcps[1], sizeof o->tcps[1], s + 2, 2);
        if (!nas_sx_tcp(o->tcps[0], &sub, sec, sizeof sec) || sub < 0 || !nas_sx_tcp(o->tcps[1], &sub, sec, sizeof sec) ||
            sub < 0)
            return NAS_E_FORMAT;
        o->ntcp = 2;
        o->act = NAS_SX_CONSOL;
        return NULL;
    }
    if (letter == 'I' && strcmp(rest, "*") == 0 && !in->click_track && !in->click_loc) {
        o->act = NAS_SX_CLEAR_PREVIEW;
        return NULL;
    }
    return NAS_E_ILL_FNCT; /* no such function */
}

/* ---- coordination ------------------------------------------------------------------------------- */

static int list_id(const char *s)
{
    size_t n = strlen(s), i;
    if (n < 2 || n > 4 || s[0] != 'P')
        return 0;
    for (i = 1; i < n; i++)
        if (!alnum(s[i]))
            return 0;
    return 1;
}

static const char *coordination(const nas_sx_in *in, char t[][40], int n, nas_sx *o)
{
    int i = 0;
    if (in->click_track || in->click_loc)
        return NAS_E_FORMAT;
    o->act = NAS_SX_COORD;
    if (n == 0)
        return NULL; /* acknowledge the only pending entry */
    if (list_id(t[0]) && (n >= 2 || (in->is_list && in->is_list(in->ctx, t[0])))) {
        cpy(o->list, sizeof o->list, t[0], strlen(t[0]));
        i = 1;
        if (n == 2 && (strcmp(t[1], "A*") == 0 || strcmp(t[1], "M*") == 0)) {
            o->act = NAS_SX_COORD_AUTO;
            o->all = t[1][0] == 'A';
            return NULL;
        }
    }
    if (i >= n)
        return NAS_E_FORMAT;
    if (!flid_ok(t[i]))
        return NAS_E_FORMAT;
    cpy(o->flid, sizeof o->flid, t[i], strlen(t[i]));
    i++;
    if (i < n && strcmp(t[i], "/") == 0) {
        o->hold = 1;
        i++;
        if (i < n && strlen(t[i]) <= 2 && all_digits(t[i], strlen(t[i]))) {
            o->line = (t[i][0] - '0') * (t[i][1] ? 10 : 1) + (t[i][1] ? t[i][1] - '0' : 0);
            i++;
        }
    } else if (i < n && i + 1 == n && strlen(t[i]) <= 2 && all_digits(t[i], strlen(t[i]))) {
        o->line = (t[i][0] - '0') * (t[i][1] ? 10 : 1) + (t[i][1] ? t[i][1] - '0' : 0);
        if (o->line < 1)
            return NAS_E_FORMAT;
        o->reorder = 1;
        return NULL;
    }
    /* the rest is message text */
    for (; i < n; i++) {
        size_t k = strlen(o->val), m = strlen(t[i]);
        if (k + (k ? 1u : 0u) + m >= sizeof o->val)
            return NAS_E_FORMAT;
        if (k)
            o->val[k++] = ' ';
        memcpy(o->val + k, t[i], m + 1u);
        o->has_text = 1;
    }
    return NULL;
}

/* ---- the command -------------------------------------------------------------------------------- */

const char *nas_sx_parse(const nas_sx_in *in, nas_sx *o)
{
    char t[NAS_SX_TOKENS][40];
    int n;
    memset(o, 0, sizeof *o);
    o->subset = -1;
    o->code = -1;
    if (strlen(in->text) >= 128)
        return NAS_E_FORMAT;
    if (in->type == NAS_SC_MULTIFUNC)
        return multifunc(in, in->text, o);
    n = split(in->text, t, NAS_SX_TOKENS);
    if (n < 0)
        return NAS_E_FORMAT;
    switch (in->type) {
    case NAS_SC_IMPLIED:
        if (in->click_loc && !in->click_track) {
            /* an aircraft id on the scope: an unsupported data block */
            if (n != 1 || !nas_sx_aid_ok(t[0]))
                return NAS_E_FORMAT;
            o->act = NAS_SX_UNSUP;
            cpy(o->aid, sizeof o->aid, t[0], strlen(t[0]));
            return NULL;
        }
        return in->click_track ? implied_track(in, t, n, o) : implied_none(in, t, n, o);
    case NAS_SC_HANDOFF:
        if (n == 0) {
            o->act = in->click_track ? NAS_SX_HO_ANSWER : NAS_SX_HO_NEAREST;
            return NULL;
        }
        if (n > 2 || in->click_loc)
            return NAS_E_FORMAT;
        if (n == 1 && !in->click_track) {
            /* a FLID: recall our handoff of it (or take one offered) */
            if (!flid_ok(t[0]))
                return NAS_E_FORMAT;
            o->act = NAS_SX_HO_ANSWER;
            cpy(o->flid, sizeof o->flid, t[0], strlen(t[0]));
            return NULL;
        }
        if ((n == 2) == (in->click_track != 0))
            return NAS_E_FORMAT;
        if (!hand_id(t[0], o) && !callsign_id(t[0]))
            return NAS_E_FORMAT;
        if (n == 2 && !flid_ok(t[1]))
            return NAS_E_FORMAT;
        o->act = NAS_SX_HANDOFF;
        cpy(o->id, sizeof o->id, t[0], strlen(t[0]));
        if (n == 2)
            cpy(o->flid, sizeof o->flid, t[1], strlen(t[1]));
        return NULL;
    case NAS_SC_INITIATE:
        if (n > 1 || in->click_loc || (n == 0 && !in->click_track) || (n == 1 && !flid_ok(t[0])))
            return NAS_E_FORMAT;
        o->act = NAS_SX_INIT;
        if (n == 1)
            cpy(o->flid, sizeof o->flid, t[0], strlen(t[0]));
        return NULL;
    case NAS_SC_TERMINATE:
        if (n > 1 || in->click_loc || (n == 0) != (in->click_track != 0))
            return NAS_E_FORMAT;
        o->act = NAS_SX_TERM;
        if (n == 1) {
            if (strcmp(t[0], "ALL") == 0)
                o->all = 1;
            else if (flid_ok(t[0]))
                cpy(o->flid, sizeof o->flid, t[0], strlen(t[0]));
            else
                return NAS_E_FORMAT;
        }
        return NULL;
    case NAS_SC_FLIGHT_DATA:
        if (in->click_track || in->click_loc || n == 0 || !nas_sx_aid_ok(t[0]))
            return NAS_E_FORMAT;
        o->act = NAS_SX_FDATA;
        cpy(o->aid, sizeof o->aid, t[0], strlen(t[0]));
        return fdata_fields(in, t, 1, n, o);
    case NAS_SC_VFR_PLAN:
        if (in->click_track) {
            if (n != 1 || (strcmp(t[0], "V") != 0 && strcmp(t[0], "R") != 0 && strcmp(t[0], "T") != 0))
                return NAS_E_FORMAT;
            o->act = NAS_SX_VOICE;
            o->voice = t[0][0];
            return NULL;
        }
        if (in->click_loc || n < 3 || n > 4)
            return NAS_E_FORMAT;
        {
            const char *e = implied_none(in, t, n, o);
            if (e != NULL || o->act != NAS_SX_VFR)
                return NAS_E_FORMAT;
            return NULL;
        }
    case NAS_SC_CONFLICT_ALERT:
        if (n == 0 || strcmp(t[0], "K") != 0) {
            if (n >= 1 && t[0][0] == 'K')
                return NAS_E_FORMAT;
            return NAS_E_ILL_FNCT;
        }
        if (in->click_loc || (n == 2) == (in->click_track != 0) || n > 2 || (n == 2 && !flid_ok(t[1])))
            return NAS_E_FORMAT;
        o->act = NAS_SX_CA;
        if (n == 2)
            cpy(o->flid, sizeof o->flid, t[1], strlen(t[1]));
        return NULL;
    case NAS_SC_REPOSITION:
        if (n == 1 && in->click_track && !in->click2_track && !in->click2_loc) {
            if (!flid_ok(t[0]))
                return NAS_E_FORMAT;
            o->act = NAS_SX_RPOS_FLID;
            cpy(o->flid, sizeof o->flid, t[0], strlen(t[0]));
            return NULL;
        }
        if (n == 0 && in->click_track && in->click2_loc && !in->click2_track) {
            o->act = NAS_SX_RPOS_LOC;
            return NULL;
        }
        if (n == 0 && in->click_track && in->click2_track) {
            o->act = NAS_SX_RPOS_TRACK;
            return NULL;
        }
        return NAS_E_FORMAT;
    case NAS_SC_COORDINATION: return coordination(in, t, n, o);
    default: return NAS_E_ILL_FNCT;
    }
}
