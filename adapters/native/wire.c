/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Command line, pipe contents and status.json (wire.h). Pure. */
#include "wire.h"

#include <stdio.h>
#include <string.h>

#include "core/json.h"
#include "core/slice.h"
#include "core/text.h"
#include "text/adapters.h"

/* ---- the command line ---------------------------------------------------- */

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* The same option, whatever its case and leading dashes or slash; a value
 * joined with '=' or ':' does not hide it. */
static int same_option(const char *arg, const char *opt)
{
    if (*arg != '-' && *arg != '/')
        return 0;
    while (*arg == '-' || *arg == '/')
        arg++;
    while (*opt == '-' || *opt == '/')
        opt++;
    while (*opt != '\0' && lower((unsigned char)*arg) == lower((unsigned char)*opt)) {
        arg++;
        opt++;
    }
    return *opt == '\0' && (*arg == '\0' || *arg == '=' || *arg == ':');
}

const char *oan_part(char *out, size_t cap, const char *s)
{
    size_t n = strlen(s);
    if (n >= cap)
        for (n = cap - 1u; n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80; n--) { /* whole characters */
        }
    memcpy(out, s, n);
    out[n] = '\0';
    return out;
}

int oan_opts_parse(int argc, char *const *argv, const oan_product *p, oan_opts *o, char *why, size_t cap)
{
    char part[101];
    int i, v;
    size_t k;
    memset(o, 0, sizeof *o);
    o->p2p = OA_P2P_UNSET;
    o->hold_s = 60;
    o->rest = argc;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char **text = strcmp(a, "--join") == 0        ? &o->join
                            : strcmp(a, "--name") == 0      ? &o->name
                            : strcmp(a, "--network") == 0   ? &o->network
                            : strcmp(a, "--p2p-group") == 0 ? &o->p2p_group
                            : strcmp(a, "--state") == 0     ? &o->state
                            : strcmp(a, "--client") == 0    ? &o->client
                            : strcmp(a, "--voice") == 0     ? &o->voice
                            : strcmp(a, "--language") == 0  ? &o->language
                                                            : NULL;
        int number = strcmp(a, "--cid") == 0 || strcmp(a, "--hold") == 0 || strcmp(a, "--p2p") == 0;
        if (strcmp(a, "--") == 0) {
            o->rest = i + 1;
            break;
        }
        if (strcmp(a, "--password-stdin") == 0) {
            o->password_stdin = 1;
        } else if (strcmp(a, "--headless") == 0) {
            o->headless = 1;
        } else if (strcmp(a, "--no-dialogs") == 0) {
            o->no_dialogs = 1;
        } else if (strcmp(a, "--no-prepare") == 0) {
            o->no_prepare = 1;
        } else if (text == NULL && !number) {
            (void)text_snprintf(why, cap, T(adapters_launch_option_unknown), oan_part(part, sizeof part, a));
            return -1;
        } else if (i + 1 >= argc) {
            (void)text_snprintf(why, cap, T(adapters_launch_option_no_value), a);
            return -1;
        } else if (text != NULL) {
            *text = argv[++i];
        } else if (strcmp(a, "--p2p") == 0) {
            const char *m = argv[++i];
            o->p2p = strcmp(m, "off") == 0 ? OA_P2P_OFF : strcmp(m, "group") == 0 ? OA_P2P_GROUP
                     : strcmp(m, "nearby") == 0 ? OA_P2P_NEARBY : OA_P2P_UNSET;
            if (o->p2p == OA_P2P_UNSET && strcmp(m, "unset") != 0) {
                (void)text_snprintf(why, cap, "%s", T(adapters_launch_option_p2p));
                return -1;
            }
        } else if (strcmp(a, "--cid") == 0) {
            if (slice_to_int(slice_cstr(argv[++i]), 1, 2147483647, &v) != 0) {
                (void)text_snprintf(why, cap, "%s", T(adapters_launch_option_cid));
                return -1;
            }
            o->cid = (uint32_t)v;
        } else {
            if (slice_to_int(slice_cstr(argv[++i]), 0, 86400, &o->hold_s) != 0) {
                (void)text_snprintf(why, cap, "%s", T(adapters_launch_option_hold));
                return -1;
            }
        }
    }
    for (i = o->rest; i < argc; i++)
        for (k = 0; k < p->nrefused; k++)
            if (same_option(argv[i], p->refused[k])) {
                (void)text_snprintf(why, cap, T(adapters_launch_option_refused), p->name, oan_part(part, sizeof part, argv[i]));
                return -1;
            }
    return 0;
}

void oan_quote_arg(buf *b, const char *arg)
{
    size_t slashes = 0;
    if (b->len > 0)
        buf_putc(b, ' ');
    if (*arg != '\0' && strpbrk(arg, " \t\n\v\"") == NULL) {
        buf_puts(b, arg);
        return;
    }
    buf_putc(b, '"');
    for (; *arg != '\0'; arg++) {
        if (*arg == '\\') {
            slashes++;
        } else {
            if (*arg == '"') /* backslashes before a quote are doubled, and the quote gets one */
                for (slashes++; slashes > 1u; slashes--)
                    buf_putc(b, '\\');
            if (*arg == '"')
                buf_putc(b, '\\');
            slashes = 0;
        }
        buf_putc(b, *arg);
    }
    for (; slashes > 0; slashes--) /* and those before the closing quote */
        buf_putc(b, '\\');
    buf_putc(b, '"');
}

/* ---- text for display ---------------------------------------------------- */

/* One UTF-8 character: its length, or 0 (not valid). */
static size_t utf8_one(const unsigned char *p, uint32_t *cp)
{
    size_t n, i;
    uint32_t c, min;
    if (p[0] < 0x80u) {
        *cp = p[0];
        return 1;
    }
    if ((p[0] & 0xe0u) == 0xc0u) {
        n = 2;
        c = p[0] & 0x1fu;
        min = 0x80;
    } else if ((p[0] & 0xf0u) == 0xe0u) {
        n = 3;
        c = p[0] & 0x0fu;
        min = 0x800;
    } else if ((p[0] & 0xf8u) == 0xf0u) {
        n = 4;
        c = p[0] & 0x07u;
        min = 0x10000;
    } else {
        return 0;
    }
    for (i = 1; i < n; i++) { /* a NUL stops it: not a continuation byte */
        if ((p[i] & 0xc0u) != 0x80u)
            return 0;
        c = c << 6 | (p[i] & 0x3fu);
    }
    if (c < min || c > 0x10ffffu || (c >= 0xd800u && c <= 0xdfffu))
        return 0;
    *cp = c;
    return n;
}

/* Not shown, or able to change how the text around it is shown. */
static int invisible(uint32_t c)
{
    return c < 0x20u || (c >= 0x7fu && c < 0xa0u) || c == 0xadu || c == 0x061cu || (c >= 0x200bu && c <= 0x200fu) ||
           (c >= 0x2028u && c <= 0x202eu) || (c >= 0x2060u && c <= 0x206fu) || c == 0xfeffu ||
           (c >= 0xfff0u && c <= 0xfffbu) || (c & 0xfffeu) == 0xfffeu || (c >= 0xe0000u && c <= 0xe0fffu);
}

void oan_clean_text(const char *in, char *out, size_t cap, size_t max_chars)
{
    const unsigned char *p = (const unsigned char *)in;
    size_t n = 0, chars = 0;
    int space = 0;
    if (cap == 0)
        return;
    while (p != NULL && *p != 0) {
        uint32_t c = 0;
        size_t k = utf8_one(p, &c);
        int blank;
        if (k == 0) {
            p++;
            continue;
        }
        blank = c == ' ' || c == 0xa0u || (c >= 0x09u && c <= 0x0du) || c == 0x2028u || c == 0x2029u;
        if (blank) {
            space = n > 0;
        } else if (!invisible(c)) {
            size_t pre = space ? 1u : 0u;
            if (chars + pre + 1u > max_chars || n + pre + k > cap - 1u)
                break;
            if (space)
                out[n++] = ' ';
            memcpy(out + n, p, k);
            n += k;
            chars += pre + 1u;
            space = 0;
        }
        p += k;
    }
    out[n] = '\0';
}

void oan_network_name(const char *network, const char *join, char *out, size_t cap)
{
    char host[256];
    const char *p, *e;
    size_t n;
    oan_clean_text(network, out, cap, OAN_NETWORK_CHARS);
    if (cap == 0 || out[0] != '\0' || join == NULL)
        return;
    p = strstr(join, "://");
    p = p != NULL ? p + 3 : join;
    e = *p == '[' ? strchr(p, ']') : NULL; /* an IPv6 address */
    n = e != NULL ? (size_t)(e - p) + 1u : strcspn(p, ":/?#");
    if (n >= sizeof host)
        n = sizeof host - 1u;
    memcpy(host, p, n);
    host[n] = '\0';
    oan_clean_text(host, out, cap, OAN_NETWORK_CHARS);
}

/* ---- settings ------------------------------------------------------------ */

static void put_str(buf *b, const char *key, const char *v)
{
    buf_putc(b, b->len > 1u ? ',' : ' ');
    json_put_string(b, key);
    buf_putc(b, ':');
    json_put_string(b, v);
}

static void put_num(buf *b, const char *key, int64_t v)
{
    buf_putc(b, b->len > 1u ? ',' : ' ');
    json_put_string(b, key);
    buf_putc(b, ':');
    buf_put_i64(b, v);
}

void oan_settings_put(buf *b, const oan_wire_settings *s)
{
    buf_putc(b, '{');
    put_str(b, "join", s->join);
    put_str(b, "client_dir", s->client_dir);
    put_str(b, "state_dir", s->state_dir);
    put_str(b, "version", s->version);
    put_str(b, "name", s->name);
    put_str(b, "network", s->network);
    put_str(b, "p2p_group", s->p2p_group);
    put_str(b, "password", s->password);
    put_str(b, "voice", s->voice);
    put_str(b, "language", s->language);
    put_num(b, "language_chosen", s->language_chosen);
    put_num(b, "p2p", s->p2p);
    put_num(b, "hold_s", s->hold_s);
    put_num(b, "cid", s->cid);
    put_num(b, "build", s->build);
    buf_putc(b, '}');
}

static int get_str(const json_tok *t, const char *key, char *out, size_t cap)
{
    int k = json_get(t, 0, key);
    return k < 0 ? -1 : json_string(&t[k], out, cap);
}

static int get_num(const json_tok *t, const char *key, int64_t min, int64_t max, int64_t *out)
{
    int k = json_get(t, 0, key);
    return k < 0 ? -1 : json_int(&t[k], min, max, out);
}

int oan_settings_get(slice in, oan_wire_settings *s)
{
    json_tok t[64];
    int64_t p2p, hold, cid, build, chosen;
    memset(s, 0, sizeof *s);
    if (json_parse(in, t, (int)(sizeof t / sizeof t[0])) < 1 || t[0].kind != JSON_OBJECT ||
        get_str(t, "join", s->join, sizeof s->join) != 0 ||
        get_str(t, "client_dir", s->client_dir, sizeof s->client_dir) != 0 ||
        get_str(t, "state_dir", s->state_dir, sizeof s->state_dir) != 0 ||
        get_str(t, "version", s->version, sizeof s->version) != 0 ||
        get_str(t, "name", s->name, sizeof s->name) != 0 ||
        get_str(t, "network", s->network, sizeof s->network) != 0 ||
        get_str(t, "p2p_group", s->p2p_group, sizeof s->p2p_group) != 0 ||
        get_str(t, "password", s->password, sizeof s->password) != 0 ||
        get_str(t, "voice", s->voice, sizeof s->voice) != 0 ||
        get_str(t, "language", s->language, sizeof s->language) != 0 || get_num(t, "language_chosen", 0, 1, &chosen) != 0 ||
        get_num(t, "p2p", OA_P2P_UNSET, OA_P2P_NEARBY, &p2p) != 0 || get_num(t, "hold_s", 0, 86400, &hold) != 0 ||
        get_num(t, "cid", 0, 2147483647, &cid) != 0 || get_num(t, "build", 0, 0xffffffffLL, &build) != 0) {
        memset(s, 0, sizeof *s);
        return -1;
    }
    s->language_chosen = (int32_t)chosen;
    s->p2p = (int32_t)p2p;
    s->hold_s = (int32_t)hold;
    s->cid = (uint32_t)cid;
    s->build = (uint32_t)build;
    return 0;
}

/* ---- status.json --------------------------------------------------------- */

const char *oan_voice_name(uint32_t state)
{
    switch (state) {
    case OA_VOICE_OFFLINE: return "offline";
    case OA_VOICE_NONE: return "none";
    case OA_VOICE_ELSEWHERE: return "elsewhere";
    case OA_VOICE_LISTEN_ONLY: return "listen";
    case OA_VOICE_READY: return "ready";
    case OA_VOICE_MUTED: return "muted";
    case OA_VOICE_CUT: return "cut";
    default: return "off";
    }
}

void oan_status_from(oan_status *out, const oa_status *in, const oa_voice_status *v)
{
    memset(out, 0, sizeof *out);
    out->attached = 1;
    out->client_connected = in->state != 0;
    out->online = in->state == 2;
    out->reconnecting = in->state == 3;
    out->peers = in->peers;
    out->peers_direct = in->peers_direct;
    out->rtt_ms = in->rtt_ms;
    out->messages_in = in->messages_in;
    out->messages_out = in->messages_out;
    out->states_in = in->states_in;
    out->states_out = in->states_out;
    out->resumes = in->resumes;
    memcpy(out->callsign, in->callsign, sizeof out->callsign);
    out->callsign[sizeof out->callsign - 1u] = '\0';
    if (v == NULL)
        return;
    out->voice = (uint32_t)v->state;
    if (v->problems != 0) { /* what the state means needs no sentence from here */
        memcpy(out->voice_error, v->text, sizeof out->voice_error);
        out->voice_error[sizeof out->voice_error - 1u] = '\0';
    }
}

static void put_bool(buf *b, const char *key, int v)
{
    buf_puts(b, b->len > 1u ? ",\"" : "\"");
    buf_puts(b, key);
    buf_puts(b, v ? "\":true" : "\":false");
}

static void put_u64(buf *b, const char *key, uint64_t v)
{
    buf_puts(b, ",\"");
    buf_puts(b, key);
    buf_puts(b, "\":");
    buf_put_u64(b, v);
}

void oan_status_json(buf *b, const oan_status *s, int stopped, const char *error, const char *preparing)
{
    buf_putc(b, '{');
    put_bool(b, "attached", s->attached != 0);
    put_bool(b, "client_connected", s->client_connected != 0);
    put_bool(b, "online", s->online != 0);
    put_bool(b, "reconnecting", s->reconnecting != 0);
    buf_puts(b, ",\"callsign\":");
    json_put_string(b, s->callsign);
    /* the names every adapter's status.json has */
    put_u64(b, "lines_in", s->messages_in);
    put_u64(b, "lines_out", s->messages_out);
    put_u64(b, "positions_in", s->states_in);
    put_u64(b, "positions_out", s->states_out);
    put_u64(b, "aliases", 0);
    put_u64(b, "resumes", s->resumes);
    put_u64(b, "peers", s->peers);
    put_u64(b, "peers_direct", s->peers_direct);
    put_u64(b, "rtt_ms", s->rtt_ms);
    put_bool(b, "stopped", stopped);
    buf_puts(b, ",\"error\":");
    json_put_string(b, error != NULL ? error : "");
    if (preparing != NULL) {
        put_bool(b, "preparing", 1);
        buf_puts(b, ",\"message\":");
        json_put_string(b, preparing);
    }
    buf_puts(b, ",\"voice\":");
    json_put_string(b, oan_voice_name(s->voice));
    buf_puts(b, ",\"voice_error\":");
    json_put_string(b, s->voice_error);
    buf_puts(b, "}\n");
}

void oan_unsupported_text(const oan_product *p, char *out, size_t cap)
{
    char versions[600] = "", before[600];
    size_t i, n = 0;
    for (i = 0; i < p->nbuilds; i++) {
        (void)snprintf(before, sizeof before, "%s", versions);
        if (i == 0)
            (void)snprintf(versions, sizeof versions, "%s", p->builds[i].version);
        else if (i + 1u < p->nbuilds)
            (void)text_snprintf(versions, sizeof versions, T(adapters_launch_versions_more), before, p->builds[i].version);
        else
            (void)text_snprintf(versions, sizeof versions, T(adapters_launch_versions_last), before, p->builds[i].version);
    }
    /* whole sentences, one after another */
    (void)text_snprintf(out, cap, TN(adapters_launch_unsupported, p->nbuilds), p->name, versions);
    if (p->unsupported != NULL) {
        n = strlen(out);
        (void)snprintf(out + n, cap - n, " %s", text_get(text_lang_now, p->unsupported));
    }
    n = strlen(out);
    (void)snprintf(out + n, cap - n, " %s", T(adapters_launch_unsupported_newer));
}
