/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* ERAM records and the message grammar (eram.h). */
#include "nas/eram.h"

#include <string.h>

/* ---- enumerations ---------------------------------------------------------------- */

static const char *const SYMBOLS[] = {"UncorrelatedPrimaryStrong", "UncorrelatedPrimaryWeak", "CorrelatedPrimary",
                                      "UncorrelatedBeacon",        "CorrelatedBeacon",        "ReducedSeparation",
                                      "IdentingBeacon",            "Mci",                     "Vfr"};
static const char *const FORMATS[] = {"UnpairedLdb", "PairedLdb", "Fdb", "Cdb"};
static const char *const CONFLICTS[] = {"NoConflict", "ControlledControlled", "ControlledUncontrolled"};
static const char *const LEADERS[] = {"", "SW", "S", "SE", "W", "Default", "E", "NW", "N", "NE"};
static const char *const HALOS[] = {"None", "Standard", "ReducedSeparation"};
static const char *const CRR[] = {"Green", "Coral", "White", "Yellow"};
static const char *const STATUS[] = {"Normal", "Coasting", "Frozen"};
static const char *const VOICES[] = {"Unknown", "Full", "ReceiveOnly", "TextOnly"};
static const char *const SIDES[] = {"RSide", "DSide"};

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static void put_enum(buf *b, int enc, const char *const *names, size_t n, int v)
{
    if (enc == NAS_ENC_UDP || v < 0 || (size_t)v >= n || !names[v][0])
        mp_int(b, v);
    else
        mp_str(b, names[v]);
}

static int read_enum(mp_reader *r, const char *const *names, size_t n, int *out)
{
    if (mp_peek(r) == MP_T_INT) {
        int64_t v;
        if (mp_read_int(r, 0, 1000, &v) != 0)
            return -1;
        *out = (int)v;
        return 0;
    } else {
        slice s;
        size_t i;
        if (mp_read_str(r, &s) != 0)
            return -1;
        for (i = 0; i < n; i++)
            if (names[i][0] && slice_eq_cstr(s, names[i])) {
                *out = (int)i;
                return 0;
            }
        return -1;
    }
}

static void put_geo(buf *b, double lat, double lon)
{
    mp_array(b, 2);
    mp_f64(b, lat);
    mp_f64(b, lon);
}

static void put_opt_int(buf *b, int has, int v)
{
    if (has)
        mp_int(b, v);
    else
        mp_nil(b);
}

/* ---- records ---------------------------------------------------------------------- */

void nas_put_sector_spec(buf *b, const nas_sector_spec *s)
{
    mp_array(b, 3);
    mp_str(b, s->facility ? s->facility : "");
    put_opt_int(b, s->has_subset, s->subset);
    mp_str(b, s->sector ? s->sector : "");
}

void nas_put_eram_target(buf *b, const nas_eram_target *t, int enc)
{
    mp_array(b, 11);
    mp_str(b, t->aircraft_id);
    mp_nil(b);                                       /* ADS-B flight id */
    put_opt_int(b, t->has_beacon, t->beacon);
    put_opt_int(b, t->has_alt, t->alt);
    put_opt_int(b, t->has_vs, t->vs);
    put_geo(b, t->lat, t->lon);
    put_opt_int(b, t->has_gs, t->gs);
    if (t->has_trk)
        mp_f64(b, t->trk);
    else
        mp_nil(b);
    put_enum(b, enc, SYMBOLS, COUNT(SYMBOLS), t->symbol);
    mp_bool(b, 0);                                   /* Mode C lost */
    mp_bool(b, t->blink_spc);
}

static void put_owner_opt(buf *b, const nas_track_owner *o, int enc)
{
    if (o)
        nas_put_track_owner(b, o, enc);
    else
        mp_nil(b);
}

void nas_put_eram_track(buf *b, const nas_eram_track *t, int enc)
{
    size_t i;
    mp_array(b, 22);
    mp_str(b, t->aircraft_id);
    mp_bool(b, t->correlated);
    put_enum(b, enc, STATUS, COUNT(STATUS), 0);
    nas_put_track_owner(b, t->owner, enc);
    put_geo(b, t->lat, t->lon);
    put_opt_int(b, t->has_alt, t->alt);
    mp_bool(b, t->reached);
    put_opt_int(b, t->has_gs, t->gs);
    if (t->has_trk)
        mp_f64(b, t->trk);
    else
        mp_nil(b);
    put_enum(b, enc, VOICES, COUNT(VOICES), t->voice);
    put_owner_opt(b, t->handoff_peer, enc);
    mp_array(b, (uint32_t)t->npo);
    for (i = 0; i < t->npo; i++) {
        const nas_eram_pointout *p = &t->po[i];
        mp_array(b, 7);
        mp_str(b, p->id);
        nas_put_sector_spec(b, &p->from);
        nas_put_sector_spec(b, &p->to);
        mp_bool(b, p->acknowledged);
        mp_bool(b, 0);                               /* recipient suppressed */
        mp_bool(b, 0);                               /* R side cleared */
        mp_bool(b, 0);                               /* D side cleared */
    }
    put_owner_opt(b, t->recent_peer, enc);
    mp_bool(b, 0);                                   /* forced */
    put_opt_int(b, t->has_cera, t->cera);
    put_opt_int(b, t->has_local, t->local);
    put_opt_int(b, t->has_interim, t->interim);
    put_opt_int(b, t->has_proc, t->proc);
    mp_str(b, t->scratchpad);
    mp_str(b, t->heading);
    mp_str(b, t->speed);
    mp_array(b, (uint32_t)t->non_freq);
    for (i = 0; i < t->non_freq; i++)
        mp_str(b, t->on_freq[i]);
}

void nas_put_eram_block(buf *b, const nas_eram_block *d, int enc)
{
    mp_array(b, 10);
    mp_str(b, d->id);
    mp_str(b, d->aircraft_id);
    put_enum(b, enc, FORMATS, COUNT(FORMATS), d->format);
    put_enum(b, enc, CONFLICTS, COUNT(CONFLICTS), 0);
    put_enum(b, enc, LEADERS, COUNT(LEADERS),
             d->leader >= 1 && d->leader <= 9 ? d->leader : NAS_ERAM_LEADER_DEFAULT);
    mp_int(b, (d->length >= 0 && d->length <= 3) ? d->length : NAS_ERAM_LENGTH_DEFAULT);
    put_enum(b, enc, HALOS, COUNT(HALOS), 0);
    mp_bool(b, d->suppress_4th);
    mp_bool(b, d->dwell);
    mp_nil(b);                                       /* CRR group */
}

void nas_put_eram_hist(buf *b, const nas_eram_hist *h, int enc)
{
    mp_array(b, 8);
    mp_str(b, h->id);
    mp_str(b, h->aircraft_id);
    mp_timestamp(b, h->at_s > 0 ? h->at_s : 0, 0);
    put_opt_int(b, h->has_beacon, h->beacon);
    put_geo(b, h->lat, h->lon);
    put_opt_int(b, h->has_alt, h->alt);              /* pressure */
    put_opt_int(b, h->has_alt, h->alt);              /* adjusted */
    put_enum(b, enc, SYMBOLS, COUNT(SYMBOLS), h->symbol);
}

void nas_put_eram_sector_config(buf *b, int vector_minutes, int crr_color, int enc)
{
    mp_array(b, 2);
    mp_int(b, vector_minutes);
    put_enum(b, enc, CRR, COUNT(CRR), crr_color);
}

void nas_put_eram_result(buf *b, int ok, const char *const *feedback, size_t n, const char *response)
{
    size_t i;
    mp_array(b, 3);
    mp_bool(b, ok);
    mp_array(b, (uint32_t)n);
    for (i = 0; i < n; i++)
        mp_str(b, feedback[i]);
    mp_str(b, response);
}

/* ---- from the client -------------------------------------------------------------- */

static int skip_n(mp_reader *r, uint32_t n)
{
    while (n-- > 0)
        if (mp_skip(r) != 0)
            return -1;
    return 0;
}

/* A string or nil into out; *too_long when it does not fit (out ""). */
static int read_opt_str(mp_reader *r, char *out, size_t cap, int *present, int *too_long)
{
    slice s;
    int k = mp_read_nil_opt(r);
    out[0] = '\0';
    *present = 0;
    if (k < 0)
        return -1;
    if (k == 1)
        return 0;
    if (mp_read_str(r, &s) != 0)
        return -1;
    *present = 1;
    if (s.n >= cap) {
        *too_long = 1;
        return 0;
    }
    memcpy(out, s.p, s.n);
    out[s.n] = '\0';
    return 0;
}

static int read_element(mp_reader *r, nas_eram_element *el, int *too_long)
{
    uint32_t n, i;
    int present, k;
    memset(el, 0, sizeof *el);
    if (mp_read_array(r, &n) != 0 || n < 1)
        return -1;
    if (read_opt_str(r, el->text, sizeof el->text, &present, too_long) != 0)
        return -1;
    el->is_pick = !present;
    /* a pick: the first aircraft id of its kinds (FDB, CDB, paired, unpaired, primary) */
    for (i = 1; i < n && i <= 5; i++) {
        char id[NAS_ERAM_TOKEN_MAX];
        if (read_opt_str(r, id, sizeof id, &present, too_long) != 0)
            return -1;
        if (present && el->is_pick && el->text[0] == '\0')
            memcpy(el->text, id, sizeof id);
    }
    if (n > 6) {
        k = mp_read_nil_opt(r);
        if (k < 0)
            return -1;
        if (k == 0) {
            uint32_t g;
            if (mp_read_array(r, &g) != 0 || g < 2 || mp_read_f64(r, &el->lat) != 0 ||
                mp_read_f64(r, &el->lon) != 0 || skip_n(r, g - 2u) != 0)
                return -1;
            el->has_loc = 1;
        }
    }
    return n > 7 ? skip_n(r, n - 7u) : 0;
}

int nas_read_eram_msg(mp_reader *r, nas_eram_msg *o)
{
    uint32_t n, m, i;
    int src = 0;
    memset(o, 0, sizeof *o);
    if (mp_read_array(r, &n) != 0 || n < 2)
        return -1;
    if (mp_read_nil_opt(r) == 0 && read_enum(r, SIDES, COUNT(SIDES), &src) != 0)
        return -1;
    o->dside = src == 1;
    if (mp_read_array(r, &m) != 0)
        return -1;
    for (i = 0; i < m; i++) {
        nas_eram_element el;
        if (read_element(r, &el, &o->too_long) != 0)
            return -1;
        if (o->n < NAS_ERAM_MAX_ELEMENTS)
            o->el[o->n++] = el;
        else
            o->too_long = 1;
    }
    if (n > 2 && mp_read_bool(r, &o->invert) != 0)
        return -1;
    return n > 3 ? skip_n(r, n - 3u) : 0;
}

int nas_read_eram_sector_config(mp_reader *r, int *vector_minutes, int *crr_color)
{
    uint32_t n;
    int64_t v;
    if (mp_read_array(r, &n) != 0 || n < 2 || mp_read_int(r, 0, 60, &v) != 0 ||
        read_enum(r, CRR, COUNT(CRR), crr_color) != 0 || *crr_color < 0 || *crr_color >= (int)COUNT(CRR))
        return -1;
    *vector_minutes = (int)v;
    return skip_n(r, n - 2u);
}

/* ---- the message grammar --------------------------------------------------------- */

static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int is_upper(char c) { return c >= 'A' && c <= 'Z'; }

static int all_digits(const char *s, size_t n)
{
    size_t i;
    if (strlen(s) != n)
        return 0;
    for (i = 0; i < n; i++)
        if (!is_digit(s[i]))
            return 0;
    return 1;
}

static int alt3(const char *s, int *out)
{
    if (!all_digits(s, 3))
        return 0;
    *out = (s[0] - '0') * 100 + (s[1] - '0') * 10 + (s[2] - '0');
    return 1;
}

static void copy_cap(char *dst, size_t cap, const char *src, size_t n)
{
    if (n >= cap)
        n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static int keypad(int d, int invert)
{
    if (!invert)
        return d;
    if (d >= 1 && d <= 3)
        return d + 6;
    if (d >= 7 && d <= 9)
        return d - 6;
    return d;
}

/* n, /n or n/n: direction 1-9, length 0-3. */
static int leader_token(const char *s, int invert, int *dir, int *len)
{
    size_t n = strlen(s);
    *dir = *len = -1;
    if (n == 1 && s[0] >= '1' && s[0] <= '9') {
        *dir = keypad(s[0] - '0', invert);
        return 1;
    }
    if (n == 2 && s[0] == '/' && s[1] >= '0' && s[1] <= '3') {
        *len = s[1] - '0';
        return 1;
    }
    if (n == 3 && s[0] >= '1' && s[0] <= '9' && s[1] == '/' && s[2] >= '0' && s[2] <= '3') {
        *dir = keypad(s[0] - '0', invert);
        *len = s[2] - '0';
        return 1;
    }
    return 0;
}

static int sector_token(const char *s)
{
    size_t n = strlen(s), i;
    if (n == 0 || n >= 16)
        return 0;
    for (i = 0; i < n; i++)
        if (!is_upper(s[i]) && !is_digit(s[i]) && s[i] != '_' && s[i] != '-')
            return 0;
    return 1;
}

/* A heading entry: Hnnn, nnL / nnR (degrees to turn), PH (present heading). */
static int heading_form(const char *s)
{
    size_t n = strlen(s), i;
    if (strcmp(s, "PH") == 0)
        return 1;
    if (n == 4 && s[0] == 'H' && all_digits(s + 1, 3)) {
        int v = (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
        return v >= 1 && v <= 360;
    }
    if (n >= 2 && n <= 4 && (s[n - 1] == 'L' || s[n - 1] == 'R')) {
        for (i = 0; i + 1 < n; i++)
            if (!is_digit(s[i]))
                return 0;
        return 1;
    }
    return 0;
}

/* A speed entry into its display form: knots ("250", "S250", with + or -)
 * -> "S250+"; Mach ("M79", "M.79", ".79", "0.79") -> "M79". bare: digits
 * alone are knots (an entry; a scratchpad's digits are text). */
static int speed_form(const char *s, int bare, char *out, size_t cap)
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
        if (d != 2 || !is_digit(s[i]) || !is_digit(s[i + 1]))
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
            if (!is_digit(s[i + n]))
                return 0;
            tmp[1 + n] = s[i + n];
        }
        tmp[1 + d] = mod;
        tmp[2 + d] = '\0';
    }
    copy_cap(out, cap, tmp, strlen(tmp));
    return 1;
}

/* Free text in a QS entry starts with U+0087 (UTF-8 C2 87). */
#define FREE_TEXT "\xC2\x87"

static int hsf_entry(const char *t, nas_eram_cmd *o)
{
    const char *slash = strchr(t, '/');
    if (strncmp(t, FREE_TEXT, 2) == 0) {
        size_t n = strlen(t + 2), i;
        if (n == 0 || n > 8)
            return -1;
        for (i = 0; i < n; i++)
            if ((unsigned char)t[2 + i] <= ' ' || (unsigned char)t[2 + i] >= 0x7f)
                return -1;
        copy_cap(o->text, sizeof o->text, t + 2, n);
        o->set_text = 1;
        return 0;
    }
    if (strcmp(t, "*") == 0) {
        o->set_text = -1;
        return 0;
    }
    if (slash == NULL) {
        if (!heading_form(t))
            return -1;
        copy_cap(o->heading, sizeof o->heading, t, strlen(t));
        o->set_heading = 1;
        return 0;
    }
    {
        char left[16];
        const char *right = slash + 1;
        size_t ln = (size_t)(slash - t);
        if (ln >= sizeof left || strchr(right, '/') != NULL)
            return -1;
        memcpy(left, t, ln);
        left[ln] = '\0';
        if (strcmp(left, "*") == 0) {
            o->set_heading = -1;
        } else if (left[0]) {
            if (!heading_form(left))
                return -1;
            copy_cap(o->heading, sizeof o->heading, left, ln);
            o->set_heading = 1;
        }
        if (strcmp(right, "*") == 0) {
            o->set_speed = -1;
        } else if (right[0]) {
            if (!speed_form(right, 1, o->speed, sizeof o->speed))
                return -1;
            o->set_speed = 1;
        }
        return o->set_heading || o->set_speed ? 0 : -1;
    }
}

static int bad(nas_eram_cmd *o, const char *why)
{
    o->err = why;
    return o->kind = NAS_EM_BAD;
}

static int known_code(const char *t)
{
    static const char *const K[] = {"QQ", "QZ", "QS", "QP", "QT", "QX", "QF", "QR", "QN", "QB", "DM"};
    size_t i;
    for (i = 0; i < COUNT(K); i++)
        if (strcmp(t, K[i]) == 0)
            return 1;
    return 0;
}

static int other_code(const char *t)
{
    static const char *const K[] = {"DM", "LF", "AM", "FP", "VP", "UM", "WR", "MR", "AR", "SR", "RS", "RD", "CM"};
    size_t i;
    if (strlen(t) != 2 || !is_upper(t[0]) || !is_upper(t[1]))
        return 0;
    if (t[0] == 'Q')
        return 1;
    for (i = 0; i < COUNT(K); i++)
        if (strcmp(t, K[i]) == 0)
            return 1;
    return 0;
}

int nas_eram_parse(const nas_eram_msg *m, nas_eram_cmd *o)
{
    const nas_eram_element *args, *last;
    const char *d0 = NULL, *d1 = NULL;
    size_t na, nd, i;
    memset(o, 0, sizeof *o);
    o->leader = o->length = -1;
    if (m->too_long)
        return bad(o, "MESSAGE TOO LONG");
    if (m->n == 0)
        return bad(o, "MESSAGE TOO SHORT");
    args = m->el;
    na = m->n;
    if (!m->el[0].is_pick && (known_code(m->el[0].text) || other_code(m->el[0].text))) {
        memcpy(o->code, m->el[0].text, 3);
        if (!known_code(o->code))
            return o->kind = NAS_EM_UNSUPPORTED;
        args++;
        na--;
    }
    if (na == 0)
        return bad(o, "NOT ENOUGH PARAMETERS");
    last = &args[na - 1u];
    if (last->text[0] == '\0')
        return bad(o, "FORMAT"); /* a place, not a flight */
    copy_cap(o->flid, sizeof o->flid, last->text, strlen(last->text));
    o->flid_pick = last->is_pick;
    nd = na - 1u;
    /* data tokens: picks only where QT D takes a target */
    for (i = 0; i < nd; i++)
        if (args[i].is_pick && !(strcmp(o->code, "QT") == 0 && i == 1))
            return bad(o, "FORMAT");
    if (nd > 0)
        d0 = args[0].text;
    if (nd > 1)
        d1 = args[1].text;

    if (o->code[0] == '\0') {
        if (nd == 0)
            return o->kind = NAS_EM_PICK;
        if (nd > 1)
            return bad(o, "FORMAT");
        if (alt3(d0, &o->alt)) {
            o->has_alt = 1;
            return o->kind = NAS_EM_ASSIGNED;
        }
        if (leader_token(d0, m->invert, &o->leader, &o->length))
            return o->kind = NAS_EM_LEADER;
        if (!sector_token(d0))
            return bad(o, "FORMAT");
        copy_cap(o->sector, sizeof o->sector, d0, strlen(d0));
        return o->kind = NAS_EM_HANDOFF;
    }
    if (strcmp(o->code, "DM") == 0) {
        if (nd > 0)
            return bad(o, "FORMAT");
        return o->kind = NAS_EM_DM;
    }
    switch (o->code[1]) {
    case 'Z':
        if (nd != 1)
            return bad(o, nd ? "FORMAT" : "NOT ENOUGH PARAMETERS");
        if (alt3(d0, &o->alt)) {
            o->has_alt = 1;
        } else if ((strncmp(d0, "VFR/", 4) == 0 || strncmp(d0, "OTP/", 4) == 0) && alt3(d0 + 4, &o->alt)) {
            o->has_alt = 1;
            o->alt_kind = d0[0] == 'V' ? NAS_EA_VFR : NAS_EA_OTP;
        } else {
            return bad(o, "FORMAT");
        }
        return o->kind = NAS_EM_ASSIGNED;
    case 'Q':
        if (nd > 1)
            return bad(o, "FORMAT");
        o->kind = NAS_EM_INTERIM;
        if (nd == 0)
            return o->kind;
        if (d0[0] == 'L' || d0[0] == 'P') {
            o->alt_kind = d0[0] == 'L' ? NAS_EA_LOCAL : NAS_EA_PROC;
            if (d0[1] == '\0')
                return o->kind;
            d0++;
        }
        if (!alt3(d0, &o->alt))
            return bad(o, "FORMAT");
        o->has_alt = 1;
        return o->kind;
    case 'R':
        if (nd > 1)
            return bad(o, "FORMAT");
        if (nd == 1 && !alt3(d0, &o->alt))
            return bad(o, "FORMAT");
        o->has_alt = nd == 1;
        return o->kind = NAS_EM_REPORTED;
    case 'S':
        if (nd == 0)
            return o->kind = NAS_EM_HSF_TOGGLE;
        if (nd > 1 || hsf_entry(d0, o) != 0)
            return bad(o, "FORMAT");
        return o->kind = NAS_EM_HSF;
    case 'P':
        if (nd == 0)
            return bad(o, "NOT ENOUGH PARAMETERS");
        if (strcmp(d0, "A") == 0) {
            if (nd > 2)
                return bad(o, "FORMAT");
            if (d1)
                copy_cap(o->po_id, sizeof o->po_id, d1, strlen(d1));
            return o->kind = NAS_EM_PO_ACK;
        }
        if (nd > 1 || !sector_token(d0))
            return bad(o, "FORMAT");
        copy_cap(o->sector, sizeof o->sector, d0, strlen(d0));
        return o->kind = NAS_EM_POINTOUT;
    case 'T':
        if (nd > 0 && (strcmp(d0, "D") != 0 || nd > 2))
            return bad(o, "FORMAT");
        return o->kind = NAS_EM_TRACK_START;
    case 'X':
        if (nd > 0)
            return bad(o, "FORMAT");
        return o->kind = NAS_EM_TRACK_DROP;
    case 'F':
        if (nd > 0)
            return bad(o, "FORMAT");
        return o->kind = NAS_EM_READOUT;
    case 'B':
        if (nd > 1)
            return bad(o, "FORMAT");
        if (nd == 1) {
            if (strlen(d0) != 4)
                return bad(o, "BCN CODE FORMAT");
            for (i = 0; i < 4; i++)
                if (d0[i] < '0' || d0[i] > '7')
                    return bad(o, "BCN CODE FORMAT");
            o->has_beacon = 1;
            o->beacon = (d0[0] - '0') * 1000 + (d0[1] - '0') * 100 + (d0[2] - '0') * 10 + (d0[3] - '0');
        }
        return o->kind = NAS_EM_BEACON;
    case 'N':
        if (nd != 1 || strcmp(d0, "//") != 0)
            return bad(o, "FORMAT");
        return o->kind = NAS_EM_ON_FREQ;
    default: return o->kind = NAS_EM_UNSUPPORTED;
    }
}

/* ---- the fourth line on a shared scratchpad ----------------------------------------- */

int nas_eram_hsf_class(const char *s, char *out, size_t cap)
{
    if (out && cap)
        out[0] = '\0';
    if (s == NULL || s[0] == '\0')
        return NAS_HSF_TEXT;
    if (heading_form(s)) {
        if (out)
            copy_cap(out, cap, s, strlen(s));
        return NAS_HSF_HEADING;
    }
    {
        char tmp[8];
        if (speed_form(s, 0, tmp, sizeof tmp)) {
            if (out)
                copy_cap(out, cap, tmp, strlen(tmp));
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
        copy_cap(h->heading, sizeof h->heading, v, strlen(v));
    else if (k == NAS_HSF_SPEED)
        copy_cap(h->speed, sizeof h->speed, v, strlen(v));
    else
        copy_cap(h->text, sizeof h->text, after, strlen(after));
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
        copy_cap(out, cap, tmp, strlen(tmp));
        return;
    }
    copy_cap(out, cap, display, n);
}
