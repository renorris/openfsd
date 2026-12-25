/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "net/portmap_wire.h"

#include <string.h>

/* ---- PCP and NAT-PMP ------------------------------------------------------ */

#define PCP_VERSION 2
#define PCP_HEADER 24
#define PCP_MAP_LEN 60
#define PROTO_UDP 17
#define UNSUPPORTED_VERSION 1 /* the result code, the same in both */

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, (uint16_t)(v >> 16));
    put16(p + 2, (uint16_t)v);
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)((unsigned)p[0] << 8 | p[1]);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)get16(p) << 16 | get16(p + 2);
}

/* An IPv4 address as PCP has them, IPv4-mapped; NULL: 0.0.0.0. */
static void put_mapped(uint8_t *p, const uint8_t *ip)
{
    memset(p, 0, 16);
    p[10] = p[11] = 0xff;
    if (ip != NULL)
        memcpy(p + 12, ip, 4);
}

static void set_ext(udp_addr *a, const uint8_t *ip, uint16_t port)
{
    memset(a, 0, sizeof *a);
    a->port = port;
    if (get32(ip) == 0)
        return;
    a->family = 4;
    memcpy(a->ip, ip, 4);
}

static void pcp_header(uint8_t *out, uint8_t opcode, const udp_addr *self, uint32_t lifetime)
{
    memset(out, 0, PCP_HEADER);
    out[0] = PCP_VERSION;
    out[1] = opcode;
    put32(out + 4, lifetime);
    put_mapped(out + 8, self->ip);
}

size_t pmw_pcp_map(uint8_t *out, const udp_addr *self, const uint8_t nonce[PMW_NONCE], uint16_t local_port,
                   const udp_addr *want, uint32_t lifetime)
{
    pcp_header(out, 1, self, lifetime);
    memset(out + 24, 0, PCP_MAP_LEN - 24);
    memcpy(out + 24, nonce, PMW_NONCE);
    out[36] = PROTO_UDP;
    put16(out + 40, local_port);
    put16(out + 42, want != NULL ? want->port : 0);
    put_mapped(out + 44, want != NULL && want->family == 4 ? want->ip : NULL);
    return PCP_MAP_LEN;
}

size_t pmw_pcp_announce(uint8_t *out, const udp_addr *self)
{
    pcp_header(out, 0, self, 0);
    return PCP_HEADER;
}

size_t pmw_pmp_map(uint8_t *out, uint16_t local_port, uint16_t want, uint32_t lifetime)
{
    memset(out, 0, 12);
    out[1] = 1; /* UDP; 2 is TCP */
    put16(out + 4, local_port);
    put16(out + 6, want);
    put32(out + 8, lifetime);
    return 12;
}

size_t pmw_pmp_address(uint8_t *out)
{
    out[0] = out[1] = 0;
    return 2;
}

static int pcp_reply(pmw_reply *r, const uint8_t *p, size_t n)
{
    static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    unsigned op = p[1] & 0x7fu;
    if (n < PCP_HEADER)
        return PMW_NOTHING;
    r->result = p[3];
    r->lifetime = get32(p + 4);
    r->epoch = get32(p + 8);
    /* A version it does speak, and yet "unsupported": that was about a NAT-PMP
     * request, whose opcode it repeats. */
    if (r->result == UNSUPPORTED_VERSION && n < PCP_MAP_LEN)
        return PMW_PMP_NOT_SPOKEN;
    if (op == 0)
        return PMW_PCP_ANNOUNCE;
    if (op != 1 || n < PCP_MAP_LEN || p[36] != PROTO_UDP)
        return PMW_NOTHING;
    memcpy(r->nonce, p + 24, PMW_NONCE);
    r->internal_port = get16(p + 40);
    if (memcmp(p + 44, mapped, sizeof mapped) == 0)
        set_ext(&r->ext, p + 56, get16(p + 42));
    return PMW_PCP_MAP;
}

static int pmp_reply(pmw_reply *r, const uint8_t *p, size_t n)
{
    unsigned op = p[1] & 0x7fu;
    if (n < 8)
        return PMW_NOTHING;
    r->result = get16(p + 2);
    r->epoch = get32(p + 4);
    if (r->result == UNSUPPORTED_VERSION)
        return PMW_PCP_NOT_SPOKEN; /* we sent version 0 too, which it speaks */
    if (op == 0) {
        if (r->result == 0) {
            if (n < 12)
                return PMW_NOTHING;
            set_ext(&r->ext, p + 8, 0);
        }
        return PMW_PMP_ADDRESS;
    }
    if (op == 1) {
        if (n >= 10)
            r->internal_port = get16(p + 8);
        if (n < 16) /* a refusal may be cut short, its port 0 then */
            return r->result != 0 ? PMW_PMP_MAP : PMW_NOTHING;
        r->ext.port = get16(p + 10);
        r->lifetime = get32(p + 12);
        return PMW_PMP_MAP;
    }
    return PMW_NOTHING;
}

int pmw_reply_parse(pmw_reply *r, const uint8_t *p, size_t n)
{
    memset(r, 0, sizeof *r);
    r->kind = PMW_NOTHING;
    if (n < 4 || !(p[1] & 0x80u)) /* a request */
        return r->kind;
    if (p[0] == 0)
        r->kind = pmp_reply(r, p, n);
    else if (p[0] == PCP_VERSION)
        r->kind = pcp_reply(r, p, n);
    else if (p[0] == 1 && p[3] == UNSUPPORTED_VERSION) /* a draft of PCP */
        r->kind = PMW_PCP_NOT_SPOKEN;
    return r->kind;
}

/* ---- text ----------------------------------------------------------------- */

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

/* s starts with `prefix` (given in lower case), in any case. */
static int has_prefix_ci(slice s, const char *prefix)
{
    size_t i;
    for (i = 0; prefix[i] != '\0'; i++)
        if (i >= s.n || lower(s.p[i]) != prefix[i])
            return 0;
    return 1;
}

static int eq_ci(slice s, const char *want)
{
    return s.n == strlen(want) && has_prefix_ci(s, want);
}

/* Where c first is in s, s.n if nowhere. */
static size_t find(slice s, char c)
{
    size_t i = 0;
    while (i < s.n && s.p[i] != c)
        i++;
    return i;
}

static int blank(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static slice trim(slice s)
{
    while (s.n > 0 && blank(s.p[0]))
        s = slice_drop(s, 1);
    while (s.n > 0 && blank(s.p[s.n - 1]))
        s.n--;
    return s;
}

/* The next "Name: value" of a header. 0 when there is none left. */
static int next_field(slice *rest, slice *name, slice *value)
{
    slice line;
    while (slice_next_line(rest, &line)) {
        size_t c = find(line, ':');
        if (c == line.n)
            continue;
        *name = trim(slice_make(line.p, c));
        *value = trim(slice_drop(line, c + 1));
        return 1;
    }
    return 0;
}

/* "HTTP/1.x NNN ..." -> NNN, else -1. */
static int status_line(slice line)
{
    int v;
    line = trim(line);
    if (!has_prefix_ci(line, "http/1.") || line.n < 12 || line.p[8] != ' ')
        return -1;
    if (line.n > 12 && line.p[12] != ' ')
        return -1;
    return slice_to_int(slice_make(line.p + 9, 3), 100, 999, &v) == 0 ? v : -1;
}

void pmw_ip4_text(char out[16], const uint8_t ip[4])
{
    size_t n = 0;
    int i;
    for (i = 0; i < 4; i++) {
        unsigned v = ip[i];
        if (i > 0)
            out[n++] = '.';
        if (v >= 100)
            out[n++] = (char)('0' + v / 100);
        if (v >= 10)
            out[n++] = (char)('0' + v / 10 % 10);
        out[n++] = (char)('0' + v % 10);
    }
    out[n] = '\0';
}

int pmw_ip4_parse(udp_addr *a, slice text)
{
    char t[16];
    text = trim(text);
    if (text.n == 0 || text.n >= sizeof t)
        return -1;
    memcpy(t, text.p, text.n);
    t[text.n] = '\0';
    if (udp_addr_parse(a, t, 0) != 0 || a->family != 4 || get32(a->ip) == 0)
        return -1;
    return 0;
}

static void put_host(buf *b, const uint8_t host[4], uint16_t port)
{
    char ip[16];
    pmw_ip4_text(ip, host);
    buf_puts(b, ip);
    buf_putc(b, ':');
    buf_put_u64(b, port);
}

/* ---- UPnP: search and URLs ------------------------------------------------ */

void pmw_search(buf *b, const uint8_t host[4], uint16_t port, const char *target)
{
    buf_puts(b, "M-SEARCH * HTTP/1.1\r\nHOST: ");
    put_host(b, host, port);
    /* MX (the most seconds to wait before answering) is for multicast, but
     * some routers ignore a search without it. */
    buf_puts(b, "\r\nMAN: \"ssdp:discover\"\r\nMX: 1\r\nST: ");
    buf_puts(b, target);
    buf_puts(b, "\r\n\r\n");
}

int pmw_search_location(slice d, slice *location)
{
    slice line, name, value;
    if (!slice_next_line(&d, &line) || status_line(line) != 200)
        return -1;
    while (next_field(&d, &name, &value))
        if (eq_ci(name, "location") && value.n > 0) {
            *location = value;
            return 0;
        }
    return -1;
}

/* path = the first keep bytes of dir, then u with &amp; undone. Refuses what
 * could break out of the request line, and drops a #fragment. */
static int set_path(pmw_url *out, const char *dir, size_t keep, slice u)
{
    size_t n = keep, i;
    if (keep >= sizeof out->path)
        return -1;
    memmove(out->path, dir, keep); /* dir may be out->path itself */
    for (i = 0; i < u.n && u.p[i] != '#'; i++) {
        char c = u.p[i];
        if (c <= ' ' || c > '~' || n + 1 >= sizeof out->path)
            return -1;
        out->path[n++] = c;
        if (c == '&' && has_prefix_ci(slice_drop(u, i), "&amp;"))
            i += 4;
    }
    out->path[n] = '\0';
    return 0;
}

/* What follows "http:": //host[:port][/path][?query] */
static int url_after_scheme(pmw_url *out, slice u)
{
    size_t i = 2, from;
    int port = 80;
    if (u.n < 3 || u.p[0] != '/' || u.p[1] != '/')
        return -1;
    if (u.p[2] == '[') { /* an IPv6 address has colons of its own */
        i += find(slice_drop(u, 2), ']');
        if (i == u.n)
            return -1;
    }
    while (i < u.n && u.p[i] != ':' && u.p[i] != '/' && u.p[i] != '?' && u.p[i] != '#')
        i++;
    if (i == 2)
        return -1;
    if (i < u.n && u.p[i] == ':') {
        from = ++i;
        while (i < u.n && u.p[i] >= '0' && u.p[i] <= '9')
            i++;
        if (i > from && slice_to_int(slice_make(u.p + from, i - from), 1, 65535, &port) != 0)
            return -1;
        if (i < u.n && u.p[i] != '/' && u.p[i] != '?' && u.p[i] != '#')
            return -1;
    }
    out->port = (uint16_t)port;
    u = slice_drop(u, i);
    return u.n > 0 && u.p[0] == '/' ? set_path(out, "", 0, u) : set_path(out, "/", 1, u);
}

int pmw_url_parse(pmw_url *out, slice url)
{
    url = trim(url);
    return has_prefix_ci(url, "http:") ? url_after_scheme(out, slice_drop(url, 5)) : -1;
}

int pmw_url_resolve(pmw_url *out, const pmw_url *base, slice url)
{
    size_t i, dir = 1;
    url = trim(url);
    if (url.n == 0 || has_prefix_ci(url, "https:"))
        return -1;
    if (has_prefix_ci(url, "http:"))
        return pmw_url_parse(out, url);
    if (url.n >= 2 && url.p[0] == '/' && url.p[1] == '/')
        return url_after_scheme(out, url);
    out->port = base->port;
    if (url.p[0] == '/')
        return set_path(out, "", 0, url);
    for (i = 0; base->path[i] != '\0' && base->path[i] != '?'; i++)
        if (base->path[i] == '/')
            dir = i + 1;
    return base->path[0] == '/' ? set_path(out, base->path, dir, url) : set_path(out, "/", 1, url);
}

/* ---- HTTP ----------------------------------------------------------------- */

#define HEADER_MAX 8192u
#define CHUNK_LINE_MAX 256u

void pmw_http_init(pmw_http *h)
{
    memset(h, 0, sizeof *h);
    buf_init(&h->in, PMW_HTTP_MAX);
}

void pmw_http_free(pmw_http *h)
{
    buf_free(&h->in);
    pmw_http_init(h);
}

/* The length of the header with its empty line, 0 while that is missing. */
static size_t header_end(pmw_http *h)
{
    const char *p = h->in.p;
    size_t i;
    for (i = h->scanned; i < h->in.len; i++) {
        if (p[i] != '\n')
            continue;
        if ((i >= 1 && p[i - 1] == '\n') || (i >= 2 && p[i - 1] == '\r' && p[i - 2] == '\n'))
            return i + 1;
    }
    h->scanned = h->in.len;
    return 0;
}

static int read_header(pmw_http *h)
{
    slice rest = slice_make(h->in.p, h->head), line, name, value;
    if (!slice_next_line(&rest, &line) || (h->status = status_line(line)) < 0)
        return -1;
    h->chunked = h->sized = 0;
    h->left = 0;
    while (next_field(&rest, &name, &value)) {
        uint64_t v;
        if (eq_ci(name, "content-length")) {
            if (slice_to_u64(value, 10, &v) != 0 || v > PMW_HTTP_MAX)
                return -1;
            h->sized = 1;
            h->left = (size_t)v;
        } else if (eq_ci(name, "transfer-encoding") && has_prefix_ci(value, "chunked")) {
            h->chunked = 1;
        }
    }
    h->rd = h->wr = h->head;
    return 0;
}

/* Decode the chunks that have arrived. 1 after the last one, 0, -1 as in pmw_http_step. */
static int read_chunks(pmw_http *h)
{
    for (;;) {
        slice line, size;
        uint64_t v;
        size_t k = h->in.len - h->rd, nl;
        if (h->left > 0) {
            if (k > h->left)
                k = h->left;
            memmove(h->in.p + h->wr, h->in.p + h->rd, k);
            h->wr += k;
            h->rd += k;
            h->left -= k;
            if (h->left > 0)
                return 0;
        }
        line = slice_make(h->in.p + h->rd, h->in.len - h->rd);
        nl = find(line, '\n');
        if (nl == line.n)
            return line.n > CHUNK_LINE_MAX ? -1 : 0;
        h->rd += nl + 1;
        line.n = nl;
        size = trim(slice_make(line.p, find(line, ';')));
        if (size.n == 0 && line.n <= 1)
            continue; /* the end of the line after a chunk */
        if (slice_to_u64(size, 16, &v) != 0 || v > PMW_HTTP_MAX)
            return -1;
        if (v == 0)
            return 1; /* trailers are of no interest */
        h->left = (size_t)v;
    }
}

int pmw_http_step(pmw_http *h, int eof)
{
    int done;
    if (h->in.err)
        return -1; /* longer than we take */
    while (h->head == 0) {
        h->head = header_end(h);
        if (h->head == 0)
            return eof || h->in.len > HEADER_MAX ? -1 : 0;
        if (read_header(h) != 0)
            return -1;
        if (h->status >= 200)
            break;
        buf_consume(&h->in, h->head); /* 100 Continue: the real one follows */
        h->head = h->scanned = 0;
    }
    if (h->chunked) {
        done = read_chunks(h);
        if (done < 0)
            return -1;
    } else {
        h->wr = h->in.len;
        if (h->sized && h->wr - h->head > h->left)
            h->wr = h->head + h->left;
        done = h->sized && h->wr - h->head == h->left;
    }
    /* Some routers announce more than they send: what came may be enough. */
    if (!done && !eof)
        return 0;
    h->body = slice_make(h->in.p + h->head, h->wr - h->head);
    return 1;
}

void pmw_get(buf *b, const uint8_t host[4], const pmw_url *u)
{
    buf_puts(b, "GET ");
    buf_puts(b, u->path);
    buf_puts(b, " HTTP/1.1\r\nHost: ");
    put_host(b, host, u->port);
    buf_puts(b, "\r\nConnection: close\r\n\r\n");
}

/* ---- XML ------------------------------------------------------------------ */

/* Enough of XML for what routers send: elements one after the other, by the
 * name without its namespace prefix, each with the text that follows its tag.
 * Attributes, comments and declarations are skipped. */
typedef struct {
    slice name;
    slice text;
    int closing;
} xml_tag;

/* Past the next `end` (at most 3 characters) in rest. 0 if there is none. */
static int skip_past(slice *rest, const char *end)
{
    size_t n = strlen(end);
    while (rest->n >= n) {
        if (memcmp(rest->p, end, n) == 0) {
            *rest = slice_drop(*rest, n);
            return 1;
        }
        *rest = slice_drop(*rest, 1);
    }
    return 0;
}

static int next_tag(slice *rest, xml_tag *t)
{
    size_t i, from;
    char quote = 0;
    for (;;) {
        if (!skip_past(rest, "<"))
            return 0;
        if (slice_has_prefix(*rest, "!--")) {
            if (!skip_past(rest, "-->"))
                return 0;
        } else if (!slice_has_prefix(*rest, "?") && !slice_has_prefix(*rest, "!")) {
            break;
        }
    }
    t->closing = slice_has_prefix(*rest, "/");
    from = (size_t)t->closing;
    for (i = from; i < rest->n && !blank(rest->p[i]) && rest->p[i] != '>' && rest->p[i] != '/'; i++)
        if (rest->p[i] == ':')
            from = i + 1;
    t->name = slice_make(rest->p + from, i - from);
    for (; i < rest->n && (quote != 0 || rest->p[i] != '>'); i++) {
        char c = rest->p[i];
        if (quote != 0)
            quote = c == quote ? 0 : quote;
        else if (c == '"' || c == '\'')
            quote = c;
    }
    if (i >= rest->n)
        return 0; /* cut off */
    *rest = slice_drop(*rest, i + 1);
    i = find(*rest, '<');
    t->text = trim(slice_make(rest->p, i));
    *rest = slice_drop(*rest, i);
    return 1;
}

int pmw_xml_text(slice xml, const char *name, slice *text)
{
    xml_tag t;
    while (next_tag(&xml, &t))
        if (!t.closing && slice_eq_cstr(t.name, name)) {
            *text = t.text;
            return 0;
        }
    return -1;
}

/* ---- UPnP: descriptions and calls ----------------------------------------- */

static const char *const service_types[PMW_SERVICE_TYPES] = {
    "urn:schemas-upnp-org:service:WANIPConnection:2",
    "urn:schemas-upnp-org:service:WANIPConnection:1",
    "urn:schemas-upnp-org:service:WANPPPConnection:1",
};

static int service_type(slice s)
{
    int i;
    for (i = 0; i < PMW_SERVICE_TYPES; i++)
        if (slice_eq_cstr(s, service_types[i]))
            return i;
    return -1;
}

int pmw_services(slice xml, const pmw_url *from, pmw_service *out, int cap)
{
    pmw_url base = *from;
    slice s, rest = xml, control = slice_make("", 0);
    xml_tag t;
    int n = 0, type = -1;
    if (pmw_xml_text(xml, "URLBase", &s) == 0 && pmw_url_parse(&base, s) != 0)
        base = *from;
    while (next_tag(&rest, &t)) {
        if (slice_eq_cstr(t.name, "service")) {
            pmw_service v;
            int i;
            if (t.closing && type >= 0 && pmw_url_resolve(&v.control, &base, control) == 0) {
                v.type = type;
                /* after the ones that are as good; the last falls off when full */
                for (i = n; i > 0 && out[i - 1].type > type; i--)
                    if (i < cap)
                        out[i] = out[i - 1];
                if (i < cap) {
                    out[i] = v;
                    n += n < cap;
                }
            }
            type = -1;
            control = slice_make("", 0);
        } else if (!t.closing && slice_eq_cstr(t.name, "serviceType")) {
            type = service_type(t.text);
        } else if (!t.closing && slice_eq_cstr(t.name, "controlURL")) {
            control = t.text;
        }
    }
    return n;
}

void pmw_call(buf *b, const uint8_t host[4], const pmw_service *s, const char *action, const pmw_arg *args,
              int nargs)
{
    const char *type = service_types[s->type];
    buf body;
    int i;
    buf_init(&body, 4096);
    buf_puts(&body, "<?xml version=\"1.0\"?>\r\n"
                    "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                    "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:");
    buf_puts(&body, action);
    buf_puts(&body, " xmlns:u=\"");
    buf_puts(&body, type);
    buf_puts(&body, "\">");
    for (i = 0; i < nargs; i++) {
        buf_putc(&body, '<');
        buf_puts(&body, args[i].name);
        buf_putc(&body, '>');
        buf_puts(&body, args[i].text);
        buf_puts(&body, "</");
        buf_puts(&body, args[i].name);
        buf_putc(&body, '>');
    }
    buf_puts(&body, "</u:");
    buf_puts(&body, action);
    buf_puts(&body, "></s:Body></s:Envelope>\r\n");

    buf_puts(b, "POST ");
    buf_puts(b, s->control.path);
    buf_puts(b, " HTTP/1.1\r\nHost: ");
    put_host(b, host, s->control.port);
    buf_puts(b, "\r\nContent-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: \"");
    buf_puts(b, type);
    buf_putc(b, '#');
    buf_puts(b, action);
    buf_puts(b, "\"\r\nConnection: close\r\nContent-Length: ");
    buf_put_u64(b, body.len);
    buf_puts(b, "\r\n\r\n");
    buf_put_slice(b, buf_slice(&body));
    if (body.err)
        b->err = 1;
    buf_free(&body);
}

int pmw_call_result(int http_status, slice body, const char *action)
{
    slice s;
    xml_tag t;
    size_t n = strlen(action);
    int code;
    if (pmw_xml_text(body, "errorCode", &s) == 0)
        return slice_to_int(s, 1, 99999, &code) == 0 ? code : -1;
    if (http_status != 200)
        return -1;
    while (next_tag(&body, &t))
        if (t.name.n == n + 8 && memcmp(t.name.p, action, n) == 0 && slice_eq_cstr(slice_drop(t.name, n), "Response"))
            return 0;
    return -1;
}
