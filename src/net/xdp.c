/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* AF_XDP fast path for UDP sockets (see udp.h, udp_xdp_attach).
 *
 * Built only with `make XDP=1` on Linux (OPENFSD_XDP, libxdp and libbpf);
 * elsewhere the functions below are stubs that report "unavailable".
 *
 * Per interface, one tiny XDP program (written out as BPF instructions
 * below, so the build needs no BPF compiler) and one XSKMAP: an IPv4 UDP
 * datagram without IP options or fragmentation, addressed to the socket's
 * port, goes to the AF_XDP socket registered for the queue it arrived on;
 * everything else, and everything on a queue without a socket, continues
 * into the kernel (XDP_PASS). Each udp_sock owns one AF_XDP socket on one
 * queue with its own UMEM: the first half of the frames receive, the
 * second half transmit.
 *
 * Receiving copies each payload into the caller's buffer and returns the
 * frame to the fill ring. Sending writes Ethernet, IPv4 and UDP headers
 * (both checksums computed here: frames sent this way get no offload) in
 * front of the payload. The destination MAC is the source MAC of the
 * latest frame received from that IPv4 address, and the source address and
 * MAC are what that frame was sent to, so replies leave the way requests
 * came in (in practice the next hop is the router). Unknown destinations go
 * through the kernel socket.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "net/udp_xdp.h"

#if defined(__linux__) && defined(OPENFSD_XDP)

#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <linux/bpf.h>
#include <linux/if_link.h>
#include <linux/if_xdp.h>
#include <xdp/xsk.h>

#include "core/log.h"
#include "text/common.h"

/* glibc 2.43+ makes these C23 const-preserving _Generic macros once
 * _GNU_SOURCE is defined, which clang refuses under -std=c99 -Wpedantic:
 * call the functions. */
#ifdef __GLIBC__
#undef memchr
#undef strchr
#undef strrchr
#undef strpbrk
#undef strstr
#endif

#define NUM_FRAMES 8192u /* 16 MiB of frames per socket */
#define FRAME_SIZE 2048u
#define RX_FRAMES (NUM_FRAMES / 2u)
#define RING 4096u
#define NEIGH_SLOTS 4096u
#define HDR_LEN 42u /* Ethernet 14 + IPv4 20 + UDP 8 */
#define MAX_IFACES 8

typedef struct {
    uint32_t ip;         /* peer IPv4, network order; 0 = empty */
    uint32_t local_ip;   /* the address the peer sent to */
    uint8_t mac[6];      /* next hop towards the peer */
    uint8_t local_mac[6];
} neigh;

typedef struct {
    int ifindex, link_fd, prog_fd, map_fd, refs, native;
    uint16_t port;
} iface;

typedef struct {
    struct xsk_umem *umem;
    struct xsk_socket *xsk;
    struct xsk_ring_prod fq, tx;
    struct xsk_ring_cons cq, rx;
    uint8_t *area;
    uint64_t txfree[NUM_FRAMES - RX_FRAMES];
    uint32_t ntxfree;
    uint32_t outstanding; /* TX frames handed to the kernel, not yet completed */
    iface *ifc;
    uint16_t port;
    uint16_t ip_id;
    uint64_t nrx, ntx;
    unsigned calls;
    neigh nb[NEIGH_SLOTS];
} xdp_path;

/* The interface table is shared by every socket in the process (loop
 * threads may attach concurrently). */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static iface g_if[MAX_IFACES];

static void lock(void) { pthread_mutex_lock(&g_lock); }
static void unlock(void) { pthread_mutex_unlock(&g_lock); }

/* ---- the XDP program ------------------------------------------------------ */

#define I(c, d, s, o, i) {(uint8_t)(c), (uint8_t)(d), (uint8_t)(s), (int16_t)(o), (int32_t)(i)}

typedef struct {
    uint8_t code, dst, src;
    int16_t off;
    int32_t imm;
} insn_spec;

static int load_program(int map_fd, uint16_t port)
{
    /* Jumps count instructions after the jump: to "pass" (instruction P)
     * from instruction i the offset is P - (i + 1). */
#define P 26
    const uint16_t port_be = (uint16_t)((port >> 8) | ((port & 0xffu) << 8)); /* as a u16 load sees it on x86 */
    const insn_spec spec[] = {
        I(BPF_ALU64 | BPF_MOV | BPF_X, 6, 1, 0, 0),         /* 0: r6 = ctx */
        I(BPF_LDX | BPF_MEM | BPF_W, 2, 6, 0, 0),           /* 1: r2 = data */
        I(BPF_LDX | BPF_MEM | BPF_W, 3, 6, 4, 0),           /* 2: r3 = data_end */
        I(BPF_ALU64 | BPF_MOV | BPF_X, 4, 2, 0, 0),         /* 3: r4 = data */
        I(BPF_ALU64 | BPF_ADD | BPF_K, 4, 0, 0, 42),        /* 4: r4 += 42 */
        I(BPF_JMP | BPF_JGT | BPF_X, 4, 3, P - 6, 0),       /* 5: shorter than the headers: pass */
        I(BPF_ALU64 | BPF_MOV | BPF_X, 4, 2, 0, 0),         /* 6: r4 = data */
        I(BPF_ALU64 | BPF_ADD | BPF_K, 4, 0, 0, 1243),      /* 7: r4 += 42 + 1200 + 1 */
        I(BPF_JMP | BPF_JLE | BPF_X, 4, 3, P - 9, 0),       /* 8: longer than any v2 packet (GSO): pass */
        I(BPF_LDX | BPF_MEM | BPF_H, 5, 2, 12, 0),          /* 9: ethertype */
        I(BPF_JMP | BPF_JNE | BPF_K, 5, 0, P - 11, 0x0008), /* 10: not IPv4: pass */
        I(BPF_LDX | BPF_MEM | BPF_B, 5, 2, 14, 0),          /* 11: version, header length */
        I(BPF_JMP | BPF_JNE | BPF_K, 5, 0, P - 13, 0x45),   /* 12: options: pass */
        I(BPF_LDX | BPF_MEM | BPF_B, 5, 2, 23, 0),          /* 13: protocol */
        I(BPF_JMP | BPF_JNE | BPF_K, 5, 0, P - 15, 17),     /* 14: not UDP: pass */
        I(BPF_LDX | BPF_MEM | BPF_H, 5, 2, 20, 0),          /* 15: flags, fragment offset */
        I(BPF_ALU64 | BPF_AND | BPF_K, 5, 0, 0, 0xff3f),    /* 16: MF and offset bits */
        I(BPF_JMP | BPF_JNE | BPF_K, 5, 0, P - 18, 0),      /* 17: fragment: pass */
        I(BPF_LDX | BPF_MEM | BPF_H, 5, 2, 36, 0),          /* 18: destination port */
        I(BPF_JMP | BPF_JNE | BPF_K, 5, 0, P - 20, port_be), /* 19: other port: pass */
        I(BPF_LDX | BPF_MEM | BPF_W, 2, 6, 16, 0),          /* 20: r2 = rx_queue_index */
        I(BPF_LD | BPF_DW | BPF_IMM, 1, BPF_PSEUDO_MAP_FD, 0, map_fd), /* 21-22: r1 = map */
        I(0, 0, 0, 0, 0),
        I(BPF_ALU64 | BPF_MOV | BPF_K, 3, 0, 0, XDP_PASS),  /* 23: no socket on this queue: pass */
        I(BPF_JMP | BPF_CALL, 0, 0, 0, BPF_FUNC_redirect_map), /* 24 */
        I(BPF_JMP | BPF_EXIT, 0, 0, 0, 0),                  /* 25 */
        I(BPF_ALU64 | BPF_MOV | BPF_K, 0, 0, 0, XDP_PASS),  /* 26 = P: pass */
        I(BPF_JMP | BPF_EXIT, 0, 0, 0, 0),                  /* 27 */
    };
#undef P
    struct bpf_insn insns[sizeof spec / sizeof spec[0]];
    struct bpf_prog_load_opts opts;
    size_t i, n = sizeof spec / sizeof spec[0];
    memset(insns, 0, sizeof insns);
    for (i = 0; i < n; i++) {
        insns[i].code = spec[i].code;
        insns[i].dst_reg = (uint8_t)(spec[i].dst & 0xfu);
        insns[i].src_reg = (uint8_t)(spec[i].src & 0xfu);
        insns[i].off = spec[i].off;
        insns[i].imm = spec[i].imm;
    }
    memset(&opts, 0, sizeof opts);
    opts.sz = sizeof opts;
    return bpf_prog_load(BPF_PROG_TYPE_XDP, "openfsd_udp", "MIT", insns, n, &opts);
}

/* The program and map for ifindex, attached on first use. NULL on failure. */
static iface *iface_get(int ifindex, uint16_t port, int generic)
{
    iface *f = NULL;
    struct bpf_link_create_opts lo;
    int i;
    for (i = 0; i < MAX_IFACES; i++)
        if (g_if[i].refs > 0 && g_if[i].ifindex == ifindex) {
            if (g_if[i].port != port) {
                log_warn(TE(common_xdp_log_port_taken), (unsigned)g_if[i].port);
                return NULL;
            }
            g_if[i].refs++;
            return &g_if[i];
        }
    for (i = 0; i < MAX_IFACES && f == NULL; i++)
        if (g_if[i].refs == 0)
            f = &g_if[i];
    if (f == NULL)
        return NULL;
    memset(f, 0, sizeof *f);
    f->link_fd = f->prog_fd = -1;
    f->map_fd = bpf_map_create(BPF_MAP_TYPE_XSKMAP, "openfsd_xsks", 4, 4, 64, NULL);
    if (f->map_fd < 0) {
        log_warn(TE(common_xdp_log_no_socket_map), errno);
        return NULL;
    }
    f->prog_fd = load_program(f->map_fd, port);
    if (f->prog_fd < 0) {
        log_warn(TE(common_xdp_log_program_refused), errno);
        close(f->map_fd);
        return NULL;
    }
    /* Native (driver) mode first, then generic. */
    memset(&lo, 0, sizeof lo);
    lo.sz = sizeof lo;
    f->link_fd = -1;
    if (!generic) {
        lo.flags = XDP_FLAGS_DRV_MODE;
        f->link_fd = bpf_link_create(f->prog_fd, ifindex, BPF_XDP, &lo);
    }
    f->native = f->link_fd >= 0;
    if (f->link_fd < 0) {
        lo.flags = XDP_FLAGS_SKB_MODE;
        f->link_fd = bpf_link_create(f->prog_fd, ifindex, BPF_XDP, &lo);
    }
    if (f->link_fd < 0) {
        log_warn(TE(common_xdp_log_cannot_attach), errno);
        close(f->prog_fd);
        close(f->map_fd);
        return NULL;
    }
    f->ifindex = ifindex;
    f->port = port;
    f->refs = 1;
    return f;
}

static void iface_put(iface *f)
{
    if (f == NULL || --f->refs > 0)
        return;
    close(f->link_fd); /* detaches the program */
    close(f->prog_fd);
    close(f->map_fd);
    memset(f, 0, sizeof *f);
}

/* ---- attach / detach ------------------------------------------------------ */

static void path_free(xdp_path *x)
{
    if (x->xsk != NULL)
        xsk_socket__delete(x->xsk);
    if (x->umem != NULL)
        (void)xsk_umem__delete(x->umem);
    free(x->area);
    free(x);
}

int udp_xdp_attach(udp_sock *u, const char *ifname, unsigned queue, unsigned flags)
{
    struct sockaddr_storage ss;
    socklen_t sl = sizeof ss;
    struct xsk_umem_config uc;
    struct xsk_socket_config sc;
    xdp_path *x;
    uint32_t idx, i;
    int ifindex, rc, zc;
    uint16_t port;
    if (u->xdp != NULL || ifname == NULL || getsockname(u->fd, (struct sockaddr *)&ss, &sl) != 0)
        return -1;
    if (ss.ss_family == AF_INET6) {
        /* "::" has IPv4's datagrams too, and those go this way; IPv6's stay with the kernel. */
        const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)&ss;
        int only6 = 1;
        socklen_t ol = sizeof only6;
        if (!IN6_IS_ADDR_UNSPECIFIED(&s6->sin6_addr) ||
            getsockopt(u->fd, IPPROTO_IPV6, IPV6_V6ONLY, &only6, &ol) != 0 || only6)
            return -1;
        port = ntohs(s6->sin6_port);
    } else {
        port = ntohs(((struct sockaddr_in *)&ss)->sin_port);
    }
    ifindex = (int)if_nametoindex(ifname);
    if (ifindex == 0) {
        log_warn(TE(common_xdp_log_no_interface), ifname);
        return -1;
    }
    x = calloc(1, sizeof *x);
    if (x == NULL)
        return -1;
    x->port = port;
    if (posix_memalign((void **)&x->area, (size_t)getpagesize(), (size_t)NUM_FRAMES * FRAME_SIZE) != 0) {
        free(x);
        return -1;
    }
    memset(&uc, 0, sizeof uc);
    uc.fill_size = RING;
    uc.comp_size = RING;
    uc.frame_size = FRAME_SIZE;
    rc = xsk_umem__create(&x->umem, x->area, (uint64_t)NUM_FRAMES * FRAME_SIZE, &x->fq, &x->cq, &uc);
    if (rc != 0) {
        log_warn(TE(common_xdp_log_no_frame_area), -rc);
        x->umem = NULL;
        path_free(x);
        return -1;
    }
    lock();
    x->ifc = iface_get(ifindex, port, (flags & UDP_XDP_GENERIC) != 0);
    unlock();
    if (x->ifc == NULL) {
        path_free(x);
        return -1;
    }
    memset(&sc, 0, sizeof sc);
    sc.rx_size = RING;
    sc.tx_size = RING;
    sc.libxdp_flags = XSK_LIBXDP_FLAGS__INHIBIT_PROG_LOAD;
    zc = 0;
    rc = -1;
    if (x->ifc->native && !(flags & UDP_XDP_COPY)) {
        zc = 1;
        sc.bind_flags = XDP_USE_NEED_WAKEUP | XDP_ZEROCOPY;
        rc = xsk_socket__create(&x->xsk, ifname, queue, x->umem, &x->rx, &x->tx, &sc);
    }
    if (rc != 0) {
        zc = 0;
        sc.bind_flags = XDP_USE_NEED_WAKEUP | XDP_COPY;
        rc = xsk_socket__create(&x->xsk, ifname, queue, x->umem, &x->rx, &x->tx, &sc);
    }
    if (rc != 0 || xsk_socket__update_xskmap(x->xsk, x->ifc->map_fd) != 0) {
        log_warn(TE(common_xdp_log_bind_failed), ifname, queue, rc < 0 ? -rc : rc);
        if (rc != 0)
            x->xsk = NULL;
        lock();
        iface_put(x->ifc);
        unlock();
        path_free(x);
        return -1;
    }
    /* Receive frames into the fill ring; transmit frames on the free list. */
    if (xsk_ring_prod__reserve(&x->fq, RX_FRAMES, &idx) != RX_FRAMES) {
        lock();
        iface_put(x->ifc);
        unlock();
        path_free(x);
        return -1;
    }
    for (i = 0; i < RX_FRAMES; i++)
        *xsk_ring_prod__fill_addr(&x->fq, idx + i) = (uint64_t)i * FRAME_SIZE;
    xsk_ring_prod__submit(&x->fq, RX_FRAMES);
    for (i = 0; i < NUM_FRAMES - RX_FRAMES; i++)
        x->txfree[i] = (uint64_t)(RX_FRAMES + i) * FRAME_SIZE;
    x->ntxfree = NUM_FRAMES - RX_FRAMES;
    u->xdp = x;
    u->feat |= UDP_FEAT_XDP | (x->ifc->native ? UDP_FEAT_XDP_NATIVE : 0u) | (zc ? UDP_FEAT_XDP_ZEROCOPY : 0u);
    log_info(TE(common_xdp_log_attached), ifname, queue, (unsigned)port,
             x->ifc->native ? TE(common_xdp_log_mode_native) : TE(common_xdp_log_mode_generic),
             zc ? TE(common_xdp_log_zero_copy) : TE(common_xdp_log_copy));
    return 0;
}

void udp_xdp_detach(udp_sock *u)
{
    xdp_path *x = u->xdp;
    if (x == NULL)
        return;
    u->xdp = NULL;
    u->feat &= ~(UDP_FEAT_XDP | UDP_FEAT_XDP_NATIVE | UDP_FEAT_XDP_ZEROCOPY);
    {
        struct xdp_statistics st;
        socklen_t sl = sizeof st;
        memset(&st, 0, sizeof st);
        if (getsockopt(xsk_socket__fd(x->xsk), SOL_XDP, XDP_STATISTICS, &st, &sl) == 0)
            log_info(TE(common_xdp_log_totals),
                     (unsigned long long)x->nrx, (unsigned long long)x->ntx, (unsigned long long)st.rx_dropped,
                     (unsigned long long)st.rx_ring_full, (unsigned long long)st.rx_fill_ring_empty_descs,
                     (unsigned long long)st.rx_invalid_descs, (unsigned long long)st.tx_invalid_descs);
    }
    xsk_socket__delete(x->xsk);
    x->xsk = NULL;
    lock();
    iface_put(x->ifc);
    unlock();
    path_free(x);
}

sock_t udp_xdp_fd(const udp_sock *u)
{
    const xdp_path *x = u->xdp;
    return x != NULL ? xsk_socket__fd(x->xsk) : SOCK_INVALID;
}

void udp_xdp_counts(const udp_sock *u, uint64_t *rx, uint64_t *tx)
{
    const xdp_path *x = u->xdp;
    *rx = x != NULL ? x->nrx : 0;
    *tx = x != NULL ? x->ntx : 0;
}

/* ---- headers and checksums ------------------------------------------------- */

static uint32_t sum16(const uint8_t *p, size_t n, uint32_t s)
{
    size_t i;
    for (i = 0; i + 1 < n; i += 2)
        s += (uint32_t)p[i] << 8 | p[i + 1];
    if (n & 1u)
        s += (uint32_t)p[n - 1] << 8;
    return s;
}

static uint16_t fold(uint32_t s)
{
    while (s >> 16)
        s = (s & 0xffffu) + (s >> 16);
    return (uint16_t)~s;
}

static uint32_t neigh_slot(uint32_t ip)
{
    uint32_t h = ip * 2654435761u;
    return (h >> 20) & (NEIGH_SLOTS - 1u);
}

/* ---- receive --------------------------------------------------------------- */

int xdp_recv(udp_sock *u, udp_msg *m, int n, int *kernel_too)
{
    xdp_path *x = u->xdp;
    uint32_t idx = 0, got, i, fidx;
    int out = 0;
    *kernel_too = 1;
    if (x == NULL || n <= 0)
        return 0;
    got = xsk_ring_cons__peek(&x->rx, (uint32_t)n, &idx);
    *kernel_too = got == 0 || (++x->calls & 7u) == 0;
    if (got == 0) {
        /* Nothing waiting: make sure the kernel keeps filling. */
        if (xsk_ring_prod__needs_wakeup(&x->fq))
            (void)recvfrom(xsk_socket__fd(x->xsk), NULL, 0, MSG_DONTWAIT, NULL, NULL);
        return 0;
    }
    for (i = 0; i < got; i++) {
        const struct xdp_desc *d = xsk_ring_cons__rx_desc(&x->rx, idx + i);
        const uint8_t *f = xsk_umem__get_data(x->area, d->addr);
        uint32_t len = d->len, ihl, tot, ulen, src, dst;
        if (len < HDR_LEN || f[12] != 0x08 || f[13] != 0x00 || (f[14] >> 4) != 4 || f[23] != 17)
            continue;
        ihl = (uint32_t)(f[14] & 0xfu) * 4u;
        tot = (uint32_t)f[16] << 8 | f[17];
        if (ihl != 20u || tot < 28u || 14u + tot > len)
            continue;
        ulen = (uint32_t)f[38] << 8 | f[39];
        if (ulen < 8u || ulen > tot - 20u || ulen - 8u > m[out].cap)
            continue;
        memcpy(&src, f + 26, 4);
        memcpy(&dst, f + 30, 4);
        memset(&m[out].addr, 0, sizeof m[out].addr);
        m[out].addr.family = 4;
        memcpy(m[out].addr.ip, &src, 4);
        m[out].addr.port = (uint16_t)((uint16_t)f[34] << 8 | f[35]);
        m[out].len = ulen - 8u;
        m[out].seg = 0;
        memcpy(m[out].buf, f + HDR_LEN, m[out].len);
        {
            neigh *e = &x->nb[neigh_slot(src)];
            e->ip = src;
            e->local_ip = dst;
            memcpy(e->mac, f + 6, 6);
            memcpy(e->local_mac, f, 6);
        }
        out++;
    }
    /* Hand the frames straight back for receiving. */
    while (xsk_ring_prod__reserve(&x->fq, got, &fidx) != got)
        ;
    for (i = 0; i < got; i++)
        *xsk_ring_prod__fill_addr(&x->fq, fidx + i) = xsk_ring_cons__rx_desc(&x->rx, idx + i)->addr;
    xsk_ring_prod__submit(&x->fq, got);
    xsk_ring_cons__release(&x->rx, got);
    x->nrx += (uint64_t)out;
    return out;
}

/* ---- send ------------------------------------------------------------------- */

static void reclaim(xdp_path *x)
{
    uint32_t idx = 0, n = xsk_ring_cons__peek(&x->cq, RING, &idx), i;
    for (i = 0; i < n; i++)
        x->txfree[x->ntxfree++] = *xsk_ring_cons__comp_addr(&x->cq, idx + i);
    if (n) {
        xsk_ring_cons__release(&x->cq, n);
        x->outstanding -= n;
    }
}

int xdp_send(udp_sock *u, const udp_msg *m, int n, int *blocked)
{
    xdp_path *x = u->xdp;
    uint32_t idx = 0;
    int k = 0, i, want;
    *blocked = 0;
    if (x == NULL || n <= 0)
        return 0;
    reclaim(x);
    /* How many from the front can go this way. */
    for (want = 0; want < n; want++) {
        const neigh *e;
        uint32_t ip;
        if (m[want].addr.family != 4 || m[want].len > FRAME_SIZE - HDR_LEN)
            break;
        memcpy(&ip, m[want].addr.ip, 4);
        e = &x->nb[neigh_slot(ip)];
        if (e->ip != ip || ip == 0)
            break;
    }
    if (want == 0)
        return 0;
    if ((uint32_t)want > x->ntxfree) {
        want = (int)x->ntxfree;
        *blocked = 1;
    }
    if (want > 0)
        k = (int)xsk_ring_prod__reserve(&x->tx, (uint32_t)want, &idx);
    if (k < want)
        *blocked = 1;
    for (i = 0; i < k; i++) {
        uint64_t addr = x->txfree[--x->ntxfree];
        uint8_t *f = xsk_umem__get_data(x->area, addr);
        uint32_t ip, plen = (uint32_t)m[i].len, tot = 28u + plen, s;
        const neigh *e;
        struct xdp_desc *d;
        uint16_t cs;
        memcpy(&ip, m[i].addr.ip, 4);
        e = &x->nb[neigh_slot(ip)];
        memcpy(f, e->mac, 6);
        memcpy(f + 6, e->local_mac, 6);
        f[12] = 0x08;
        f[13] = 0x00;
        f[14] = 0x45;
        f[15] = 0;
        f[16] = (uint8_t)(tot >> 8);
        f[17] = (uint8_t)tot;
        f[18] = (uint8_t)(x->ip_id >> 8);
        f[19] = (uint8_t)x->ip_id;
        x->ip_id++;
        f[20] = 0x40; /* don't fragment */
        f[21] = 0;
        f[22] = 64;
        f[23] = 17;
        f[24] = f[25] = 0;
        memcpy(f + 26, &e->local_ip, 4);
        memcpy(f + 30, &ip, 4);
        cs = fold(sum16(f + 14, 20, 0));
        f[24] = (uint8_t)(cs >> 8);
        f[25] = (uint8_t)cs;
        f[34] = (uint8_t)(x->port >> 8);
        f[35] = (uint8_t)x->port;
        f[36] = (uint8_t)(m[i].addr.port >> 8);
        f[37] = (uint8_t)m[i].addr.port;
        f[38] = (uint8_t)((8u + plen) >> 8);
        f[39] = (uint8_t)(8u + plen);
        f[40] = f[41] = 0;
        memcpy(f + HDR_LEN, m[i].buf, plen);
        /* UDP checksum over the pseudo-header, header and payload. */
        s = sum16(f + 26, 8, 0) + 17u + 8u + plen;
        s = sum16(f + 34, 8u + plen, s);
        cs = fold(s);
        if (cs == 0)
            cs = 0xffffu;
        f[40] = (uint8_t)(cs >> 8);
        f[41] = (uint8_t)cs;
        d = xsk_ring_prod__tx_desc(&x->tx, idx + (uint32_t)i);
        d->addr = addr;
        d->len = HDR_LEN + plen;
        d->options = 0;
    }
    if (k > 0) {
        xsk_ring_prod__submit(&x->tx, (uint32_t)k);
        x->outstanding += (uint32_t)k;
        x->ntx += (uint64_t)k;
    }
    if (x->outstanding > 0 && (xsk_ring_prod__needs_wakeup(&x->tx) || *blocked))
        (void)sendto(xsk_socket__fd(x->xsk), NULL, 0, MSG_DONTWAIT, NULL, 0);
    if (*blocked)
        reclaim(x);
    return k;
}

#else /* not built with XDP */

int udp_xdp_attach(udp_sock *u, const char *ifname, unsigned queue, unsigned flags)
{
    (void)u;
    (void)ifname;
    (void)queue;
    (void)flags;
    return -1;
}

void udp_xdp_detach(udp_sock *u) { (void)u; }

sock_t udp_xdp_fd(const udp_sock *u)
{
    (void)u;
    return SOCK_INVALID;
}

void udp_xdp_counts(const udp_sock *u, uint64_t *rx, uint64_t *tx)
{
    (void)u;
    *rx = *tx = 0;
}

int xdp_recv(udp_sock *u, udp_msg *m, int n, int *kernel_too)
{
    (void)u;
    (void)m;
    (void)n;
    *kernel_too = 1;
    return 0;
}

int xdp_send(udp_sock *u, const udp_msg *m, int n, int *blocked)
{
    (void)u;
    (void)m;
    (void)n;
    *blocked = 0;
    return 0;
}

#endif
