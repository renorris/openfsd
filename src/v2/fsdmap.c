/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* FSD <-> v2 translation. See fsdmap.h and docs/protocol-v2.md ("FSD mapping").
 *
 * Reading a line tries the mappers listed for its type in order; the first
 * whose message is valid and (for verified types) renders back to exactly
 * the same bytes wins. If none does, the line goes to the legacy tunnel.
 * "Canonical" types (login, logoff, kill, positions, ...) are never tunnelled:
 * they are normalized instead, because the server must understand them.
 */
#include <string.h>

#include "proto/fsd.h"
#include "v2/fsdmap.h"

#define NOFIT 100 /* internal: this mapper does not apply; try the next */

typedef struct {
    v2_fsdmap *m;
    const fsd_packet *p;
    slice line;
    int overflow;
    slice unresolved;
} cx;

/* ---- small helpers ------------------------------------------------------------- */

static int is_digit(char c) { return c >= '0' && c <= '9'; }

static int is_server(slice s) { return slice_eq_cstr(s, "SERVER") || slice_eq_cstr(s, "server"); }

static slice F(const cx *c, size_t i) { return fsd_field(c->p, i); }

/* Canonical unsigned decimal: digits only, no leading zero (except "0"). */
static int canon_u32(slice s, uint32_t max, uint32_t *out)
{
    uint64_t v;
    if (s.n == 0 || s.n > 10 || (s.n > 1 && s.p[0] == '0'))
        return -1;
    if (slice_to_u64(s, 10, &v) != 0 || v > max)
        return -1;
    *out = (uint32_t)v;
    return 0;
}

/* Any unsigned decimal (canonical types accept leading zeros). */
static int any_u32(slice s, uint32_t max, uint32_t *out)
{
    uint64_t v;
    if (s.n == 0 || slice_to_u64(s, 10, &v) != 0 || v > max)
        return -1;
    *out = (uint32_t)v;
    return 0;
}

/* Strict decimal [-+]digits[.digits] to a fixed-point integer with `scale`
 * fraction digits, rounded half away from zero on the first dropped digit. */
static int dec_fixed(slice s, unsigned scale, int64_t lim, int64_t *out)
{
    size_t i = 0, intd = 0, fd = 0;
    unsigned frac = 0;
    int neg = 0, up = 0;
    int64_t v = 0;
    if (s.n && (s.p[0] == '-' || s.p[0] == '+')) {
        neg = s.p[0] == '-';
        i++;
    }
    for (; i < s.n && is_digit(s.p[i]); i++, intd++) {
        if (v > 100000000000000LL)
            return -1;
        v = v * 10 + (s.p[i] - '0');
    }
    if (intd == 0)
        return -1;
    if (i < s.n && s.p[i] == '.') {
        for (i++; i < s.n && is_digit(s.p[i]); i++, fd++) {
            if (frac < scale) {
                if (v > 100000000000000LL)
                    return -1;
                v = v * 10 + (s.p[i] - '0');
                frac++;
            } else if (fd == scale) {
                up = s.p[i] >= '5';
            }
        }
        if (fd == 0)
            return -1;
    }
    if (i != s.n)
        return -1;
    for (; frac < scale; frac++) {
        if (v > 100000000000000LL)
            return -1;
        v *= 10;
    }
    v += up;
    if (v > lim)
        return -1;
    *out = neg ? -v : v;
    return 0;
}

static int dec32(slice s, unsigned scale, int64_t lim, int32_t *out)
{
    int64_t v;
    if (dec_fixed(s, scale, lim, &v) != 0)
        return -1;
    *out = (int32_t)v;
    return 0;
}

/* Latin-1 bytes -> UTF-8 (borrowed when already ASCII). */
static slice l1(cx *c, slice s)
{
    size_t i, extra = 0, k = 0;
    char *o;
    for (i = 0; i < s.n; i++)
        extra += (unsigned char)s.p[i] >= 0x80;
    if (extra == 0)
        return s;
    if (V2_FSD_ARENA - c->m->arena_used < s.n + extra) {
        c->overflow = 1;
        return slice_make("", 0);
    }
    o = c->m->arena + c->m->arena_used;
    for (i = 0; i < s.n; i++) {
        unsigned char b = (unsigned char)s.p[i];
        if (b < 0x80) {
            o[k++] = (char)b;
        } else {
            o[k++] = (char)(0xC0u | (b >> 6));
            o[k++] = (char)(0x80u | (b & 0x3Fu));
        }
    }
    c->m->arena_used += k;
    return slice_make(o, k);
}

/* Latin-1 -> UTF-8 for canonical (normalized) fields: control bytes are
 * dropped, as the server does for names today, and the result is cut to
 * `max` bytes on a character boundary. */
static slice l1_clean(cx *c, slice s, size_t max)
{
    size_t i, k = 0;
    char *o = c->m->arena + c->m->arena_used;
    size_t room = V2_FSD_ARENA - c->m->arena_used;
    if (room < max)
        max = room;
    for (i = 0; i < s.n; i++) {
        unsigned char b = (unsigned char)s.p[i];
        if (b < 0x20 || b == 0x7F)
            continue;
        if (b < 0x80) {
            if (k + 1 > max)
                break;
            o[k++] = (char)b;
        } else {
            if (k + 2 > max)
                break;
            o[k++] = (char)(0xC0u | (b >> 6));
            o[k++] = (char)(0x80u | (b & 0x3Fu));
        }
    }
    c->m->arena_used += k;
    return slice_make(o, k);
}

/* ---- resolving callsigns ------------------------------------------------------------ */

/* Not a callsign at all: reserved FSD names, pseudo-recipients ("*A", "@94835",
 * "FP", "unknown") and anything else outside the callsign rule. Such names
 * never resolve; lines that use them where a session belongs are tunnelled. */
static int pseudo(slice s)
{
    return !fsd_callsign_valid(s);
}

/* Callsign -> session. NOFIT for pseudo names, UNRESOLVED if unknown. */
static int res_session(cx *c, slice cs, uint64_t *out)
{
    const v2_resolver *r = &c->m->r;
    if (pseudo(cs))
        return NOFIT;
    if (r->to_session == NULL || r->to_session(r->user, cs, out) != 0 || *out == V2_SESSION_NONE) {
        c->unresolved = cs;
        return V2_FSD_UNRESOLVED;
    }
    return 0;
}

/* Sender field: SERVER is session 0. */
static int res_from(cx *c, slice cs, uint64_t *out)
{
    if (is_server(cs)) {
        *out = V2_SESSION_NONE;
        return 0;
    }
    return res_session(c, cs, out);
}

/* A target named in a payload. Unknown targets are not an error: the line
 * falls back to the tunnel and travels as it is. */
static int res_target(cx *c, slice cs, uint64_t *out)
{
    int rc = res_session(c, cs, out);
    return rc == 0 ? 0 : NOFIT;
}

static int parse_freq_list(slice s, v2_dest *d)
{
    size_t i = 0;
    d->kind = V2_DEST_FREQUENCY;
    d->nfreq = 0;
    while (i < s.n) {
        size_t j;
        uint32_t n;
        if (s.p[i] != '@' || d->nfreq >= V2_MAX_FREQS)
            return -1;
        for (j = i + 1; j < s.n && s.p[j] != '&'; j++)
            ;
        if (j - i - 1 > 5 || canon_u32(slice_make(s.p + i + 1, j - i - 1), 99999, &n) != 0)
            return -1;
        d->freq_khz[d->nfreq++] = 100000u + n;
        if (j == s.n)
            break;
        i = j + 1;
        if (i == s.n)
            return -1; /* trailing '&' */
    }
    return d->nfreq ? 0 : -1;
}

static int parse_dest(cx *c, slice s, v2_dest *d)
{
    static const struct {
        const char *name;
        uint8_t kind;
    } SPECIAL[] = {{"SERVER", V2_DEST_SERVER},     {"*", V2_DEST_ALL},           {"*S", V2_DEST_SUPERVISORS},
                   {"*A", V2_DEST_ALL_ATC},        {"*P", V2_DEST_ALL_PILOTS},   {"@49999", V2_DEST_ATC_CHAT},
                   {"@94835", V2_DEST_ATC_NEARBY}, {"@94836", V2_DEST_NEARBY}};
    size_t i;
    memset(d, 0, sizeof *d);
    for (i = 0; i < sizeof SPECIAL / sizeof SPECIAL[0]; i++) {
        if (slice_eq_cstr(s, SPECIAL[i].name)) {
            d->kind = SPECIAL[i].kind;
            return 0;
        }
    }
    if (s.n && s.p[0] == '@')
        return parse_freq_list(s, d) == 0 ? 0 : NOFIT;
    d->kind = V2_DEST_SESSION;
    return res_session(c, s, &d->session);
}

/* ---- rendering helpers ------------------------------------------------------------- */

typedef struct {
    v2_fsdmap *m;
    buf *b;
    int err;
} rc_t;

static void r_s(rc_t *r, const char *s) { buf_puts(r->b, s); }
static void r_c(rc_t *r, char ch) { buf_putc(r->b, ch); }
static void r_u(rc_t *r, uint64_t v) { buf_put_u64(r->b, v); }

/* Raw bytes: CR LF NUL always dropped; ':' dropped unless keep_colon. */
static void r_raw(rc_t *r, slice s, int keep_colon)
{
    size_t i, start = 0;
    for (i = 0; i <= s.n; i++) {
        if (i == s.n || s.p[i] == '\r' || s.p[i] == '\n' || s.p[i] == '\0' || (!keep_colon && s.p[i] == ':')) {
            if (i > start)
                buf_put(r->b, s.p + start, i - start);
            start = i + 1;
        }
    }
}

/* UTF-8 -> Latin-1. Characters past U+00FF and invalid bytes become '?';
 * CR LF NUL (and ':' unless keep_colon) are dropped. */
static void r_text(rc_t *r, slice s, int keep_colon)
{
    const unsigned char *p = (const unsigned char *)s.p;
    size_t i = 0;
    while (i < s.n) {
        unsigned char c = p[i];
        uint32_t cp = '?';
        size_t len = 1, k;
        if (c < 0x80) {
            cp = c;
        } else {
            size_t need = (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : 0;
            if (need && s.n - i > need) {
                uint32_t v = c & (need == 1 ? 0x1Fu : need == 2 ? 0x0Fu : 0x07u);
                for (k = 1; k <= need && (p[i + k] & 0xC0) == 0x80; k++)
                    v = (v << 6) | (p[i + k] & 0x3Fu);
                if (k > need) {
                    len = need + 1;
                    cp = v <= 0xFF && v >= 0x80 && need == 1 ? v : '?';
                }
            }
        }
        i += len;
        if (cp == '\r' || cp == '\n' || cp == 0 || (!keep_colon && cp == ':'))
            continue;
        r_c(r, (char)(unsigned char)cp);
    }
}

static void r_fixed(rc_t *r, int64_t v, unsigned scale)
{
    uint64_t a = v < 0 ? (uint64_t)(-(v + 1)) + 1u : (uint64_t)v, p = 1;
    unsigned i;
    char frac[20];
    for (i = 0; i < scale; i++)
        p *= 10;
    if (v < 0)
        r_c(r, '-');
    r_u(r, a / p);
    if (scale == 0)
        return;
    a %= p;
    for (i = scale; i > 0; i--) {
        frac[i - 1] = (char)('0' + (int)(a % 10));
        a /= 10;
    }
    r_c(r, '.');
    buf_put(r->b, frac, scale);
}

static void r_octal4(rc_t *r, unsigned v)
{
    char o[4];
    o[0] = (char)('0' + ((v >> 9) & 7u));
    o[1] = (char)('0' + ((v >> 6) & 7u));
    o[2] = (char)('0' + ((v >> 3) & 7u));
    o[3] = (char)('0' + (v & 7u));
    buf_put(r->b, o, 4);
}

static int lookup_cs(rc_t *r, uint64_t sid)
{
    char cs[V2_FSD_CALLSIGN_MAX];
    const v2_resolver *res = &r->m->r;
    int n;
    if (sid == V2_SESSION_NONE || res->to_callsign == NULL)
        return -1;
    n = res->to_callsign(res->user, sid, cs, sizeof cs);
    if (n <= 0 || (size_t)n > sizeof cs)
        return -1;
    r_raw(r, slice_make(cs, (size_t)n), 0);
    return 0;
}

static void r_session(rc_t *r, uint64_t sid)
{
    if (lookup_cs(r, sid) != 0)
        r->err = V2_FSD_UNRESOLVED;
}

/* A plan's aircraft: its session's callsign; one named only by its label
 * (an amendment by callsign) goes by the label. */
static void r_subject(rc_t *r, uint64_t sid, slice label)
{
    if (sid == V2_SESSION_NONE && label.n > 0)
        r_raw(r, label, 0);
    else
        r_session(r, sid);
}

/* A sender: session 0 is the server, spelled as openfsd spells it today
 * for that packet type ("server" in #TM #PC $ER $AR, "SERVER" elsewhere). */
static void r_from(rc_t *r, uint64_t sid, int lower)
{
    if (sid == V2_SESSION_NONE)
        r_s(r, lower ? "server" : "SERVER");
    else
        r_session(r, sid);
}

static void r_self(rc_t *r, const char *fallback)
{
    if (lookup_cs(r, r->m->r.self) == 0)
        return;
    if (fallback)
        r_s(r, fallback);
    else
        r->err = V2_FSD_UNRESOLVED;
}

static void r_dest(rc_t *r, const v2_dest *d)
{
    static const char *const NAMES[V2_DEST_KIND_COUNT] = {"SERVER", NULL, "*", "*S", "*A", "*P", NULL,
                                                          "@49999", "@94835", "@94836", NULL};
    size_t i;
    if (d->kind >= V2_DEST_KIND_COUNT || (NAMES[d->kind] == NULL && d->kind != V2_DEST_SESSION &&
                                          d->kind != V2_DEST_FREQUENCY)) {
        r->err = V2_FSD_MALFORMED;
    } else if (d->kind == V2_DEST_SESSION) {
        r_session(r, d->session);
    } else if (d->kind == V2_DEST_FREQUENCY) {
        if (d->nfreq < 1 || d->nfreq > V2_MAX_FREQS)
            r->err = V2_FSD_MALFORMED;
        for (i = 0; i < d->nfreq && i < V2_MAX_FREQS; i++) {
            if (d->freq_khz[i] < 100000u || d->freq_khz[i] > 199999u) {
                r->err = V2_FSD_MALFORMED;
                return;
            }
            if (i)
                r_c(r, '&');
            r_c(r, '@');
            r_u(r, d->freq_khz[i] - 100000u);
        }
    } else {
        r_s(r, NAMES[d->kind]);
    }
}

/* ---- query kinds and ATC operations -------------------------------------------- */

typedef struct {
    const char *name;
    signed char q_target, r_target; /* index of the target callsign among the args, -1 none */
    signed char q_tail, r_tail;     /* index of the trailing free-text arg (keeps ':'), -1 none */
} qkind;

static const qkind QKINDS[V2_Q_KIND_COUNT] = {
    {NULL, -1, -1, -1, -1},     {"ATC", 0, 1, -1, -1},      {"CAPS", -1, -1, -1, -1},
    {"C?", -1, -1, -1, -1},     {"RN", -1, -1, -1, -1},     {"SV", -1, -1, -1, -1},
    {"ATIS", -1, -1, -1, 1},    {"IP", -1, -1, -1, -1},     {"INF", -1, -1, 0, 0},
    {"FP", 0, -1, -1, -1},      {"IPC", -1, -1, -1, -1},    {"ACC", -1, -1, 0, 0},
    {"NEWINFO", -1, -1, -1, -1}, {"NEWATIS", -1, -1, -1, -1}, {"SIMDATA", -1, -1, -1, -1},
    {NULL, -1, -1, -1, -1}, /* VERSION: native only */
};

typedef struct {
    const char *cq, *pc; /* FSD names in $CQ and #PC CCP form (NULL: no such form) */
    signed char target;  /* index of the target among the args, -1 none */
    signed char tail;    /* index of the trailing free-text arg, -1 none */
} atcop;

static const atcop ATCOPS[V2_ATC_OP_COUNT] = {
    {NULL, NULL, -1, -1}, {"WH", NULL, 0, -1},   {NULL, "IH", 0, -1},  {"IT", NULL, 0, -1},
    {"DR", NULL, 0, -1},  {"HT", NULL, 0, -1},   {"TA", "TA", 0, -1},  {"FA", "FA", 0, -1},
    {"BC", "BC", 0, -1},  {"SC", "SC", 0, 1},    {"VT", "VT", 0, -1},  {"GD", "GD", 0, 1},
    {"EST", NULL, 0, 4},  {NULL, "DP", 0, -1},   {NULL, "ST", 0, -1},  {"BY", NULL, -1, -1},
    {"HI", NULL, -1, -1}, {"HLP", NULL, -1, 0},  {"NOHLP", NULL, -1, 0},
    /* native only: no FSD form */
    {NULL, NULL, 0, 1},   {NULL, NULL, 0, -1},   {NULL, NULL, 0, -1},  {NULL, NULL, 0, -1},
};

static int qkind_of(slice name)
{
    int k;
    for (k = 1; k < V2_Q_KIND_COUNT; k++)
        if (QKINDS[k].name != NULL && slice_eq_cstr(name, QKINDS[k].name))
            return k;
    return V2_Q_OTHER;
}

static int atcop_of(slice name, int pc)
{
    int k;
    for (k = 1; k < V2_ATC_OP_COUNT; k++) {
        const char *n = pc ? ATCOPS[k].pc : ATCOPS[k].cq;
        if (n && slice_eq_cstr(name, n))
            return k;
    }
    return 0;
}

/* Collect the fields from `first` on as args: the target field (if any) is
 * resolved and removed, the tail field takes the rest of the line. */
static int take_args(cx *c, size_t first, int target_idx, int tail_idx, uint64_t *target, slice *argv,
                     uint8_t *argc, size_t max)
{
    size_t n = c->p->nf > first ? c->p->nf - first : 0, i;
    *argc = 0;
    *target = V2_SESSION_NONE;
    if (tail_idx >= 0 && n > (size_t)tail_idx + 1)
        n = (size_t)tail_idx + 1;
    for (i = 0; i < n; i++) {
        int is_tail = tail_idx >= 0 && i == (size_t)tail_idx;
        slice s;
        if (!is_tail && first + i >= FSD_MAX_FIELDS)
            return NOFIT;
        s = is_tail ? fsd_rest(c->p, first + i) : F(c, first + i);
        if (target_idx >= 0 && i == (size_t)target_idx) {
            if (res_target(c, s, target) != 0)
                return NOFIT;
            continue;
        }
        if (*argc >= max)
            return NOFIT;
        argv[(*argc)++] = l1(c, s);
    }
    return 0;
}

static void put_args(rc_t *r, uint64_t target, int target_idx, int tail_idx, const slice *argv, size_t argc)
{
    size_t total = argc + (target != V2_SESSION_NONE && target_idx >= 0), j, a = 0;
    for (j = 0; j < total; j++) {
        r_c(r, ':');
        if (target != V2_SESSION_NONE && target_idx >= 0 &&
            (j == (size_t)target_idx || (a == argc && j == total - 1))) {
            r_session(r, target);
            target = V2_SESSION_NONE;
            continue;
        }
        r_text(r, argv[a], tail_idx >= 0 && j == (size_t)tail_idx && j == total - 1);
        a++;
    }
}

/* ---- mappers: FSD -> v2 ----------------------------------------------------------- */

typedef int (*mapper)(cx *c, v2_msg *msg);

static int map_text(cx *c, v2_msg *msg)
{
    v2_text *t = &msg->u.text;
    int rc;
    v2_msg_init(msg, V2_MSG_TEXT);
    if (c->p->nf < 3)
        return NOFIT;
    if ((rc = res_from(c, F(c, 0), &t->from)) != 0 || (rc = parse_dest(c, F(c, 1), &t->to)) != 0)
        return rc;
    t->text = l1(c, fsd_rest(c->p, 2));
    return 0;
}

static int map_fp_query(cx *c, v2_msg *msg)
{
    v2_fp_query *q = &msg->u.fp_query;
    int rc;
    v2_msg_init(msg, V2_MSG_FLIGHT_PLAN_QUERY);
    if (c->p->nf != 4 || !slice_eq_cstr(F(c, 1), "SERVER") || !slice_eq_cstr(F(c, 2), "FP"))
        return NOFIT;
    if ((rc = res_from(c, F(c, 0), &q->from)) != 0)
        return rc;
    rc = res_session(c, F(c, 3), &q->subject);
    return rc == V2_FSD_UNRESOLVED ? rc : rc ? NOFIT : 0;
}

static int octal4(slice s, uint16_t *out)
{
    size_t i;
    unsigned v = 0;
    if (s.n != 4)
        return -1;
    for (i = 0; i < 4; i++) {
        if (s.p[i] < '0' || s.p[i] > '7')
            return -1;
        v = v * 8u + (unsigned)(s.p[i] - '0');
    }
    *out = (uint16_t)v;
    return 0;
}

static int map_squawk(cx *c, v2_msg *msg)
{
    v2_squawk_assign *q = &msg->u.squawk;
    int rc;
    v2_msg_init(msg, V2_MSG_SQUAWK_ASSIGN);
    if (c->p->nf != 6 || !slice_eq_cstr(F(c, 2), "IPC") || !slice_eq_cstr(F(c, 3), "W") ||
        !slice_eq_cstr(F(c, 4), "852") || octal4(F(c, 5), &q->code) != 0)
        return NOFIT;
    if ((rc = res_from(c, F(c, 0), &q->from)) != 0 || (rc = res_session(c, F(c, 1), &q->to)) != 0)
        return rc;
    q->flags = V2_SQUAWK_FORCE;
    return 0;
}

static int map_atc_data(cx *c, v2_msg *msg, int pc)
{
    v2_atc_data *a = &msg->u.atc_data;
    size_t first = pc ? 4 : 3;
    int rc, op;
    v2_msg_init(msg, V2_MSG_ATC_DATA);
    if (c->p->nf < first || (pc && !slice_eq_cstr(F(c, 2), "CCP")))
        return NOFIT;
    op = atcop_of(F(c, first - 1), pc);
    if (op == 0)
        return NOFIT;
    if ((rc = res_from(c, F(c, 0), &a->from)) != 0 || (rc = parse_dest(c, F(c, 1), &a->to)) != 0)
        return rc;
    a->op = (uint8_t)op;
    a->flags = pc ? V2_ATC_FSD_PC : 0;
    return take_args(c, first, ATCOPS[op].target, ATCOPS[op].tail, &a->target, a->argv, &a->argc,
                     V2_MAX_ATC_ARGS);
}

static int map_atc_data_cq(cx *c, v2_msg *msg) { return map_atc_data(c, msg, 0); }
static int map_atc_data_pc(cx *c, v2_msg *msg) { return map_atc_data(c, msg, 1); }

static int map_query_common(cx *c, v2_msg *msg, int reply)
{
    v2_query *q = &msg->u.query;
    int rc, kind;
    v2_msg_init(msg, reply ? V2_MSG_REPLY : V2_MSG_QUERY);
    if (c->p->nf < 3)
        return NOFIT;
    if ((rc = res_from(c, F(c, 0), &q->from)) != 0 || (rc = parse_dest(c, F(c, 1), &q->to)) != 0)
        return rc;
    kind = qkind_of(F(c, 2));
    q->kind = (uint8_t)kind;
    if (kind == V2_Q_OTHER)
        q->name = F(c, 2);
    return take_args(c, 3, reply ? QKINDS[kind].r_target : QKINDS[kind].q_target,
                     reply ? QKINDS[kind].r_tail : QKINDS[kind].q_tail, &q->target, q->argv, &q->argc, V2_MAX_ARGS);
}

static int map_query(cx *c, v2_msg *msg) { return map_query_common(c, msg, 0); }
static int map_reply(cx *c, v2_msg *msg) { return map_query_common(c, msg, 1); }

static const char ATIS_PARTS[] = "?ATZVE"; /* index = V2_ATIS_* */

static int map_atis(cx *c, v2_msg *msg)
{
    v2_atis *a = &msg->u.atis;
    const char *at;
    slice part = F(c, 3);
    int rc;
    v2_msg_init(msg, V2_MSG_ATIS);
    if (c->p->nf < 5 || !slice_eq_cstr(F(c, 2), "ATIS") || part.n != 1 || part.p[0] == '?' ||
        (at = strchr(ATIS_PARTS, part.p[0])) == NULL || part.p[0] == '\0')
        return NOFIT;
    if ((rc = res_from(c, F(c, 0), &a->from)) != 0 || (rc = res_session(c, F(c, 1), &a->to)) != 0)
        return rc;
    a->part = (uint8_t)(at - ATIS_PARTS);
    a->value = l1(c, fsd_rest(c->p, 4));
    return 0;
}

static int map_pc_target(cx *c, v2_msg *msg)
{
    slice op = F(c, 3);
    uint64_t from, to, target;
    int rc;
    if (c->p->nf != 5 || !slice_eq_cstr(F(c, 2), "CCP") || !(slice_eq_cstr(op, "HC") || slice_eq_cstr(op, "PT")))
        return NOFIT;
    if ((rc = res_from(c, F(c, 0), &from)) != 0 || (rc = res_session(c, F(c, 1), &to)) != 0)
        return rc;
    if (res_target(c, F(c, 4), &target) != 0)
        return NOFIT;
    if (slice_eq_cstr(op, "HC")) {
        v2_msg_init(msg, V2_MSG_HANDOFF);
        msg->u.handoff.op = V2_HANDOFF_CANCEL;
        msg->u.handoff.from = from;
        msg->u.handoff.to = to;
        msg->u.handoff.target = target;
    } else {
        v2_msg_init(msg, V2_MSG_POINTOUT);
        msg->u.pointout.from = from;
        msg->u.pointout.to = to;
        msg->u.pointout.target = target;
    }
    return 0;
}

static int map_handoff(cx *c, v2_msg *msg)
{
    v2_handoff *h = &msg->u.handoff;
    int rc;
    v2_msg_init(msg, V2_MSG_HANDOFF);
    if (c->p->nf != 3)
        return NOFIT;
    h->op = c->p->type == FSD_HANDOFF_REQUEST ? V2_HANDOFF_REQUEST : V2_HANDOFF_ACCEPT;
    if ((rc = res_from(c, F(c, 0), &h->from)) != 0 || (rc = res_session(c, F(c, 1), &h->to)) != 0)
        return rc;
    return res_target(c, F(c, 2), &h->target);
}

static int map_pir(cx *c, v2_msg *msg)
{
    v2_plane_info_request *q = &msg->u.pir;
    int rc;
    v2_msg_init(msg, V2_MSG_PLANE_INFO_REQUEST);
    if (c->p->nf != 3 || !slice_eq_cstr(F(c, 2), "PIR"))
        return NOFIT;
    if ((rc = res_from(c, F(c, 0), &q->from)) != 0 || (rc = res_session(c, F(c, 1), &q->to)) != 0)
        return rc;
    return 0;
}

static int map_plane_info(cx *c, v2_msg *msg)
{
    v2_plane_info *pi = &msg->u.plane_info;
    size_t i;
    int rc;
    v2_msg_init(msg, V2_MSG_PLANE_INFO);
    if (c->p->nf < 4 || c->p->nf > FSD_MAX_FIELDS || !slice_eq_cstr(F(c, 2), "PI") || !slice_eq_cstr(F(c, 3), "GEN"))
        return NOFIT;
    if ((rc = res_from(c, F(c, 0), &pi->from)) != 0 || (rc = res_session(c, F(c, 1), &pi->to)) != 0)
        return rc;
    for (i = 4; i < c->p->nf; i++) {
        slice f = F(c, i);
        const char *eq = memchr(f.p, '=', f.n);
        if (eq == NULL || pi->count >= V2_MAX_PAIRS)
            return NOFIT;
        pi->p[pi->count].key = slice_make(f.p, (size_t)(eq - f.p));
        pi->p[pi->count].value = l1(c, slice_make(eq + 1, f.n - (size_t)(eq - f.p) - 1u));
        pi->count++;
    }
    return 0;
}

static int map_plan(cx *c, v2_plan *pl, size_t first)
{
    slice *dst[14];
    size_t i;
    dst[0] = &pl->rules;
    dst[1] = &pl->aircraft;
    dst[2] = &pl->tas;
    dst[3] = &pl->dep;
    dst[4] = &pl->dep_time;
    dst[5] = &pl->act_dep_time;
    dst[6] = &pl->alt;
    dst[7] = &pl->dest;
    dst[8] = &pl->hrs_enroute;
    dst[9] = &pl->min_enroute;
    dst[10] = &pl->hrs_fuel;
    dst[11] = &pl->min_fuel;
    dst[12] = &pl->alternate;
    dst[13] = &pl->remarks;
    for (i = 0; i < 14; i++)
        *dst[i] = l1(c, F(c, first + i));
    pl->route = l1(c, fsd_rest(c->p, first + 14));
    return 0;
}

static int map_fp(cx *c, v2_msg *msg)
{
    v2_flight_plan *fp = &msg->u.fp;
    int rc;
    v2_msg_init(msg, V2_MSG_FLIGHT_PLAN);
    if (c->p->nf < 17)
        return NOFIT;
    if ((rc = res_from(c, F(c, 0), &fp->from)) != 0 || fp->from == V2_SESSION_NONE ||
        (rc = parse_dest(c, F(c, 1), &fp->to)) != 0)
        return rc ? rc : NOFIT;
    fp->subject = fp->from;
    fp->op = fp->to.kind == V2_DEST_SERVER ? V2_FP_FILE : V2_FP_RESULT;
    return map_plan(c, &fp->plan, 2);
}

static int map_am(cx *c, v2_msg *msg)
{
    v2_flight_plan *fp = &msg->u.fp;
    int rc;
    v2_msg_init(msg, V2_MSG_FLIGHT_PLAN);
    if (c->p->nf < 18)
        return NOFIT;
    if ((rc = res_from(c, F(c, 0), &fp->from)) != 0 || (rc = parse_dest(c, F(c, 1), &fp->to)) != 0)
        return rc;
    if (res_target(c, F(c, 2), &fp->subject) != 0)
        return NOFIT;
    fp->op = V2_FP_AMEND;
    return map_plan(c, &fp->plan, 3);
}

static int map_metar_request(cx *c, v2_msg *msg)
{
    v2_metar_request *q = &msg->u.metar_request;
    int rc;
    v2_msg_init(msg, V2_MSG_METAR_REQUEST);
    if (c->p->nf != 4 || !slice_eq_cstr(F(c, 1), "SERVER") || !slice_eq_cstr(F(c, 2), "METAR"))
        return NOFIT;
    if ((rc = res_from(c, F(c, 0), &q->from)) != 0)
        return rc;
    q->station = F(c, 3);
    return 0;
}

static int map_metar(cx *c, v2_msg *msg)
{
    v2_metar *q = &msg->u.metar;
    v2_msg_init(msg, V2_MSG_METAR);
    if (c->p->nf < 4 || !is_server(F(c, 0)) || !slice_eq_cstr(F(c, 2), "METAR"))
        return NOFIT;
    q->text = l1(c, fsd_rest(c->p, 3));
    return 0;
}

static int fsd_code_fatal(uint32_t code)
{
    switch (code) {
    case 1: case 2: case 3: case 6: case 10: case 11: case 12: case 13: case 15: case 16: case 17: return 1;
    default: return 0;
    }
}

static int map_error(cx *c, v2_msg *msg)
{
    v2_error *e = &msg->u.error;
    slice code = F(c, 2), param = F(c, 3);
    uint32_t v;
    v2_msg_init(msg, V2_MSG_ERROR);
    if (c->p->nf < 5 || !is_server(F(c, 0)) || code.n != 3 || any_u32(code, 999, &v) != 0 || v < 1 ||
        v > V2_EC_AUTH_TIMEOUT)
        return NOFIT;
    e->code = (uint8_t)v;
    e->flags = fsd_code_fatal(v) ? V2_ERROR_FATAL : 0;
    /* The parameter is often a callsign (007, 008): carry it as a session. */
    if (!(param.n && !pseudo(param) && c->m->r.to_session &&
          c->m->r.to_session(c->m->r.user, param, &e->subject) == 0 && e->subject != V2_SESSION_NONE)) {
        e->subject = V2_SESSION_NONE;
        e->param = l1(c, param);
    }
    e->message = l1(c, fsd_rest(c->p, 4));
    return 0;
}

/* ---- canonical (normalized) mappers ------------------------------------------------ */

static int looks_like_jwt(slice s)
{
    size_t i, dots = 0;
    for (i = 0; i < s.n; i++) {
        char ch = s.p[i];
        if (ch == '.')
            dots++;
        else if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || is_digit(ch) || ch == '-' || ch == '_'))
            return 0;
    }
    return dots == 2;
}

static int map_login(cx *c, v2_msg *msg)
{
    v2_login *l = &msg->u.login;
    int atc = c->p->type == FSD_ADD_ATC;
    uint32_t v;
    v2_msg_init(msg, V2_MSG_LOGIN);
    if (c->p->nf < (atc ? 7u : 8u) || !v2_label_valid(F(c, 0)))
        return V2_FSD_MALFORMED;
    l->label = F(c, 0);
    l->role = atc ? V2_ROLE_ATC : V2_ROLE_PILOT;
    if (any_u32(F(c, atc ? 3 : 2), 2147483647u, &l->cid) != 0)
        return V2_FSD_MALFORMED;
    l->secret = F(c, atc ? 4 : 3);
    l->auth = looks_like_jwt(l->secret) ? V2_AUTH_TOKEN : V2_AUTH_PASSWORD;
    if (any_u32(F(c, atc ? 5 : 4), 255, &v) != 0)
        return V2_FSD_MALFORMED;
    l->rating = (uint8_t)v;
    if (any_u32(F(c, atc ? 6 : 5), 0xFFFF, &l->fsd_rev) != 0)
        return V2_FSD_MALFORMED;
    if (atc) {
        l->real_name = l1_clean(c, F(c, 2), 64);
    } else {
        if (any_u32(F(c, 6), 0xFFFF, &l->sim_type) != 0)
            return V2_FSD_MALFORMED;
        l->real_name = l1_clean(c, fsd_rest(c->p, 7), 64);
    }
    return 0;
}

static int map_logoff(cx *c, v2_msg *msg)
{
    v2_logoff *l = &msg->u.logoff;
    int rc;
    v2_msg_init(msg, V2_MSG_LOGOFF);
    if ((rc = res_from(c, F(c, 0), &l->from)) != 0)
        return rc == NOFIT ? V2_FSD_MALFORMED : rc;
    l->role = c->p->type == FSD_DELETE_ATC ? V2_ROLE_ATC : V2_ROLE_PILOT;
    if (any_u32(F(c, 1), 2147483647u, &l->cid) != 0)
        l->cid = 0; /* VRC sends "cs:SERVER" */
    return 0;
}

static int map_client_ident(cx *c, v2_msg *msg)
{
    v2_client_info *ci = &msg->u.client_info;
    uint64_t id;
    slice hex = F(c, 2);
    v2_msg_init(msg, V2_MSG_CLIENT_INFO);
    if (c->p->nf < 8 || hex.n == 0 || hex.n > 4 || slice_to_u64(hex, 16, &id) != 0)
        return V2_FSD_MALFORMED;
    ci->version = V2_APP_VERSION;
    ci->client_id = (uint16_t)id;
    ci->name = l1_clean(c, F(c, 3), 32);
    if (any_u32(F(c, 4), 0xFFFF, &ci->ver_major) != 0 || any_u32(F(c, 5), 0xFFFF, &ci->ver_minor) != 0 ||
        any_u32(F(c, 6), 2147483647u, &ci->cid) != 0)
        return V2_FSD_MALFORMED;
    ci->machine_id = l1_clean(c, F(c, 7), 64);
    return 0;
}

static int map_server_ident(cx *c, v2_msg *msg)
{
    v2_server_info *si = &msg->u.server_info;
    v2_msg_init(msg, V2_MSG_SERVER_INFO);
    if (c->p->nf < 3)
        return V2_FSD_MALFORMED;
    si->version = V2_APP_VERSION;
    si->software = l1_clean(c, F(c, 2), 64);
    return 0;
}

static int map_kill(cx *c, v2_msg *msg)
{
    v2_kill *k = &msg->u.kill;
    int rc;
    v2_msg_init(msg, V2_MSG_KILL);
    if (c->p->nf < 2)
        return V2_FSD_MALFORMED;
    if ((rc = res_from(c, F(c, 0), &k->from)) != 0 || (rc = res_session(c, F(c, 1), &k->target)) != 0)
        return rc == NOFIT ? V2_FSD_MALFORMED : rc;
    k->reason = l1_clean(c, fsd_rest(c->p, 2), 256);
    return 0;
}

static int map_vis_center(cx *c, v2_msg *msg)
{
    v2_vis_center *v = &msg->u.vis_center;
    uint32_t idx;
    int rc;
    v2_msg_init(msg, V2_MSG_VIS_CENTER);
    if (c->p->nf < 4 || any_u32(F(c, 1), 15, &idx) != 0 || dec32(F(c, 2), 7, 900000000, &v->lat_e7) != 0 ||
        dec32(F(c, 3), 7, 1800000000, &v->lon_e7) != 0)
        return V2_FSD_MALFORMED;
    if ((rc = res_from(c, F(c, 0), &v->from)) != 0)
        return rc == NOFIT ? V2_FSD_MALFORMED : rc;
    v->index = (uint8_t)idx;
    return 0;
}

/* ---- positions ---------------------------------------------------------------------- */

static int parse_freqs_atc(slice s, v2_fsd_position *p)
{
    size_t i = 0;
    p->nfreq = 0;
    while (i < s.n) {
        size_t j;
        uint32_t n;
        for (j = i; j < s.n && s.p[j] != '&'; j++)
            ;
        if (j - i > 6 || any_u32(slice_make(s.p + i, j - i), 99999, &n) != 0)
            return -1;
        if (p->nfreq < V2_MAX_FREQS)
            p->freq_khz[p->nfreq++] = 100000u + n;
        i = j + 1;
    }
    return 0;
}

static int parse_position(cx *c, v2_fsd_position *pos)
{
    const fsd_packet *p = c->p;
    uint32_t v;
    int64_t w;
    size_t i;
    memset(pos, 0, sizeof *pos);
    switch (p->type) {
    case FSD_PILOT_POSITION: {
        slice mode = F(c, 0);
        pos->kind = V2_POS_PILOT;
        if (p->nf < 9 || mode.n != 1 || !(mode.p[0] == 'S' || mode.p[0] == 'N' || mode.p[0] == 'Y') ||
            octal4(F(c, 2), &pos->squawk) != 0 || dec32(F(c, 3), 0, 2147483647, &pos->rating) != 0 ||
            dec32(F(c, 4), 7, 900000000, &pos->lat_e7) != 0 || dec32(F(c, 5), 7, 1800000000, &pos->lon_e7) != 0 ||
            dec32(F(c, 6), 2, 2147483647, &pos->alt_ft_e2) != 0 ||
            dec32(F(c, 7), 0, 2147483647, &pos->groundspeed_kt) != 0 ||
            any_u32(F(c, 8), 0xFFFFFFFFu, &pos->pbh) != 0)
            return V2_FSD_MALFORMED;
        pos->xpdr_mode = mode.p[0];
        if (p->nf >= 10) {
            if (dec32(F(c, 9), 0, 2147483647, &pos->pdelta_ft) != 0)
                return V2_FSD_MALFORMED;
            pos->flags |= V2_POS_HAS_PDELTA;
        }
        return 0;
    }
    case FSD_FAST_POSITION:
    case FSD_SLOW_POSITION:
    case FSD_STOPPED_POSITION: {
        int stopped = p->type == FSD_STOPPED_POSITION;
        size_t nose = stopped ? 6 : 12;
        pos->kind = (uint8_t)(stopped ? V2_POS_STOPPED : p->type == FSD_FAST_POSITION ? V2_POS_FAST : V2_POS_SLOW);
        if (p->nf < nose || dec32(F(c, 1), 7, 900000000, &pos->lat_e7) != 0 ||
            dec32(F(c, 2), 7, 1800000000, &pos->lon_e7) != 0 || dec32(F(c, 3), 2, 2147483647, &pos->alt_ft_e2) != 0 ||
            dec32(F(c, 4), 2, 2147483647, &pos->agl_ft_e2) != 0 || any_u32(F(c, 5), 0xFFFFFFFFu, &pos->pbh) != 0)
            return V2_FSD_MALFORMED;
        if (!stopped)
            for (i = 0; i < 3; i++)
                if (dec32(F(c, 6 + i), 4, 2147483647, &pos->vel_e4[i]) != 0 ||
                    dec32(F(c, 9 + i), 4, 2147483647, &pos->rot_e4[i]) != 0)
                    return V2_FSD_MALFORMED;
        if (p->nf > nose) {
            if (dec32(F(c, nose), 2, 2147483647, &pos->nose_gear_e2) != 0)
                return V2_FSD_MALFORMED;
            pos->flags |= V2_POS_HAS_NOSE_GEAR;
        }
        return 0;
    }
    default: /* FSD_ATC_POSITION */
        pos->kind = V2_POS_ATC;
        if (p->nf < 7 || parse_freqs_atc(F(c, 1), pos) != 0 || any_u32(F(c, 2), 6, &v) != 0 ||
            dec_fixed(F(c, 3), 0, 2147483647, &w) != 0 || w < 0 || dec32(F(c, 4), 0, 2147483647, &pos->rating) != 0 ||
            dec32(F(c, 5), 7, 900000000, &pos->lat_e7) != 0 || dec32(F(c, 6), 7, 1800000000, &pos->lon_e7) != 0)
            return V2_FSD_MALFORMED;
        pos->facility = (uint8_t)v;
        pos->vis_range_nm = (uint16_t)(w > 65535 ? 65535 : w);
        if (p->nf >= 8) {
            if (dec32(F(c, 7), 0, 2147483647, &pos->elevation) != 0)
                return V2_FSD_MALFORMED;
            pos->flags |= V2_POS_HAS_ELEVATION;
        }
        return 0;
    }
}

int v2_fsd_put_position(buf *out, slice callsign, const v2_fsd_position *p)
{
    rc_t r;
    size_t start = out->len, i;
    r.m = NULL;
    r.b = out;
    r.err = 0;
    switch (p->kind) {
    case V2_POS_PILOT:
        if (p->squawk > 07777 || !(p->xpdr_mode == 'S' || p->xpdr_mode == 'N' || p->xpdr_mode == 'Y'))
            return V2_FSD_MALFORMED;
        r_c(&r, '@');
        r_c(&r, p->xpdr_mode);
        r_c(&r, ':');
        r_raw(&r, callsign, 0);
        r_c(&r, ':');
        r_octal4(&r, p->squawk);
        r_c(&r, ':');
        r_fixed(&r, p->rating, 0);
        r_c(&r, ':');
        r_fixed(&r, p->lat_e7, 7);
        r_c(&r, ':');
        r_fixed(&r, p->lon_e7, 7);
        r_c(&r, ':');
        r_fixed(&r, (p->alt_ft_e2 >= 0 ? (int64_t)p->alt_ft_e2 + 50 : (int64_t)p->alt_ft_e2 - 50) / 100, 0);
        r_c(&r, ':');
        r_fixed(&r, p->groundspeed_kt, 0);
        r_c(&r, ':');
        r_u(&r, p->pbh);
        if (p->flags & V2_POS_HAS_PDELTA) {
            r_c(&r, ':');
            r_fixed(&r, p->pdelta_ft, 0);
        }
        break;
    case V2_POS_FAST:
    case V2_POS_SLOW:
    case V2_POS_STOPPED:
        r_s(&r, p->kind == V2_POS_FAST ? "^" : p->kind == V2_POS_SLOW ? "#SL" : "#ST");
        r_raw(&r, callsign, 0);
        r_c(&r, ':');
        r_fixed(&r, p->lat_e7, 7);
        r_c(&r, ':');
        r_fixed(&r, p->lon_e7, 7);
        r_c(&r, ':');
        r_fixed(&r, p->alt_ft_e2, 2);
        r_c(&r, ':');
        r_fixed(&r, p->agl_ft_e2, 2);
        r_c(&r, ':');
        r_u(&r, p->pbh);
        if (p->kind != V2_POS_STOPPED) {
            for (i = 0; i < 3; i++) {
                r_c(&r, ':');
                r_fixed(&r, p->vel_e4[i], 4);
            }
            for (i = 0; i < 3; i++) {
                r_c(&r, ':');
                r_fixed(&r, p->rot_e4[i], 4);
            }
        }
        if (p->flags & V2_POS_HAS_NOSE_GEAR) {
            r_c(&r, ':');
            r_fixed(&r, p->nose_gear_e2, 2);
        }
        break;
    case V2_POS_ATC:
        r_c(&r, '%');
        r_raw(&r, callsign, 0);
        r_c(&r, ':');
        for (i = 0; i < p->nfreq && i < V2_MAX_FREQS; i++) {
            if (p->freq_khz[i] < 100000u || p->freq_khz[i] > 199999u) {
                out->len = start;
                return V2_FSD_MALFORMED;
            }
            if (i)
                r_c(&r, '&');
            r_u(&r, p->freq_khz[i] - 100000u);
        }
        r_c(&r, ':');
        r_u(&r, p->facility);
        r_c(&r, ':');
        r_u(&r, p->vis_range_nm);
        r_c(&r, ':');
        r_fixed(&r, p->rating, 0);
        r_c(&r, ':');
        r_fixed(&r, p->lat_e7, 7);
        r_c(&r, ':');
        r_fixed(&r, p->lon_e7, 7);
        if (p->flags & V2_POS_HAS_ELEVATION) {
            r_c(&r, ':');
            r_fixed(&r, p->elevation, 0);
        }
        break;
    default: return V2_FSD_MALFORMED;
    }
    r_s(&r, "\r\n");
    if (out->err) {
        out->len = start;
        return V2_FSD_NOSPACE;
    }
    return 0;
}

void v2_fsd_atc_config(const v2_fsd_position *p, uint64_t from, v2_msg *out)
{
    v2_atc_config *a = &out->u.atc_config;
    size_t i;
    v2_msg_init(out, V2_MSG_ATC_CONFIG);
    a->from = from;
    a->facility = p->facility;
    a->range_nm = p->vis_range_nm;
    a->nfreq = p->nfreq <= V2_MAX_FREQS ? p->nfreq : (uint8_t)V2_MAX_FREQS;
    for (i = 0; i < a->nfreq; i++)
        a->freq_khz[i] = p->freq_khz[i];
}

/* ---- tunnel --------------------------------------------------------------------- */

/* Types whose first two fields are from and to. */
static int header_type(fsd_type t)
{
    switch (t) {
    case FSD_TEXT_MESSAGE: case FSD_CLIENT_QUERY: case FSD_CLIENT_RESPONSE: case FSD_PRO_CONTROLLER:
    case FSD_SQUAWKBOX: case FSD_HANDOFF_REQUEST: case FSD_HANDOFF_ACCEPT: case FSD_FLIGHT_PLAN:
    case FSD_FP_AMENDMENT: case FSD_PING: case FSD_PONG: case FSD_METAR_REQUEST: case FSD_METAR_RESPONSE:
    case FSD_WEATHER_REQUEST: case FSD_WIND_DATA: case FSD_CLOUD_DATA: case FSD_TEMP_DATA: case FSD_ERROR:
        return 1;
    default: return 0;
    }
}

static int map_tunnel_header(cx *c, v2_msg *msg)
{
    v2_tunnel *t = &msg->u.tunnel;
    int rc;
    v2_msg_init(msg, V2_MSG_TUNNEL);
    if (!header_type(c->p->type) || c->p->nf < 2)
        return NOFIT;
    if (res_from(c, F(c, 0), &t->from) != 0)
        return NOFIT;
    if ((rc = parse_dest(c, F(c, 1), &t->to)) != 0)
        return rc;
    t->flags = V2_TUNNEL_HEADER;
    t->tag = slice_cstr(fsd_prefix(c->p->type));
    if (c->p->nf > 2) {
        t->flags |= V2_TUNNEL_HAS_BODY;
        t->body = fsd_rest(c->p, 2);
    }
    return 0;
}

static int map_tunnel_raw(cx *c, v2_msg *msg)
{
    v2_tunnel *t = &msg->u.tunnel;
    v2_msg_init(msg, V2_MSG_TUNNEL);
    t->flags = V2_TUNNEL_HAS_BODY;
    t->from = c->m->r.self;
    t->to.kind = V2_DEST_SERVER;
    t->body = c->line;
    return 0;
}

/* ---- FSD -> v2 driver --------------------------------------------------------------- */

void v2_fsdmap_init(v2_fsdmap *m, const v2_resolver *r, buf *scratch)
{
    memset(m, 0, sizeof *m);
    if (r)
        m->r = *r;
    m->scratch = scratch;
}

static int verified(cx *c, const v2_msg *msg)
{
    buf *s = c->m->scratch;
    if (c->overflow || v2_msg_check(msg, NULL) != V2_MSG_OK)
        return 0;
    if (s == NULL)
        return 1;
    buf_reset(s);
    if (v2_fsd_from_v2(c->m, msg, s) != 1)
        return 0;
    return s->len == c->line.n + 2u && memcmp(s->p, c->line.p, c->line.n) == 0;
}

static const mapper M_TEXT[] = {map_text, map_tunnel_header, NULL};
static const mapper M_CQ[] = {map_fp_query, map_squawk, map_atc_data_cq, map_query, map_tunnel_header, NULL};
static const mapper M_CR[] = {map_atis, map_reply, map_tunnel_header, NULL};
static const mapper M_PC[] = {map_pc_target, map_atc_data_pc, map_tunnel_header, NULL};
static const mapper M_SB[] = {map_pir, map_plane_info, map_tunnel_header, NULL};
static const mapper M_HO[] = {map_handoff, map_tunnel_header, NULL};
static const mapper M_FP[] = {map_fp, map_tunnel_header, NULL};
static const mapper M_AM[] = {map_am, map_tunnel_header, NULL};
static const mapper M_AX[] = {map_metar_request, map_tunnel_header, NULL};
static const mapper M_AR[] = {map_metar, map_tunnel_header, NULL};
static const mapper M_ER[] = {map_error, map_tunnel_header, NULL};
static const mapper M_OTHER[] = {map_tunnel_header, NULL};

static const mapper *verified_mappers(fsd_type t)
{
    switch (t) {
    case FSD_TEXT_MESSAGE: return M_TEXT;
    case FSD_CLIENT_QUERY: return M_CQ;
    case FSD_CLIENT_RESPONSE: return M_CR;
    case FSD_PRO_CONTROLLER: return M_PC;
    case FSD_SQUAWKBOX: return M_SB;
    case FSD_HANDOFF_REQUEST:
    case FSD_HANDOFF_ACCEPT: return M_HO;
    case FSD_FLIGHT_PLAN: return M_FP;
    case FSD_FP_AMENDMENT: return M_AM;
    case FSD_METAR_REQUEST: return M_AX;
    case FSD_METAR_RESPONSE: return M_AR;
    case FSD_ERROR: return M_ER;
    default: return M_OTHER;
    }
}

static mapper canonical_mapper(fsd_type t)
{
    switch (t) {
    case FSD_ADD_ATC:
    case FSD_ADD_PILOT: return map_login;
    case FSD_DELETE_ATC:
    case FSD_DELETE_PILOT: return map_logoff;
    case FSD_CLIENT_IDENT: return map_client_ident;
    case FSD_SERVER_IDENT: return map_server_ident;
    case FSD_KILL: return map_kill;
    case FSD_SECONDARY_VIS: return map_vis_center;
    default: return NULL;
    }
}

int v2_fsd_to_v2(v2_fsdmap *m, slice line, v2_fsd_result *out)
{
    cx c;
    const mapper *list;
    mapper canon;
    size_t i;
    int rc;

    memset(out, 0, sizeof *out);
    m->arena_used = 0;
    if (line.n && line.p[line.n - 1] == '\0')
        line.n--;
    if (line.n == 0 || line.n > FSD_MAX_LINE || memchr(line.p, '\r', line.n) || memchr(line.p, '\n', line.n) ||
        memchr(line.p, '\0', line.n) || fsd_parse(line, &out->pkt) != 0)
        return V2_FSD_MALFORMED;
    memset(&c, 0, sizeof c);
    c.m = m;
    c.p = &out->pkt;
    c.line = line;
    out->fsd = out->pkt.type;

    switch (out->pkt.type) {
    case FSD_PILOT_POSITION:
    case FSD_FAST_POSITION:
    case FSD_SLOW_POSITION:
    case FSD_STOPPED_POSITION:
    case FSD_ATC_POSITION:
        out->callsign = fsd_source(&out->pkt);
        if (parse_position(&c, &out->pos) != 0 || !v2_label_valid(out->callsign))
            return V2_FSD_MALFORMED;
        return V2_FSD_POSITION;
    case FSD_AUTH_CHALLENGE:
    case FSD_AUTH_RESPONSE:
    case FSD_SEND_FAST:
    case FSD_CHANGE_SERVER: return V2_FSD_LOCAL;
    case FSD_PING:
    case FSD_PONG:
        if (is_server(fsd_field(&out->pkt, 1)))
            return V2_FSD_LOCAL;
        break;
    default: break;
    }

    canon = canonical_mapper(out->pkt.type);
    if (canon) {
        rc = canon(&c, &out->msg);
        if (rc == V2_FSD_UNRESOLVED)
            out->callsign = c.unresolved;
        if (rc != 0)
            return rc == NOFIT ? V2_FSD_MALFORMED : rc;
        return c.overflow || v2_msg_check(&out->msg, NULL) != V2_MSG_OK ? V2_FSD_MALFORMED : V2_FSD_MSG;
    }

    list = verified_mappers(out->pkt.type);
    for (i = 0; list[i]; i++) {
        size_t mark = m->arena_used;
        c.overflow = 0;
        rc = list[i](&c, &out->msg);
        if (rc == 0 && verified(&c, &out->msg))
            return V2_FSD_MSG;
        if (rc == V2_FSD_UNRESOLVED) {
            out->callsign = c.unresolved;
            return rc;
        }
        if (rc != 0 && rc != NOFIT)
            return rc;
        m->arena_used = mark;
    }
    map_tunnel_raw(&c, &out->msg);
    return v2_msg_check(&out->msg, NULL) == V2_MSG_OK ? V2_FSD_MSG : V2_FSD_MALFORMED;
}

/* ---- v2 -> FSD ------------------------------------------------------------------------ */

static int fsd_code_of(int code)
{
    if (code >= 1 && code <= V2_EC_AUTH_TIMEOUT)
        return code;
    switch (code) {
    case V2_EC_RATE_LIMITED:
    case V2_EC_UNAVAILABLE:
    case V2_EC_INTERNAL: return V2_EC_SERVER_FULL;
    case V2_EC_AMBIGUOUS_LABEL: return V2_EC_NO_SUCH_SESSION;
    case V2_EC_SECTOR_TAKEN: return V2_EC_NOT_AUTHORIZED;
    case V2_EC_RESUME_EXPIRED: return V2_EC_AUTH_FAILED;
    default: return V2_EC_SYNTAX;
    }
}

static void r_error(rc_t *r, int code, uint64_t subject, slice param, slice message)
{
    int fc = fsd_code_of(code);
    r_s(r, "$ERserver:");
    r_self(r, "unknown");
    r_c(r, ':');
    r_c(r, (char)('0' + fc / 100));
    r_c(r, (char)('0' + fc / 10 % 10));
    r_c(r, (char)('0' + fc % 10));
    r_c(r, ':');
    if (subject != V2_SESSION_NONE)
        r_session(r, subject);
    else
        r_text(r, param, 0);
    r_c(r, ':');
    r_text(r, message, 1);
}

static void r_plan(rc_t *r, const v2_plan *pl)
{
    const slice *f[14];
    size_t i;
    f[0] = &pl->rules;
    f[1] = &pl->aircraft;
    f[2] = &pl->tas;
    f[3] = &pl->dep;
    f[4] = &pl->dep_time;
    f[5] = &pl->act_dep_time;
    f[6] = &pl->alt;
    f[7] = &pl->dest;
    f[8] = &pl->hrs_enroute;
    f[9] = &pl->min_enroute;
    f[10] = &pl->hrs_fuel;
    f[11] = &pl->min_fuel;
    f[12] = &pl->alternate;
    f[13] = &pl->remarks;
    for (i = 0; i < 14; i++) {
        r_c(r, ':');
        r_text(r, *f[i], 0);
    }
    r_c(r, ':');
    r_text(r, pl->route, 1);
}

/* Render; returns 1 (line), 0 (no FSD form) or r->err. */
static int render(rc_t *r, const v2_msg *msg)
{
    const v2_msg *g = msg;
    size_t i;
    switch (g->type) {
    case V2_MSG_SERVER_INFO:
        r_s(r, "$DISERVER:CLIENT:");
        r_text(r, g->u.server_info.software, 0);
        r_c(r, ':');
        r_raw(r, r->m->di_challenge, 0);
        break;
    case V2_MSG_CLIENT_INFO: {
        static const char HEX[] = "0123456789abcdef";
        const v2_client_info *ci = &g->u.client_info;
        r_s(r, "$ID");
        r_self(r, NULL);
        r_s(r, ":SERVER:");
        for (i = 0; i < 4; i++)
            r_c(r, HEX[(ci->client_id >> (12 - 4 * i)) & 0xFu]);
        r_c(r, ':');
        r_text(r, ci->name, 0);
        r_c(r, ':');
        r_u(r, ci->ver_major);
        r_c(r, ':');
        r_u(r, ci->ver_minor);
        r_c(r, ':');
        r_u(r, ci->cid);
        r_c(r, ':');
        r_text(r, ci->machine_id, 0);
        break;
    }
    case V2_MSG_LOGIN: {
        const v2_login *l = &g->u.login;
        if (l->role == V2_ROLE_PILOT) {
            r_s(r, "#AP");
            r_raw(r, l->label, 0);
            r_s(r, ":SERVER:");
            r_u(r, l->cid);
            r_c(r, ':');
            r_raw(r, l->secret, 0);
            r_c(r, ':');
            r_u(r, l->rating);
            r_c(r, ':');
            r_u(r, l->fsd_rev);
            r_c(r, ':');
            r_u(r, l->sim_type);
            r_c(r, ':');
            r_text(r, l->real_name, 1);
        } else {
            r_s(r, "#AA");
            r_raw(r, l->label, 0);
            r_s(r, ":SERVER:");
            r_text(r, l->real_name, 0);
            r_c(r, ':');
            r_u(r, l->cid);
            r_c(r, ':');
            r_raw(r, l->secret, 0);
            r_c(r, ':');
            r_u(r, l->rating);
            r_c(r, ':');
            r_u(r, l->fsd_rev);
        }
        break;
    }
    case V2_MSG_LOGIN_RESULT:
        if (g->u.login_result.result == V2_EC_OK)
            return 0;
        r_error(r, g->u.login_result.result, V2_SESSION_NONE, slice_make("", 0), g->u.login_result.message);
        break;
    case V2_MSG_LOGOFF:
        r_s(r, g->u.logoff.role == V2_ROLE_PILOT ? "#DP" : "#DA");
        r_from(r, g->u.logoff.from, 0);
        r_c(r, ':');
        r_u(r, g->u.logoff.cid);
        break;
    case V2_MSG_SERVER_NOTICE:
        r_s(r, "#TMserver:");
        r_self(r, NULL);
        r_c(r, ':');
        r_text(r, g->u.notice.text, 1);
        break;
    case V2_MSG_ERROR:
        r_error(r, g->u.error.code, g->u.error.subject, g->u.error.param, g->u.error.message);
        break;
    case V2_MSG_KILL:
        r_s(r, "$!!");
        r_from(r, g->u.kill.from, 0);
        r_c(r, ':');
        r_session(r, g->u.kill.target);
        if (g->u.kill.reason.n) {
            r_c(r, ':');
            r_text(r, g->u.kill.reason, 1);
        }
        break;
    case V2_MSG_HANDLE_BIND: {
        const v2_handle_bind *hb = &g->u.bind;
        r_s(r, hb->kind == V2_ROLE_PILOT ? "#AP" : "#AA");
        if (lookup_cs(r, hb->session) != 0)
            r_raw(r, hb->label, 0);
        r_s(r, ":SERVER:");
        if (hb->kind == V2_ROLE_PILOT) {
            r_u(r, hb->cid);
            r_s(r, "::");
            r_u(r, hb->rating);
            r_s(r, ":101:");
            r_u(r, hb->sim_type);
            r_c(r, ':');
            r_text(r, hb->real_name, 1);
        } else {
            r_text(r, hb->real_name, 0);
            r_c(r, ':');
            r_u(r, hb->cid);
            r_s(r, "::");
            r_u(r, hb->rating);
            r_s(r, ":100");
        }
        break;
    }
    case V2_MSG_HANDLE_UNBIND:
        r_s(r, g->u.unbind.kind == V2_ROLE_PILOT ? "#DP" : "#DA");
        r_session(r, g->u.unbind.session);
        r_c(r, ':');
        r_u(r, g->u.unbind.cid);
        break;
    case V2_MSG_TEXT:
        if (g->u.text.to.kind == V2_DEST_NAS)
            return 0; /* native only */
        r_s(r, "#TM");
        r_from(r, g->u.text.from, 1);
        r_c(r, ':');
        r_dest(r, &g->u.text.to);
        r_c(r, ':');
        r_text(r, g->u.text.text, 1);
        break;
    case V2_MSG_QUERY:
    case V2_MSG_REPLY: {
        const v2_query *q = &g->u.query;
        int reply = g->type == V2_MSG_REPLY;
        const qkind *k = q->kind < V2_Q_KIND_COUNT ? &QKINDS[q->kind] : &QKINDS[0];
        if (q->kind != V2_Q_OTHER && k->name == NULL)
            return 0; /* native only */
        r_s(r, reply ? "$CR" : "$CQ");
        r_from(r, q->from, 0);
        r_c(r, ':');
        r_dest(r, &q->to);
        r_c(r, ':');
        if (q->kind == V2_Q_OTHER)
            r_raw(r, q->name, 0);
        else
            r_s(r, k->name);
        put_args(r, q->target, reply ? k->r_target : k->q_target, reply ? k->r_tail : k->q_tail, q->argv,
                 q->argc <= V2_MAX_ARGS ? q->argc : V2_MAX_ARGS);
        break;
    }
    case V2_MSG_PLANE_INFO_REQUEST:
        r_s(r, "#SB");
        r_from(r, g->u.pir.from, 1);
        r_c(r, ':');
        r_session(r, g->u.pir.to);
        r_s(r, ":PIR");
        break;
    case V2_MSG_PLANE_INFO: {
        const v2_plane_info *pi = &g->u.plane_info;
        r_s(r, "#SB");
        r_from(r, pi->from, 1);
        r_c(r, ':');
        r_session(r, pi->to);
        r_s(r, ":PI:GEN");
        for (i = 0; i < pi->count && i < V2_MAX_PAIRS; i++) {
            r_c(r, ':');
            r_raw(r, pi->p[i].key, 0);
            r_c(r, '=');
            r_text(r, pi->p[i].value, 0);
        }
        break;
    }
    case V2_MSG_ATIS:
        if (g->u.atis.part < 1 || g->u.atis.part > 5)
            return V2_FSD_MALFORMED;
        r_s(r, "$CR");
        r_from(r, g->u.atis.from, 0);
        r_c(r, ':');
        r_session(r, g->u.atis.to);
        r_s(r, ":ATIS:");
        r_c(r, ATIS_PARTS[g->u.atis.part]);
        r_c(r, ':');
        r_text(r, g->u.atis.value, 1);
        break;
    case V2_MSG_VIS_CENTER:
        r_c(r, '\'');
        r_from(r, g->u.vis_center.from, 0);
        r_c(r, ':');
        r_u(r, g->u.vis_center.index);
        r_c(r, ':');
        r_fixed(r, g->u.vis_center.lat_e7, 7);
        r_c(r, ':');
        r_fixed(r, g->u.vis_center.lon_e7, 7);
        break;
    case V2_MSG_HANDOFF: {
        const v2_handoff *h = &g->u.handoff;
        int pc = h->op == V2_HANDOFF_CANCEL || h->op == V2_HANDOFF_REFUSE;
        if (h->op < 1 || h->op > 4)
            return V2_FSD_MALFORMED;
        r_s(r, pc ? "#PC" : h->op == V2_HANDOFF_REQUEST ? "$HO" : "$HA");
        r_from(r, h->from, pc);
        r_c(r, ':');
        r_session(r, h->to);
        r_s(r, pc ? ":CCP:HC:" : ":");
        r_session(r, h->target);
        break;
    }
    case V2_MSG_POINTOUT:
        r_s(r, "#PC");
        r_from(r, g->u.pointout.from, 1);
        r_c(r, ':');
        r_session(r, g->u.pointout.to);
        r_s(r, ":CCP:PT:");
        r_session(r, g->u.pointout.target);
        break;
    case V2_MSG_ATC_DATA: {
        const v2_atc_data *a = &g->u.atc_data;
        const atcop *op;
        int pc;
        if (a->op < 1 || a->op >= V2_ATC_OP_COUNT)
            return V2_FSD_MALFORMED;
        op = &ATCOPS[a->op];
        if (op->cq == NULL && op->pc == NULL)
            return 0; /* native only */
        pc = op->cq == NULL || (op->pc != NULL && (a->flags & V2_ATC_FSD_PC));
        r_s(r, pc ? "#PC" : "$CQ");
        r_from(r, a->from, pc);
        r_c(r, ':');
        r_dest(r, &a->to);
        r_s(r, pc ? ":CCP:" : ":");
        r_s(r, pc ? op->pc : op->cq);
        put_args(r, a->target, op->target, op->tail, a->argv, a->argc <= V2_MAX_ATC_ARGS ? a->argc : V2_MAX_ATC_ARGS);
        break;
    }
    case V2_MSG_SQUAWK_ASSIGN:
        r_s(r, "$CQ");
        r_from(r, g->u.squawk.from, 0);
        r_c(r, ':');
        r_session(r, g->u.squawk.to);
        r_s(r, ":IPC:W:852:");
        r_octal4(r, g->u.squawk.code);
        break;
    case V2_MSG_FLIGHT_PLAN: {
        const v2_flight_plan *fp = &g->u.fp;
        if (fp->op == V2_FP_WITHDRAWN)
            return 0; /* native only */
        if (fp->op == V2_FP_AMEND) {
            r_s(r, "$AM");
            r_from(r, fp->from, 0);
            r_c(r, ':');
            r_dest(r, &fp->to);
            r_c(r, ':');
            r_subject(r, fp->subject, fp->label);
        } else {
            r_s(r, "$FP");
            r_subject(r, fp->subject, fp->label);
            r_c(r, ':');
            r_dest(r, &fp->to);
        }
        r_plan(r, &fp->plan);
        break;
    }
    case V2_MSG_FLIGHT_PLAN_QUERY:
        if (g->u.fp_query.subject == V2_SESSION_NONE)
            return 0; /* every plan: native only */
        r_s(r, "$CQ");
        r_from(r, g->u.fp_query.from, 0);
        r_s(r, ":SERVER:FP:");
        r_session(r, g->u.fp_query.subject);
        break;
    case V2_MSG_METAR_REQUEST:
        r_s(r, "$AX");
        r_from(r, g->u.metar_request.from, 0);
        r_s(r, ":SERVER:METAR:");
        r_raw(r, g->u.metar_request.station, 0);
        break;
    case V2_MSG_METAR:
        r_s(r, "$ARserver:");
        r_self(r, NULL);
        r_s(r, ":METAR:");
        r_text(r, g->u.metar.text, 1);
        break;
    case V2_MSG_TUNNEL: {
        const v2_tunnel *t = &g->u.tunnel;
        if (!(t->flags & V2_TUNNEL_HEADER)) {
            r_raw(r, t->body, 1);
            break;
        }
        r_raw(r, t->tag, 0);
        r_from(r, t->from, slice_eq_cstr(t->tag, "#TM") || slice_eq_cstr(t->tag, "#PC") ||
                               slice_eq_cstr(t->tag, "$ER") || slice_eq_cstr(t->tag, "$AR"));
        r_c(r, ':');
        r_dest(r, &t->to);
        if (t->flags & V2_TUNNEL_HAS_BODY) {
            r_c(r, ':');
            r_raw(r, t->body, 1);
        }
        break;
    }
    default: return 0; /* no FSD form */
    }
    return r->err ? r->err : 1;
}

int v2_fsd_from_v2(v2_fsdmap *m, const v2_msg *msg, buf *out)
{
    rc_t r;
    size_t start = out->len;
    int rc;
    r.m = m;
    r.b = out;
    r.err = 0;
    rc = render(&r, msg);
    if (rc == 1) {
        /* v2 strings may be longer than an FSD line allows (a 4096-byte TEXT
         * plus its header): such a message has no FSD form. */
        if (!out->err && out->len - start > FSD_MAX_LINE)
            rc = V2_FSD_MALFORMED;
        r_s(&r, "\r\n");
        if (rc == 1 && out->err)
            rc = V2_FSD_NOSPACE;
    }
    if (rc != 1)
        out->len = start;
    return rc;
}

const char *v2_fsd_result_name(int r)
{
    switch (r) {
    case V2_FSD_MSG: return "MSG";
    case V2_FSD_POSITION: return "POSITION";
    case V2_FSD_LOCAL: return "LOCAL";
    case V2_FSD_MALFORMED: return "MALFORMED";
    case V2_FSD_UNRESOLVED: return "UNRESOLVED";
    case V2_FSD_NOSPACE: return "NOSPACE";
    default: return "?";
    }
}
