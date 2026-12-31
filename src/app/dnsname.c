/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "app/dnsname.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "net/child.h"
#include "net/workers.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */
#include "text/server.h"

#define ROUTE53 "route53"
#define SHIPPED "dns-" ROUTE53 /* deploy/dns/route53, as tools/dist.sh names it, */
#define INSTALLED "/usr/local/share/openfsd/" SHIPPED /* and where install.sh puts it */
#define ADDRESSES_MS 45000 /* several questions, each with a limit of its own */
#define POINT_MS 150000    /* the shipped program waits up to a minute for the provider's servers to know it */
#define NEVER (-1)
#define SAID_MAX 240u      /* of the program's reason */

/* The only variables of ours the program gets: what a script needs to run at all, the way out through a proxy, and what
 * deploy/dns/route53 reads. Whoever has a program of their own keeps its secrets in a file, or in a credential of systemd's. */
static const char *const program_env[] = {
    "PATH", "HOME", "TMPDIR", "CREDENTIALS_DIRECTORY",
    "http_proxy", "https_proxy", "HTTPS_PROXY", "all_proxy", "ALL_PROXY", "no_proxy", "NO_PROXY",
    "SSL_CERT_FILE", "SSL_CERT_DIR", "CURL_CA_BUNDLE",
    "AWS_ACCESS_KEY_ID", "AWS_SECRET_ACCESS_KEY", "AWS_SESSION_TOKEN", "OPENFSD_ROUTE53_ZONE", NULL};

/* ---- pure ------------------------------------------------------------------------------ */

static int is_digit(char c) { return c >= '0' && c <= '9'; }

int dnsname_is_name(const char *s)
{
    size_t n = strlen(s), i, label = 0;
    int digits = 1; /* the last label has nothing else: an IPv4 address, or a mistake in one */
    if (n == 0 || n > DNSNAME_NAME_MAX)
        return 0;
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (c == '.') {
            if (label == 0 || s[i - 1u] == '-' || i + 1u == n)
                return 0;
            label = 0;
            digits = 1;
            continue;
        }
        if (!is_digit(c)) {
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (c == '-' && label > 0)))
                return 0;
            digits = 0;
        }
        if (++label > 63u)
            return 0;
    }
    return !digits && s[n - 1u] != '-';
}

static int whole_path(const char *s)
{
#ifdef _WIN32
    return ((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= 'A' && s[0] <= 'Z')) && s[1] == ':' && (s[2] == '\\' || s[2] == '/');
#else
    return s[0] == '/';
#endif
}

static int is_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f != NULL)
        (void)fclose(f);
    return f != NULL;
}

int dnsname_program(const char *setting, const char *exe_dir, char *out, size_t cap)
{
    buf b;
    int rc;
    if (cap == 0)
        return -1;
    buf_init(&b, cap);
    if (strcmp(setting, ROUTE53) != 0) {
        if (!whole_path(setting))
            return -1;
        buf_puts(&b, setting);
    } else {
        if (exe_dir != NULL) { /* a bundle that was only unpacked */
            buf_puts(&b, exe_dir);
            buf_puts(&b, "/" SHIPPED);
            buf_putc(&b, '\0');
        }
        if (exe_dir == NULL || b.err || !is_file(b.p)) {
            buf_reset(&b);
            buf_puts(&b, INSTALLED);
        } else {
            b.len--;
        }
    }
    buf_putc(&b, '\0');
    rc = b.err ? -1 : 0;
    if (rc == 0)
        memcpy(out, b.p, b.len);
    buf_free(&b);
    return rc;
}

/* Not "any", not for groups, not for this cable only. */
static int others_can_use(const udp_addr *a)
{
    static const uint8_t none[16];
    if (a->family == 4)
        return a->ip[0] != 0 && a->ip[0] < 224;
    return memcmp(a->ip, none, 16) != 0 && a->ip[0] != 0xff && !(a->ip[0] == 0xfe && (a->ip[1] & 0xc0) == 0x80);
}

int dnsname_parse(slice printed, dnsname_addrs *out)
{
    udp_addr got[2]; /* IPv4, IPv6 */
    slice line;
    unsigned i;
    memset(got, 0, sizeof got);
    memset(out, 0, sizeof *out);
    while (slice_next_line(&printed, &line)) {
        char ip[64];
        udp_addr a;
        size_t k;
        while (line.n > 0 && (line.p[0] == ' ' || line.p[0] == '\t'))
            line = slice_drop(line, 1);
        while (line.n > 0 && (line.p[line.n - 1u] == ' ' || line.p[line.n - 1u] == '\t'))
            line.n--;
        if (line.n >= sizeof ip)
            return -1;
        for (k = 0; k < line.n; k++) /* some systems would also take fe80::1%eth0 */
            if (memchr("0123456789abcdefABCDEF.:", line.p[k], 24) == NULL)
                return -1;
        memcpy(ip, line.p, line.n);
        ip[line.n] = '\0';
        if (udp_addr_parse(&a, ip, 0) != 0 || !others_can_use(&a))
            return -1;
        if (got[a.family == 6].family == 0)
            got[a.family == 6] = a;
    }
    for (i = 0; i < 2; i++)
        if (got[i].family != 0)
            out->a[out->n++] = got[i];
    return 0;
}

int dnsname_same(const dnsname_addrs *a, const dnsname_addrs *b)
{
    unsigned i;
    if (a->n != b->n)
        return 0;
    for (i = 0; i < a->n; i++)
        if (a->a[i].family != b->a[i].family || memcmp(a->a[i].ip, b->a[i].ip, sizeof a->a[i].ip) != 0)
            return 0;
    return 1;
}

int dnsname_kind(const char *listen_host)
{
    static const uint8_t any[16];
    udp_addr a;
    if (udp_addr_parse(&a, listen_host, 0) != 0)
        return 0; /* all of them, or a name, of which nobody knows */
    return a.family == 4 ? 4 : memcmp(a.ip, any, sizeof any) == 0 ? 0 : 6;
}

void dnsname_keep(dnsname_addrs *a, int kind)
{
    unsigned i, n = 0;
    for (i = 0; i < a->n; i++)
        if (kind == 0 || a->a[i].family == kind)
            a->a[n++] = a->a[i];
    a->n = n;
}

/* The address alone, as text. */
static void bare(const udp_addr *a, char *out, size_t cap)
{
    char t[80];
    size_t n;
    udp_addr_format(a, t, sizeof t); /* "203.0.113.7:0", "[2001:db8::7]:0" */
    n = (size_t)(strrchr(t, ':') - t);
    if (t[0] == '[')
        snprintf(out, cap, "%.*s", (int)(n - 2u), t + 1);
    else
        snprintf(out, cap, "%.*s", (int)n, t);
}

void dnsname_text(const dnsname_addrs *a, char out[DNSNAME_TEXT_MAX])
{
    char t[2][64] = {"", ""};
    unsigned i;
    for (i = 0; i < a->n; i++)
        bare(&a->a[i], t[i], sizeof t[i]);
    snprintf(out, DNSNAME_TEXT_MAX, "%s%s%s", t[0], a->n > 1u ? ", " : "", t[1]);
}

void dnsname_places(const dnsname_addrs *a, uint16_t port, char out[DNSNAME_TEXT_MAX])
{
    char t[2][64] = {"", ""};
    unsigned i;
    for (i = 0; i < a->n; i++) {
        udp_addr with = a->a[i];
        with.port = port;
        udp_addr_format(&with, t[i], sizeof t[i]);
    }
    snprintf(out, DNSNAME_TEXT_MAX, "%s%s%s", t[0], a->n > 1u ? "," : "", t[1]);
}

/* ---- the program ------------------------------------------------------------------------ */

/* The last line with something in it, as it may stand in a log. */
static void last_words(slice printed, char out[SAID_MAX])
{
    slice line, last = slice_make("", 0);
    size_t i, n = 0;
    while (slice_next_line(&printed, &line))
        last = line;
    for (i = 0; i < last.n && n + 1u < SAID_MAX; i++) {
        unsigned char c = (unsigned char)last.p[i];
        out[n++] = c >= 0x20 && c < 0x7f ? (char)c : ' ';
    }
    out[n] = '\0';
}

/* 0, or -1 and why. printed: what it wrote, for the caller to free. */
static int run(const char *const *argv, int timeout_ms, int (*stop)(void *), void *ud, buf *printed, char *why)
{
    child_spec c;
    char said[SAID_MAX];
    int code;
    memset(&c, 0, sizeof c);
    c.argv = argv;
    c.env = program_env;
    c.timeout_ms = timeout_ms;
    c.group = 1; /* a script's curl must not live on: it could still change the name */
    c.stop = stop;
    c.ud = ud;
    buf_init(printed, DNSNAME_OUT_MAX);
    code = child_run(&c, printed);
    if (code == 0)
        return 0;
    last_words(buf_slice(printed), said);
    switch (code) {
    case CHILD_ESTART: snprintf(why, DNSNAME_WHY_MAX, TE(server_dns_log_why_not_started), argv[0]); break;
    case CHILD_ETIME: snprintf(why, DNSNAME_WHY_MAX, TE(server_dns_log_why_too_slow), timeout_ms / 1000); break;
    case CHILD_ESIZE: snprintf(why, DNSNAME_WHY_MAX, TE(server_dns_log_why_too_long)); break;
    case CHILD_ESTOP: snprintf(why, DNSNAME_WHY_MAX, TE(server_dns_log_why_stopping)); break;
    case CHILD_ECRASH: snprintf(why, DNSNAME_WHY_MAX, TE(server_dns_log_why_crashed)); break;
    default:
        if (said[0] != '\0')
            snprintf(why, DNSNAME_WHY_MAX, "%s", said);
        else
            snprintf(why, DNSNAME_WHY_MAX, TE(server_dns_log_why_exit_code), code);
        break;
    }
    return -1;
}

int dnsname_ask(const char *program, int kind, int (*stop)(void *ud), void *ud, dnsname_addrs *out, char why[DNSNAME_WHY_MAX])
{
    const char *argv[3];
    buf printed;
    int rc;
    argv[0] = program;
    argv[1] = "addresses";
    argv[2] = NULL;
    why[0] = '\0';
    memset(out, 0, sizeof *out);
    rc = run(argv, ADDRESSES_MS, stop, ud, &printed, why);
    if (rc == 0 && dnsname_parse(buf_slice(&printed), out) != 0) {
        snprintf(why, DNSNAME_WHY_MAX, TE(server_dns_log_why_bad_line));
        rc = -1;
    }
    dnsname_keep(out, kind);
    if (rc == 0 && out->n == 0) {
        snprintf(why, DNSNAME_WHY_MAX, TE(server_dns_log_why_no_address));
        rc = -1;
    }
    buf_free(&printed);
    return rc;
}

static int point(const char *program, const char *name, uint16_t port, int ttl_s, const dnsname_addrs *to,
                 int (*stop)(void *), void *ud, char *why)
{
    const char *argv[8];
    char ip[2][64], num[2][16];
    buf printed;
    size_t n = 0;
    unsigned i;
    int rc;
    snprintf(num[0], sizeof num[0], "%u", (unsigned)port);
    snprintf(num[1], sizeof num[1], "%d", ttl_s);
    argv[n++] = program;
    argv[n++] = "point";
    argv[n++] = name;
    argv[n++] = num[0];
    argv[n++] = num[1];
    for (i = 0; i < to->n; i++) {
        bare(&to->a[i], ip[i], sizeof ip[i]);
        argv[n++] = ip[i];
    }
    argv[n] = NULL;
    rc = run(argv, POINT_MS, stop, ud, &printed, why);
    buf_free(&printed);
    return rc;
}

/* ---- the server that keeps its name ------------------------------------------------------- */

struct dnsname {
    char program[1024], name[DNSNAME_NAME_MAX + 1u];
    uint16_t port;
    int kind, ttl_s;
    long long (*now_ms)(void);
    workers *w;
    int may;                /* as of the last tick */
    int running, given_up;
    uint32_t silent;        /* seen so far */
    long long due_ms;       /* the next look, or NEVER */
    long long looked_ms;    /* the last one */
    long long pause_ms;     /* 0: the last one went well */
    dnsname_addrs leads_to; /* n = 0: nobody knows */
    mutex_t mu;
    int stopping;           /* mu: read by the program's thread */
};

typedef struct {
    job base;
    dnsname *d;
    dnsname_addrs was, is;
    int rc, changed;
    char why[DNSNAME_WHY_MAX];
} look;

static int stopping(void *ud)
{
    dnsname *d = ud;
    int s;
    mutex_lock(&d->mu);
    s = d->stopping;
    mutex_unlock(&d->mu);
    return s;
}

static void look_run(job *j)
{
    look *k = (look *)j;
    dnsname *d = k->d; /* what is read of it here never changes */
    k->rc = dnsname_ask(d->program, d->kind, stopping, d, &k->is, k->why);
    if (k->rc != 0 || dnsname_same(&k->is, &k->was))
        return;
    k->changed = 1;
    k->rc = point(d->program, d->name, d->port, d->ttl_s, &k->is, stopping, d, k->why);
}

static void sooner(dnsname *d, long long at)
{
    if (d->due_ms == NEVER || at < d->due_ms)
        d->due_ms = at;
}

static void failed(dnsname *d, const char *why)
{
    d->pause_ms = d->pause_ms == 0 ? DNSNAME_PAUSE_MS : d->pause_ms * 2;
    if (d->pause_ms > DNSNAME_PAUSE_MAX_MS)
        d->pause_ms = DNSNAME_PAUSE_MAX_MS;
    sooner(d, d->now_ms() + d->pause_ms);
    log_warn(TE(server_dns_log_failed), d->name, why, (int)(d->pause_ms / 1000));
}

static void look_done(job *j)
{
    look *k = (look *)j;
    dnsname *d = k->d;
    d->running = 0;
    if (!stopping(d)) {
        if (k->rc == 0) {
            d->pause_ms = 0;
            d->leads_to = k->is;
        } else if (k->changed) {
            memset(&d->leads_to, 0, sizeof d->leads_to); /* it may have changed one record and not the other */
        }
        if (k->rc != 0) {
            failed(d, k->why);
        } else if (k->changed) {
            char to[DNSNAME_TEXT_MAX];
            dnsname_text(&k->is, to);
            log_info(TE(server_dns_log_leads_here), d->name, to, (unsigned)d->port);
        }
    }
    free(k);
}

dnsname *dnsname_new(loop *l, const dnsname_config *c)
{
    dnsname *d = calloc(1, sizeof *d);
    size_t np = strlen(c->program), nn = strlen(c->name);
    if (d == NULL)
        return NULL;
    if (np >= sizeof d->program || nn >= sizeof d->name || (d->w = workers_start(l, 1)) == NULL) {
        free(d);
        return NULL;
    }
    memcpy(d->program, c->program, np + 1u);
    memcpy(d->name, c->name, nn + 1u);
    d->kind = c->kind;
    d->port = c->port;
    d->ttl_s = c->ttl_s;
    d->now_ms = c->now_ms != NULL ? c->now_ms : loop_now_ms;
    d->may = 1; /* the first tick knows better, and must not wait */
    d->looked_ms = -DNSNAME_LOOK_MS;
    mutex_init(&d->mu);
    return d;
}

void dnsname_tick(dnsname *d, long long now_ms, int may, uint32_t silent)
{
    look *k;
    if (d == NULL)
        return;
    workers_tick(d->w, now_ms);
    d->may = may;
    if (silent != d->silent) { /* also while the program runs: it may have asked too early */
        long long at = d->looked_ms + DNSNAME_LOOK_MS;
        d->silent = silent;
        sooner(d, at > now_ms ? at : now_ms);
    }
    if (!may || d->given_up || d->running || d->due_ms == NEVER || now_ms < d->due_ms)
        return;
    d->due_ms = NEVER;
    d->looked_ms = now_ms;
    k = calloc(1, sizeof *k);
    if (k != NULL) {
        k->base.run = look_run;
        k->base.done = look_done;
        k->d = d;
        k->was = d->leads_to;
        d->running = 1;
        if (workers_try_submit(d->w, &k->base) == 0)
            return;
    }
    free(k); /* no memory, or no thread: the event loop cannot wait for the program */
    d->running = 0;
    failed(d, TE(server_dns_log_why_no_memory));
}

int dnsname_wait_ms(dnsname *d, long long now_ms, int max_ms)
{
    int t;
    if (d == NULL)
        return max_ms;
    t = workers_wait_ms(d->w, now_ms, max_ms);
    if (d->may && !d->given_up && !d->running && d->due_ms != NEVER) {
        long long left = d->due_ms > now_ms ? d->due_ms - now_ms : 0;
        if (left < t)
            t = (int)left;
    }
    return t;
}

void dnsname_threads_rest(dnsname *d)
{
    if (d != NULL)
        workers_rest(d->w);
}

int dnsname_running(const dnsname *d) { return d != NULL && d->running; }

void dnsname_give_up(dnsname *d)
{
    if (d == NULL)
        return;
    d->given_up = 1;
    mutex_lock(&d->mu);
    d->stopping = 1;
    mutex_unlock(&d->mu);
}

void dnsname_stop(dnsname *d)
{
    workers *w;
    if (d == NULL)
        return;
    dnsname_give_up(d);
    w = d->w;
    d->w = NULL;
    if (w != NULL)
        workers_stop(w); /* runs look_done */
}

void dnsname_free(dnsname *d)
{
    if (d == NULL)
        return;
    dnsname_stop(d);
    mutex_destroy(&d->mu);
    free(d);
}
