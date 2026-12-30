/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What a small UDP datagram costs on Linux: one by one to many addresses
 * (the fan-out of a voice frame), and in the other direction. No transport,
 * only the system calls, so that ways to send can be compared.
 *
 *   bench_send send HOST PORT [key=value ...]    flat out, or at rate=
 *   bench_send frame HOST PORT [key=value ...]   one datagram to each of
 *       dests= every 20 ms with fork-join threads (net/fjpool.h), as the
 *       server sends a voice frame: how long it takes, what is refused
 *   bench_send recv BIND PORT [key=value ...]    count what arrives
 *   bench_send prime HOST PORT [key=value ...]   on the receiving machine:
 *       one datagram from each of its dests= addresses to a sender with
 *       mode=tree xdp=..., which learns next hops from what it receives
 *
 * Keys (defaults first):
 *   mode=sendmmsg   send: sendto | sendmmsg | conn (a connected socket for
 *                   each destination) | tree (udp_send_batch) | uring
 *                   recv: recvmmsg | tree (udp_recv_batch) | uring (multishot)
 *   batch=64        datagrams per system call (tree: at most UDP_BATCH)
 *   dests=200       destinations; spread=addr: HOST, HOST+1, ...;
 *                   spread=port: PORT, PORT+1, ...
 *   threads=1 cpu=0 threads, pinned to cpu, cpu+1, ... (cpu=-1: not pinned)
 *   shared=0        1: all threads use one socket, else one each on one port
 *   flows=1         sockets per thread, used in turn (many senders, for recv)
 *   sport=0 bind=0.0.0.0  local port and address of a sender ("::": IPv4 through
 *                   a dual-stack socket)
 *   size=100 secs=3 rate=0 (datagrams per second and thread; 0: flat out)
 *   gso=1           datagrams in a row for one address, sent as one with
 *                   UDP_SEGMENT (mode=sendmmsg)
 *   sndbuf=0 rcvbuf=0  bytes; 0: what udp_open gets
 *   pmtu=want       want (the kernel's default) | do | probe: IP_MTU_DISCOVER;
 *                   with the last two the kernel does not make up an IP ID
 *   op=send         uring: send | sendmsg | zc (zero-copy, registered buffers)
 *   sqpoll=-1       uring: a kernel thread submits, on this processor
 *   busypoll=0      SO_BUSY_POLL, microseconds
 *   xdp=IFNAME queue=0 generic=0 copy=0   mode=tree: udp_xdp_attach, thread i
 *                   on queue+i (a build with OPENFSD_XDP, root). A sender first
 *                   waits for bench_send prime, up to 20 s
 *   seal=0          1: ChaCha20-Poly1305 over each datagram first
 *   chunk=32        frame: fewest datagrams worth a thread
 *   dev=eth0        whose counters to print
 *
 * One line comes out: datagrams per second; thread_ns, the threads' own CPU
 * time per datagram; cycles and instr, per datagram and over all processors,
 * softirq included: the number to compare (0 where perf events are not
 * allowed: kernel.perf_event_paranoid); sys_ns, the same as busy time, which
 * the kernel samples with its tick; what was refused (socket buffer full) and
 * what the interface counted.
 *
 * Not in the Makefile. On Linux, from the root of the tree, after make (for
 * build/gen):
 *   gcc -std=c99 -O2 -g -D_POSIX_C_SOURCE=200809L -Isrc -Ibuild/gen -Ithird_party/monocypher -o /tmp/bench_send \
 *      tests/bench/bench_send.c src/net/udp.c src/net/xdp.c src/net/sock.c src/net/fjpool.c src/net/loop.c \
 *      src/net/loop_epoll.c src/net/loop_poll.c src/core/log.c \
 *      src/core/thread.c src/core/slice.c src/crypto/aead.c third_party/monocypher/monocypher.c \
 *      third_party/monocypher/optional/monocypher-ed25519.c -lpthread
 * and for xdp= also -DOPENFSD_XDP -lxdp -lbpf. Use two machines (loopback has
 * no driver and no queue), pin, repeat, and keep the runs short.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include <stdio.h>

#ifndef __linux__
int main(void)
{
    fprintf(stderr, "bench_send: Linux only\n");
    return 2;
}
#else

#include <arpa/inet.h>
#include <errno.h>
#include <linux/io_uring.h>
#include <linux/perf_event.h>
#include <netinet/in.h>
#include <netinet/udp.h>
#include <poll.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#include "core/log.h"
#include "core/slice.h"
#include "core/thread.h"
#include "crypto/aead.h"
#include "net/fjpool.h"
#include "net/udp.h"

#ifndef UDP_SEGMENT
#define UDP_SEGMENT 103
#endif

#define MAX_BATCH 1024
#define MAX_DESTS 65536
#define MAX_THREADS 64
#define MAX_FLOWS 1024
#define BUF_BYTES 2048u
#define ZC_BUFS 4096u    /* registered buffers of a zero-copy sender */
#define RECV_BUFS 4096u  /* provided buffers of a multishot receiver (a power of two) */
#define RECV_BUF_BYTES 256u
#define FRAME_US 20000u

typedef struct {
    const char *cmd, *host, *mode, *spread, *op, *xdp, *dev, *pmtu, *bind;
    int64_t port, batch, dests, threads, cpu, shared, flows, sport, size, secs, rate, gso, sndbuf, rcvbuf, sqpoll,
        busypoll, queue, generic, copy, seal, chunk;
} options;

static options g_opt;
static struct sockaddr_in *g_dest;
/* 0 threads set up, 1 warm-up, 2 measured, 3 over */
static int g_phase;
static int g_ready, g_learnt;

static int load_int(const int *p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
static void store_int(int *p, int v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }

static uint64_t clock_ns(clockid_t c)
{
    struct timespec ts;
    clock_gettime(c, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

static void die(const char *what)
{
    fprintf(stderr, "bench_send: %s: %s\n", what, strerror(errno));
    exit(1);
}

static void *must_alloc(size_t n)
{
    void *p = NULL;
    if (posix_memalign(&p, 4096, n ? n : 1) != 0)
        die("memory");
    memset(p, 0, n);
    return p;
}

static void pin(int64_t cpu)
{
    cpu_set_t set;
    if (cpu < 0)
        return;
    CPU_ZERO(&set);
    CPU_SET((size_t)cpu % CPU_SETSIZE, &set);
    if (sched_setaffinity(0, sizeof set, &set) != 0)
        die("sched_setaffinity");
}

/* ---- io_uring without liburing -------------------------------------------- */

typedef struct {
    int fd, ring_fd; /* ring_fd: the registered index, for io_uring_enter */
    unsigned enter_flags, setup_flags;
    unsigned *sq_tail, *sq_flags, *sq_array, sq_mask, sq_entries, sq_local;
    unsigned *cq_head, *cq_tail, cq_mask;
    struct io_uring_sqe *sqes;
    struct io_uring_cqe *cqes;
} uring;

static void uring_open(uring *r, unsigned entries, unsigned cq_entries, int64_t sqpoll_cpu)
{
    struct io_uring_params p;
    struct io_uring_rsrc_update up;
    uint8_t *ring;
    size_t len, cqlen;
    unsigned i;
    long fd;
    memset(r, 0, sizeof *r);
    memset(&p, 0, sizeof p);
    p.flags = IORING_SETUP_CQSIZE | IORING_SETUP_SINGLE_ISSUER;
    p.cq_entries = cq_entries;
    if (sqpoll_cpu >= 0) {
        p.flags |= IORING_SETUP_SQPOLL | IORING_SETUP_SQ_AFF;
        p.sq_thread_cpu = (unsigned)sqpoll_cpu;
        p.sq_thread_idle = 1000;
    } else {
        p.flags |= IORING_SETUP_DEFER_TASKRUN;
    }
    fd = syscall(__NR_io_uring_setup, entries, &p);
    if (fd < 0)
        die("io_uring_setup");
    r->fd = (int)fd;
    r->setup_flags = p.flags;
    len = p.sq_off.array + p.sq_entries * sizeof(unsigned);
    cqlen = p.cq_off.cqes + p.cq_entries * sizeof(struct io_uring_cqe);
    if (cqlen > len)
        len = cqlen;
    ring = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, r->fd, IORING_OFF_SQ_RING);
    if (ring == MAP_FAILED)
        die("mmap ring");
    r->sqes = mmap(NULL, p.sq_entries * sizeof *r->sqes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, r->fd,
                   IORING_OFF_SQES);
    if (r->sqes == MAP_FAILED)
        die("mmap sqes");
    r->sq_tail = (unsigned *)(void *)(ring + p.sq_off.tail);
    r->sq_flags = (unsigned *)(void *)(ring + p.sq_off.flags);
    r->sq_array = (unsigned *)(void *)(ring + p.sq_off.array);
    r->sq_entries = p.sq_entries;
    r->sq_mask = p.sq_entries - 1u;
    r->cq_head = (unsigned *)(void *)(ring + p.cq_off.head);
    r->cq_tail = (unsigned *)(void *)(ring + p.cq_off.tail);
    r->cq_mask = p.cq_entries - 1u;
    r->cqes = (struct io_uring_cqe *)(void *)(ring + p.cq_off.cqes);
    for (i = 0; i < p.sq_entries; i++)
        r->sq_array[i] = i;
    r->ring_fd = r->fd;
    memset(&up, 0, sizeof up);
    up.offset = ~0u;
    up.data = (unsigned)r->fd;
    if (syscall(__NR_io_uring_register, r->fd, IORING_REGISTER_RING_FDS, &up, 1) == 1) {
        r->ring_fd = (int)up.offset;
        r->enter_flags = IORING_ENTER_REGISTERED_RING;
    }
}

static struct io_uring_sqe *uring_sqe(uring *r)
{
    struct io_uring_sqe *s = &r->sqes[r->sq_local++ & r->sq_mask];
    memset(s, 0, sizeof *s);
    return s;
}

static int uring_enter(uring *r, unsigned submit, unsigned wait, int timeout_ms)
{
    struct io_uring_getevents_arg arg;
    struct __kernel_timespec ts;
    unsigned flags = r->enter_flags | IORING_ENTER_GETEVENTS;
    __atomic_store_n(r->sq_tail, r->sq_local, __ATOMIC_RELEASE);
    if (r->setup_flags & IORING_SETUP_SQPOLL) {
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (!(__atomic_load_n(r->sq_flags, __ATOMIC_RELAXED) & IORING_SQ_NEED_WAKEUP))
            return 0; /* its thread is awake; completions are polled in memory */
        flags = r->enter_flags | IORING_ENTER_SQ_WAKEUP;
        wait = 0;
    }
    if (timeout_ms < 0)
        return (int)syscall(__NR_io_uring_enter, r->ring_fd, submit, wait, flags, NULL, (size_t)0);
    memset(&arg, 0, sizeof arg);
    ts.tv_sec = timeout_ms / 1000;
    ts.tv_nsec = (timeout_ms % 1000) * 1000000;
    arg.ts = (uint64_t)(uintptr_t)&ts;
    return (int)syscall(__NR_io_uring_enter, r->ring_fd, submit, wait, flags | IORING_ENTER_EXT_ARG, &arg, sizeof arg);
}

/* ---- one thread --------------------------------------------------------------- */

typedef struct worker worker;
struct worker {
    int idx;
    int64_t lo, hi, pos; /* its destinations, and the next one */
    udp_sock sock[MAX_FLOWS];
    size_t nsock, turn;
    int *conn; /* mode=conn: one per destination from lo */
    uint8_t *buf;
    uint64_t seq;
    struct mmsghdr *mh;
    struct iovec *iov;
    struct sockaddr_in *from;
    udp_msg *um;
    char (*ctl)[CMSG_SPACE(sizeof(uint16_t))];
    uring ring;
    uint32_t *zfree;
    uint32_t nzfree, inflight;
    struct io_uring_buf_ring *br;
    uint16_t br_tail;
    struct msghdr rmsg;
    int armed;
    /* counts, all and as they were at the start of the measured part */
    uint64_t done, calls, refused, errors, done0, calls0, refused0, t0, cpu0;
    /* results */
    uint64_t wall, cpu;
    uint64_t xdp_tx, xdp_rx;
};

static worker *g_w;

static uint8_t *buf_at(const worker *w, size_t i) { return w->buf + i * BUF_BYTES; }

/* What a datagram costs before it is sent: at least new bytes in it. */
static void fill(worker *w, uint8_t *p)
{
    static const uint8_t key[32] = {1};
    uint64_t n = ++w->seq;
    memcpy(p, &n, sizeof n);
    if (g_opt.seal && g_opt.size > 24)
        aead_seal(key, n, p, 8, p + 8, (size_t)g_opt.size - 24u, p + 8, p + g_opt.size - 16);
}

static const struct sockaddr_in *next_dest(worker *w)
{
    const struct sockaddr_in *d = &g_dest[w->pos];
    if (++w->pos >= w->hi)
        w->pos = w->lo;
    return d;
}

/* Undo the last n of next_dest: they were not sent. */
static void back(worker *w, int64_t n)
{
    int64_t span = w->hi - w->lo;
    w->pos = w->lo + (((w->pos - w->lo - n) % span) + span) % span;
}

static void wait_writable(int fd)
{
    struct pollfd p;
    p.fd = fd;
    p.events = POLLOUT;
    p.revents = 0;
    (void)poll(&p, 1, 20);
}

static int is_full(int e) { return e == EAGAIN || e == EWOULDBLOCK || e == ENOBUFS; }

static void sent_less(worker *w, int fd, int e)
{
    if (is_full(e)) {
        w->refused++;
        wait_writable(fd);
    } else {
        w->errors++;
    }
}

static void step_sendto(worker *w)
{
    int fd = w->sock[w->turn].fd;
    int64_t i;
    for (i = 0; i < g_opt.batch; i++) {
        const struct sockaddr_in *d = next_dest(w);
        fill(w, buf_at(w, 0));
        w->calls++;
        if (sendto(fd, buf_at(w, 0), (size_t)g_opt.size, MSG_DONTWAIT, (const struct sockaddr *)(const void *)d,
                   sizeof *d) < 0) {
            back(w, 1);
            sent_less(w, fd, errno);
            return;
        }
        w->done++;
    }
}

static void step_conn(worker *w)
{
    int64_t i;
    for (i = 0; i < g_opt.batch; i++) {
        int fd = w->conn[w->pos - w->lo];
        (void)next_dest(w);
        fill(w, buf_at(w, 0));
        w->calls++;
        if (send(fd, buf_at(w, 0), (size_t)g_opt.size, MSG_DONTWAIT) < 0) {
            back(w, 1);
            sent_less(w, fd, errno);
            return;
        }
        w->done++;
    }
}

/* One sendmmsg call for the next n destinations; how many datagrams went. */
static int64_t mmsg_once(worker *w, int fd, int64_t n)
{
    int64_t g = g_opt.gso, i, k = 0, msgs = n / g;
    int sent;
    for (i = 0; i < msgs; i++) {
        int64_t j;
        for (j = 0; j < g; j++, k++)
            fill(w, buf_at(w, (size_t)k));
        w->mh[i].msg_hdr.msg_name = (void *)(uintptr_t)next_dest(w);
    }
    w->calls++;
    sent = sendmmsg(fd, w->mh, (unsigned)msgs, MSG_DONTWAIT);
    if (sent < msgs)
        back(w, msgs - (sent > 0 ? sent : 0));
    if (sent < 0)
        return is_full(errno) ? 0 : -1;
    w->done += (uint64_t)(sent * g);
    return sent * g;
}

static void step_mmsg(worker *w)
{
    int fd = w->sock[w->turn].fd;
    int64_t k = mmsg_once(w, fd, g_opt.batch);
    if (k == 0) {
        w->refused++;
        wait_writable(fd);
    } else if (k < 0) {
        w->errors++;
    }
}

static void step_tree(worker *w)
{
    udp_sock *u = &w->sock[w->turn];
    int64_t i;
    int n = (int)g_opt.batch, sent;
    for (i = 0; i < n; i++) {
        const struct sockaddr_in *d = next_dest(w);
        fill(w, buf_at(w, (size_t)i));
        w->um[i].buf = buf_at(w, (size_t)i);
        w->um[i].len = (size_t)g_opt.size;
        memset(&w->um[i].addr, 0, sizeof w->um[i].addr);
        w->um[i].addr.family = 4;
        memcpy(w->um[i].addr.ip, &d->sin_addr, 4);
        w->um[i].addr.port = ntohs(d->sin_port);
    }
    w->calls++;
    sent = udp_send_batch(u, w->um, n);
    if (sent < 0)
        sent = 0;
    w->done += (uint64_t)sent;
    if (sent < n) {
        back(w, n - sent);
        w->refused++;
        wait_writable(u->xdp != NULL ? udp_xdp_fd(u) : u->fd);
    }
}

/* Take completions; those of a zero-copy send come twice, and only the
 * second gives the buffer back. */
static unsigned uring_reap(worker *w)
{
    uring *r = &w->ring;
    unsigned head = *r->cq_head, tail = __atomic_load_n(r->cq_tail, __ATOMIC_ACQUIRE), n = tail - head;
    for (; head != tail; head++) {
        const struct io_uring_cqe *c = &r->cqes[head & r->cq_mask];
        if (!(c->flags & IORING_CQE_F_NOTIF)) {
            if (c->res >= 0)
                w->done++;
            else if (is_full(-c->res))
                w->refused++;
            else
                w->errors++;
        }
        if (!(c->flags & IORING_CQE_F_MORE)) {
            w->zfree[w->nzfree++] = (uint32_t)c->user_data;
            w->inflight--;
        }
    }
    __atomic_store_n(r->cq_head, head, __ATOMIC_RELEASE);
    return n;
}

static void step_uring(worker *w)
{
    int zc = strcmp(g_opt.op, "zc") == 0, msg = strcmp(g_opt.op, "sendmsg") == 0, sq = g_opt.sqpoll >= 0;
    uint64_t refused = w->refused;
    unsigned n = 0, batch = (unsigned)g_opt.batch;
    if (w->nzfree < batch) {
        /* zero-copy or SQPOLL: everything is on its way */
        if (!sq)
            (void)uring_enter(&w->ring, 0, 1, -1);
        else
            (void)uring_enter(&w->ring, 0, 0, -1);
        (void)uring_reap(w);
        return;
    }
    for (n = 0; n < batch; n++) {
        const struct sockaddr_in *d = next_dest(w);
        uint32_t b = w->zfree[--w->nzfree];
        struct io_uring_sqe *s = uring_sqe(&w->ring);
        fill(w, buf_at(w, b));
        s->fd = 0;
        s->flags = IOSQE_FIXED_FILE;
        s->user_data = b;
        s->msg_flags = MSG_DONTWAIT;
        if (msg) {
            s->opcode = IORING_OP_SENDMSG;
            w->mh[b].msg_hdr.msg_name = (void *)(uintptr_t)d;
            s->addr = (uint64_t)(uintptr_t)&w->mh[b].msg_hdr;
            s->len = 1;
        } else {
            s->opcode = zc ? IORING_OP_SEND_ZC : IORING_OP_SEND;
            s->addr = (uint64_t)(uintptr_t)buf_at(w, b);
            s->len = (unsigned)g_opt.size;
            s->addr2 = (uint64_t)(uintptr_t)d;
            s->addr_len = sizeof *d;
            if (zc) {
                s->ioprio = IORING_RECVSEND_FIXED_BUF;
                s->buf_index = 0;
            }
        }
    }
    w->inflight += batch;
    w->calls++;
    if (uring_enter(&w->ring, batch, zc ? 0 : batch, -1) < 0 && errno != EAGAIN && errno != EBUSY && errno != EINTR)
        die("io_uring_enter");
    (void)uring_reap(w);
    if (w->refused != refused)
        wait_writable(w->sock[0].fd);
}

/* ---- receiving -------------------------------------------------------------------- */

static int wait_readable(const udp_sock *u)
{
    struct pollfd p[2];
    nfds_t n = 1;
    p[0].fd = u->fd;
    p[0].events = POLLIN;
    if (u->xdp != NULL) {
        p[1].fd = udp_xdp_fd(u);
        p[1].events = POLLIN;
        n = 2;
    }
    return poll(p, n, 50);
}

static void step_recvmmsg(worker *w)
{
    int64_t i;
    int got;
    for (i = 0; i < g_opt.batch; i++)
        w->mh[i].msg_hdr.msg_namelen = sizeof w->from[0];
    got = recvmmsg(w->sock[0].fd, w->mh, (unsigned)g_opt.batch, MSG_DONTWAIT, NULL);
    if (got <= 0) {
        (void)wait_readable(&w->sock[0]);
        return;
    }
    w->calls++;
    w->done += (uint64_t)got;
}

static void step_recv_tree(worker *w)
{
    int i, n = (int)g_opt.batch, got;
    for (i = 0; i < n; i++) {
        w->um[i].buf = buf_at(w, (size_t)i);
        w->um[i].cap = BUF_BYTES;
    }
    got = udp_recv_batch(&w->sock[0], w->um, n);
    if (got <= 0) {
        (void)wait_readable(&w->sock[0]);
        return;
    }
    w->calls++;
    w->done += (uint64_t)got;
}

static void br_give(worker *w, uint16_t bid)
{
    struct io_uring_buf *b = &w->br->bufs[w->br_tail & (RECV_BUFS - 1u)];
    b->addr = (uint64_t)(uintptr_t)(w->buf + (size_t)bid * RECV_BUF_BYTES);
    b->len = RECV_BUF_BYTES;
    b->bid = bid;
    w->br_tail++;
}

static void step_recv_uring(worker *w)
{
    uring *r = &w->ring;
    unsigned head, tail, submit = 0;
    if (!w->armed) {
        struct io_uring_sqe *s = uring_sqe(r);
        s->opcode = IORING_OP_RECVMSG;
        s->fd = 0;
        s->flags = IOSQE_FIXED_FILE | IOSQE_BUFFER_SELECT;
        s->ioprio = IORING_RECV_MULTISHOT;
        s->addr = (uint64_t)(uintptr_t)&w->rmsg;
        s->len = 1;
        s->buf_group = 0;
        submit = 1;
        w->armed = 1;
    }
    if (uring_enter(r, submit, 1, 50) < 0 && errno != ETIME && errno != EINTR && errno != EAGAIN)
        die("io_uring_enter");
    head = *r->cq_head;
    tail = __atomic_load_n(r->cq_tail, __ATOMIC_ACQUIRE);
    if (head == tail)
        return;
    w->calls++;
    for (; head != tail; head++) {
        const struct io_uring_cqe *c = &r->cqes[head & r->cq_mask];
        if (c->res >= 0 && (c->flags & IORING_CQE_F_BUFFER)) {
            uint16_t bid = (uint16_t)(c->flags >> IORING_CQE_BUFFER_SHIFT);
            struct io_uring_recvmsg_out o;
            memcpy(&o, w->buf + (size_t)bid * RECV_BUF_BYTES, sizeof o);
            if (o.payloadlen == (unsigned)g_opt.size && o.namelen == sizeof(struct sockaddr_in))
                w->done++;
            else
                w->errors++;
            br_give(w, bid);
        } else if (c->res != -ENOBUFS) {
            w->errors++;
        }
        if (!(c->flags & IORING_CQE_F_MORE)) {
            w->armed = 0;
            w->refused++; /* stopped: out of buffers or room for completions */
        }
    }
    __atomic_store_n(r->cq_head, head, __ATOMIC_RELEASE);
    __atomic_store_n(&w->br->tail, w->br_tail, __ATOMIC_RELEASE);
}

/* ---- setting up -------------------------------------------------------------------- */

static void open_sock(udp_sock *u, int64_t port, int64_t queue)
{
    const char *bind_to = strcmp(g_opt.cmd, "recv") == 0 ? g_opt.host : g_opt.bind;
    if (udp_open(u, bind_to, (uint16_t)port, UDP_REUSEPORT) != 0)
        exit(1);
    if (g_opt.sndbuf > 0 || g_opt.rcvbuf > 0)
        (void)udp_set_buffers(u, (int)g_opt.rcvbuf, (int)g_opt.sndbuf, NULL, NULL);
    if (strcmp(g_opt.pmtu, "want") != 0) {
        int v = strcmp(g_opt.pmtu, "do") == 0 ? IP_PMTUDISC_DO : IP_PMTUDISC_PROBE;
        if (setsockopt(u->fd, IPPROTO_IP, IP_MTU_DISCOVER, &v, sizeof v) != 0)
            die("IP_MTU_DISCOVER");
    }
    if (g_opt.busypoll > 0 && udp_set_busy_poll(u, (unsigned)g_opt.busypoll) != 0)
        fprintf(stderr, "bench_send: busy polling refused\n");
    if (g_opt.xdp != NULL &&
        udp_xdp_attach(u, g_opt.xdp, (unsigned)queue,
                       (g_opt.generic ? UDP_XDP_GENERIC : 0u) | (g_opt.copy ? UDP_XDP_COPY : 0u)) != 0) {
        fprintf(stderr, "bench_send: AF_XDP unavailable\n");
        exit(1);
    }
}

static void setup_uring(worker *w, int receiving)
{
    struct io_uring_buf_reg reg;
    struct iovec iov;
    uint32_t i;
    int64_t sq = g_opt.sqpoll >= 0 && !receiving ? g_opt.sqpoll + w->idx : -1;
    unsigned entries = receiving ? 8u : MAX_BATCH, cq = receiving ? 2u * RECV_BUFS : 4u * ZC_BUFS;
    uring_open(&w->ring, entries, cq, sq);
    if (syscall(__NR_io_uring_register, w->ring.fd, IORING_REGISTER_FILES, &w->sock[0].fd, 1) < 0)
        die("register file");
    if (receiving) {
        w->buf = must_alloc((size_t)RECV_BUFS * RECV_BUF_BYTES);
        w->br = must_alloc(RECV_BUFS * sizeof(struct io_uring_buf));
        memset(&reg, 0, sizeof reg);
        reg.ring_addr = (uint64_t)(uintptr_t)w->br;
        reg.ring_entries = RECV_BUFS;
        if (syscall(__NR_io_uring_register, w->ring.fd, IORING_REGISTER_PBUF_RING, &reg, 1) < 0)
            die("register buffer ring");
        for (i = 0; i < RECV_BUFS; i++)
            br_give(w, (uint16_t)i);
        __atomic_store_n(&w->br->tail, w->br_tail, __ATOMIC_RELEASE);
        w->rmsg.msg_namelen = sizeof(struct sockaddr_in);
        return;
    }
    if (strcmp(g_opt.op, "zc") == 0) {
        iov.iov_base = w->buf;
        iov.iov_len = (size_t)ZC_BUFS * BUF_BYTES;
        if (syscall(__NR_io_uring_register, w->ring.fd, IORING_REGISTER_BUFFERS, &iov, 1) < 0)
            die("register buffers");
    }
    w->zfree = must_alloc(ZC_BUFS * sizeof *w->zfree);
    /* As many buffers as are needed, so that a plain send reuses warm ones. */
    w->nzfree = strcmp(g_opt.op, "zc") == 0 ? ZC_BUFS : sq >= 0 ? MAX_BATCH : (uint32_t)g_opt.batch;
    for (i = 0; i < w->nzfree; i++)
        w->zfree[i] = i;
}

static void setup(worker *w)
{
    int receiving = strcmp(g_opt.cmd, "recv") == 0;
    size_t i, nbuf = strcmp(g_opt.mode, "uring") == 0 ? ZC_BUFS : MAX_BATCH;
    int64_t d;
    w->lo = g_opt.dests * w->idx / g_opt.threads;
    w->hi = g_opt.dests * (w->idx + 1) / g_opt.threads;
    if (w->hi <= w->lo)
        w->hi = w->lo + 1;
    w->pos = w->lo;
    if (strcmp(g_opt.mode, "conn") == 0) {
        w->conn = must_alloc((size_t)(w->hi - w->lo) * sizeof *w->conn);
        for (d = w->lo; d < w->hi; d++) {
            udp_sock u;
            open_sock(&u, g_opt.sport, 0);
            if (connect(u.fd, (const struct sockaddr *)(const void *)&g_dest[d], sizeof g_dest[d]) != 0)
                die("connect");
            w->conn[d - w->lo] = u.fd;
        }
    } else if (g_opt.shared && w->idx > 0) {
        w->sock[0] = g_w[0].sock[0]; /* thread 0 was set up first */
        w->nsock = 1;
    } else {
        w->nsock = receiving ? 1 : (size_t)g_opt.flows;
        for (i = 0; i < w->nsock; i++)
            open_sock(&w->sock[i], receiving ? g_opt.port : g_opt.sport, g_opt.queue + w->idx);
    }
    if (receiving && strcmp(g_opt.mode, "uring") == 0) {
        setup_uring(w, 1);
        return;
    }
    w->buf = must_alloc(nbuf * BUF_BYTES);
    w->mh = must_alloc(nbuf * sizeof *w->mh);
    w->iov = must_alloc(nbuf * sizeof *w->iov);
    w->from = must_alloc(nbuf * sizeof *w->from);
    w->um = must_alloc(MAX_BATCH * sizeof *w->um);
    w->ctl = must_alloc(MAX_BATCH * sizeof *w->ctl);
    for (i = 0; i < nbuf; i++) {
        struct msghdr *h = &w->mh[i].msg_hdr;
        w->iov[i].iov_base = buf_at(w, i);
        w->iov[i].iov_len = receiving ? BUF_BYTES : (size_t)g_opt.size;
        h->msg_iov = &w->iov[i];
        h->msg_iovlen = 1;
        h->msg_name = &w->from[i];
        h->msg_namelen = sizeof w->from[i];
    }
    for (i = 0; !receiving && g_opt.gso > 1 && i < MAX_BATCH / (size_t)g_opt.gso; i++) {
        struct msghdr *h = &w->mh[i].msg_hdr;
        struct cmsghdr *c;
        uint16_t seg = (uint16_t)g_opt.size;
        h->msg_iov = &w->iov[i * (size_t)g_opt.gso];
        h->msg_iovlen = (size_t)g_opt.gso;
        h->msg_control = w->ctl[i];
        h->msg_controllen = sizeof w->ctl[i];
        c = CMSG_FIRSTHDR(h);
        c->cmsg_level = SOL_UDP;
        c->cmsg_type = UDP_SEGMENT;
        c->cmsg_len = CMSG_LEN(sizeof seg);
        memcpy(CMSG_DATA(c), &seg, sizeof seg);
    }
    if (strcmp(g_opt.mode, "uring") == 0)
        setup_uring(w, 0);
}

/* The AF_XDP path sends only to addresses it has heard from: read until
 * half a second passes without a datagram. */
static void learn(worker *w)
{
    uint64_t last = clock_ns(CLOCK_MONOTONIC), now, patience = 20000000000u;
    int i;
    do {
        for (i = 0; i < UDP_BATCH; i++) {
            w->um[i].buf = buf_at(w, (size_t)i);
            w->um[i].cap = BUF_BYTES;
        }
        now = clock_ns(CLOCK_MONOTONIC);
        if (udp_recv_batch(&w->sock[0], w->um, UDP_BATCH) > 0) {
            last = now;
            patience = 500000000u;
        } else {
            (void)wait_readable(&w->sock[0]);
        }
    } while (now - last < patience);
}

typedef void (*step_fn)(worker *w);

static step_fn pick_step(void)
{
    const char *m = g_opt.mode;
    if (strcmp(g_opt.cmd, "recv") == 0)
        return strcmp(m, "tree") == 0 ? step_recv_tree : strcmp(m, "uring") == 0 ? step_recv_uring : step_recvmmsg;
    return strcmp(m, "sendto") == 0 ? step_sendto
           : strcmp(m, "conn") == 0 ? step_conn
           : strcmp(m, "tree") == 0 ? step_tree
           : strcmp(m, "uring") == 0 ? step_uring
                                     : step_mmsg;
}

static void worker_main(void *arg)
{
    worker *w = arg;
    step_fn step = pick_step();
    int seen = 1;
    uint64_t next = 0, gap = g_opt.rate > 0 ? (uint64_t)(g_opt.batch * 1000000000 / g_opt.rate) : 0;
    pin(g_opt.cpu < 0 ? -1 : g_opt.cpu + w->idx);
    (void)prctl(PR_SET_TIMERSLACK, 1ul, 0ul, 0ul, 0ul);
    while (load_int(&g_ready) != w->idx) /* one after the other: a shared socket is thread 0's */
        thread_sleep_ms(1);
    setup(w);
    store_int(&g_ready, w->idx + 1);
    if (g_opt.xdp != NULL && strcmp(g_opt.cmd, "send") == 0)
        learn(w);
    (void)__atomic_add_fetch(&g_learnt, 1, __ATOMIC_ACQ_REL);
    while (load_int(&g_phase) == 0)
        thread_sleep_ms(1);
    next = clock_ns(CLOCK_MONOTONIC);
    for (;;) {
        int ph = load_int(&g_phase);
        if (ph != seen) {
            uint64_t now = clock_ns(CLOCK_MONOTONIC), cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID);
            if (ph == 3) {
                w->wall = now - w->t0;
                w->cpu = cpu - w->cpu0;
                break;
            }
            w->t0 = now;
            w->cpu0 = cpu;
            w->done0 = w->done;
            w->calls0 = w->calls;
            w->refused0 = w->refused;
            seen = ph;
        }
        if (gap > 0) {
            struct timespec ts;
            next += gap;
            ts.tv_sec = (time_t)(next / 1000000000u);
            ts.tv_nsec = (long)(next % 1000000000u);
            (void)clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
        }
        step(w);
        if (++w->turn >= w->nsock)
            w->turn = 0;
    }
    if (g_opt.xdp != NULL)
        udp_xdp_counts(&w->sock[0], &w->xdp_rx, &w->xdp_tx);
}

/* ---- the machine's own counters ------------------------------------------------------ */

#define MAX_CPUS 256

/* Cycles and instructions of each processor, whatever it runs. */
static int g_pmu[MAX_CPUS][2];
static int g_ncpu;

static void pmu_open(void)
{
    static const uint64_t what[2] = {PERF_COUNT_HW_CPU_CYCLES, PERF_COUNT_HW_INSTRUCTIONS};
    struct perf_event_attr a;
    int i, k;
    g_ncpu = (int)sysconf(_SC_NPROCESSORS_ONLN);
    if (g_ncpu > MAX_CPUS)
        g_ncpu = MAX_CPUS;
    for (i = 0; i < g_ncpu; i++)
        for (k = 0; k < 2; k++) {
            memset(&a, 0, sizeof a);
            a.size = sizeof a;
            a.type = PERF_TYPE_HARDWARE;
            a.config = what[k];
            g_pmu[i][k] = (int)syscall(__NR_perf_event_open, &a, -1, i, -1, 0ul);
        }
}

static void pmu_read(uint64_t v[2])
{
    int i, k;
    v[0] = v[1] = 0;
    for (i = 0; i < g_ncpu; i++)
        for (k = 0; k < 2; k++) {
            uint64_t x = 0;
            if (g_pmu[i][k] >= 0 && read(g_pmu[i][k], &x, sizeof x) == (ssize_t)sizeof x)
                v[k] += x;
        }
}

typedef struct {
    double busy, soft, steal; /* seconds, all processors */
    uint64_t tx, tx_drop, rx, rx_drop, snd_err, rcv_err;
    uint64_t pmu[2];
} counters;

static uint64_t read_num(const char *dir, const char *name)
{
    char path[256];
    unsigned long long v = 0;
    FILE *f;
    (void)snprintf(path, sizeof path, "/sys/class/net/%s/%s/%s", g_opt.dev, dir, name);
    f = fopen(path, "r");
    if (f == NULL)
        return 0;
    if (fscanf(f, "%llu", &v) != 1)
        v = 0;
    fclose(f);
    return v;
}

static void read_counters(counters *c)
{
    unsigned long long v[8] = {0};
    char line[512];
    int udp_lines = 0;
    double hz = (double)sysconf(_SC_CLK_TCK);
    FILE *f = fopen("/proc/stat", "r");
    memset(c, 0, sizeof *c);
    if (f != NULL) {
        if (fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6],
                   &v[7]) == 8) {
            c->busy = (double)(v[0] + v[1] + v[2] + v[5] + v[6]) / hz;
            c->soft = (double)(v[5] + v[6]) / hz;
            c->steal = (double)v[7] / hz;
        }
        fclose(f);
    }
    f = fopen("/proc/net/snmp", "r");
    while (f != NULL && fgets(line, sizeof line, f) != NULL) {
        /* Udp: InDatagrams NoPorts InErrors OutDatagrams RcvbufErrors SndbufErrors ... */
        if (strncmp(line, "Udp: ", 5) == 0 && ++udp_lines == 2 &&
            sscanf(line, "Udp: %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6) {
            c->rcv_err = v[4];
            c->snd_err = v[5];
        }
    }
    if (f != NULL)
        fclose(f);
    c->tx = read_num("statistics", "tx_packets");
    c->tx_drop = read_num("statistics", "tx_dropped");
    c->rx = read_num("statistics", "rx_packets");
    c->rx_drop = read_num("statistics", "rx_dropped");
    pmu_read(c->pmu);
}

/* ---- send, recv ----------------------------------------------------------------------- */

static int run_flat(void)
{
    thread_t th[MAX_THREADS];
    counters a, b;
    double pps = 0.0, cpu = 0.0, wall;
    uint64_t done = 0, calls = 0, refused = 0, errors = 0, t0, xtx = 0, xrx = 0, all = 0;
    int i, n = (int)g_opt.threads;
    g_w = must_alloc((size_t)n * sizeof *g_w);
    for (i = 0; i < n; i++) {
        g_w[i].idx = i;
        if (thread_start(&th[i], worker_main, &g_w[i]) != 0)
            die("thread");
    }
    while (load_int(&g_ready) != n || load_int(&g_learnt) != n)
        thread_sleep_ms(1);
    pmu_open();
    store_int(&g_phase, 1);
    thread_sleep_ms(300);
    read_counters(&a);
    t0 = clock_ns(CLOCK_MONOTONIC);
    store_int(&g_phase, 2);
    thread_sleep_ms((unsigned)g_opt.secs * 1000u);
    store_int(&g_phase, 3);
    wall = (double)(clock_ns(CLOCK_MONOTONIC) - t0) / 1e9;
    read_counters(&b);
    for (i = 0; i < n; i++) {
        worker *w = &g_w[i];
        thread_join(th[i]);
        done += w->done - w->done0;
        calls += w->calls - w->calls0;
        refused += w->refused - w->refused0;
        errors += w->errors;
        all += w->done;
        pps += w->wall ? (double)(w->done - w->done0) * 1e9 / (double)w->wall : 0.0;
        cpu += (double)w->cpu / 1e9;
        xtx += w->xdp_tx;
        xrx += w->xdp_rx;
    }
    printf("%s mode=%s batch=%lld threads=%d shared=%lld dests=%lld gso=%lld pps=%.0f thread_ns=%.0f cycles=%.0f instr=%.0f sys_ns=%.0f "
           "cpus=%.2f soft=%.2f steal=%.2f per_call=%.1f refused=%llu errors=%llu nic_tx=%.0f nic_txdrop=%llu "
           "nic_rx=%.0f nic_rxdrop=%llu sndbuf_err=%llu rcvbuf_err=%llu",
           g_opt.cmd, g_opt.mode, (long long)g_opt.batch, n, (long long)g_opt.shared, (long long)g_opt.dests,
           (long long)g_opt.gso, pps, done ? cpu * 1e9 / (double)done : 0.0,
           done ? (double)(b.pmu[0] - a.pmu[0]) / (double)done : 0.0,
           done ? (double)(b.pmu[1] - a.pmu[1]) / (double)done : 0.0,
           done ? (b.busy - a.busy) * 1e9 / (double)done : 0.0, (b.busy - a.busy) / wall, (b.soft - a.soft) / wall,
           (b.steal - a.steal) / wall, calls ? (double)done / (double)calls : 0.0, (unsigned long long)refused,
           (unsigned long long)errors, (double)(b.tx - a.tx) / wall, (unsigned long long)(b.tx_drop - a.tx_drop),
           (double)(b.rx - a.rx) / wall, (unsigned long long)(b.rx_drop - a.rx_drop),
           (unsigned long long)(b.snd_err - a.snd_err), (unsigned long long)(b.rcv_err - a.rcv_err));
    if (g_opt.xdp != NULL)
        printf(" xdp=%s xdp_tx=%llu xdp_rx=%llu all=%llu",
               !(g_w[0].sock[0].feat & UDP_FEAT_XDP_NATIVE)    ? "generic"
               : (g_w[0].sock[0].feat & UDP_FEAT_XDP_ZEROCOPY) ? "native_zerocopy"
                                                               : "native_copy",
               (unsigned long long)xtx, (unsigned long long)xrx,
               (unsigned long long)all);
    printf("\n");
    fflush(stdout);
    for (i = 0; i < n && g_opt.xdp != NULL; i++)
        udp_close(&g_w[i].sock[0]);
    return 0;
}

/* ---- frame ------------------------------------------------------------------------------ */

static void frame_task(void *ctx, size_t begin, size_t end, unsigned worker_idx)
{
    worker *w = &g_w[worker_idx];
    int fd = w->sock[0].fd;
    int64_t left = (int64_t)(end - begin);
    (void)ctx;
    w->lo = 0;
    w->hi = g_opt.dests;
    w->pos = (int64_t)begin;
    while (left > 0) {
        int64_t n = left < g_opt.batch ? left : g_opt.batch, k = mmsg_once(w, fd, n);
        if (k <= 0) {
            w->refused += (uint64_t)left; /* late voice is lost voice */
            return;
        }
        left -= k;
    }
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static int run_frames(void)
{
    size_t frames = (size_t)g_opt.secs * 1000000u / FRAME_US, i;
    uint64_t *took = must_alloc(frames * sizeof *took), next, cpu, done = 0, refused = 0;
    fjpool *pool = fj_start((unsigned)g_opt.threads - 1u);
    counters a, b;
    int t;
    if (pool == NULL)
        die("threads");
    fj_fill(pool);
    if (fj_helpers(pool) + 1u < (unsigned)g_opt.threads)
        die("threads");
    g_w = must_alloc((size_t)g_opt.threads * sizeof *g_w);
    for (t = 0; t < g_opt.threads; t++) {
        g_w[t].idx = t;
        setup(&g_w[t]);
    }
    (void)prctl(PR_SET_TIMERSLACK, 1ul, 0ul, 0ul, 0ul);
    pmu_open();
    read_counters(&a);
    cpu = clock_ns(CLOCK_PROCESS_CPUTIME_ID);
    next = clock_ns(CLOCK_MONOTONIC);
    for (i = 0; i < frames; i++) {
        struct timespec ts;
        uint64_t t0;
        next += FRAME_US * 1000u;
        ts.tv_sec = (time_t)(next / 1000000000u);
        ts.tv_nsec = (long)(next % 1000000000u);
        (void)clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
        t0 = clock_ns(CLOCK_MONOTONIC);
        fj_run(pool, frame_task, NULL, (size_t)g_opt.dests, (size_t)g_opt.chunk);
        took[i] = clock_ns(CLOCK_MONOTONIC) - t0;
    }
    cpu = clock_ns(CLOCK_PROCESS_CPUTIME_ID) - cpu;
    thread_sleep_ms(50);
    read_counters(&b);
    for (t = 0; t < g_opt.threads; t++) {
        done += g_w[t].done;
        refused += g_w[t].refused;
    }
    qsort(took, frames, sizeof *took, cmp_u64);
    printf("frame batch=%lld threads=%lld shared=%lld dests=%lld frames=%lu us_p50=%.0f us_p99=%.0f us_max=%.0f "
           "cpu_ns=%.0f cycles=%.0f sent=%llu refused=%llu nic_tx=%llu nic_txdrop=%llu\n",
           (long long)g_opt.batch, (long long)g_opt.threads, (long long)g_opt.shared, (long long)g_opt.dests,
           (unsigned long)frames, (double)took[frames / 2] / 1e3, (double)took[frames * 99 / 100] / 1e3,
           (double)took[frames - 1] / 1e3, done ? (double)cpu / (double)done : 0.0,
           done ? (double)(b.pmu[0] - a.pmu[0]) / (double)done : 0.0, (unsigned long long)done,
           (unsigned long long)refused, (unsigned long long)(b.tx - a.tx),
           (unsigned long long)(b.tx_drop - a.tx_drop));
    fj_stop(pool);
    free(took);
    return 0;
}

/* ---- prime -------------------------------------------------------------------------------- */

/* From each of dests= local addresses, starting at op= (an address here),
 * flows= source ports: enough that each address reaches each queue. */
static int run_prime(void)
{
    struct sockaddr_in to, from;
    int64_t i, k;
    int on = 1;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons((uint16_t)g_opt.port);
    if (inet_pton(AF_INET, g_opt.host, &to.sin_addr) != 1)
        return 2;
    for (i = 0; i < g_opt.dests; i++)
        for (k = 0; k < g_opt.flows; k++) {
            int fd = socket(AF_INET, SOCK_DGRAM, 0);
            memset(&from, 0, sizeof from);
            from.sin_family = AF_INET;
            if (fd < 0 || inet_pton(AF_INET, g_opt.op, &from.sin_addr) != 1)
                die("prime");
            from.sin_addr.s_addr = htonl(ntohl(from.sin_addr.s_addr) + (uint32_t)i);
            (void)setsockopt(fd, IPPROTO_IP, IP_FREEBIND, &on, sizeof on);
            if (bind(fd, (const struct sockaddr *)(const void *)&from, sizeof from) != 0 ||
                sendto(fd, "openfsd-bench-prime", 19, 0, (const struct sockaddr *)(const void *)&to, sizeof to) < 0)
                die("prime");
            close(fd);
        }
    return 0;
}

/* ---- arguments ------------------------------------------------------------------------------ */

static int take(const char *arg)
{
    static const struct {
        const char *name;
        const char **s;
        int64_t *n;
        int64_t lo, hi;
    } keys[] = {
        {"mode", &g_opt.mode, NULL, 0, 0},
        {"spread", &g_opt.spread, NULL, 0, 0},
        {"op", &g_opt.op, NULL, 0, 0},
        {"xdp", &g_opt.xdp, NULL, 0, 0},
        {"dev", &g_opt.dev, NULL, 0, 0},
        {"pmtu", &g_opt.pmtu, NULL, 0, 0},
        {"bind", &g_opt.bind, NULL, 0, 0},
        {"batch", NULL, &g_opt.batch, 1, MAX_BATCH},
        {"dests", NULL, &g_opt.dests, 1, MAX_DESTS},
        {"threads", NULL, &g_opt.threads, 1, MAX_THREADS},
        {"cpu", NULL, &g_opt.cpu, -1, 1023},
        {"shared", NULL, &g_opt.shared, 0, 1},
        {"flows", NULL, &g_opt.flows, 1, MAX_FLOWS},
        {"sport", NULL, &g_opt.sport, 0, 65535},
        {"size", NULL, &g_opt.size, 8, 1472},
        {"secs", NULL, &g_opt.secs, 1, 60},
        {"rate", NULL, &g_opt.rate, 0, 10000000},
        {"gso", NULL, &g_opt.gso, 1, 64},
        {"sndbuf", NULL, &g_opt.sndbuf, 0, 1 << 30},
        {"rcvbuf", NULL, &g_opt.rcvbuf, 0, 1 << 30},
        {"sqpoll", NULL, &g_opt.sqpoll, -1, 1023},
        {"busypoll", NULL, &g_opt.busypoll, 0, 1000},
        {"queue", NULL, &g_opt.queue, 0, 63},
        {"generic", NULL, &g_opt.generic, 0, 1},
        {"copy", NULL, &g_opt.copy, 0, 1},
        {"seal", NULL, &g_opt.seal, 0, 1},
        {"chunk", NULL, &g_opt.chunk, 1, MAX_DESTS},
    };
    const char *eq = strchr(arg, '=');
    size_t i, n = eq ? (size_t)(eq - arg) : 0;
    for (i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        if (strlen(keys[i].name) != n || strncmp(keys[i].name, arg, n) != 0)
            continue;
        if (keys[i].s != NULL) {
            *keys[i].s = eq + 1;
            return 0;
        }
        return slice_to_i64(slice_cstr(eq + 1), keys[i].n) == 0 && *keys[i].n >= keys[i].lo && *keys[i].n <= keys[i].hi
                   ? 0
                   : -1;
    }
    return -1;
}

int main(int argc, char **argv)
{
    struct rlimit rl;
    struct in_addr base;
    int64_t i;
    log_set_level(LOG_WARN);
    g_opt.mode = "sendmmsg";
    g_opt.spread = "addr";
    g_opt.op = "send";
    g_opt.dev = "eth0";
    g_opt.pmtu = "want";
    g_opt.bind = "0.0.0.0";
    g_opt.batch = 64;
    g_opt.dests = 200;
    g_opt.threads = g_opt.flows = g_opt.gso = 1;
    g_opt.size = 100;
    g_opt.secs = 3;
    g_opt.sqpoll = -1;
    g_opt.chunk = 32;
    if (argc < 4 || slice_to_i64(slice_cstr(argv[3]), &g_opt.port) != 0 || g_opt.port < 1 || g_opt.port > 65535) {
        fprintf(stderr, "usage: bench_send send|frame|recv|prime HOST PORT [key=value ...] (see bench_send.c)\n");
        return 2;
    }
    g_opt.cmd = argv[1];
    g_opt.host = argv[2];
    for (i = 4; i < argc; i++)
        if (take(argv[i]) != 0) {
            fprintf(stderr, "bench_send: bad argument %s\n", argv[i]);
            return 2;
        }
    if (g_opt.batch % g_opt.gso != 0 || (strcmp(g_opt.mode, "tree") == 0 && g_opt.batch > UDP_BATCH)) {
        fprintf(stderr, "bench_send: batch does not fit gso or mode\n");
        return 2;
    }
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0) {
        rl.rlim_cur = rl.rlim_max;
        (void)setrlimit(RLIMIT_NOFILE, &rl);
    }
    if (strcmp(g_opt.cmd, "prime") == 0)
        return run_prime();
    if (inet_pton(AF_INET, g_opt.host, &base) != 1) {
        fprintf(stderr, "bench_send: HOST is an IPv4 address\n");
        return 2;
    }
    g_dest = must_alloc((size_t)g_opt.dests * sizeof *g_dest);
    for (i = 0; i < g_opt.dests; i++) {
        int by_port = strcmp(g_opt.spread, "port") == 0;
        g_dest[i].sin_family = AF_INET;
        g_dest[i].sin_port = htons((uint16_t)(g_opt.port + (by_port ? i : 0)));
        g_dest[i].sin_addr.s_addr = htonl(ntohl(base.s_addr) + (by_port ? 0u : (uint32_t)i));
    }
    if (strcmp(g_opt.cmd, "frame") == 0)
        return run_frames();
    if (strcmp(g_opt.cmd, "send") == 0 || strcmp(g_opt.cmd, "recv") == 0)
        return run_flat();
    fprintf(stderr, "bench_send: unknown command %s\n", g_opt.cmd);
    return 2;
}

#endif
