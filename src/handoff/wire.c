/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "handoff/wire.h"

#include <string.h>

#include "net/udp.h"
#include "transport/driver.h"
#include "v2/msg.h"

static const char hello_text[HO_HELLO_LEN] = "openfsd-handoff"; /* its 0 is where the version goes */

void ho_hello(uint8_t out[HO_HELLO_LEN])
{
    memcpy(out, hello_text, HO_HELLO_LEN);
    out[HO_HELLO_LEN - 1u] = HO_VERSION;
}

unsigned ho_is_hello(const uint8_t *p, size_t n)
{
    return n >= HO_HELLO_LEN && memcmp(p, hello_text, HO_HELLO_LEN - 1u) == 0 ? p[HO_HELLO_LEN - 1u] : 0u;
}

/* ---- messages ---- */

static void put_u(buf *b, uint64_t v, unsigned bytes)
{
    while (bytes > 0)
        buf_putc(b, (char)(uint8_t)(v >> (8u * --bytes)));
}

static uint64_t get_u(const uint8_t *p, unsigned bytes)
{
    uint64_t v = 0;
    while (bytes-- > 0)
        v = v << 8 | *p++;
    return v;
}

static int put_text(buf *b, slice s)
{
    if (s.n > 255u)
        return -1;
    put_u(b, s.n, 1);
    buf_put_slice(b, s);
    return 0;
}

int ho_encode(buf *b, const ho_msg *m)
{
    int rc = 0;
    put_u(b, m->type, 1);
    switch (m->type) {
    case HO_ASK:
        put_u(b, m->want, 1);
        buf_put(b, m->id, sizeof m->id);
        put_u(b, m->schema, 4);
        put_u(b, m->serial, 4);
        rc = put_text(b, m->as) | put_text(b, m->at);
        break;
    case HO_NO:
        put_u(b, m->code, 1);
        rc = put_text(b, m->as);
        break;
    case HO_BASE:
    case HO_ONLINE:
    case HO_LAST: put_u(b, m->size, 8); break;
    case HO_PAGES:
        put_u(b, m->block, 4);
        buf_put_slice(b, m->data);
        break;
    case HO_DATA:
    case HO_SESSIONS:
    case HO_SUM:
    case HO_COMMIT: buf_put_slice(b, m->data); break;
    default: break;
    }
    return rc != 0 || b->err ? -1 : 0;
}

/* n bytes at *p, which moves on; NULL when there are not so many. */
static const uint8_t *take(const uint8_t **p, size_t *left, size_t n)
{
    const uint8_t *at = *p;
    if (*left < n)
        return NULL;
    *p += n;
    *left -= n;
    return at;
}

static int take_text(const uint8_t **p, size_t *left, slice *out)
{
    const uint8_t *n = take(p, left, 1), *t = n != NULL ? take(p, left, *n) : NULL;
    if (t == NULL)
        return -1;
    *out = slice_make((const char *)t, *n);
    return 0;
}

int ho_decode(const uint8_t *p, size_t n, ho_msg *m)
{
    const uint8_t *q;
    memset(m, 0, sizeof *m);
    m->as = m->at = m->data = slice_make("", 0);
    if ((q = take(&p, &n, 1)) == NULL)
        return -1;
    m->type = *q;
    switch (m->type) {
    case HO_ASK:
        if ((q = take(&p, &n, 1u + HO_ID_LEN + 8u)) == NULL)
            return -1;
        m->want = q[0];
        memcpy(m->id, q + 1, HO_ID_LEN);
        m->schema = (uint32_t)get_u(q + 1u + HO_ID_LEN, 4);
        m->serial = (uint32_t)get_u(q + 5u + HO_ID_LEN, 4);
        return take_text(&p, &n, &m->as) != 0 || take_text(&p, &n, &m->at) != 0 ? -1 : 0;
    case HO_NO:
        if ((q = take(&p, &n, 1)) == NULL)
            return -1;
        m->code = *q;
        return take_text(&p, &n, &m->as);
    case HO_BASE:
    case HO_ONLINE:
    case HO_LAST:
        if ((q = take(&p, &n, 8)) == NULL)
            return -1;
        m->size = get_u(q, 8);
        return 0;
    case HO_PAGES:
        if ((q = take(&p, &n, 4)) == NULL || n == 0 || n > HO_RUN * HO_BLOCK)
            return -1;
        m->block = (uint32_t)get_u(q, 4);
        break;
    case HO_SUM:
        if (n < 32u)
            return -1;
        n = 32u;
        break;
    case HO_DATA:
    case HO_SESSIONS:
    case HO_COMMIT:
    case HO_HAVE:
    case HO_READY:
    case HO_OPEN:
    case HO_WAIT:
    case HO_BACK: break;
    default: return -1;
    }
    m->data = slice_make((const char *)p, n);
    return 0;
}

/* ---- addresses ---- */

int ho_addr_parse(slice s, tp_addr *a)
{
    char host[HO_ADDR_MAX];
    udp_addr ua;
    size_t colon = s.n;
    slice h;
    int port;
    while (colon > 0 && s.p[colon - 1u] != ':')
        colon--;
    if (colon < 2u || slice_to_int(slice_drop(s, colon), 1, 65535, &port) != 0)
        return -1;
    h = slice_make(s.p, colon - 1u);
    if (h.n >= 2u && h.p[0] == '[' && h.p[h.n - 1u] == ']')
        h = slice_make(h.p + 1, h.n - 2u);
    else if (memchr(h.p, ':', h.n) != NULL)
        return -1; /* IPv6 without brackets: which colon is the port's? */
    if (h.n == 0 || h.n >= sizeof host)
        return -1;
    memcpy(host, h.p, h.n);
    host[h.n] = '\0';
    if (udp_addr_parse(&ua, host, (uint16_t)port) != 0)
        return -1;
    tp_addr_from_udp(a, &ua);
    return 0;
}

void ho_addr_text(const tp_addr *a, char out[HO_ADDR_MAX])
{
    udp_addr ua;
    tp_addr_to_udp(&ua, a);
    udp_addr_format(&ua, out, HO_ADDR_MAX);
}

static void host_text(const tp_addr *a, char *out, size_t cap)
{
    char t[HO_ADDR_MAX];
    size_t n, from;
    ho_addr_text(a, t); /* "ip:port", "[ip]:port" */
    n = strlen(t);
    while (n > 0 && t[n - 1u] != ':')
        n--;
    from = t[0] == '[';
    n = n > 1u + 2u * from ? n - 1u - 2u * from : 0;
    if (n >= cap)
        n = 0;
    memcpy(out, t + from, n);
    out[n] = '\0';
}

/* ---- the list for clients ---- */

int ho_places_parse(slice s, ho_places *p)
{
    static const uint8_t any[16];
    const char *comma = memchr(s.p, ',', s.n);
    size_t first = comma != NULL ? (size_t)(comma - s.p) : s.n;
    unsigned i;
    memset(p, 0, sizeof *p);
    if (ho_addr_parse(slice_make(s.p, first), &p->a[0]) != 0 ||
        (comma != NULL && ho_addr_parse(slice_drop(s, first + 1u), &p->a[1]) != 0))
        return -1;
    p->n = comma != NULL ? 2u : 1u;
    for (i = 0; i < p->n; i++)
        if (memcmp(p->a[i].ip, any, sizeof any) == 0)
            return -1;
    return p->n == 2u && p->a[0].family == p->a[1].family ? -1 : 0;
}

void ho_places_text(const ho_places *p, char out[HO_PLACES_MAX])
{
    char t[2][HO_ADDR_MAX];
    ho_addr_text(&p->a[0], t[0]);
    t[1][0] = '\0';
    if (p->n > 1u)
        ho_addr_text(&p->a[1], t[1]);
    snprintf(out, HO_PLACES_MAX, "%s%s%s", t[0], p->n > 1u ? "," : "", t[1]);
}

int ho_edge_list(buf *b, uint32_t serial, unsigned edge, const uint8_t pub[32], const tp_addr *here,
                 const ho_places *there)
{
    char host[3][HO_ADDR_MAX], t[HO_ADDR_MAX];
    v2_msg m;
    unsigned i;
    v2_msg_init(&m, V2_MSG_EDGE_LIST);
    m.u.edge_list.serial = serial;
    m.u.edge_list.count = (uint8_t)(there->n + 1u);
    m.u.edge_list.sig = slice_make("", 0);
    for (i = 0; i <= there->n; i++) {
        const tp_addr *a = i < there->n ? &there->a[i] : here;
        v2_edge *e = &m.u.edge_list.e[i];
        host_text(a, t, sizeof t);
        if (v2_edge_host_put(host[i], sizeof host[i], t) != 0)
            return -1;
        e->edge = (uint16_t)edge;
        e->flags = i < there->n ? (uint8_t)0 : (uint8_t)V2_EDGE_DRAINING;
        e->host = slice_cstr(host[i]);
        e->port = a->port;
        e->key = slice_make((const char *)pub, 32);
    }
    return v2_msg_encode(b, &m) != V2_MSG_OK || b->err ? -1 : 0;
}
