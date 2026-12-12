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
           "  --cluster-dir DIR  Raft log, snapshots and the store copy (default cluster)\n"
           "  --cluster-key PATH this node's private key (default DIR/node.key, created if missing)\n"
           "  --cluster-bootstrap  found a new group with --peers as its first members (first start\n"
           "                     of each founder only; a node added later starts without it)\n"
           "  --cluster-spare-after D  promote a spare once a voter is silent this long (default 5m,\n"
           "                     off = never)\n"
           "  A witness (role in --peers) runs only the group: no FSD, no web.\n"
           "\n"
           "       openfsd cluster key|status|add|remove|transfer|rotate-key [flags]\n"
           "  key                print this node's public key (creates the key file if needed)\n"
           "  status [--node N]  the group as node N (default: the first that answers) sees it\n"
           "  add SPEC           add a member: id@ip:port#key/voter|witness|spare\n"
           "  remove ID          remove a member\n"
           "  transfer ID        hand leadership to member ID\n"
           "  rotate-key         new token-signing key (old ones stay valid until rotated out)\n"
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

group *cluster_start(const cluster_flags *f, void (*on_config)(void *ctx, const char *key), void *ctx, int *role)
{
    group_config c;
    cnet_peer peers[GROUP_MAX_PEERS];
    size_t n = 0, i;
    uint64_t id;
    int v;
    group_config_defaults(&c);
    if (f->node_id == NULL || slice_to_u64(slice_cstr(f->node_id), 10, &id) != 0 || id == 0) {
        log_error("cluster: --node-id must be a number from 1");
        return NULL;
    }
    if (parse_peers(f, peers, &n) != 0 || load_key(f, &c.key) != 0)
        return NULL;
    for (i = 0; i < n; i++)
        if (peers[i].id == id) {
            if (memcmp(peers[i].pub, c.key.pub, 32) != 0) {
                char k[KEY_TEXT_LEN + 1];
                key_text_format(k, c.key.pub);
                log_error("cluster: --peers lists another key for node %llu than this node's (%s)",
                          (unsigned long long)id, k);
                return NULL;
            }
            *role = peers[i].role;
        }
    if (f->spare_after && f->spare_after[0] && parse_ms(f->spare_after, &c.spare_after_ms) != 0) {
        log_error("cluster: bad --cluster-spare-after %s (e.g. 90s, 5m, off)", f->spare_after);
        return NULL;
    }
    if (f->heartbeat_ms && f->heartbeat_ms[0]) {
        if (slice_to_int(slice_cstr(f->heartbeat_ms), 10, 10000, &v) != 0) {
            log_error("cluster: bad --cluster-heartbeat-ms");
            return NULL;
        }
        c.heartbeat_ms = (uint32_t)v;
    }
    if (f->election_ms && f->election_ms[0]) {
        if (slice_to_int(slice_cstr(f->election_ms), 100, 60000, &v) != 0) {
            log_error("cluster: bad --cluster-election-ms");
            return NULL;
        }
        c.election_ms = (uint32_t)v;
    }
    if (c.election_ms < 3 * c.heartbeat_ms) {
        log_error("cluster: the election timeout must be at least three heartbeats");
        return NULL;
    }
    c.cluster_id = f->cluster_id;
    c.node_id = id;
    c.dir = f->dir && f->dir[0] ? f->dir : "cluster";
    c.listen = f->listen;
    c.peers = peers;
    c.n_peers = n;
    c.bootstrap = f->bootstrap;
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
