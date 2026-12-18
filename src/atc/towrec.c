/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Surface track records and derived values (towrec.h). */
#include "atc/towrec.h"

#include <string.h>

#include "core/msgpack.h"

/* ---- shared state ---------------------------------------------------------------- */

void nas_tower_annot_init(nas_tower_annot *a)
{
    memset(a, 0, sizeof *a);
    a->beacon = -1;
}

int nas_tower_annot_empty(const nas_tower_annot *a)
{
    return !a->tagged && !a->terminated && !a->suspended && !a->blanked && !a->inhibited && !a->ov_beacon &&
           !a->ov_cat && !a->ov_type && !a->ov_fix;
}

void nas_put_tower_annot(buf *b, const nas_tower_annot *a)
{
    mp_array(b, 8);
    mp_int(b, (a->tagged ? 1 : 0) | (a->terminated ? 2 : 0) | (a->suspended ? 4 : 0) | (a->blanked ? 8 : 0) |
                  (a->inhibited ? 16 : 0));
    mp_str(b, a->coast_id);
    mp_int(b, (a->ov_beacon ? 1 : 0) | (a->ov_cat ? 2 : 0) | (a->ov_type ? 4 : 0) | (a->ov_fix ? 8 : 0));
    mp_int(b, a->beacon);
    mp_str(b, a->cat);
    mp_str(b, a->type);
    mp_str(b, a->fix);
    mp_uint(b, a->suspended_ms);
}

int nas_read_tower_annot(slice v, nas_tower_annot *a)
{
    mp_reader r;
    uint32_t n;
    int64_t fl, ov, bc;
    nas_tower_annot_init(a);
    mp_reader_init(&r, (const uint8_t *)v.p, v.n);
    if (mp_read_array(&r, &n) != 0 || n < 7 || mp_read_int(&r, 0, 255, &fl) != 0 ||
        mp_read_cstr(&r, a->coast_id, sizeof a->coast_id) != 0 || mp_read_int(&r, 0, 255, &ov) != 0 ||
        mp_read_int(&r, -1, 7777, &bc) != 0 || mp_read_cstr(&r, a->cat, sizeof a->cat) != 0 ||
        mp_read_cstr(&r, a->type, sizeof a->type) != 0 || mp_read_cstr(&r, a->fix, sizeof a->fix) != 0) {
        nas_tower_annot_init(a);
        return -1;
    }
    a->tagged = (fl & 1) != 0;
    a->terminated = (fl & 2) != 0;
    a->suspended = (fl & 4) != 0;
    a->blanked = (fl & 8) != 0;
    a->inhibited = (fl & 16) != 0;
    a->ov_beacon = (ov & 1) != 0;
    a->ov_cat = (ov & 2) != 0;
    a->ov_type = (ov & 4) != 0;
    a->ov_fix = (ov & 8) != 0;
    a->beacon = (int)bc;
    if (n >= 8) {
        uint64_t u;
        if (mp_read_u64(&r, &u) == 0 && u <= 0xffffffffu)
            a->suspended_ms = (uint32_t)u;
    }
    return 0;
}

/* ---- derived values --------------------------------------------------------------- */

void nas_asdex_category(int cwt, const nas_actype *t, const char *wake, const char *type, int vfr, char out[2])
{
    char w = wake && wake[0] ? wake[0] : '\0';
    int heavy, super, b757, tcas;
    out[0] = out[1] = '\0';
    if (t != NULL && t->wtc)
        w = t->wtc;
    if (cwt) {
        if (t != NULL && t->cwt) {
            out[0] = t->cwt;
            return;
        }
        /* the type is not in the CWT data: its wake class */
        switch (w) {
        case 'J': out[0] = 'A'; return;
        case 'H': out[0] = 'D'; return;
        case 'M': out[0] = 'F'; return;
        case 'L': out[0] = 'I'; return;
        default: return;
        }
    }
    super = w == 'J' || (t != NULL && t->weight == 'J');
    heavy = w == 'H' || (t != NULL && t->weight == 'H');
    b757 = (t != NULL && t->cwt == 'E') || (type != NULL && (strcmp(type, "B752") == 0 || strcmp(type, "B753") == 0));
    /* every non-piston aircraft has TCAS; an unknown type below medium is taken as piston */
    tcas = t != NULL && t->engine ? t->engine != 'P' : (w == 'M' || heavy || super);
    if (super)
        out[0] = 'J';
    else if (vfr)
        out[0] = heavy ? 'W' : 'V';
    else if (heavy)
        out[0] = 'B';
    else if (b757)
        out[0] = 'L';
    else if (tcas)
        out[0] = 'T';
}

int nas_wake_heavy(const char *wake) { return wake != NULL && (wake[0] == 'H' || wake[0] == 'J'); }

static int is_sep(char c) { return c == ' ' || c == '.' || c == '/' || c == '\t'; }

/* Three characters, upper case: the first three, or (tail) the last. */
static void put3(char out[4], const char *s, int tail)
{
    size_t n = strlen(s), i;
    if (n > 3) {
        if (tail)
            s += n - 3;
        n = 3;
    }
    for (i = 0; i < n; i++)
        out[i] = s[i] >= 'a' && s[i] <= 'z' ? (char)(s[i] - 32) : s[i];
    out[n] = '\0';
}

/* Does the route contain pattern at p (whole elements; '#' any digit)? */
static int pattern_at(const char *p, const char *pattern)
{
    size_t i;
    for (i = 0; pattern[i]; i++) {
        char c = p[i] >= 'a' && p[i] <= 'z' ? (char)(p[i] - 32) : p[i];
        char q = pattern[i] >= 'a' && pattern[i] <= 'z' ? (char)(pattern[i] - 32) : pattern[i];
        if (c == '\0')
            return 0;
        if (q == '#' ? !(c >= '0' && c <= '9') : (is_sep(q) ? !is_sep(c) : c != q))
            return 0;
    }
    return p[i] == '\0' || is_sep(p[i]);
}

void nas_asdex_fix(const nas_artcc *a, int fac, int said, const char *route, const char *dest_faa, int dest_fix,
                   char out[4])
{
    size_t i;
    out[0] = '\0';
    for (i = 0; a != NULL && route != NULL && i < a->nfixr; i++) {
        const nas_fix_rule *f = &a->fixr[i];
        const char *p = route;
        if (f->fac != fac || f->said != said)
            continue;
        while (*p) {
            while (*p && is_sep(*p))
                p++;
            if (*p && pattern_at(p, f->pattern)) {
                put3(out, f->fix, 0);
                return;
            }
            while (*p && !is_sep(*p))
                p++;
        }
    }
    if (dest_fix && dest_faa != NULL && strlen(dest_faa) == 3)
        put3(out, dest_faa, 0);
}
