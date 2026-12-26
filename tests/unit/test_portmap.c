/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Port mapping (net/portmap.h) against made-up routers on 127.0.0.1, which
 * run in the same loop. Time is virtual: advance() goes from one deadline to
 * the next, so hours of renewals take milliseconds. Nothing leaves the host.
 * The routers build their replies by hand, not with portmap_wire.c. */
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "core/buf.h"
#include "core/slice.h"
#include "net/loop.h"
#include "net/netif.h"
#include "net/portmap.h"
#include "net/portmap_wire.h"
#include "net/udp.h"

#define SEC 1000000u
#define LOCAL_PORT 41234
#define CONNS 8

/* ---- the router ----------------------------------------------------------- */

typedef struct router router;

typedef struct {
    router *r;
    sock_t fd;
    buf in;
} conn;

enum { BY_LENGTH, BY_CHUNKS, BY_CLOSE };

struct router {
    loop *l;
    const uint64_t *now;
    udp_sock pxp, ssdp;
    sock_t web;
    int web_port;
    conn c[CONNS];

    /* what it does */
    int pcp, pmp;      /* spoken */
    int upnp;          /* 0, or the version of the gateway device */
    int silent;        /* off, or the cable is out */
    int says_no;       /* PCP and NAT-PMP: result 2, not authorized */
    int drop;          /* so many PCP and NAT-PMP requests are lost first */
    uint8_t wan[4];
    uint16_t gives;    /* another external port than the one asked for */
    uint32_t lifetime; /* 0: what is asked for */
    uint32_t epoch0;   /* seconds since it started, at virtual time epoch_at */
    uint64_t epoch_at;
    int bad_nonce, bad_port;
    size_t cut;        /* PCP and NAT-PMP map replies: only so many bytes (0: all) */
    int flip_at;       /* ... and this byte (-1: none) ... */
    uint8_t flip;      /* ... changed by this */
    int framing;
    const char *location; /* "http://HOST" of its LOCATION, without the port */
    const char *control;  /* the same for controlURL; NULL: relative */
    const char *xml;      /* another description */
    size_t xml_pad;       /* so much more of it */
    int hold_xml;         /* do not answer that yet */
    int ip_down;          /* WANIPConnection has no address, WANPPPConnection has */
    int taken;            /* so many external ports are, first */
    int permanent_only;
    int no_any;           /* no AddAnyPortMapping, though version 2 */

    /* what it saw */
    int pcp_maps, pcp_deletes, announces, pmp_maps, pmp_deletes, pmp_addresses;
    int searches, gets, addresses, adds, unmaps;
    uint8_t nonce[12];
    uint16_t asked;    /* external port, by any protocol */
    uint16_t unmapped;
    uint32_t asked_lifetime;
    udp_addr client, searcher;
    char add_body[1500];
    char paths[256];
};

static void w16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void w32(uint8_t *p, uint32_t v)
{
    w16(p, v >> 16);
    w16(p + 2, v & 0xffffu);
}

static uint16_t r16(const uint8_t *p)
{
    return (uint16_t)(p[0] << 8 | p[1]);
}

static uint32_t r32(const uint8_t *p)
{
    return (uint32_t)r16(p) << 16 | r16(p + 2);
}

static uint32_t router_epoch(const router *r)
{
    return r->epoch0 + (uint32_t)((*r->now - r->epoch_at) / SEC);
}

static void send_to(udp_sock *u, const udp_addr *to, const void *p, size_t n)
{
    udp_msg m;
    uint8_t t[2048];
    if (n > sizeof t)
        return;
    memcpy(t, p, n);
    memset(&m, 0, sizeof m);
    m.buf = t;
    m.len = n;
    m.addr = *to;
    T_EQ_INT(udp_send_batch(u, &m, 1), 1);
}

/* A map reply, damaged as the test wants it. */
static void send_map(router *r, const udp_addr *to, uint8_t *p, size_t n)
{
    if (r->flip_at >= 0 && (size_t)r->flip_at < n)
        p[r->flip_at] ^= r->flip;
    if (r->cut != 0 && r->cut < n)
        n = r->cut;
    send_to(&r->pxp, to, p, n);
}

static void router_pcp(router *r, const udp_addr *from, const uint8_t *q, size_t n)
{
    uint8_t a[60];
    uint32_t life = r32(q + 4);
    memset(a, 0, sizeof a);
    a[0] = 2;
    a[1] = q[1] | 0x80u;
    w32(a + 8, router_epoch(r));
    if (q[1] == 0) {
        r->announces++;
        send_to(&r->pxp, from, a, 24);
        return;
    }
    T_EQ_INT(n, 60);
    T_EQ_INT(q[1], 1);
    T_EQ_INT(q[18] == 0xff && q[19] == 0xff && q[20] == 127 && q[23] == 1, 1); /* our address, mapped */
    T_EQ_INT(q[36], 17);
    memcpy(r->nonce, q + 24, 12);
    r->asked_lifetime = life;
    if (life == 0) {
        r->pcp_deletes++;
        return;
    }
    r->pcp_maps++;
    r->asked = r16(q + 42);
    a[3] = r->says_no ? 2 : 0;
    w32(a + 4, r->lifetime ? r->lifetime : life);
    memcpy(a + 24, q + 24, 36);
    if (r->gives)
        w16(a + 42, r->gives);
    if (r->bad_nonce)
        a[30] ^= 1;
    if (r->bad_port)
        a[41] ^= 1;
    a[54] = a[55] = 0xff;
    memcpy(a + 56, r->wan, 4);
    send_map(r, from, a, sizeof a);
}

static void router_pmp(router *r, const udp_addr *from, const uint8_t *q, size_t n)
{
    uint8_t a[16];
    memset(a, 0, sizeof a);
    a[1] = q[1] | 0x80u;
    a[3] = r->says_no ? 2 : 0;
    w32(a + 4, router_epoch(r));
    if (q[1] == 0) {
        T_EQ_INT(n, 2);
        r->pmp_addresses++;
        memcpy(a + 8, r->wan, 4);
        send_to(&r->pxp, from, a, 12);
        return;
    }
    T_EQ_INT(n, 12);
    T_EQ_INT(q[1], 1);
    r->asked_lifetime = r32(q + 8);
    if (r->asked_lifetime == 0) {
        r->pmp_deletes++;
        return;
    }
    r->pmp_maps++;
    r->asked = r16(q + 6);
    w16(a + 8, r->bad_port ? r16(q + 4) ^ 1u : r16(q + 4));
    w16(a + 10, r->gives ? r->gives : r->asked);
    w32(a + 12, r->lifetime ? r->lifetime : r->asked_lifetime);
    send_map(r, from, a, sizeof a);
}

static void on_router_pxp(loop *l, sock_t s, unsigned ev, void *ud)
{
    router *r = ud;
    uint8_t q[1500];
    udp_msg m;
    (void)l;
    (void)s;
    (void)ev;
    memset(&m, 0, sizeof m);
    m.buf = q;
    m.cap = sizeof q;
    while (udp_recv_batch(&r->pxp, &m, 1) == 1) {
        r->client = m.addr;
        if (r->silent || (!r->pcp && !r->pmp && !r->says_no))
            continue;
        if (r->drop > 0) {
            r->drop--;
            continue;
        }
        if (q[0] == 2 && r->pcp) {
            router_pcp(r, &m.addr, q, m.len);
        } else if (q[0] == 0 && (r->pmp || r->says_no)) {
            router_pmp(r, &m.addr, q, m.len);
        } else if (q[0] == 2) { /* RFC 6886, 3.5: version 0, unsupported version */
            uint8_t a[8] = {0, 0x81, 0, 1, 0, 0, 0, 0};
            w32(a + 4, router_epoch(r));
            send_to(&r->pxp, &m.addr, a, sizeof a);
        } else { /* the same from a PCP server (RFC 6887, 9) */
            uint8_t a[24] = {2, 0x80, 0, 1};
            a[1] = q[1] | 0x80u;
            w32(a + 8, router_epoch(r));
            send_to(&r->pxp, &m.addr, a, sizeof a);
        }
    }
}

static void on_router_ssdp(loop *l, sock_t s, unsigned ev, void *ud)
{
    router *r = ud;
    char q[1500];
    udp_msg m;
    (void)l;
    (void)s;
    (void)ev;
    memset(&m, 0, sizeof m);
    m.buf = (uint8_t *)q;
    m.cap = sizeof q - 1;
    while (udp_recv_batch(&r->ssdp, &m, 1) == 1) {
        buf b;
        q[m.len] = '\0';
        r->searches++;
        r->searcher = m.addr;
        T_ASSERT(strncmp(q, "M-SEARCH * HTTP/1.1\r\n", 21) == 0);
        T_ASSERT(strstr(q, "MAN: \"ssdp:discover\"\r\n") != NULL);
        T_ASSERT(strcmp(q + m.len - 4, "\r\n\r\n") == 0);
        if (r->silent || r->upnp == 0)
            continue;
        if (strstr(q, "InternetGatewayDevice:1\r\n") == NULL &&
            (r->upnp < 2 || strstr(q, "InternetGatewayDevice:2\r\n") == NULL))
            continue;
        buf_init(&b, 1400);
        buf_puts(&b, "HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=120\r\nST: x\r\nLocation: ");
        buf_puts(&b, r->location ? r->location : "http://127.0.0.1");
        buf_putc(&b, ':');
        buf_put_i64(&b, r->web_port);
        buf_puts(&b, "/dev/root.xml\r\nEXT:\r\n\r\n");
        send_to(&r->ssdp, &m.addr, b.p, b.len);
        buf_free(&b);
    }
}

static void put_service(buf *b, const char *type, const char *control)
{
    buf_puts(b, "<service>\n<serviceType>urn:schemas-upnp-org:service:");
    buf_puts(b, type);
    buf_puts(b, "</serviceType>\n<serviceId>urn:upnp-org:serviceId:x</serviceId>\n<controlURL>");
    buf_puts(b, control);
    buf_puts(b, "</controlURL>\n<eventSubURL>/evt</eventSubURL><SCPDURL>/x.xml</SCPDURL></service>\n");
}

static void put_description(const router *r, buf *b)
{
    buf ctl;
    buf_init(&ctl, 256);
    if (r->control) {
        buf_puts(&ctl, r->control);
        buf_putc(&ctl, ':');
        buf_put_i64(&ctl, r->web_port);
        buf_puts(&ctl, "/dev/");
    }
    buf_puts(&ctl, "ctl/ip?a=1&amp;b=2");
    buf_putc(&ctl, '\0');
    buf_puts(b, "<?xml version=\"1.0\"?>\n<!-- <service> not one --><root xmlns=\"urn:schemas-upnp-org:device-1-0\">"
                "<device><friendlyName a=\"x>y\">Router</friendlyName><serviceList>\n");
    put_service(b, "Layer3Forwarding:1", "/ctl/l3f");
    buf_puts(b, "</serviceList><deviceList><device><serviceList>\n");
    put_service(b, "WANPPPConnection:1", "/ctl/ppp");
    put_service(b, r->upnp == 2 ? "WANIPConnection:2" : "WANIPConnection:1", ctl.p);
    buf_puts(b, "</serviceList></device></deviceList></device></root>\n");
    buf_free(&ctl);
}

static void answer(conn *c, int status, const buf *body)
{
    router *r = c->r;
    buf b;
    size_t i, k;
    buf_init(&b, 1u << 20);
    buf_puts(&b, status == 200 ? "HTTP/1.1 200 OK\r\n" : "HTTP/1.1 500 Internal Server Error\r\n");
    buf_puts(&b, "Content-Type: text/xml\r\n");
    if (r->framing == BY_LENGTH) {
        buf_puts(&b, "CONTENT-LENGTH: ");
        buf_put_u64(&b, body->len);
        buf_puts(&b, "\r\n");
    } else if (r->framing == BY_CHUNKS) {
        buf_puts(&b, "Transfer-Encoding: chunked\r\n");
    }
    buf_puts(&b, "\r\n");
    for (i = 0; r->framing == BY_CHUNKS && i < body->len; i += k) {
        static const char hex[] = "0123456789ABCDEF";
        k = body->len - i < 0xa7 ? body->len - i : 0xa7;
        buf_putc(&b, hex[k >> 4]);
        buf_putc(&b, hex[k & 15]);
        buf_puts(&b, i == 0 ? ";ext=1\r\n" : "\r\n");
        buf_put(&b, body->p + i, k);
        buf_puts(&b, "\r\n");
    }
    if (r->framing == BY_CHUNKS)
        buf_puts(&b, "0\r\n\r\n");
    else
        buf_put(&b, body->p, body->len);
    /* The client may stop listening before the end of a long one. */
    for (i = 0; i < b.len;) {
        long n = sock_send(c->fd, b.p + i, b.len - i);
        if (n < 0)
            break;
        i += (size_t)n;
    }
    buf_free(&b);
    loop_remove(r->l, c->fd);
    sock_close(c->fd);
    c->fd = SOCK_INVALID;
    buf_free(&c->in);
}

/* The number in <name>...</name>. */
static int number_in(const char *body, const char *name)
{
    const char *p = strstr(body, name);
    int v = 0;
    if (p == NULL)
        return -1;
    for (p += strlen(name) + 1; *p >= '0' && *p <= '9'; p++)
        v = v * 10 + (*p - '0');
    return v;
}

/* Returns the HTTP status it goes with. */
static int fault(buf *b, int code)
{
    buf_puts(b, "<s:Envelope><s:Body><s:Fault><faultcode>s:Client</faultcode><detail><UPnPError "
                "xmlns=\"urn:schemas-upnp-org:control-1-0\"><errorCode>");
    buf_put_i64(b, code);
    buf_puts(b, "</errorCode><errorDescription>no</errorDescription></UPnPError></detail></s:Fault></s:Body>"
                "</s:Envelope>");
    return 500;
}

static void router_call(conn *c, const char *q)
{
    router *r = c->r;
    const char *body = strstr(q, "\r\n\r\n");
    int ppp = strncmp(q, "POST /ctl/ppp ", 14) == 0, status = 200;
    const char *type = ppp ? "WANPPPConnection:1#" : r->upnp == 2 ? "WANIPConnection:2#" : "WANIPConnection:1#";
    buf b;
    buf_init(&b, 4096);
    T_ASSERT(ppp || strncmp(q, "POST /dev/ctl/ip?a=1&b=2 HTTP/1.1\r\n", 35) == 0);
    T_ASSERT(strstr(q, type) != NULL);
    if (strstr(q, "#GetExternalIPAddress\"\r\n") != NULL) {
        char ip[16];
        static const uint8_t none[4] = {0, 0, 0, 0};
        r->addresses++;
        pmw_ip4_text(ip, r->ip_down && !ppp ? none : r->wan);
        buf_puts(&b, "<s:Envelope><s:Body><u:GetExternalIPAddressResponse xmlns:u=\"x\"><NewExternalIPAddress>");
        buf_puts(&b, ip);
        buf_puts(&b, "</NewExternalIPAddress></u:GetExternalIPAddressResponse></s:Body></s:Envelope>");
    } else if (strstr(q, "#DeletePortMapping\"\r\n") != NULL) {
        r->unmaps++;
        r->unmapped = (uint16_t)number_in(body, "NewExternalPort");
        buf_puts(&b, "<s:Envelope><s:Body><u:DeletePortMappingResponse/></s:Body></s:Envelope>");
    } else {
        int any = strstr(q, "#AddAnyPortMapping\"\r\n") != NULL;
        T_ASSERT(any || strstr(q, "#AddPortMapping\"\r\n") != NULL);
        T_ASSERT(strstr(body, "<NewProtocol>UDP</NewProtocol>") != NULL);
        T_ASSERT(strstr(body, "<NewInternalClient>127.0.0.1</NewInternalClient>") != NULL);
        T_EQ_INT(number_in(body, "NewInternalPort"), LOCAL_PORT);
        r->adds++;
        r->asked = (uint16_t)number_in(body, "NewExternalPort");
        r->asked_lifetime = (uint32_t)number_in(body, "NewLeaseDuration");
        T_ASSERT(r->asked >= 1024);
        if (strlen(body) < sizeof r->add_body)
            memcpy(r->add_body, body, strlen(body) + 1);
        if (any && r->no_any) {
            status = fault(&b, 401);
        } else if (r->permanent_only && r->asked_lifetime != 0) {
            status = fault(&b, 725);
        } else if (!any && r->taken > 0) {
            r->taken--;
            status = fault(&b, 718);
        } else if (any) {
            buf_puts(&b, "<s:Envelope><s:Body><u:AddAnyPortMappingResponse xmlns:u=\"x\"><NewReservedPort>");
            buf_put_i64(&b, r->gives ? r->gives : r->asked);
            buf_puts(&b, "</NewReservedPort></u:AddAnyPortMappingResponse></s:Body></s:Envelope>");
        } else {
            buf_puts(&b, "<s:Envelope><s:Body><u:AddPortMappingResponse xmlns:u=\"x\"/></s:Body></s:Envelope>");
        }
    }
    answer(c, status, &b);
    buf_free(&b);
}

/* The description, once it may go out. */
static void router_describe(conn *c)
{
    router *r = c->r;
    buf b;
    size_t i;
    buf_init(&b, 1u << 20);
    if (r->xml)
        buf_puts(&b, r->xml);
    else
        put_description(r, &b);
    for (i = 0; i < r->xml_pad; i++)
        buf_putc(&b, 'x');
    answer(c, 200, &b);
    buf_free(&b);
}

static void on_conn(loop *l, sock_t s, unsigned ev, void *ud)
{
    conn *c = ud;
    char t[4096];
    const char *end;
    long n = sock_recv(s, t, sizeof t);
    (void)ev;
    if (n == -1)
        return;
    if (n <= 0) {
        loop_remove(l, s);
        sock_close(s);
        c->fd = SOCK_INVALID;
        buf_free(&c->in);
        return;
    }
    buf_put(&c->in, t, (size_t)n);
    buf_reserve(&c->in, 1);
    c->in.p[c->in.len] = '\0';
    end = strstr(c->in.p, "\r\n\r\n");
    if (end == NULL)
        return;
    T_ASSERT(strstr(c->in.p, "\r\nHost: 127.0.0.1:") != NULL);
    if (strncmp(c->in.p, "GET ", 4) == 0) {
        T_ASSERT(strncmp(c->in.p, "GET /dev/root.xml HTTP/1.1\r\n", 28) == 0);
        c->r->gets++;
        if (!c->r->hold_xml)
            router_describe(c);
    } else if (strlen(end + 4) == (size_t)number_in(c->in.p, "Content-Length:")) {
        router_call(c, c->in.p);
    }
}

static void on_web(loop *l, sock_t s, unsigned ev, void *ud)
{
    router *r = ud;
    int i;
    sock_t fd;
    (void)ev;
    while ((fd = sock_accept(s, NULL, 0)) != SOCK_INVALID) {
        for (i = 0; i < CONNS && r->c[i].fd != SOCK_INVALID; i++)
            ;
        T_ASSERT(i < CONNS);
        if (i == CONNS) {
            sock_close(fd);
            return;
        }
        r->c[i].r = r;
        r->c[i].fd = fd;
        buf_init(&r->c[i].in, 16384);
        loop_add(l, fd, LOOP_READ, on_conn, &r->c[i]);
    }
}

/* ---- a world with one ------------------------------------------------------ */

typedef struct {
    loop *l;
    uint64_t now, next;
    router r;
    portmap *pm;
    portmap_config cfg;
    uint32_t seed;
    int calls;
    int up;
    udp_addr ext;
    char how[16];
    udp_sock mark;     /* sends to itself (settle) */
    int marks_sent, marks, mark_events;
} world;

static void on_mark(loop *l, sock_t s, unsigned ev, void *ud)
{
    world *w = ud;
    uint8_t b[16];
    udp_msg m;
    (void)l;
    (void)s;
    (void)ev;
    w->mark_events++;
    for (;;) {
        memset(&m, 0, sizeof m);
        m.buf = b;
        m.cap = sizeof b;
        if (udp_recv_batch(&w->mark, &m, 1) != 1)
            return;
        w->marks++;
    }
}

static void on_ext(void *ud, const udp_addr *ext, const char *how)
{
    world *w = ud;
    w->calls++;
    w->up = ext != NULL;
    if (ext != NULL)
        w->ext = *ext;
    if (strlen(how) < sizeof w->how)
        memcpy(w->how, how, strlen(how) + 1);
}

static void test_random(void *ud, void *out, size_t n)
{
    world *w = ud;
    uint8_t *p = out;
    while (n-- > 0) {
        w->seed = w->seed * 1103515245u + 12345u;
        *p++ = (uint8_t)(w->seed >> 16);
    }
}

static void world_open(world *w)
{
    router *r = &w->r;
    int i;
    memset(w, 0, sizeof *w);
    w->l = loop_new();
    w->now = 1000u * (uint64_t)SEC;
    w->seed = 7;
    r->l = w->l;
    r->now = &w->now;
    r->epoch0 = 100000;
    r->epoch_at = w->now;
    r->flip_at = -1;
    r->wan[0] = 203;
    r->wan[2] = 113;
    r->wan[3] = 7;
    for (i = 0; i < CONNS; i++)
        r->c[i].fd = SOCK_INVALID;
    T_EQ_INT(udp_open(&r->pxp, "127.0.0.1", 0, 0), 0);
    T_EQ_INT(udp_open(&r->ssdp, "127.0.0.1", 0, 0), 0);
    T_EQ_INT(udp_open(&w->mark, "127.0.0.1", 0, 0), 0);
    r->web = sock_listen("127.0.0.1:0", 16, &r->web_port);
    T_ASSERT(r->web != SOCK_INVALID);
    loop_add(w->l, r->pxp.fd, LOOP_READ, on_router_pxp, r);
    loop_add(w->l, r->ssdp.fd, LOOP_READ, on_router_ssdp, r);
    loop_add(w->l, r->web, LOOP_READ, on_web, r);
    loop_add(w->l, w->mark.fd, LOOP_READ, on_mark, w);
    w->cfg.local_port = LOCAL_PORT;
    w->cfg.fn = on_ext;
    w->cfg.random = test_random;
    w->cfg.ud = w;
    udp_addr_parse(&w->cfg.gateway, "127.0.0.1", 0);
    udp_addr_parse(&w->cfg.self, "127.0.0.1", 0);
    w->cfg.pxp_port = udp_local_port(&r->pxp);
    w->cfg.ssdp_port = udp_local_port(&r->ssdp);
}

static void world_start(world *w)
{
    w->pm = portmap_new(w->l, &w->cfg, w->now);
    T_ASSERT(w->pm != NULL);
    T_EQ_INT(w->calls, 0);
    w->next = portmap_poll(w->pm, w->now);
}

static void world_close(world *w)
{
    router *r = &w->r;
    int i;
    portmap_free(w->pm);
    for (i = 0; i < CONNS; i++)
        if (r->c[i].fd != SOCK_INVALID) {
            loop_remove(w->l, r->c[i].fd);
            sock_close(r->c[i].fd);
            buf_free(&r->c[i].in);
        }
    loop_remove(w->l, r->pxp.fd);
    loop_remove(w->l, r->ssdp.fd);
    loop_remove(w->l, r->web);
    loop_remove(w->l, w->mark.fd);
    udp_close(&w->mark);
    udp_close(&r->pxp);
    udp_close(&r->ssdp);
    sock_close(r->web);
    loop_free(w->l);
}

static int pass(world *w, int ms)
{
    int n = loop_run_once(w->l, ms);
    if (w->pm != NULL)
        w->next = portmap_poll(w->pm, w->now);
    return n;
}

/* What was sent on this computer before has arrived: a datagram of our own,
 * sent after it, has come through the same queue. macOS delivers from a thread
 * of its own, at times later than any short wait. Returns how much else came. */
static int arrived(world *w)
{
    long long end = loop_now_ms() + 5000;
    int seen = 0, marks = w->mark_events;
    udp_addr self;
    udp_addr_parse(&self, "127.0.0.1", udp_local_port(&w->mark));
    send_to(&w->mark, &self, "m", 1);
    w->marks_sent++;
    while (w->marks < w->marks_sent && loop_now_ms() < end)
        seen += pass(w, 100);
    T_EQ_INT(w->marks, w->marks_sent);
    w->marks_sent = w->marks;
    return seen - (w->mark_events - marks);
}

/* Until nothing arrives any more. A connection takes a few turns that nobody
 * sees, so nothing has to come several times. */
static void settle(world *w)
{
    int quiet;
    do {
        for (quiet = 0; quiet < 4; quiet++)
            if (arrived(w) > 0)
                quiet = -1;
    } while (pass(w, w->r.silent ? 0 : 4) > 0);
}

/* Time does not move meanwhile; a slow machine has 5 real seconds. */
#define UNTIL(w, cond)                                       \
    do {                                                     \
        long long end_ = loop_now_ms() + 5000;               \
        while (!(cond) && loop_now_ms() < end_)              \
            pass((w), 1);                                    \
        T_ASSERT(cond);                                      \
    } while (0)

static void advance(world *w, uint64_t us)
{
    uint64_t to = w->now + us;
    settle(w);
    while (w->next < to) {
        if (w->next > w->now)
            w->now = w->next;
        w->next = portmap_poll(w->pm, w->now);
        settle(w);
    }
    w->now = to;
    w->next = portmap_poll(w->pm, w->now);
    settle(w);
}

static void check_up(const world *w, const char *how, const char *ip, int port)
{
    char t[16];
    T_EQ_INT(w->up, 1);
    T_EQ_STR(w->how, how);
    pmw_ip4_text(t, w->ext.ip);
    T_EQ_STR(t, ip);
    T_EQ_INT(w->ext.port, port);
}

/* ---- PCP and NAT-PMP ------------------------------------------------------ */

static void test_pcp(void)
{
    world w;
    uint8_t nonce[12];
    T_CASE("portmap: PCP maps, renews at half the lease with the same nonce and port, deletes on free");
    world_open(&w);
    w.r.pcp = 1;
    w.r.gives = 50123;
    world_start(&w);
    UNTIL(&w, w.calls > 0);
    check_up(&w, "pcp", "203.0.113.7", 50123);
    T_EQ_INT(w.r.asked, LOCAL_PORT); /* first choice */
    T_EQ_INT(w.r.asked_lifetime, 7200);
    memcpy(nonce, w.r.nonce, 12);
    settle(&w);
    advance(&w, 3599u * (uint64_t)SEC);
    T_EQ_INT(w.r.pcp_maps, 1);
    T_EQ_INT(w.r.announces, 5); /* every ten minutes: still the same router? */
    advance(&w, 2u * SEC);
    T_EQ_INT(w.r.pcp_maps, 2);
    T_EQ_INT(w.r.asked, 50123);
    T_EQ_INT(memcmp(nonce, w.r.nonce, 12), 0);
    advance(&w, 3600u * (uint64_t)SEC);
    T_EQ_INT(w.r.pcp_maps, 3);
    T_EQ_INT(w.calls, 1); /* nothing changed */
    T_EQ_INT(w.r.adds + w.r.pmp_maps, 0);
    portmap_free(w.pm);
    w.pm = NULL;
    UNTIL(&w, w.r.pcp_deletes == 1);
    T_EQ_INT(memcmp(nonce, w.r.nonce, 12), 0);
    world_close(&w);
}

static void test_pmp(void)
{
    world w;
    T_CASE("portmap: a NAT-PMP router that answers PCP with 'unsupported version'");
    world_open(&w);
    w.r.pmp = 1;
    w.r.lifetime = 1200;
    world_start(&w);
    UNTIL(&w, w.calls > 0);
    check_up(&w, "nat-pmp", "203.0.113.7", LOCAL_PORT);
    settle(&w);
    T_EQ_INT(w.r.pmp_maps, 1);
    advance(&w, 599u * SEC);
    T_EQ_INT(w.r.pmp_maps, 1);
    advance(&w, 2u * SEC); /* half of what it granted, not of what was asked for */
    T_EQ_INT(w.r.pmp_maps, 2);
    T_EQ_INT(w.calls, 1);
    portmap_free(w.pm);
    w.pm = NULL;
    UNTIL(&w, w.r.pmp_deletes == 1);
    world_close(&w);
}

static void test_all_at_once(void)
{
    world w;
    T_CASE("portmap: PCP goes before UPnP, and lost requests are sent again");
    world_open(&w);
    w.r.pcp = w.r.pmp = 1;
    w.r.upnp = 1;
    w.r.drop = 3; /* the first PCP and both NAT-PMP requests */
    world_start(&w);
    UNTIL(&w, w.r.addresses == 1);
    settle(&w);
    T_EQ_INT(w.calls, 0); /* UPnP is ready, and waits */
    T_EQ_INT(w.r.adds, 0);
    advance(&w, 250000);
    T_EQ_INT(w.calls, 1);
    check_up(&w, "pcp", "203.0.113.7", LOCAL_PORT);
    advance(&w, 10u * SEC);
    T_EQ_INT(w.r.adds, 0);
    T_EQ_INT(w.calls, 1);
    world_close(&w);
}

static void test_nobody(void)
{
    world w;
    T_CASE("portmap: a router that speaks none of them");
    world_open(&w);
    w.r.silent = 1;
    world_start(&w);
    advance(&w, 2700000);
    T_EQ_INT(w.calls, 0);
    T_EQ_INT(w.r.searches, 2 + 3 + 4 + 4);
    advance(&w, 100000);
    T_EQ_INT(w.calls, 1);
    T_EQ_INT(w.up, 0);
    T_EQ_STR(w.how, "none");
    T_ASSERT(w.next == UINT64_MAX);
    advance(&w, 86400u * (uint64_t)SEC);
    T_EQ_INT(w.calls, 1);
    T_CASE("portmap: renew searches again and reports again");
    w.r.silent = 0;
    w.r.pmp = 1;
    portmap_renew(w.pm, w.now);
    UNTIL(&w, w.calls == 2);
    check_up(&w, "nat-pmp", "203.0.113.7", LOCAL_PORT);
    portmap_renew(w.pm, w.now);
    UNTIL(&w, w.calls == 3); /* the same address */
    check_up(&w, "nat-pmp", "203.0.113.7", LOCAL_PORT);
    w.r.silent = 1;
    portmap_renew(w.pm, w.now);
    advance(&w, 3u * SEC);
    T_EQ_INT(w.calls, 4);
    T_EQ_INT(w.up, 0);
    world_close(&w);

    T_CASE("portmap: a router that refuses all of them is given up at once");
    world_open(&w);
    w.r.says_no = 1; /* NAT-PMP result 2, and PCP unsupported */
    world_start(&w);
    settle(&w);
    advance(&w, 2800000); /* UPnP has no way to say so */
    T_EQ_INT(w.calls, 1);
    T_EQ_INT(w.up, 0);
    T_EQ_INT(w.r.pmp_maps, 1); /* not asked again */
    world_close(&w);
}

static void test_loss(void)
{
    world w;
    T_CASE("portmap: a mapping that cannot be renewed is lost when it runs out, and found again");
    world_open(&w);
    w.r.pcp = 1;
    world_start(&w);
    UNTIL(&w, w.calls == 1);
    settle(&w);
    w.r.silent = 1;
    advance(&w, 7199u * (uint64_t)SEC);
    T_EQ_INT(w.calls, 1);
    advance(&w, 2u * SEC);
    T_EQ_INT(w.calls, 2);
    T_EQ_INT(w.up, 0);
    advance(&w, 60u * SEC);
    T_EQ_INT(w.r.pcp_maps, 1); /* those that a silent router got are not counted */
    w.r.silent = 0;
    advance(&w, 130u * SEC);
    T_EQ_INT(w.calls, 3);
    check_up(&w, "pcp", "203.0.113.7", LOCAL_PORT);

    T_CASE("portmap: a renewal that is refused does not end the mapping before its time");
    w.r.says_no = 1;
    advance(&w, 3700u * (uint64_t)SEC);
    T_ASSERT(w.r.pcp_maps >= 3);
    T_EQ_INT(w.calls, 3);
    w.r.says_no = 0;
    advance(&w, 3400u * (uint64_t)SEC);
    T_EQ_INT(w.calls, 3);
    advance(&w, 3600u * (uint64_t)SEC);
    T_EQ_INT(w.calls, 3);
    T_EQ_INT(w.up, 1);
    world_close(&w);
}

static void test_reboot(void)
{
    world w;
    T_CASE("portmap: PCP's epoch going back means the mapping is gone: map again");
    world_open(&w);
    w.r.pcp = 1;
    world_start(&w);
    UNTIL(&w, w.calls == 1);
    advance(&w, 300u * SEC);
    w.r.epoch0 = 0;
    w.r.epoch_at = w.now;
    w.r.gives = 50999;
    T_EQ_INT(w.r.pcp_maps, 1);
    advance(&w, 301u * SEC);
    T_EQ_INT(w.r.pcp_maps, 2);
    T_EQ_INT(w.calls, 2);
    check_up(&w, "pcp", "203.0.113.7", 50999);
    advance(&w, 1300u * SEC); /* all is well since */
    T_EQ_INT(w.r.pcp_maps, 2);
    T_CASE("portmap: a router that came back without the mapping, and gives none");
    w.r.epoch0 = 0;
    w.r.epoch_at = w.now;
    w.r.says_no = 1;
    advance(&w, 620u * SEC);
    T_EQ_INT(w.calls, 3);
    T_EQ_INT(w.up, 0);
    world_close(&w);

    T_CASE("portmap: NAT-PMP's epoch, and another external address");
    world_open(&w);
    w.r.pmp = 1;
    world_start(&w);
    UNTIL(&w, w.calls == 1);
    advance(&w, 100u * SEC);
    w.r.epoch0 = 3;
    w.r.epoch_at = w.now;
    advance(&w, 501u * SEC);
    T_EQ_INT(w.r.pmp_maps, 2);
    T_EQ_INT(w.calls, 1); /* the same as before */
    w.r.wan[3] = 8;
    advance(&w, 601u * SEC);
    T_EQ_INT(w.r.pmp_maps, 3);
    T_EQ_INT(w.calls, 2);
    check_up(&w, "nat-pmp", "203.0.113.8", LOCAL_PORT);
    world_close(&w);
}

static void test_addresses(void)
{
    static const uint8_t cgnat[4] = {100, 64, 3, 4}, none[4] = {0, 0, 0, 0};
    world w;
    T_CASE("portmap: an address behind a carrier's NAT is reported, none at all is no mapping");
    world_open(&w);
    w.r.pcp = 1;
    memcpy(w.r.wan, cgnat, 4);
    world_start(&w);
    UNTIL(&w, w.calls == 1);
    check_up(&w, "pcp", "100.64.3.4", LOCAL_PORT);
    T_EQ_INT(netif_kind(&w.ext), NETIF_CGNAT);
    world_close(&w);
    world_open(&w);
    w.r.pcp = w.r.pmp = 1;
    w.r.upnp = 1;
    memcpy(w.r.wan, none, 4);
    world_start(&w);
    advance(&w, 3u * SEC);
    T_EQ_INT(w.calls, 1);
    T_EQ_INT(w.up, 0);
    T_EQ_INT(w.r.adds, 0);
    world_close(&w);
}

/* A socket at another address of this host whose datagrams to 127.0.0.1
 * arrive, 0 if there is none. */
static int stranger(udp_sock *u)
{
    netif_addr a[32];
    udp_sock probe;
    udp_addr to;
    uint8_t in[8];
    udp_msg m;
    int i, n = netif_addrs(a, 32), ok = 0;
    long long end = loop_now_ms() + 50;
    char ip[16];
    memcpy(ip, "127.0.0.2", 10); /* not on macOS */
    for (i = 0; i < n; i++)
        if (a[i].addr.family == 4) {
            pmw_ip4_text(ip, a[i].addr.ip);
            break;
        }
    if (udp_open(u, ip, 0, 0) != 0)
        return 0;
    if (udp_open(&probe, "127.0.0.1", 0, 0) == 0) {
        udp_addr_parse(&to, "127.0.0.1", udp_local_port(&probe));
        send_to(u, &to, "x", 1);
        memset(&m, 0, sizeof m);
        m.buf = in;
        m.cap = sizeof in;
        while (!ok && loop_now_ms() < end)
            ok = udp_recv_batch(&probe, &m, 1) == 1;
        udp_close(&probe);
    }
    if (!ok)
        udp_close(u);
    return ok;
}

static void test_strangers(void)
{
    world w;
    udp_sock u;
    uint8_t a[60];
    static const char found[] = "HTTP/1.1 200 OK\r\nLOCATION: http://127.0.0.1:";
    buf b;
    T_CASE("portmap: replies with a wrong nonce or internal port are ignored");
    world_open(&w);
    w.r.pcp = w.r.bad_nonce = 1;
    world_start(&w);
    settle(&w);
    T_EQ_INT(w.r.pcp_maps, 1);
    T_EQ_INT(w.calls, 0);
    w.r.bad_nonce = 0;
    w.r.bad_port = 1;
    advance(&w, 300000);
    T_EQ_INT(w.r.pcp_maps, 2);
    T_EQ_INT(w.calls, 0);
    w.r.bad_port = 0;
    advance(&w, 500000);
    T_EQ_INT(w.calls, 1);
    T_EQ_INT(w.up, 1);
    world_close(&w);
    world_open(&w);
    w.r.pmp = w.r.bad_port = 1;
    world_start(&w);
    settle(&w);
    T_EQ_INT(w.calls, 0);
    w.r.bad_port = 0;
    advance(&w, 300000);
    T_EQ_INT(w.calls, 1);
    world_close(&w);

    T_CASE("portmap: replies from another port or address than the router's are ignored");
    world_open(&w);
    w.r.pcp = 1;
    w.r.bad_nonce = 1; /* the router's own do not count, but it has seen the nonce */
    world_start(&w);
    settle(&w);
    memset(a, 0, sizeof a);
    a[0] = 2;
    a[1] = 0x81;
    w32(a + 4, 7200);
    memcpy(a + 24, w.r.nonce, 12);
    a[36] = 17;
    w16(a + 40, LOCAL_PORT);
    w16(a + 42, 6666);
    a[54] = a[55] = 0xff;
    a[56] = 198;
    a[57] = 51;
    a[58] = 100;
    a[59] = 6;
    send_to(&w.r.ssdp, &w.r.client, a, sizeof a); /* another port */
    settle(&w);
    T_EQ_INT(w.calls, 0);
    if (stranger(&u)) {
        send_to(&u, &w.r.client, a, sizeof a);
        buf_init(&b, 256);
        buf_puts(&b, found);
        buf_put_i64(&b, w.r.web_port);
        buf_puts(&b, "/dev/root.xml\r\n\r\n");
        send_to(&u, &w.r.searcher, b.p, b.len);
        settle(&w);
        T_EQ_INT(w.calls, 0);
        T_EQ_INT(w.r.gets, 0);
        /* and the same from the router */
        send_to(&w.r.ssdp, &w.r.searcher, b.p, b.len);
        UNTIL(&w, w.r.gets == 1);
        buf_free(&b);
        udp_close(&u);
    } else {
        fprintf(stderr, "portmap: no second address here: a reply from one was not tried\n");
    }
    send_to(&w.r.pxp, &w.r.client, a, sizeof a); /* it is a good one */
    UNTIL(&w, w.calls == 1);
    check_up(&w, "pcp", "198.51.100.6", 6666);
    world_close(&w);
}

/* ---- UPnP ----------------------------------------------------------------- */

static void test_upnp(void)
{
    int framing;
    world w;
    for (framing = BY_LENGTH; framing <= BY_CLOSE; framing++) {
        T_CASE("portmap: UPnP 1, after half a second without the others");
        world_open(&w);
        w.r.upnp = 1;
        w.r.framing = framing;
        w.cfg.description = "openfsd <&> test";
        world_start(&w);
        UNTIL(&w, w.r.addresses == 1);
        settle(&w);
        T_EQ_INT(w.r.adds, 0);
        advance(&w, 499000);
        T_EQ_INT(w.r.adds, 0);
        w.now += 2000;
        UNTIL(&w, w.calls == 1);
        check_up(&w, "upnp", "203.0.113.7", LOCAL_PORT);
        T_EQ_INT(w.r.adds, 1);
        T_EQ_INT(w.r.asked_lifetime, 7200);
        T_ASSERT(strstr(w.r.add_body, "<NewPortMappingDescription>openfsd     test</NewPort") != NULL);
        T_EQ_INT(w.r.gets, 1); /* two searches, one description */
        world_close(&w);
    }

    T_CASE("portmap: UPnP is not waited for when the others refuse");
    world_open(&w);
    w.r.upnp = 1;
    w.r.says_no = 1;
    world_start(&w);
    UNTIL(&w, w.calls == 1);
    check_up(&w, "upnp", "203.0.113.7", LOCAL_PORT);

    T_CASE("portmap: UPnP is renewed from the search on, and deleted by portmap_stop");
    settle(&w);
    advance(&w, 3599u * (uint64_t)SEC);
    T_EQ_INT(w.r.adds, 1);
    w.now += 2u * SEC;
    UNTIL(&w, w.r.adds == 2);
    settle(&w);
    T_EQ_INT(w.r.gets, 2);
    T_EQ_INT(w.r.asked, LOCAL_PORT);
    T_EQ_INT(w.calls, 1);
    portmap_stop(w.pm, w.now);
    UNTIL(&w, w.next == UINT64_MAX);
    T_EQ_INT(w.r.unmaps, 1);
    T_EQ_INT(w.r.unmapped, LOCAL_PORT);
    T_EQ_INT(w.calls, 1);
    world_close(&w);

    T_CASE("portmap: portmap_stop does not wait for ever");
    world_open(&w);
    w.r.upnp = 1;
    w.r.says_no = 1;
    world_start(&w);
    UNTIL(&w, w.calls == 1);
    settle(&w);
    loop_remove(w.l, w.r.web); /* it does not answer any more */
    portmap_stop(w.pm, w.now);
    settle(&w);
    T_ASSERT(w.next <= w.now + 2u * SEC);
    advance(&w, 2u * SEC);
    T_ASSERT(w.next == UINT64_MAX);
    loop_add(w.l, w.r.web, LOOP_READ, on_web, &w.r);
    world_close(&w);
}

static void test_upnp_ports(void)
{
    world w;
    uint16_t first;
    T_CASE("portmap: an external port that is taken: another one, never below 1024");
    world_open(&w);
    w.r.upnp = 1;
    w.r.says_no = 1;
    w.r.taken = 2;
    world_start(&w);
    UNTIL(&w, w.calls == 1);
    T_EQ_INT(w.r.adds, 3);
    T_ASSERT(w.r.asked != LOCAL_PORT && w.r.asked >= 1024);
    check_up(&w, "upnp", "203.0.113.7", w.r.asked);
    T_CASE("portmap: taken when it is renewed: another one, and the old one is deleted");
    first = w.r.asked;
    settle(&w);
    w.r.taken = 1;
    w.now += 3601u * (uint64_t)SEC;
    UNTIL(&w, w.r.unmaps == 1);
    T_EQ_INT(w.r.adds, 5);
    T_EQ_INT(w.r.unmapped, first);
    T_EQ_INT(w.calls, 2);
    T_ASSERT(w.ext.port != first && w.ext.port == w.r.asked);
    world_close(&w);

    T_CASE("portmap: all of them taken");
    world_open(&w);
    w.r.upnp = 1;
    w.r.says_no = 1;
    w.r.taken = 1000;
    world_start(&w);
    UNTIL(&w, w.r.adds == 8); /* seven on the first service, and one on the other */
    advance(&w, 3u * SEC);
    T_EQ_INT(w.calls, 1);
    T_EQ_INT(w.up, 0);
    T_EQ_INT(w.r.adds, 8);
    world_close(&w);

    T_CASE("portmap: only permanent mappings (error 725)");
    world_open(&w);
    w.r.upnp = 1;
    w.r.says_no = 1;
    w.r.permanent_only = 1;
    world_start(&w);
    UNTIL(&w, w.calls == 1);
    T_EQ_INT(w.r.adds, 2);
    T_EQ_INT(w.r.asked_lifetime, 0);
    check_up(&w, "upnp", "203.0.113.7", LOCAL_PORT);
    settle(&w);
    w.now += 3601u * (uint64_t)SEC;
    UNTIL(&w, w.r.adds == 3); /* renewed all the same: it may have been reset */
    world_close(&w);

    T_CASE("portmap: UPnP 2 chooses the port itself");
    world_open(&w);
    w.r.upnp = 2;
    w.r.says_no = 1;
    w.r.gives = 60001;
    world_start(&w);
    UNTIL(&w, w.calls == 1);
    check_up(&w, "upnp", "203.0.113.7", 60001);
    T_EQ_INT(w.r.adds, 1);
    world_close(&w);
    T_CASE("portmap: UPnP 2 without AddAnyPortMapping");
    world_open(&w);
    w.r.upnp = 2;
    w.r.says_no = 1;
    w.r.no_any = 1;
    world_start(&w);
    UNTIL(&w, w.calls == 1);
    check_up(&w, "upnp", "203.0.113.7", LOCAL_PORT);
    T_EQ_INT(w.r.adds, 2);
    T_EQ_INT(w.r.addresses, 1); /* by the same service */
    world_close(&w);
}

static void test_upnp_odd(void)
{
    static const char *const garbage[] = {
        "", "<", "<root>", "not xml at all", "<service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1",
        "<service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType></service>",
        "<service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType>"
        "<controlURL>https://127.0.0.1/x</controlURL></service>",
        "<service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType>"
        "<controlURL>/a b\r\nX: y</controlURL></service>",
    };
    size_t i;
    world w;
    T_CASE("portmap: a description that takes seconds");
    world_open(&w);
    w.r.upnp = 1;
    w.r.hold_xml = 1;
    world_start(&w);
    UNTIL(&w, w.r.gets == 1);
    advance(&w, 4u * SEC);
    T_EQ_INT(w.calls, 0);
    for (i = 0; i < CONNS; i++)
        if (w.r.c[i].fd != SOCK_INVALID)
            router_describe(&w.r.c[i]);
    UNTIL(&w, w.calls == 1);
    check_up(&w, "upnp", "203.0.113.7", LOCAL_PORT);
    world_close(&w);
    T_CASE("portmap: a description that never comes");
    world_open(&w);
    w.r.upnp = 1;
    w.r.hold_xml = 1;
    world_start(&w);
    UNTIL(&w, w.r.gets == 1);
    advance(&w, 5100000);
    T_EQ_INT(w.calls, 1);
    T_EQ_INT(w.up, 0);
    world_close(&w);

    T_CASE("portmap: URLs that name another host lead to the router");
    world_open(&w);
    w.r.upnp = 1;
    w.r.says_no = 1;
    w.r.location = "http://192.0.2.99";
    w.r.control = "http://no-such-host.invalid";
    world_start(&w);
    UNTIL(&w, w.calls == 1);
    check_up(&w, "upnp", "203.0.113.7", LOCAL_PORT);
    world_close(&w);

    T_CASE("portmap: a service without an address is passed over");
    world_open(&w);
    w.r.upnp = 1;
    w.r.says_no = 1;
    w.r.ip_down = 1;
    world_start(&w);
    UNTIL(&w, w.calls == 1);
    T_EQ_INT(w.r.addresses, 2);
    check_up(&w, "upnp", "203.0.113.7", LOCAL_PORT);
    world_close(&w);

    T_CASE("portmap: descriptions that are none, or too long");
    for (i = 0; i < sizeof garbage / sizeof garbage[0] + 3; i++) {
        world_open(&w);
        w.r.upnp = 1;
        w.r.says_no = 1;
        if (i < sizeof garbage / sizeof garbage[0])
            w.r.xml = garbage[i];
        else {
            w.r.framing = (int)(i - sizeof garbage / sizeof garbage[0]);
            w.r.xml_pad = 100000;
        }
        world_start(&w);
        UNTIL(&w, w.r.gets == 1);
        advance(&w, 2800000);
        T_EQ_INT(w.calls, 1);
        T_EQ_INT(w.up, 0);
        T_EQ_INT(w.r.adds + w.r.addresses, 0);
        world_close(&w);
    }
}

/* ---- damaged replies ------------------------------------------------------ */

/* Each reply cut at every byte, and with every byte changed: nothing that
 * matters may be wrong in one that counts. `matters`: '1' for those bytes. */
static void damage(int pcp, const char *matters)
{
    static const uint8_t flips[] = {0x01, 0xff};
    size_t n = strlen(matters), i, k;
    world w;
    world_open(&w);
    w.r.pcp = pcp;
    w.r.pmp = !pcp;
    world_start(&w);
    UNTIL(&w, w.calls == 1);
    for (i = 0; i < 3 * n; i++) {
        int before, maps = w.r.pcp_maps + w.r.pmp_maps, want;
        k = i % n;
        w.r.cut = i < n ? k : 0;
        w.r.flip_at = i < n ? -1 : (int)k;
        w.r.flip = flips[i / n > 1];
        if (i == 0)
            continue; /* cut 0 is all of it */
        want = i >= n && matters[k] == '0';
        before = w.calls;
        portmap_renew(w.pm, w.now);
        UNTIL(&w, w.r.pcp_maps + w.r.pmp_maps == maps + 1);
        if (want)
            UNTIL(&w, w.calls == before + 1);
        else
            while (pass(&w, 1) > 0)
                ;
        T_EQ_INT(w.calls - before, want);
        T_EQ_INT(w.calls == before || (w.up && w.ext.port != 0), 1);
    }
    world_close(&w);
}

static void test_damage(void)
{
    T_CASE("portmap: PCP replies, damaged");
    damage(1, "1101"                 /* version, opcode, reserved, result */
              "00000000"             /* lifetime, epoch */
              "000000000000"         /* reserved */
              "111111111111"         /* nonce */
              "1000" "1100"          /* protocol; internal and external port */
              "111111111111" "0000"  /* the address: IPv4-mapped, and the IPv4 */
    );
    T_CASE("portmap: NAT-PMP replies, damaged");
    damage(0, "1111" "0000" "1100" "0000");
}

/* ---- the formats ---------------------------------------------------------- */

static void test_requests(void)
{
    static const uint8_t nonce[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    static const uint8_t pcp[60] = {2, 1, 0, 0, 0, 0, 0x1c, 0x20, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff,
                                    192, 168, 1, 5, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 17, 0, 0, 0,
                                    0xa1, 0x12, 0xc3, 0x50, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff,
                                    203, 0, 113, 7};
    static const uint8_t pmp[12] = {0, 1, 0, 0, 0xa1, 0x12, 0xc3, 0x50, 0, 0, 0x1c, 0x20};
    uint8_t out[PMW_REQUEST_MAX];
    udp_addr self, want;
    pmw_service s;
    static const pmw_arg arg = {"NewExternalPort", "5"};
    buf b;
    T_CASE("portmap: requests as RFC 6887 and RFC 6886 have them");
    udp_addr_parse(&self, "192.168.1.5", 0);
    udp_addr_parse(&want, "203.0.113.7", 50000);
    T_EQ_INT(pmw_pcp_map(out, &self, nonce, 41234, &want, 7200), 60);
    T_EQ_INT(memcmp(out, pcp, 60), 0);
    T_EQ_INT(pmw_pmp_map(out, 41234, 50000, 7200), 12);
    T_EQ_INT(memcmp(out, pmp, 12), 0);
    T_EQ_INT(pmw_pmp_address(out), 2);
    T_EQ_INT(out[0] | out[1], 0);
    T_EQ_INT(pmw_pcp_announce(out, &self), 24);
    T_EQ_INT(memcmp(out + 8, pcp + 8, 16), 0);
    T_EQ_INT(out[0] == 2 && out[1] == 0 && out[7] == 0, 1);

    T_CASE("portmap: a UPnP call");
    s.type = PMW_WANPPP1;
    s.control.port = 5000;
    memcpy(s.control.path, "/ctl", 5);
    buf_init(&b, 4096);
    pmw_call(&b, self.ip, &s, "DeletePortMapping", &arg, 1);
    T_EQ_INT(b.err, 0);
    T_EQ_SLICE(buf_slice(&b),
               "POST /ctl HTTP/1.1\r\nHost: 192.168.1.5:5000\r\nContent-Type: text/xml; charset=\"utf-8\"\r\n"
               "SOAPAction: \"urn:schemas-upnp-org:service:WANPPPConnection:1#DeletePortMapping\"\r\n"
               "Connection: close\r\nContent-Length: 316\r\n\r\n"
               "<?xml version=\"1.0\"?>\r\n<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
               "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:DeletePortMapping "
               "xmlns:u=\"urn:schemas-upnp-org:service:WANPPPConnection:1\"><NewExternalPort>5</NewExternalPort>"
               "</u:DeletePortMapping></s:Body></s:Envelope>\r\n");
    buf_free(&b);
}

static void url_is(const char *base, const char *url, int port, const char *path)
{
    pmw_url b, u;
    T_EQ_INT(pmw_url_parse(&b, slice_cstr(base)), 0);
    if (port < 0) {
        T_EQ_INT(pmw_url_resolve(&u, &b, slice_cstr(url)), -1);
        return;
    }
    T_EQ_INT(pmw_url_resolve(&u, &b, slice_cstr(url)), 0);
    T_EQ_INT(u.port, port);
    T_EQ_STR(u.path, path);
}

static void test_urls(void)
{
    static const char base[] = "http://10.0.0.1:5000/a/b.xml?q=/x";
    char longer[PMW_PATH_MAX + 20];
    pmw_url u;
    T_CASE("portmap: URLs");
    url_is(base, "/ctl", 5000, "/ctl");
    url_is(base, "ctl", 5000, "/a/ctl");
    url_is(base, "?x", 5000, "/a/?x");
    url_is(base, " HTTP://Other/ctl#top ", 80, "/ctl");
    url_is(base, "http://other", 80, "/");
    url_is(base, "http://other:81?x=1&amp;y=2", 81, "/?x=1&y=2");
    url_is(base, "http://other:/x", 80, "/x");
    url_is(base, "//other:82/x", 82, "/x");
    url_is(base, "http://[fe80::1]:83/x", 83, "/x");
    url_is(base, "", -1, NULL);
    url_is(base, "https://other/x", -1, NULL);
    url_is(base, "http://", -1, NULL);
    url_is(base, "http://:80/x", -1, NULL);
    url_is(base, "http://other:0/x", -1, NULL);
    url_is(base, "http://other:65536/x", -1, NULL);
    url_is(base, "http://other:80x/x", -1, NULL);
    url_is(base, "http://[fe80::1/x", -1, NULL);
    url_is(base, "/a b", -1, NULL);
    url_is(base, "/a\r\nHost: x", -1, NULL);
    T_EQ_INT(pmw_url_parse(&u, slice_cstr("/x")), -1);
    memset(longer, 'a', sizeof longer);
    longer[0] = '/';
    longer[PMW_PATH_MAX - 1] = '\0';
    url_is(base, longer, 5000, longer);
    longer[PMW_PATH_MAX - 1] = 'a';
    longer[PMW_PATH_MAX] = '\0';
    url_is(base, longer, -1, NULL);
}

/* Feed a response in pieces of `step` bytes, then close. The body, or "!". */
static void http_is(const char *text, size_t step, int status, const char *body)
{
    pmw_http h;
    size_t n = strlen(text), i, k;
    int r = 0;
    pmw_http_init(&h);
    for (i = 0; i < n && r == 0; i += k) {
        k = n - i < step ? n - i : step;
        buf_put(&h.in, text + i, k);
        r = pmw_http_step(&h, 0);
    }
    if (r == 0)
        r = pmw_http_step(&h, 1);
    T_EQ_INT(r, body != NULL ? 1 : -1);
    if (r == 1 && body != NULL) {
        T_EQ_INT(h.status, status);
        T_EQ_SLICE(h.body, body);
    }
    pmw_http_free(&h);
}

static void test_http(void)
{
    size_t step;
    T_CASE("portmap: HTTP responses, whole and in pieces");
    for (step = 1; step < 100; step = step * 3 + 1) {
        http_is("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello, more", step, 200, "hello");
        http_is("HTTP/1.0 200 OK\r\n\r\nhello", step, 200, "hello");
        http_is("HTTP/1.1 500 Internal\nserver: x\n\nno", step, 500, "no");
        http_is("HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n", step, 200, "");
        http_is("HTTP/1.1 200\r\nContent-Length: 50\r\n\r\nshort", step, 200, "short");
        http_is("HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\ncontent-length: 2\r\n\r\nhi", step, 200, "hi");
        http_is("HTTP/1.1 200 OK\r\nTransfer-Encoding: Chunked\r\n\r\n"
                "4;x=y\r\nab\r\n\r\n00a\r\n0123456789\r\n0\r\nT: x\r\n\r\n",
                step, 200, "ab\r\n0123456789");
        http_is("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhel", step, 200, "hel");
        http_is("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\nhello", step, 0, NULL);
        http_is("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nfffffffffffffffff\r\nhello", step, 0, NULL);
        http_is("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n10001\r\nhello", step, 0, NULL);
        http_is("HTTP/1.1 200 OK\r\nContent-Length: 65537\r\n\r\nhello", step, 0, NULL);
        http_is("HTTP/1.1 200 OK\r\nContent-Length: -1\r\n\r\nhello", step, 0, NULL);
        http_is("HTTP/2 200\r\n\r\nhello", step, 0, NULL);
        http_is("hello", step, 0, NULL);
        http_is("", step, 0, NULL);
    }
}

static void test_xml(void)
{
    pmw_url from;
    pmw_service s[3];
    router r;
    buf b;
    slice t;
    udp_addr a;
    T_CASE("portmap: device descriptions");
    pmw_url_parse(&from, slice_cstr("http://10.0.0.1:5000/dev/root.xml"));
    memset(&r, 0, sizeof r);
    r.upnp = 2;
    buf_init(&b, 8192);
    put_description(&r, &b);
    T_EQ_INT(pmw_services(buf_slice(&b), &from, s, 3), 2);
    T_EQ_INT(s[0].type, PMW_WANIP2); /* the better one, though it comes second */
    T_EQ_INT(s[0].control.port, 5000);
    T_EQ_STR(s[0].control.path, "/dev/ctl/ip?a=1&b=2");
    T_EQ_INT(s[1].type, PMW_WANPPP1);
    T_EQ_STR(s[1].control.path, "/ctl/ppp");
    T_EQ_INT(pmw_services(buf_slice(&b), &from, s, 1), 1);
    T_EQ_INT(s[0].type, PMW_WANIP2);
    T_EQ_INT(pmw_services(buf_slice(&b), &from, s, 0), 0);
    buf_reset(&b);
    buf_puts(&b, "<root><URLBase>http://10.0.0.1:81/base/</URLBase>");
    put_service(&b, "WANIPConnection:1", "x");
    buf_puts(&b, "<d:service xmlns:d='>'>"
                 "<d:serviceType> urn:schemas-upnp-org:service:WANIPConnection:1\n</d:serviceType>"
                 "<d:controlURL>/y</d:controlURL></d:service>");
    T_EQ_INT(pmw_services(buf_slice(&b), &from, s, 3), 2);
    T_EQ_INT(s[0].control.port, 81);
    T_EQ_STR(s[0].control.path, "/base/x");
    T_EQ_STR(s[1].control.path, "/y");
    buf_free(&b);

    T_CASE("portmap: a PCP router's refusals of NAT-PMP, and the other way round");
    {
        static const uint8_t v2[2][24] = {{2, 0x80, 0, 1}, {2, 0x81, 0, 1}}, v0[8] = {0, 0x81, 0, 1};
        pmw_reply p;
        T_EQ_INT(pmw_reply_parse(&p, v2[0], 24), PMW_PMP_NOT_SPOKEN);
        T_EQ_INT(pmw_reply_parse(&p, v2[1], 24), PMW_PMP_NOT_SPOKEN);
        T_EQ_INT(pmw_reply_parse(&p, v0, 8), PMW_PCP_NOT_SPOKEN);
    }

    T_CASE("portmap: SOAP replies");
    T_EQ_INT(pmw_call_result(200, slice_cstr("<a><u:FooResponse/></a>"), "Foo"), 0);
    T_EQ_INT(pmw_call_result(200, slice_cstr("<a><u:FooResponse></a>"), "Fo"), -1);
    T_EQ_INT(pmw_call_result(500, slice_cstr("<a><u:FooResponse></a>"), "Foo"), -1);
    T_EQ_INT(pmw_call_result(500, slice_cstr("<e:errorCode> 718 </e:errorCode>"), "Foo"), 718);
    T_EQ_INT(pmw_call_result(200, slice_cstr("<errorCode>x</errorCode>"), "Foo"), -1);
    T_EQ_INT(pmw_xml_text(slice_cstr("<x:A>\n 1.2.3.4 </x:A>"), "A", &t), 0);
    T_EQ_SLICE(t, "1.2.3.4");
    T_EQ_INT(pmw_ip4_parse(&a, t), 0);
    T_EQ_INT(pmw_ip4_parse(&a, slice_cstr("0.0.0.0")), -1);
    T_EQ_INT(pmw_ip4_parse(&a, slice_cstr("")), -1);
    T_EQ_INT(pmw_ip4_parse(&a, slice_cstr("1.2.3")), -1);
    T_EQ_INT(pmw_ip4_parse(&a, slice_cstr("::1")), -1);
    T_EQ_INT(pmw_ip4_parse(&a, slice_cstr("255.255.255.2555")), -1);
}

/* Every parser on one input. It is in memory of exactly its size, so that
 * ASan sees a byte read past it. */
static void parse_all(const char *text, size_t n)
{
    char *p = malloc(n ? n : 1);
    slice s, t;
    pmw_url from, u;
    pmw_service sv[2];
    pmw_reply rep;
    pmw_http h;
    int i, k;
    if (p == NULL)
        return;
    memcpy(p, text, n);
    s = slice_make(p, n);
    memset(&from, 0, sizeof from);
    from.port = 80;
    from.path[0] = '/';
    (void)pmw_reply_parse(&rep, (const uint8_t *)p, n);
    if (pmw_search_location(s, &t) == 0)
        T_ASSERT(t.p >= p && t.p + t.n <= p + n && t.n > 0);
    if (pmw_url_resolve(&u, &from, s) == 0)
        T_ASSERT(u.port != 0 && strlen(u.path) < sizeof u.path);
    k = pmw_services(s, &from, sv, 2);
    T_ASSERT(k >= 0 && k <= 2);
    for (i = 0; i < k; i++)
        T_ASSERT(sv[i].control.port != 0 && sv[i].control.path[0] == '/' &&
                 strpbrk(sv[i].control.path, " \r\n") == NULL);
    (void)pmw_call_result(200, s, "AddPortMapping");
    pmw_http_init(&h);
    buf_put(&h.in, p, n);
    if (pmw_http_step(&h, 0) == 1 || pmw_http_step(&h, 1) == 1)
        T_ASSERT(h.body.p >= h.in.p && h.body.p + h.body.n <= h.in.p + h.in.len);
    pmw_http_free(&h);
    free(p);
}

static void test_fuzz(void)
{
    static const char flips[] = {0x01, 0x20, 0x0f, (char)0x80, (char)0xff};
    static const char *const texts[] = {
        "HTTP/1.1 200 OK\r\nST: urn:x\r\nLOCATION: http://10.0.0.1:5000/root.xml\r\n\r\n",
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4;x\r\nabcd\r\n0a\r\n0123456789\r\n0\r\n\r\n",
        "HTTP/1.1 500 No\r\nContent-Length: 40\r\n\r\n<a:errorCode a='x' b=\"y\">718</a:errorCode>",
        "<s:Body><u:AddPortMappingResponse xmlns:u=\"urn:x\"></u:AddPortMappingResponse></s:Body>",
        "http://10.0.0.1:5000/a/b?c=1&amp;d=2",
    };
    static const uint8_t pcp[60] = {2, 0x81, 0, 0, 0, 0, 0x1c, 0x20, 0, 0, 1, 0, [36] = 17, [40] = 0xa1, 0x12,
                                    0xa1, 0x12, [54] = 0xff, 0xff, 203, 0, 113, 7};
    static const uint8_t pmp[16] = {0, 0x81, 0, 0, 0, 0, 1, 0, 0xa1, 0x12, 0xa1, 0x12, 0, 0, 0x1c, 0x20};
    router r;
    buf b;
    size_t i, at, k;
    T_CASE("portmap: every parser on cut and changed input");
    buf_init(&b, 8192);
    for (i = 0; i < sizeof texts / sizeof texts[0] + 3; i++) {
        size_t nt = sizeof texts / sizeof texts[0];
        buf_reset(&b);
        if (i < nt) {
            buf_puts(&b, texts[i]);
        } else if (i == nt) {
            memset(&r, 0, sizeof r);
            r.upnp = 1;
            put_description(&r, &b);
        } else {
            buf_put(&b, i == nt + 1 ? pcp : pmp, i == nt + 1 ? sizeof pcp : sizeof pmp);
        }
        for (at = 0; at <= b.len; at++)
            parse_all(b.p, at);
        for (at = 0; at < b.len; at++)
            for (k = 0; k < sizeof flips; k++) {
                b.p[at] = (char)(b.p[at] ^ flips[k]);
                parse_all(b.p, b.len);
                b.p[at] = (char)(b.p[at] ^ flips[k]);
            }
    }
    buf_free(&b);
}

/* ---- this host's addresses ------------------------------------------------ */

static void test_netif(void)
{
    static const struct {
        const char *ip;
        unsigned kind;
    } kinds[] = {{"8.8.8.8", NETIF_GLOBAL}, {"10.1.2.3", NETIF_PRIVATE}, {"172.15.0.1", NETIF_GLOBAL},
                 {"172.31.9.9", NETIF_PRIVATE}, {"192.168.0.1", NETIF_PRIVATE}, {"192.0.0.2", NETIF_PRIVATE},
                 {"100.63.0.1", NETIF_GLOBAL}, {"100.127.0.1", NETIF_CGNAT}, {"100.128.0.1", NETIF_GLOBAL},
                 {"169.254.1.1", 0}, {"127.0.0.1", 0}, {"0.0.0.0", 0}, {"224.0.0.1", 0}, {"255.255.255.255", 0},
                 {"2001:db8::1", NETIF_GLOBAL}, {"fd00::1", NETIF_PRIVATE}, {"fe80::1", 0}, {"::1", 0}, {"::", 0},
                 {"ff02::1", 0}};
    netif_addr a[64], one[1];
    udp_addr gw, self, src;
    size_t k;
    int i, j, n;
    T_CASE("netif: kinds of addresses");
    for (k = 0; k < sizeof kinds / sizeof kinds[0]; k++) {
        T_EQ_INT(udp_addr_parse(&src, kinds[k].ip, 0), 0);
        if (netif_kind(&src) != kinds[k].kind)
            t_fail(__FILE__, __LINE__, "%s is %u", kinds[k].ip, netif_kind(&src));
    }
    T_CASE("netif: this host's addresses");
    n = netif_addrs(a, 64);
    T_ASSERT(n >= 0 && n <= 64);
    for (i = 0; i < n; i++) {
        T_ASSERT((a[i].flags & 7u) == netif_kind(&a[i].addr) && a[i].addr.port == 0);
        for (j = 0; j < i; j++)
            T_ASSERT(memcmp(&a[i].addr, &a[j].addr, sizeof a[i].addr) != 0);
    }
    if (n > 0 && netif_source(4, &src) == 0) {
        T_EQ_INT(memcmp(src.ip, a[0].addr.ip, 16), 0); /* the default route's is first */
        T_EQ_INT(netif_addrs(one, 1), 1);
        T_EQ_INT(memcmp(src.ip, one[0].addr.ip, 16), 0);
    }
    if (netif_gateway4(&gw, &self) == 0) {
        T_ASSERT(gw.family == 4 && self.family == 4 && netif_kind(&gw) != 0 && netif_kind(&self) != 0);
        T_ASSERT(memcmp(gw.ip, self.ip, 4) != 0);
    }
}

void suite_portmap(void)
{
    test_netif();
    test_requests();
    test_urls();
    test_http();
    test_xml();
    test_fuzz();
    test_pcp();
    test_pmp();
    test_all_at_once();
    test_nobody();
    test_loss();
    test_reboot();
    test_addresses();
    test_strangers();
    test_upnp();
    test_upnp_ports();
    test_upnp_odd();
    test_damage();
}
