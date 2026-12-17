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
    mp_str(b, t->adsb_id);                           /* ADS-B flight id (nil none) */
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
    put_enum(b, enc, STATUS, COUNT(STATUS), t->status >= 0 && t->status <= 2 ? t->status : 0);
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
    mp_bool(b, t->recent_peer != NULL && t->recent_forced);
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
    put_enum(b, enc, CONFLICTS, COUNT(CONFLICTS), d->conflict >= 0 && d->conflict <= 2 ? d->conflict : 0);
    put_enum(b, enc, LEADERS, COUNT(LEADERS),
             d->leader >= 1 && d->leader <= 9 ? d->leader : NAS_ERAM_LEADER_DEFAULT);
    mp_int(b, (d->length >= 0 && d->length <= 3) ? d->length : NAS_ERAM_LENGTH_DEFAULT);
    put_enum(b, enc, HALOS, COUNT(HALOS), d->halo >= 0 && d->halo <= 2 ? d->halo : 0);
    mp_bool(b, d->suppress_4th);
    mp_bool(b, d->dwell);
    mp_str(b, d->crr);                               /* CRR group (nil none) */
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

void nas_put_eram_route_line(buf *b, const char *aid, const double (*pt)[2], size_t n, int to_term)
{
    size_t i;
    mp_array(b, 3);
    mp_str(b, aid);
    mp_array(b, (uint32_t)n);
    for (i = 0; i < n; i++)
        put_geo(b, pt[i][0], pt[i][1]);
    mp_bool(b, to_term);
}

void nas_put_eram_crr_group(buf *b, const char *label, int color, double lat, double lon, int enc)
{
    mp_array(b, 3);
    mp_str(b, label);
    put_enum(b, enc, CRR, COUNT(CRR), color >= 0 && color <= 3 ? color : NAS_CRR_WHITE);
    put_geo(b, lat, lon);
}

void nas_put_eram_conflict(buf *b, const char *id, const char *a, const char *c)
{
    mp_array(b, 3);
    mp_str(b, id);
    mp_str(b, a);
    mp_str(b, c);
}

void nas_put_nexrad(buf *b, const uint8_t *data, size_t len, double top, double left, int width, int height)
{
    mp_array(b, 4);
    mp_bin(b, data, len);
    put_geo(b, top, left);
    mp_int(b, width);
    mp_int(b, height);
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

int nas_read_crr_color(mp_reader *r, int64_t *color)
{
    int c;
    if (read_enum(r, CRR, COUNT(CRR), &c) != 0 || c < 0 || c >= (int)COUNT(CRR))
        return -1;
    *color = c;
    return 0;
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

static int atoi_digits(const char *s)
{
    int v = 0;
    for (; *s >= '0' && *s <= '9' && v < 100000; s++)
        v = v * 10 + (*s - '0');
    return v;
}

/* An aircraft type: letters, digits and '/', 1..max. */
static int alnum_slash(const char *s, size_t max)
{
    size_t n = strlen(s), i;
    if (n == 0 || n > max)
        return 0;
    for (i = 0; i < n; i++)
        if (!is_upper(s[i]) && !is_digit(s[i]) && s[i] != '/')
            return 0;
    return 1;
}

/* The override a message takes: QQ /TT (or ///), others /OK. */
#define QQ_OK(code) ((code)[1] == 'Q' ? "/TT" : "/OK")

static int bad(nas_eram_cmd *o, const char *why)
{
    o->err = why;
    return o->kind = NAS_EM_BAD;
}

/* Message types the server processes. */
static int known_code(const char *t)
{
    static const char *const K[] = {"QQ", "QZ", "QS", "QP", "QT", "QX", "QF", "QR", "QN", "QB", "QU",
                                    "QL", "QH", "DM", "LF", "LA", "LB", "LC", "AM", "VP", "RF"};
    size_t i;
    for (i = 0; i < COUNT(K); i++)
        if (strcmp(t, K[i]) == 0)
            return 1;
    return 0;
}

/* Message types that are not (the client's own, or undocumented): FORMAT. */
static int other_code(const char *t)
{
    static const char *const K[] = {"FP", "UM", "WR", "MR", "AR", "SR", "RS", "RD", "CM"};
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

static void set_flid(nas_eram_cmd *o, const nas_eram_element *e)
{
    copy_cap(o->flid, sizeof o->flid, e->text, strlen(e->text));
    o->flid_pick = e->is_pick;
}

/* A flight element: a picked aircraft, or a token. */
static int flid_el(const nas_eram_element *e) { return e->text[0] != '\0' && !(e->text[0] == '/' && e->text[1] == '/'); }

/* A location element: a pick, or a "//" token. */
static int loc_el(const nas_eram_element *e)
{
    return (e->is_pick && (e->has_loc || e->text[0])) || (!e->is_pick && e->text[0] == '/' && e->text[1] == '/' && e->text[2]);
}

static int add_where(nas_eram_cmd *o, const nas_eram_element *e)
{
    nas_eram_where *w;
    if (o->nwhere == NAS_ERAM_MAX_ELEMENTS)
        return -1;
    w = &o->where[o->nwhere++];
    memset(w, 0, sizeof *w);
    w->lat = e->lat;
    w->lon = e->lon;
    if (e->is_pick) {
        w->kind = e->text[0] ? NAS_EW_TRACK : NAS_EW_POINT;
        copy_cap(w->text, sizeof w->text, e->text, strlen(e->text));
        return 0;
    }
    w->kind = NAS_EW_TOKEN;
    if (e->text[0] == '/' && e->text[1] == '/')
        copy_cap(w->text, sizeof w->text, e->text + 2, strlen(e->text + 2));
    else
        copy_cap(w->text, sizeof w->text, e->text, strlen(e->text));
    return w->text[0] ? 0 : -1;
}

/* "nnnBnnn" */
static int block_shaped(const char *s)
{
    size_t i;
    if (strlen(s) != 7 || s[3] != 'B')
        return 0;
    for (i = 0; i < 7; i++)
        if (i != 3 && !is_digit(s[i]))
            return 0;
    return 1;
}

/* An assigned altitude: "350", "VFR", "VFR/055", "OTP", "OTP/105", "200B250". */
static int alt_spec(const char *s, nas_eram_cmd *o)
{
    o->alt_kind = NAS_EA_PLAIN;
    o->has_alt = 0;
    if (alt3(s, &o->alt)) {
        o->has_alt = 1;
        return 1;
    }
    if (strcmp(s, "VFR") == 0 || strcmp(s, "OTP") == 0) {
        o->alt_kind = s[0] == 'V' ? NAS_EA_VFR : NAS_EA_OTP;
        return 1;
    }
    if ((strncmp(s, "VFR/", 4) == 0 || strncmp(s, "OTP/", 4) == 0) && alt3(s + 4, &o->alt)) {
        o->has_alt = 1;
        o->alt_kind = s[0] == 'V' ? NAS_EA_VFR : NAS_EA_OTP;
        return 1;
    }
    if (strlen(s) == 7 && s[3] == 'B') {
        char lo[4];
        memcpy(lo, s, 3);
        lo[3] = '\0';
        if (alt3(lo, &o->low) && alt3(s + 4, &o->alt) && o->low < o->alt) {
            o->has_alt = 1;
            o->alt_kind = NAS_EA_BLOCK;
            return 1;
        }
    }
    return 0;
}

/* The implied messages (no type, QN, or QZ without an altitude). */
static int implied(const nas_eram_msg *m, const nas_eram_element *args, size_t na, int altitudes, nas_eram_cmd *o)
{
    const char *d0;
    if (na > 0 && !args[0].is_pick && strcmp(args[0].text, "/OK") == 0) {
        o->ok = 1;
        args++;
        na--;
        if (na != 1)
            return bad(o, na ? "FORMAT" : "NOT ENOUGH PARAMETERS");
    }
    if (na == 0)
        return bad(o, "NOT ENOUGH PARAMETERS");
    if (na > 2)
        return bad(o, "FORMAT");
    if (na == 1) {
        if (!args[0].is_pick && args[0].text[0] == '/' && args[0].text[1] == '/') {
            if (args[0].text[2] == '\0' || o->ok)
                return bad(o, args[0].text[2] ? "FORMAT" : "NOT ENOUGH PARAMETERS");
            copy_cap(o->flid, sizeof o->flid, args[0].text + 2, strlen(args[0].text + 2));
            return o->kind = NAS_EM_ON_FREQ;
        }
        if (args[0].text[0] == '\0')
            return bad(o, "FORMAT"); /* a place, not a flight */
        set_flid(o, &args[0]);
        return o->kind = NAS_EM_PICK;
    }
    if (args[0].is_pick || !flid_el(&args[1]))
        return bad(o, args[0].is_pick ? "FORMAT" : "FORMAT");
    d0 = args[0].text;
    set_flid(o, &args[1]);
    if (strcmp(d0, "//") == 0)
        return o->kind = NAS_EM_ON_FREQ;
    if (altitudes && alt3(d0, &o->alt)) {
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

/* "1A2B" alphanumerics, 1..max. */
static int alnum(const char *s, size_t max)
{
    size_t n = strlen(s), i;
    if (n == 0 || n > max)
        return 0;
    for (i = 0; i < n; i++)
        if (!is_upper(s[i]) && !is_digit(s[i]))
            return 0;
    return 1;
}

/* Aircraft for LF: picks, or ids separated by '/'. */
static int crr_aircraft(const nas_eram_element *args, size_t na, nas_eram_cmd *o)
{
    size_t i;
    for (i = 0; i < na; i++) {
        const char *t = args[i].text;
        if (args[i].is_pick) {
            if (t[0] == '\0' || o->nacs == NAS_ERAM_CRR_ACS)
                return -1;
            copy_cap(o->acs[o->nacs], sizeof o->acs[0], t, strlen(t));
            o->ac_pick[o->nacs++] = 1;
            continue;
        }
        while (*t) {
            const char *q = strchr(t, '/');
            size_t len = q ? (size_t)(q - t) : strlen(t);
            if (len == 0 || o->nacs == NAS_ERAM_CRR_ACS)
                return -1;
            copy_cap(o->acs[o->nacs], sizeof o->acs[0], t, len);
            o->ac_pick[o->nacs++] = 0;
            t += len;
            if (*t == '/' && *++t == '\0')
                return -1;
        }
    }
    return o->nacs > 0 ? 0 : -1;
}

/* "/450", "T/450", "T": LA's third element. */
static int speed_opt(const char *s, nas_eram_cmd *o)
{
    if (s[0] == 'T') {
        o->bearing_true = 1;
        s++;
        if (*s == '\0')
            return 1;
    }
    if (s[0] != '/' || strlen(s + 1) < 1 || strlen(s + 1) > 4 || !all_digits(s + 1, strlen(s + 1)))
        return 0;
    o->has_speed = 1;
    o->speed_kt = atoi_digits(s + 1);
    return o->speed_kt > 0;
}

static int am_field(const char *s)
{
    static const struct {
        const char *name;
        int field;
    } F[] = {{"TYP", NAS_AM_TYP}, {"3", NAS_AM_TYP},  {"BCN", NAS_AM_BCN}, {"4", NAS_AM_BCN},
             {"SPD", NAS_AM_SPD}, {"5", NAS_AM_SPD},  {"ALT", NAS_AM_ALT}, {"8", NAS_AM_ALT},
             {"RTE", NAS_AM_RTE}, {"10", NAS_AM_RTE}, {"RMK", NAS_AM_RMK}, {"11", NAS_AM_RMK}};
    size_t i;
    for (i = 0; i < COUNT(F); i++)
        if (strcmp(s, F[i].name) == 0)
            return F[i].field;
    return 0;
}

static int code4(const char *s, nas_eram_cmd *o)
{
    size_t i;
    if (strlen(s) != 4)
        return 0;
    for (i = 0; i < 4; i++)
        if (s[i] < '0' || s[i] > '7')
            return 0;
    o->has_beacon = 1;
    o->beacon = atoi_digits(s);
    return 1;
}

static int parse_am(const nas_eram_element *args, size_t na, nas_eram_cmd *o)
{
    size_t i = 1;
    if (na == 0)
        return bad(o, "NOT ENOUGH PARAMETERS");
    if (!flid_el(&args[0]))
        return bad(o, "FORMAT");
    set_flid(o, &args[0]);
    if (na == 1)
        return o->kind = NAS_EM_READOUT;
    while (i < na) {
        int f = args[i].is_pick ? 0 : am_field(args[i].text);
        char *v;
        if (f == 0 || o->nam == NAS_ERAM_AM_MAX)
            return bad(o, "FORMAT");
        o->am[o->nam].field = f;
        v = o->am[o->nam].value;
        v[0] = '\0';
        o->nam++;
        i++;
        if (f == NAS_AM_RMK) {
            /* "++TEXT WITH SPACES++", one word, or nothing (clear) */
            if (i < na && !args[i].is_pick && strncmp(args[i].text, "++", 2) == 0) {
                size_t at = 0;
                int closed = 0;
                const char *t = args[i].text + 2;
                for (; i < na && !closed; i++, t = args[i < na ? i : 0].text) {
                    size_t n = strlen(t);
                    if (args[i].is_pick)
                        return bad(o, "FORMAT");
                    if (n >= 2 && strcmp(t + n - 2, "++") == 0) {
                        n -= 2;
                        closed = 1;
                    }
                    if (at + (at ? 1u : 0u) + n + 1u > sizeof o->am[0].value)
                        return bad(o, "MESSAGE TOO LONG");
                    if (at)
                        v[at++] = ' ';
                    memcpy(v + at, t, n);
                    at += n;
                    v[at] = '\0';
                }
                if (!closed)
                    return bad(o, "FORMAT");
            } else if (i < na && !args[i].is_pick && am_field(args[i].text) == 0) {
                copy_cap(v, sizeof o->am[0].value, args[i].text, strlen(args[i].text));
                i++;
            }
            continue;
        }
        if (i >= na || args[i].is_pick)
            return bad(o, "NOT ENOUGH PARAMETERS");
        copy_cap(v, sizeof o->am[0].value, args[i].text, strlen(args[i].text));
        if (f == NAS_AM_BCN && !code4(v, o))
            return bad(o, "BCN CODE FORMAT");
        if (f == NAS_AM_ALT) {
            nas_eram_cmd tmp;
            memset(&tmp, 0, sizeof tmp);
            if (!alt_spec(v, &tmp))
                return bad(o, "FORMAT");
        }
        if (f == NAS_AM_SPD && !(all_digits(v, strlen(v)) && strlen(v) >= 2 && strlen(v) <= 4))
            return bad(o, "FORMAT");
        i++;
    }
    return o->kind = NAS_EM_AMEND;
}

int nas_eram_parse(const nas_eram_msg *m, nas_eram_cmd *o)
{
    const nas_eram_element *args, *last;
    const char *d0 = NULL, *d1 = NULL;
    size_t na, nd, i;
    memset(o, 0, sizeof *o);
    o->leader = o->length = -1;
    o->minutes = -1;
    o->hhmm = -1;
    if (m->too_long)
        return bad(o, "MESSAGE TOO LONG");
    if (m->n == 0)
        return bad(o, "MESSAGE TOO SHORT");
    args = m->el;
    na = m->n;
    if (!m->el[0].is_pick && (known_code(m->el[0].text) || other_code(m->el[0].text))) {
        memcpy(o->code, m->el[0].text, 3);
        if (!known_code(o->code))
            return bad(o, "FORMAT"); /* not a message the system takes */
        args++;
        na--;
    }
    if (o->code[0] == '\0' || strcmp(o->code, "QN") == 0)
        return implied(m, args, na, o->code[0] == '\0', o);
    if (strcmp(o->code, "QZ") == 0) {
        if (na == 2 && !args[0].is_pick && flid_el(&args[1]) && alt_spec(args[0].text, o)) {
            set_flid(o, &args[1]);
            return o->kind = NAS_EM_ASSIGNED;
        }
        if (na == 1 && !args[0].is_pick && alt_spec(args[0].text, o))
            return bad(o, "NOT ENOUGH PARAMETERS");
        if (na > 0 && !args[0].is_pick && block_shaped(args[0].text))
            return bad(o, "FORMAT"); /* a block whose floor is not below its ceiling */
        return implied(m, args, na, 0, o);
    }
    /* messages without a flight last */
    switch (o->code[0] == 'L' ? o->code[1] : o->code[0] == 'Q' && (o->code[1] == 'L' || o->code[1] == 'U') ? o->code[1]
                                                 : o->code[0] == 'A' || o->code[0] == 'R' ? o->code[0] : 0) {
    case 'L': /* QL */
        if (o->code[0] == 'Q') {
            for (i = 0; i < na; i++) {
                if (args[i].is_pick || !sector_token(args[i].text))
                    return bad(o, "FORMAT");
                copy_cap(o->sectors[o->nsectors++], sizeof o->sectors[0], args[i].text, strlen(args[i].text));
            }
            return o->kind = NAS_EM_QUICKLOOK;
        }
        break;
    case 'U': /* QU */
        if (na > 0 && !args[0].is_pick && strcmp(args[0].text, "/OK") == 0) {
            o->ok = 1;
            args++;
            na--;
            if (na == 0)
                return bad(o, "NOT ENOUGH PARAMETERS");
        }
        if (na == 0)
            return o->kind = NAS_EM_ROUTE_CLEAR;
        last = &args[na - 1u];
        if (!flid_el(last))
            return bad(o, "FORMAT");
        set_flid(o, last);
        if (na == 1)
            return o->kind = NAS_EM_ROUTE_CLEAR;
        if (na == 2 && !args[0].is_pick && (strcmp(args[0].text, "/M") == 0 || (all_digits(args[0].text, strlen(args[0].text)) && strlen(args[0].text) <= 3))) {
            o->minutes = strcmp(args[0].text, "/M") == 0 ? 0 : atoi_digits(args[0].text);
            if (o->minutes == 0 && args[0].text[0] != '/')
                return bad(o, "FORMAT");
            return o->kind = NAS_EM_ROUTE_SHOW;
        }
        if (strchr(o->flid, '/') != NULL)
            return bad(o, "FORMAT"); /* a direct is for one flight */
        for (i = 0; i + 1u < na; i++) {
            if (args[i].is_pick && args[i].text[0])
                return bad(o, "FORMAT"); /* an aircraft is not a place */
            if (add_where(o, &args[i]) != 0)
                return bad(o, "FORMAT");
        }
        return o->kind = NAS_EM_DIRECT;
    case 'F': /* LF */
        if (na == 0)
            return bad(o, "NOT ENOUGH PARAMETERS");
        if (loc_el(&args[0]) && !(args[0].is_pick && args[0].text[0])) {
            if (add_where(o, &args[0]) != 0)
                return bad(o, "FORMAT");
            i = 1;
            if (i < na && !args[i].is_pick && alnum(args[i].text, 5)) {
                copy_cap(o->label, sizeof o->label, args[i].text, strlen(args[i].text));
                i++;
            }
            if (i < na && crr_aircraft(args + i, na - i, o) != 0)
                return bad(o, "FORMAT");
            return o->kind = NAS_EM_CRR;
        }
        if (args[0].is_pick || !alnum(args[0].text, 5))
            return bad(o, "FORMAT");
        copy_cap(o->label, sizeof o->label, args[0].text, strlen(args[0].text));
        if (na < 2)
            return bad(o, "NOT ENOUGH PARAMETERS");
        if (crr_aircraft(args + 1, na - 1u, o) != 0)
            return bad(o, "FORMAT");
        return o->kind = NAS_EM_CRR_TOGGLE;
    case 'A': /* LA, AM */
        if (o->code[0] == 'A')
            return parse_am(args, na, o);
        if (na < 2)
            return bad(o, "NOT ENOUGH PARAMETERS");
        if (na > 3 || !loc_el(&args[0]) || !loc_el(&args[1]) || add_where(o, &args[0]) != 0 ||
            add_where(o, &args[1]) != 0 || (na == 3 && (args[2].is_pick || !speed_opt(args[2].text, o))))
            return bad(o, "FORMAT");
        return o->kind = NAS_EM_RANGE;
    case 'B': /* LB */
    case 'C': /* LC */
        if (na < 2)
            return bad(o, "NOT ENOUGH PARAMETERS");
        if (na > 2 || args[0].is_pick || !loc_el(&args[1]) || add_where(o, &args[1]) != 0)
            return bad(o, "FORMAT");
        {
            const char *t = args[0].text, *sl = strchr(t, '/');
            size_t fn = sl ? (size_t)(sl - t) : strlen(t);
            if (t[0] == '/' && t[1] == '/') /* "//FIX" */
                return bad(o, "FORMAT");
            copy_cap(o->fix, sizeof o->fix, t, fn);
            if (!alnum(o->fix, 12))
                return bad(o, "FORMAT");
            if (o->code[1] == 'C') {
                if (sl == NULL || strlen(sl + 1) != 4 || !all_digits(sl + 1, 4) || args[1].text[0] == '\0' ||
                    !args[1].is_pick)
                    return bad(o, sl == NULL ? "NOT ENOUGH PARAMETERS" : "FORMAT");
                o->hhmm = atoi_digits(sl + 1);
                if (o->hhmm / 100 > 23 || o->hhmm % 100 > 59)
                    return bad(o, "FORMAT");
                return o->kind = NAS_EM_SPEED_ADJ;
            }
            if (sl != NULL) {
                if (strlen(sl + 1) < 1 || strlen(sl + 1) > 4 || !all_digits(sl + 1, strlen(sl + 1)) ||
                    (o->speed_kt = atoi_digits(sl + 1)) <= 0)
                    return bad(o, "FORMAT");
                o->has_speed = 1;
            }
            return o->kind = NAS_EM_RANGE_FIX;
        }
    case 'R': /* RF */
        if (na < 2)
            return bad(o, "NOT ENOUGH PARAMETERS");
        if (na > 2 || !flid_el(&args[0]) || args[1].is_pick || !alnum(args[1].text, 15))
            return bad(o, "FORMAT");
        set_flid(o, &args[0]);
        copy_cap(o->facility, sizeof o->facility, args[1].text, strlen(args[1].text));
        return o->kind = NAS_EM_TRANSFER;
    default: break;
    }
    if (na == 0)
        return bad(o, "NOT ENOUGH PARAMETERS");
    /* the flight last */
    last = &args[na - 1u];
    if (!flid_el(last))
        return bad(o, "FORMAT"); /* a place, not a flight */
    set_flid(o, last);
    nd = na - 1u;
    if (strcmp(o->code, "QQ") == 0 || strcmp(o->code, "QX") == 0) {
        const char *a = QQ_OK(o->code);
        if (nd > 0 && !args[0].is_pick &&
            (strcmp(args[0].text, a) == 0 || (o->code[1] == 'Q' && strcmp(args[0].text, "///") == 0))) {
            o->ok = 1;
            args++;
            nd--;
        }
    }
    /* locations where a message takes them; data tokens elsewhere */
    if (strcmp(o->code, "QT") == 0 || strcmp(o->code, "QH") == 0) {
        size_t k = 0;
        if (strcmp(o->code, "QH") == 0) {
            if (nd == 0)
                return bad(o, "NOT ENOUGH PARAMETERS");
            if (args[0].is_pick || strcmp(args[0].text, "F") != 0)
                return bad(o, "FORMAT");
            if (nd < 2)
                return bad(o, "NOT ENOUGH PARAMETERS");
            k = 1;
        } else if (nd > 0 && !args[0].is_pick && strcmp(args[0].text, "D") == 0) {
            k = 1;
        }
        if (nd > k + 1u || (nd == k + 1u && (!loc_el(&args[k]) && args[k].is_pick)))
            return bad(o, "FORMAT");
        if (nd == k + 1u) {
            nas_eram_element e = args[k];
            if (!e.is_pick && !(e.text[0] == '/' && e.text[1] == '/'))
                return bad(o, "FORMAT");
            if (add_where(o, &e) != 0)
                return bad(o, "FORMAT");
        } else if (k == 1 && o->code[1] == 'T') {
            return bad(o, "NOT ENOUGH PARAMETERS");
        }
        return o->kind = o->code[1] == 'H' ? NAS_EM_FREEZE : NAS_EM_TRACK_START;
    }
    if (strcmp(o->code, "VP") == 0) {
        size_t at = 0;
        if (nd < 2)
            return bad(o, "NOT ENOUGH PARAMETERS");
        if (args[0].is_pick || !alnum_slash(args[0].text, sizeof o->type - 1u))
            return bad(o, "FORMAT");
        copy_cap(o->type, sizeof o->type, args[0].text, strlen(args[0].text));
        for (i = 1; i < nd; i++) {
            const char *t = args[i].text;
            size_t n = strlen(t), j;
            if (args[i].is_pick || n == 0)
                return bad(o, "FORMAT");
            if (at + 1u + n + 1u > sizeof o->route)
                return bad(o, "MESSAGE TOO LONG");
            if (at)
                o->route[at++] = ' ';
            for (j = 0; j < n; j++)
                o->route[at++] = t[j] == '.' ? ' ' : t[j];
            o->route[at] = '\0';
        }
        return o->kind = NAS_EM_VFR_PLAN;
    }
    for (i = 0; i < nd; i++)
        if (args[i].is_pick)
            return bad(o, "FORMAT");
    if (nd > 0)
        d0 = args[0].text;
    if (nd > 1)
        d1 = args[1].text;
    if (strcmp(o->code, "DM") == 0) {
        if (nd > 0)
            return bad(o, "FORMAT");
        return o->kind = NAS_EM_DM;
    }
    switch (o->code[1]) {
    case 'Q':
        if (nd > 1)
            return bad(o, "FORMAT");
        o->kind = NAS_EM_INTERIM;
        if (nd == 0)
            return o->kind;
        if (d0[0] == 'L' || d0[0] == 'P' || d0[0] == 'R') {
            o->alt_kind = d0[0] == 'L' ? NAS_EA_LOCAL : d0[0] == 'P' ? NAS_EA_PROC : NAS_EA_PLAIN;
            o->with_cera = d0[0] == 'R';
            if (d0[1] == '\0')
                return d0[0] == 'R' ? bad(o, "FORMAT") : o->kind;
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
            return o->kind = NAS_EM_PO_LDB;
        if (strcmp(d0, "A") == 0) {
            if (nd > 2)
                return bad(o, "FORMAT");
            if (d1) { /* a sector, or the point-out the pop-up picked */
                if (sector_token(d1))
                    copy_cap(o->sector, sizeof o->sector, d1, strlen(d1));
                copy_cap(o->po_id, sizeof o->po_id, d1, strlen(d1));
            }
            return o->kind = NAS_EM_PO_ACK;
        }
        if (nd == 1 && (strcmp(d0, "J") == 0 || strcmp(d0, "T") == 0)) {
            o->halo = d0[0] == 'J' ? 1 : 2;
            return o->kind = NAS_EM_HALO;
        }
        if (nd > 1 || !sector_token(d0))
            return bad(o, "FORMAT");
        copy_cap(o->sector, sizeof o->sector, d0, strlen(d0));
        return o->kind = NAS_EM_POINTOUT;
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
        if (nd == 0)
            return o->kind = NAS_EM_BEACON;
        if (d0[0] == '/' && strlen(d0) == 2) {
            char v = d0[1] >= 'a' && d0[1] <= 'z' ? (char)(d0[1] - 32) : d0[1];
            if (v != 'V' && v != 'R' && v != 'T')
                return bad(o, "FORMAT");
            o->voice = v;
            return o->kind = NAS_EM_VOICE;
        }
        if (strlen(d0) == 1 && is_upper(d0[0])) {
            o->equip = d0[0];
            return o->kind = NAS_EM_EQUIP;
        }
        if (!code4(d0, o))
            return bad(o, "BCN CODE FORMAT");
        return o->kind = NAS_EM_BEACON;
    default: return bad(o, "FORMAT");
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
