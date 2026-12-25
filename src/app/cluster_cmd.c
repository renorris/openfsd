/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Cluster flags, node start-up and the `openfsd cluster` command: see
 * cluster_cmd.h. */
#include "app/cluster_cmd.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "app/keys.h"
#include "cluster/admin.h"
#include "cluster/rsm.h"
#include "core/log.h"
#include "core/slice.h"
#include "crypto/keytext.h"
#include "net/fs.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */

#define CALL_TIMEOUT_MS 20000u
#define CONNECT_TIMEOUT_MS 1500u

static const char *env(const char *name) { return getenv(name); }

void cluster_flags_env(cluster_flags *f)
{
    memset(f, 0, sizeof *f);
    f->cluster_id = env("OPENFSD_CLUSTER_ID");
    f->node_id = env("OPENFSD_CLUSTER_NODE_ID");
    f->peers = env("OPENFSD_CLUSTER_PEERS");
    f->listen = env("OPENFSD_CLUSTER_LISTEN");
    f->dir = env("OPENFSD_CLUSTER_DIR");
    f->key_path = env("OPENFSD_CLUSTER_KEY");
    f->spare_after = env("OPENFSD_CLUSTER_SPARE_AFTER");
}

int cluster_flag(cluster_flags *f, const char *arg, const char *val)
{
    static const struct {
        const char *name;
        size_t off;
    } opts[] = {
        {"--cluster-id", offsetof(cluster_flags, cluster_id)},
        {"--node-id", offsetof(cluster_flags, node_id)},
        {"--peers", offsetof(cluster_flags, peers)},
        {"--cluster-listen", offsetof(cluster_flags, listen)},
        {"--cluster-dir", offsetof(cluster_flags, dir)},
        {"--cluster-key", offsetof(cluster_flags, key_path)},
        {"--cluster-spare-after", offsetof(cluster_flags, spare_after)},
        {"--cluster-heartbeat-ms", offsetof(cluster_flags, heartbeat_ms)},
        {"--cluster-election-ms", offsetof(cluster_flags, election_ms)},
    };
    size_t i;
    if (strcmp(arg, "--cluster-bootstrap") == 0) {
        f->bootstrap = 1;
        return 1;
    }
    for (i = 0; i < sizeof opts / sizeof opts[0]; i++) {
        if (strcmp(arg, opts[i].name) == 0 && val) {
            *(const char **)(void *)((char *)f + opts[i].off) = val;
            return 2;
        }
    }
    return 0;
}

int cluster_enabled(const cluster_flags *f) { return f->cluster_id && f->cluster_id[0]; }

const char *cluster_usage(void)
{
    return "Clustering (see docs/clustering.md):\n"
           "  --cluster-id ID    join the replicated group ID; the store is replicated and --db is\n"
           "                     not used (env OPENFSD_CLUSTER_ID)\n"
           "  --node-id N        this node's id, 1 or more, never reused (env OPENFSD_CLUSTER_NODE_ID)\n"
           "  --peers LIST       id@ip:port#key[/voter|/witness|/spare],... every member this node\n"
           "                     should know, itself included (env OPENFSD_CLUSTER_PEERS)\n"
           "  --cluster-listen ADDR  ip:port for cluster traffic (default: own --peers entry)\n"
           "  --cluster-dir DIR  Raft log, snapshots, the store copy and the v2 key (default cluster)\n"
           "  --cluster-key PATH this node's private key (default DIR/node.key, created if missing)\n"
           "  --cluster-bootstrap  found a new group with --peers as its first members (first start\n"
           "                     of each founder only; a node added later starts without it)\n"
           "  --cluster-spare-after D  promote a spare once a voter is silent this long (default 5m,\n"
           "                     off = never)\n"
           "  --cluster-heartbeat-ms N  leader heartbeat interval (default 250)\n"
           "  --cluster-election-ms N   election timeout, random in N..2N ms (default 1000; at\n"
           "                     least three heartbeats)\n"
           "  A witness (role in --peers) runs only the group: no FSD, no web.\n"
           "\n"
           "       openfsd cluster key|seed|status|add|remove|transfer|rotate-key [flags]\n"
           "  key                print this node's public key (creates the key file if needed)\n"
           "  seed FILE|URL      found a new group from an existing database (SQLite file or PostgreSQL\n"
           "                     URL): run once on the first member, stopped, with its --node-id; then\n"
           "                     start it, and the others without --cluster-bootstrap\n"
           "  status [--node N]  the group as node N (default: the first that answers) sees it\n"
           "  add SPEC           add a member: id@ip:port#key/voter|witness|spare\n"
           "  remove ID          remove a member\n"
           "  transfer ID        hand leadership to member ID\n"
           "  rotate-key         new token-signing key, in use a minute later (the 3 newest are valid)\n"
           "  The command uses --cluster-id, --peers and --cluster-key (or --cluster-dir) like the server.\n";
}

/* "300", "300s", "5m", "1h" -> ms; "off" -> UINT64_MAX. */
static int parse_ms(const char *v, uint64_t *out)
{
    size_t n = strlen(v);
    uint64_t x, mul = 1000;
    if (strcmp(v, "off") == 0) {
        *out = UINT64_MAX;
        return 0;
    }
    if (n > 2 && strcmp(v + n - 2, "ms") == 0) {
        mul = 1;
        n -= 2;
    } else if (n > 0) {
        switch (v[n - 1]) {
        case 's': mul = 1000; n--; break;
        case 'm': mul = 60000; n--; break;
        case 'h': mul = 3600000; n--; break;
        default: break;
        }
    }
    if (n == 0 || slice_to_u64(slice_make(v, n), 10, &x) != 0 || x > 1000000000u)
        return -1;
    *out = x * mul;
    return 0;
}

static void default_key_path(const cluster_flags *f, char *out, size_t cap)
{
    buf b;
    if (f->key_path && f->key_path[0]) {
        size_t n = strlen(f->key_path);
        if (n >= cap)
            n = cap - 1;
        memcpy(out, f->key_path, n);
        out[n] = '\0';
        return;
    }
    buf_init(&b, cap - 1);
    buf_puts(&b, f->dir && f->dir[0] ? f->dir : "cluster");
    buf_puts(&b, "/node.key");
    if (b.err)
        b.len = 0;
    memcpy(out, b.p, b.len);
    out[b.len] = '\0';
    buf_free(&b);
}

static int load_key(const cluster_flags *f, noise_keypair *kp)
{
    char path[1024];
    int created = 0;
    if (!(f->key_path && f->key_path[0]))
        (void)fs_mkdir(f->dir && f->dir[0] ? f->dir : "cluster");
    default_key_path(f, path, sizeof path);
    if (keys_load_or_create_static(path, kp, &created) != 0)
        return -1;
    if (created)
        log_info("cluster: created node key %s", path);
    return 0;
}

static int parse_peers(const cluster_flags *f, cnet_peer *peers, size_t *n)
{
    char err[300];
    if (f->peers == NULL || cnet_parse_peers(f->peers, peers, GROUP_MAX_PEERS, n, err, sizeof err) != 0) {
        log_error("cluster: --peers: %s", f->peers ? err : "missing");
        return -1;
    }
    return 0;
}

/* A group_config from the flags (peers into `peers`, the key loaded and
 * checked against this node's --peers entry). 0 or -1 (logged). */
static int config_from_flags(const cluster_flags *f, group_config *c, cnet_peer *peers, int *role)
{
    size_t n = 0, i;
    uint64_t id;
    int v;
    group_config_defaults(c);
    if (f->node_id == NULL || slice_to_u64(slice_cstr(f->node_id), 10, &id) != 0 || id == 0) {
        log_error("cluster: --node-id must be a number from 1");
        return -1;
    }
    if (parse_peers(f, peers, &n) != 0 || load_key(f, &c->key) != 0)
        return -1;
    for (i = 0; i < n; i++)
        if (peers[i].id == id) {
            if (memcmp(peers[i].pub, c->key.pub, 32) != 0) {
                char k[KEY_TEXT_LEN + 1];
                key_text_format(k, c->key.pub);
                log_error("cluster: --peers lists another key for node %llu than this node's (%s)",
                          (unsigned long long)id, k);
                return -1;
            }
            *role = peers[i].role;
        }
    if (f->spare_after && f->spare_after[0] && parse_ms(f->spare_after, &c->spare_after_ms) != 0) {
        log_error("cluster: bad --cluster-spare-after %s (e.g. 90s, 5m, off)", f->spare_after);
        return -1;
    }
    if (f->heartbeat_ms && f->heartbeat_ms[0]) {
        if (slice_to_int(slice_cstr(f->heartbeat_ms), 10, 10000, &v) != 0) {
            log_error("cluster: bad --cluster-heartbeat-ms");
            return -1;
        }
        c->heartbeat_ms = (uint32_t)v;
    }
    if (f->election_ms && f->election_ms[0]) {
        if (slice_to_int(slice_cstr(f->election_ms), 100, 60000, &v) != 0) {
            log_error("cluster: bad --cluster-election-ms");
            return -1;
        }
        c->election_ms = (uint32_t)v;
    }
    if (c->election_ms < 3 * c->heartbeat_ms) {
        log_error("cluster: the election timeout must be at least three heartbeats");
        return -1;
    }
    c->cluster_id = f->cluster_id;
    c->node_id = id;
    c->dir = f->dir && f->dir[0] ? f->dir : "cluster";
    c->listen = f->listen;
    c->peers = peers;
    c->n_peers = n;
    c->bootstrap = f->bootstrap;
    return 0;
}

group *cluster_start(const cluster_flags *f, void (*on_config)(void *ctx, const char *key), void *ctx, int *role)
{
    group_config c;
    cnet_peer peers[GROUP_MAX_PEERS];
    if (config_from_flags(f, &c, peers, role) != 0)
        return NULL;
    c.on_config = on_config;
    c.hook_ctx = ctx;
    return group_start(&c); /* copies the peers */
}

/* ---- openfsd cluster ---- */

typedef struct {
    cluster_flags f;
    noise_keypair key;
    cnet_peer peers[GROUP_MAX_PEERS];
    size_t n;
} cmd_ctx;

static const cnet_peer *find_peer(const cmd_ctx *c, uint64_t id)
{
    size_t i;
    for (i = 0; i < c->n; i++)
        if (c->peers[i].id == id)
            return &c->peers[i];
    return NULL;
}

/* Run a command on `first` (0: any member, in --peers order), following
 * GROUP_ENOTLEADER answers that name the leader. */
static int run_cmd(cmd_ctx *c, uint64_t first, int cmd, const buf *args, long long *status, buf *out)
{
    uint64_t tried[GROUP_MAX_PEERS * 2];
    size_t nt = 0, i = 0, k;
    uint64_t next = first;
    for (;;) {
        const cnet_peer *p = NULL;
        cadmin *a;
        int rc;
        if (next) {
            p = find_peer(c, next);
            if (p == NULL) {
                log_error("cluster: node %llu is not in --peers", (unsigned long long)next);
                return -1;
            }
            next = 0;
        } else {
            while (i < c->n && p == NULL) {
                p = &c->peers[i++];
                for (k = 0; k < nt; k++)
                    if (tried[k] == p->id)
                        p = NULL;
            }
            if (p == NULL || first)
                break;
        }
        if (nt == sizeof tried / sizeof tried[0])
            break;
        tried[nt++] = p->id;
        a = cadmin_open(c->f.cluster_id, &c->key, p, CONNECT_TIMEOUT_MS);
        if (a == NULL) {
            log_warn("cluster: node %llu (%s) does not answer", (unsigned long long)p->id, p->host);
            if (first)
                return -1;
            continue;
        }
        buf_reset(out);
        rc = cadmin_call(a, cmd, args ? args->p : NULL, args ? args->len : 0, status, out, CALL_TIMEOUT_MS);
        cadmin_close(a);
        if (rc != 0) {
            log_warn("cluster: node %llu gave no answer", (unsigned long long)p->id);
            continue;
        }
        if (*status == GROUP_ENOTLEADER && out->len == 8) {
            rsm_rd r;
            uint64_t leader;
            rsm_rd_init(&r, out->p, 8);
            leader = rsm_get_u64(&r);
            for (k = 0; k < nt; k++)
                if (tried[k] == leader)
                    leader = 0;
            if (leader) {
                next = leader;
                first = 0;
                continue;
            }
        }
        return 0;
    }
    log_error("cluster: no member answered");
    return -1;
}

/* The number after "key": in a status object (0 if absent). */
static uint64_t json_u64(const buf *b, const char *key)
{
    size_t kl = strlen(key), i, n;
    uint64_t v = 0;
    for (i = 0; i + kl + 3 <= b->len; i++) {
        const char *p = b->p + i;
        if (p[0] != '"' || memcmp(p + 1, key, kl) != 0 || p[1 + kl] != '"' || p[2 + kl] != ':')
            continue;
        p += kl + 3;
        for (n = 0; p + n < b->p + b->len && p[n] >= '0' && p[n] <= '9'; n++) {
        }
        if (n == 0 || slice_to_u64(slice_make(p, n), 10, &v) != 0)
            return 0;
        return v;
    }
    return 0;
}

typedef struct {
    const cmd_ctx *c;
    const cnet_peer *p;
    int answered;           /* status came back */
    uint64_t last, snap;    /* its log */
} probe_job;

static void probe_peer(void *arg)
{
    probe_job *j = arg;
    cadmin *a = cadmin_open(j->c->f.cluster_id, &j->c->key, j->p, 1000);
    buf res;
    long long status = 0;
    if (a == NULL)
        return; /* not running (or another group's): nothing to clash with */
    buf_init(&res, CNET_MAX_MSG);
    if (cadmin_call(a, CNET_ADM_STATUS, NULL, 0, &status, &res, 5000) == 0 && status == 0) {
        j->answered = 1;
        j->last = json_u64(&res, "last_index");
        j->snap = json_u64(&res, "snapshot_index");
    }
    cadmin_close(a);
    buf_free(&res);
}

/* Refuse to seed while this node runs, or while another member already
 * belongs to a group under this id: it would found a second history. A
 * member that answers with an empty log is waiting to be added: fine. The
 * members are asked at once. */
static int seed_preflight(cmd_ctx *c, uint64_t self)
{
    probe_job jobs[GROUP_MAX_PEERS];
    thread_t th[GROUP_MAX_PEERS];
    int started[GROUP_MAX_PEERS];
    size_t i;
    int rc = 0;
    for (i = 0; i < c->n; i++) {
        memset(&jobs[i], 0, sizeof jobs[i]);
        jobs[i].c = c;
        jobs[i].p = &c->peers[i];
        started[i] = thread_start(&th[i], probe_peer, &jobs[i]) == 0;
        if (!started[i])
            probe_peer(&jobs[i]);
    }
    for (i = 0; i < c->n; i++)
        if (started[i])
            thread_join(th[i]);
    for (i = 0; i < c->n && rc == 0; i++) {
        const probe_job *j = &jobs[i];
        if (!j->answered)
            continue;
        if (j->p->id == self) {
            log_error("cluster: seed: node %llu is running; stop it first (the seed writes its directory)",
                      (unsigned long long)self);
            rc = -1;
        } else if (j->last || j->snap) {
            log_error("cluster: seed: node %llu already belongs to group \"%s\" (log up to %llu): seed only a "
                      "new group, with a new --cluster-id and empty directories, and start the other members "
                      "without --cluster-bootstrap",
                      (unsigned long long)j->p->id, c->f.cluster_id, (unsigned long long)j->last);
            rc = -1;
        }
    }
    return rc;
}

static int seed_cmd(cmd_ctx *c, const char *source, buf *out)
{
    group_config gc;
    cnet_peer peers[GROUP_MAX_PEERS];
    long long rows[64];
    uint64_t bytes = 0;
    int role = 0;
    size_t i;
    if (source == NULL || source[0] == '\0') {
        log_error("cluster: seed needs the source database: openfsd cluster seed FILE|URL");
        return 2;
    }
    if (store_n_tables > sizeof rows / sizeof rows[0] || config_from_flags(&c->f, &gc, peers, &role) != 0)
        return 1;
    if (seed_preflight(c, gc.node_id) != 0)
        return 1;
    if (group_seed(&gc, source, rows, &bytes) != 0)
        return 1;
    buf_puts(out, "seeded node ");
    buf_put_u64(out, gc.node_id);
    buf_puts(out, " of \"");
    buf_puts(out, gc.cluster_id);
    buf_puts(out, "\" from ");
    buf_puts(out, store_spec_is_pg(source) ? "the PostgreSQL database" : source); /* a URL may hold a password */
    buf_puts(out, "\n");
    for (i = 0; i < store_n_tables; i++) {
        buf_puts(out, "  ");
        buf_puts(out, store_tables[i].name);
        buf_puts(out, ": ");
        buf_put_i64(out, rows[i]);
        buf_puts(out, rows[i] == 1 ? " row\n" : " rows\n");
    }
    buf_puts(out, "verified: every table matches the source row for row\n");
    buf_puts(out, "first snapshot: ");
    buf_put_u64(out, bytes);
    buf_puts(out, " bytes; ");
    buf_put_u64(out, gc.n_peers);
    buf_puts(out, gc.n_peers == 1 ? " member" : " members");
    buf_puts(out, " in the directory\n");
    buf_puts(out, "next: start this node; it leads alone, then adds every other member of --peers. Start them "
                  "with empty directories and without --cluster-bootstrap.\n");
    return 0;
}

int cluster_cmd_main(int argc, char **argv, buf *out)
{
    cmd_ctx *c = calloc(1, sizeof *c);
    const char *cmd = NULL, *arg = NULL;
    uint64_t node = 0, id = 0;
    long long status = 0;
    buf args;
    int i, rc = 1, code = 0;
    if (c == NULL)
        return 1;
    cluster_flags_env(&c->f);
    log_set_level(LOG_WARN);
    for (i = 1; i < argc; i++) {
        const char *val = i + 1 < argc ? argv[i + 1] : NULL;
        int used = cluster_flag(&c->f, argv[i], val);
        if (used) {
            i += used - 1;
        } else if (val && strcmp(argv[i], "--node") == 0) {
            if (slice_to_u64(slice_cstr(val), 10, &node) != 0) {
                free(c);
                return 2;
            }
            i++;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            buf_puts(out, cluster_usage());
            free(c);
            return 0;
        } else if (cmd == NULL && argv[i][0] != '-') {
            cmd = argv[i];
        } else if (arg == NULL && argv[i][0] != '-') {
            arg = argv[i];
        } else {
            buf_puts(out, cluster_usage());
            free(c);
            return 2;
        }
    }
    if (cmd == NULL) {
        buf_puts(out, cluster_usage());
        free(c);
        return 2;
    }
    if (load_key(&c->f, &c->key) != 0) {
        free(c);
        return 1;
    }
    if (strcmp(cmd, "key") == 0) {
        char k[KEY_TEXT_LEN + 1];
        key_text_format(k, c->key.pub);
        buf_puts(out, k);
        buf_putc(out, '\n');
        free(c);
        return 0;
    }
    if (!cluster_enabled(&c->f) || parse_peers(&c->f, c->peers, &c->n) != 0) {
        log_error("cluster: the command needs --cluster-id and --peers");
        free(c);
        return 2;
    }
    if (strcmp(cmd, "seed") == 0) {
        rc = seed_cmd(c, arg, out);
        free(c);
        return rc;
    }
    buf_init(&args, 4096);
    if (strcmp(cmd, "status") == 0) {
        code = CNET_ADM_STATUS;
    } else if (strcmp(cmd, "add") == 0 && arg) {
        cnet_peer p;
        if (cnet_parse_peer(arg, strlen(arg), &p) != 0) {
            log_error("cluster: bad member %s (want id@ip:port#key/voter|witness|spare)", arg);
            goto done;
        }
        code = CNET_ADM_ADD;
        rsm_put_str(&args, arg);
    } else if ((strcmp(cmd, "remove") == 0 || strcmp(cmd, "transfer") == 0) && arg) {
        if (slice_to_u64(slice_cstr(arg), 10, &id) != 0 || id == 0) {
            log_error("cluster: bad node id %s", arg);
            goto done;
        }
        code = cmd[0] == 'r' ? CNET_ADM_REMOVE : CNET_ADM_TRANSFER;
        rsm_put_u64(&args, id);
    } else if (strcmp(cmd, "rotate-key") == 0) {
        code = CNET_ADM_ROTATE_KEY;
    } else {
        buf_puts(out, cluster_usage());
        rc = 2;
        goto done;
    }
    {
        buf res;
        buf_init(&res, CNET_MAX_MSG);
        if (run_cmd(c, node, code, &args, &status, &res) != 0) {
            buf_free(&res);
            goto done;
        }
        if (status != 0) {
            if (status == GROUP_EUNAVAILABLE)
                log_error("cluster: %s", GROUP_READONLY_TEXT);
            else if (code == CNET_ADM_TRANSFER && res.len > 0 && res.len < 200)
                log_error("cluster: refused: %.*s", (int)res.len, res.p);
            else
                log_error("cluster: refused (%lld)", status);
            buf_free(&res);
            goto done;
        }
        if (code == CNET_ADM_STATUS) {
            buf_put(out, res.p, res.len);
            buf_putc(out, '\n');
        } else if (code == CNET_ADM_TRANSFER) {
            buf_puts(out, "leadership transfer to ");
            buf_put_u64(out, id);
            buf_puts(out, " started\n");
        } else {
            buf_puts(out, "ok: committed\n");
        }
        buf_free(&res);
    }
    rc = 0;
done:
    buf_free(&args);
    free(c);
    return rc;
}
