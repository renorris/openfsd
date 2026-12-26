/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The cluster layer: framing and peer lists (cnet), the replicated state
 * machine (rsm: apply, results, retries applied once, snapshots), and a
 * three-node group over loopback (group: elections, forwarded writes,
 * linearizable reads, sector fencing, token keys, failover, read-only), and
 * seeding a new group from an existing database (rsm_seed, group_seed). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "log_args.h"
#include "suites.h"

#include "cluster/cnet.h"
#include "cluster/group.h"
#include "cluster/raft_node.h"
#include "cluster/rsm.h"
#include "core/log.h"
#include "core/text.h"
#include "crypto/crypto.h"
#include "crypto/keytext.h"
#include "core/compat.h"
#include "db/backup.h"
#include "db/db.h"
#include "net/fs.h"
#include "net/loop.h"
#include "sqlite3.h"
#include "store_env.h"
#include "text/server.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */

static void test_cnet(void)
{
    cnet_hello h, back;
    uint8_t b[256];
    size_t n;
    cnet_peer peers[4];
    char err[200], key[KEY_TEXT_LEN + 1];
    uint8_t pub[32];
    char spec[512];
    cnet_rx rx;
    uint8_t frag[64];

    T_CASE("cnet hello");
    memset(&h, 0, sizeof h);
    h.kind = CNET_HELLO_PEER;
    h.node_id = 0x0102030405060708ull;
    memcpy(h.cluster, "east", 5);
    n = cnet_hello_encode(&h, b, sizeof b);
    T_ASSERT(n > 0);
    T_EQ_INT(cnet_hello_decode(b, n, &back), 0);
    T_EQ_INT(back.kind, CNET_HELLO_PEER);
    T_ASSERT(back.node_id == h.node_id);
    T_EQ_STR(back.cluster, "east");
    T_EQ_INT(cnet_hello_decode(b, n - 1, &back), -1);
    b[0] = 'X';
    T_EQ_INT(cnet_hello_decode(b, n, &back), -1);

    T_EQ_INT((int)cnet_hello_encode(&h, b, sizeof b), 15 + 4); /* no levels: the form older releases read */
    T_CASE("cnet hello levels and version");
    h.compat = 3;
    h.compat_min = 2;
    memcpy(h.version, "v2.1.0-rc.1", 12);
    n = cnet_hello_encode(&h, b, sizeof b);
    T_ASSERT(n > 0);
    memset(&back, 0, sizeof back);
    T_EQ_INT(cnet_hello_decode(b, n, &back), 0);
    T_EQ_INT(back.compat, 3);
    T_EQ_INT(back.compat_min, 2);
    T_EQ_STR(back.version, "v2.1.0-rc.1");
    /* a newer release may append more: skipped */
    b[n] = 0xaa;
    b[n + 1] = 0xbb;
    T_EQ_INT(cnet_hello_decode(b, n + 2, &back), 0);
    T_EQ_STR(back.version, "v2.1.0-rc.1");
    /* a release before levels: the cluster id ends it */
    T_EQ_INT(cnet_hello_decode(b, 15 + 4, &back), 0);
    T_EQ_INT(back.compat, 0);
    T_EQ_STR(back.version, "");
    T_EQ_INT(cnet_hello_decode(b, 15 + 4 + 3, &back), -1); /* levels cut short */
    T_EQ_INT(cnet_hello_decode(b, n - 1, &back), -1);       /* version cut short */
    b[n - 2] = ' ';
    T_EQ_INT(cnet_hello_decode(b, n, &back), -1); /* not a version */

    T_CASE("cnet peers");
    memset(pub, 7, sizeof pub);
    key_text_format(key, pub);
    snprintf(spec, sizeof spec, "1@10.0.0.1:7000#%s,2@[::1]:7001#%s/witness,30@10.0.0.3:7002#%s/spare", key, key,
             key);
    T_EQ_INT(cnet_parse_peers(spec, peers, 4, &n, err, sizeof err), 0);
    T_EQ_INT((int)n, 3);
    T_ASSERT(peers[0].id == 1 && peers[0].port == 7000 && peers[0].role == CNET_ROLE_VOTER);
    T_EQ_STR(peers[1].host, "::1");
    T_EQ_INT(peers[1].role, CNET_ROLE_WITNESS);
    T_ASSERT(peers[2].id == 30 && peers[2].role == CNET_ROLE_SPARE);
    T_ASSERT(memcmp(peers[0].pub, pub, 32) == 0);
    snprintf(spec, sizeof spec, "1@10.0.0.1:7000#%s,1@10.0.0.2:7000#%s", key, key);
    T_EQ_INT(cnet_parse_peers(spec, peers, 4, &n, err, sizeof err), -1); /* duplicate id */
    T_EQ_INT(cnet_parse_peers("1@host.example:7000#abc", peers, 4, &n, err, sizeof err), -1);
    snprintf(spec, sizeof spec, "0@10.0.0.1:7000#%s", key);
    T_EQ_INT(cnet_parse_peers(spec, peers, 4, &n, err, sizeof err), -1); /* id 0 */
    snprintf(spec, sizeof spec, "1@10.0.0.1:7000#%s/boss", key);
    T_EQ_INT(cnet_parse_peers(spec, peers, 4, &n, err, sizeof err), -1);

    T_CASE("cnet reassembly");
    cnet_rx_init(&rx);
    frag[0] = CNET_RAFT | 0x80;
    memcpy(frag + 1, "abc", 3);
    T_EQ_INT(cnet_rx_feed(&rx, frag, 4), 0);
    frag[0] = CNET_RAFT;
    memcpy(frag + 1, "de", 2);
    T_EQ_INT(cnet_rx_feed(&rx, frag, 3), 1);
    T_EQ_INT(rx.kind, CNET_RAFT);
    T_EQ_MEM(rx.b.p, rx.b.len, "abcde");
    frag[0] = CNET_FWD_REQ | 0x80;
    T_EQ_INT(cnet_rx_feed(&rx, frag, 2), 0);
    frag[0] = CNET_RAFT; /* kind changes mid-message */
    T_EQ_INT(cnet_rx_feed(&rx, frag, 2), -1);
    cnet_rx_free(&rx);
    cnet_rx_init(&rx);
    frag[0] = 99;
    T_EQ_INT(cnet_rx_feed(&rx, frag, 2), -1);
    T_EQ_INT(cnet_rx_feed(&rx, frag, 0), -1);
    cnet_rx_free(&rx);
}

/* ---- the state machine, driven by hand ---- */

static uint64_t next_index;

static void apply_op(rsm *m, const buf *op, buf *res)
{
    raft_entry e;
    memset(&e, 0, sizeof e);
    e.term = 1;
    e.index = ++next_index;
    e.type = RAFT_ENTRY_NORMAL;
    e.data = (const unsigned char *)op->p;
    e.len = (uint32_t)op->len;
    buf_reset(res);
    rsm_sm.apply(m, &e, res);
}

static int rc_of(const buf *res)
{
    rsm_rd r;
    return rsm_result_rc(&r, res->p, res->len);
}

static void digest_all(store *s, unsigned char out[32 * 16])
{
    size_t i;
    memset(out, 0, 32 * 16);
    for (i = 0; i < store_n_tables && i < 16; i++) {
        long long rows;
        T_EQ_INT(store_digest(s, &store_tables[i], out + 32 * i, &rows), 0);
    }
}

static void test_rsm(void)
{
    rsm *a = rsm_open(":memory:", NULL), *b = rsm_open(":memory:", NULL);
    buf op, res, snap;
    store_audit au;
    store_sector c, got;
    store_audit list[8];
    rsm_member mem;
    rsm_key keys[4];
    rsm_rd rd;
    int n;
    unsigned char da[32 * 16], db[32 * 16];

    T_CASE("rsm apply");
    T_ASSERT(a != NULL && b != NULL);
    if (a == NULL || b == NULL)
        return;
    next_index = 0;
    buf_init(&op, 1 << 16);
    buf_init(&res, 1 << 16);
    buf_init(&snap, 1 << 24);
    rsm_enc_config_set(&op, "WELCOME_MESSAGE", "hello");
    rsm_op_set_id(&op, 1, 1);
    apply_op(a, &op, &res);
    T_EQ_INT(rc_of(&res), 0);
    {
        char v[64];
        T_EQ_INT(store_config_get(rsm_local(a), "WELCOME_MESSAGE", v, sizeof v), 0);
        T_EQ_STR(v, "hello");
    }

    T_CASE("rsm retry applies once");
    memset(&au, 0, sizeof au);
    au.at = 1000;
    memcpy(au.action, "x", 2);
    buf_reset(&op);
    rsm_enc_audit(&op, &au);
    rsm_op_set_id(&op, 7, 42);
    apply_op(a, &op, &res);
    T_EQ_INT(rc_of(&res), 0);
    apply_op(a, &op, &res); /* the same (origin, seq) again: the first result */
    T_EQ_INT(rc_of(&res), 0);
    T_EQ_INT(store_audit_list(rsm_local(a), 0, list, 8, &n), 0);
    T_EQ_INT(n, 1);

    T_CASE("rsm sector fencing");
    memset(&c, 0, sizeof c);
    memcpy(c.name, "EDGG", 5);
    memcpy(c.callsign, "EDGG_CTR", 9);
    c.owner_cid = 100;
    c.owner_session = 1;
    c.claimed_at = 1000;
    c.lease_until = 1060;
    buf_reset(&op);
    rsm_enc_sector_claim(&op, &c, 1000);
    rsm_op_set_id(&op, 7, 43);
    apply_op(a, &op, &res);
    T_EQ_INT(rsm_result_rc(&rd, res.p, res.len), 0);
    rsm_dec_sector(&rd, &got);
    T_ASSERT(got.term >= 1 && got.owner_session == 1);
    c.owner_session = 2; /* someone else while the lease runs */
    buf_reset(&op);
    rsm_enc_sector_claim(&op, &c, 1010);
    rsm_op_set_id(&op, 7, 44);
    apply_op(a, &op, &res);
    T_EQ_INT(rc_of(&res), STORE_CONFLICT);
    buf_reset(&op); /* after it ran out: a new owner, a higher term */
    rsm_enc_sector_claim(&op, &c, 1061);
    rsm_op_set_id(&op, 7, 45);
    apply_op(a, &op, &res);
    {
        store_sector g2;
        T_EQ_INT(rsm_result_rc(&rd, res.p, res.len), 0);
        rsm_dec_sector(&rd, &g2);
        T_ASSERT(g2.owner_session == 2 && g2.term > got.term);
    }

    T_CASE("rsm members and keys");
    memset(&mem, 0, sizeof mem);
    mem.id = 3;
    mem.role = RSM_ROLE_VOTER;
    memcpy(mem.addr, "10.0.0.3:7000", 14);
    buf_reset(&op);
    rsm_enc_members(&op, &mem, 1);
    rsm_op_set_id(&op, 1, 2);
    apply_op(a, &op, &res);
    T_EQ_INT(rc_of(&res), 0);
    {
        rsm_member out[4];
        T_EQ_INT((int)rsm_members(a, out, 4), 1);
        T_ASSERT(out[0].id == 3);
    }
    for (n = 0; n < 4; n++) {
        uint8_t k[32];
        memset(k, n + 1, sizeof k);
        buf_reset(&op);
        rsm_op_begin(&op, RSM_KEY_ADD);
        rsm_put_i64(&op, 2000 + n);
        rsm_put_raw(&op, k, 32);
        rsm_op_set_id(&op, 1, (uint64_t)(10 + n));
        apply_op(a, &op, &res);
        T_EQ_INT(rc_of(&res), 0);
    }
    T_EQ_INT((int)rsm_keys(a, keys, 4), RSM_MAX_KEYS);
    T_EQ_INT(keys[0].key[0], 4); /* newest first */

    T_CASE("token keys: a new one signs once every server had time to hear of it");
    {
        /* created 2003, 2002, 2001: keys 4, 3, 2 */
        static const struct { long long now; int first, second, third; } o[] = {
            {2003 + RSM_KEY_SETTLE_S, 4, 3, 2}, {2002 + RSM_KEY_SETTLE_S, 3, 4, 2},
            {2001 + RSM_KEY_SETTLE_S, 2, 4, 3}, {2000 + RSM_KEY_SETTLE_S, 2, 4, 3}, {0, 2, 4, 3},
        };
        for (n = 0; n < (int)(sizeof o / sizeof o[0]); n++) {
            rsm_key k[RSM_MAX_KEYS];
            memcpy(k, keys, sizeof k);
            rsm_keys_order(k, RSM_MAX_KEYS, o[n].now);
            T_EQ_INT(k[0].key[0], o[n].first);
            T_EQ_INT(k[1].key[0], o[n].second);
            T_EQ_INT(k[2].key[0], o[n].third);
        }
        rsm_keys_order(keys, 1, 0); /* the only one signs, however new */
        T_EQ_INT(keys[0].key[0], 4);
    }

    T_CASE("rsm snapshot round trip");
    T_EQ_INT(rsm_sm.save(a, &snap), 0);
    T_EQ_INT(rsm_sm.restore(b, (const unsigned char *)snap.p, snap.len), 0);
    T_ASSERT(rsm_applied(b) == rsm_applied(a));
    T_ASSERT(rsm_chain(b) == rsm_chain(a));
    digest_all(rsm_local(a), da);
    digest_all(rsm_local(b), db);
    for (n = 0; n < 16; n++)
        if (memcmp(da + 32 * n, db + 32 * n, 32) != 0)
            t_fail(__FILE__, __LINE__, "table %s differs after restore", store_tables[n].name);
    T_EQ_INT((int)rsm_keys(b, keys, 4), RSM_MAX_KEYS);
    /* The retry memory travels with the snapshot. */
    buf_reset(&op);
    rsm_enc_audit(&op, &au);
    rsm_op_set_id(&op, 7, 42);
    apply_op(b, &op, &res);
    T_EQ_INT(store_audit_list(rsm_local(b), 0, list, 8, &n), 0);
    T_EQ_INT(n, 1);
    T_EQ_INT(rsm_sm.restore(b, (const unsigned char *)snap.p, snap.len / 2), -1); /* truncated */

    buf_free(&op);
    buf_free(&res);
    buf_free(&snap);
    rsm_close(a);
    rsm_close(b);
}

/* ---- three nodes over loopback ---- */

#define N3 3

static int wait_leader(group **g, int skip, uint64_t *leader, long long ms)
{
    long long end = loop_now_ms() + ms;
    while (loop_now_ms() < end) {
        int i;
        for (i = 0; i < N3; i++) {
            group_status st;
            if (i == skip || g[i] == NULL)
                continue;
            group_status_get(g[i], &st);
            if (st.leader && st.writable && (int)st.leader - 1 != skip) {
                *leader = st.leader;
                return 0;
            }
        }
        thread_sleep_ms(20);
    }
    return -1;
}

/* Where temporary files go: $TMPDIR, else Windows' %TEMP% / %TMP%, else /tmp. */
static const char *tmp_root(void)
{
    static const char *const names[] = {"TMPDIR", "TEMP", "TMP"};
    size_t i;
    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        const char *t = getenv(names[i]);
        if (t != NULL && t[0] != '\0')
            return t;
    }
    return "/tmp";
}

static void test_group(void)
{
    char dirs[N3][512];
    cnet_peer peers[N3];
    group_config cfg[N3];
    group *g[N3];
    const char *tmp = tmp_root();
    uint16_t base;
    uint64_t leader = 0, r;
    int i, rc;
    store_sector sec;
    rsm_key keys[4];
    char v[64];

    T_CASE("group over loopback");
    if (crypto_random(&r, sizeof r) != 0)
        return;
    base = (uint16_t)(20000 + (r % 20000));
    for (i = 0; i < N3; i++) {
        group_config_defaults(&cfg[i]);
        T_EQ_INT(noise_keypair_generate(&cfg[i].key), 0);
        peers[i].id = (uint64_t)i + 1;
        peers[i].role = CNET_ROLE_VOTER;
        memcpy(peers[i].host, "127.0.0.1", 10);
        peers[i].port = (uint16_t)(base + i);
        memcpy(peers[i].pub, cfg[i].key.pub, 32);
        snprintf(dirs[i], sizeof dirs[i], "%s/openfsd-group-%llu-%d", tmp,
                 (unsigned long long)(r >> 20), i + 1);
    }
    for (i = 0; i < N3; i++) {
        cfg[i].cluster_id = "unit";
        cfg[i].node_id = (uint64_t)i + 1;
        cfg[i].dir = dirs[i];
        cfg[i].peers = peers;
        cfg[i].n_peers = N3;
        cfg[i].bootstrap = 1;
        cfg[i].heartbeat_ms = 50;
        cfg[i].election_ms = 300;
        cfg[i].write_timeout_ms = 3000;
        cfg[i].read_timeout_ms = 3000;
        cfg[i].snapshot_every = 64;
        g[i] = group_start(&cfg[i]);
        T_ASSERT(g[i] != NULL);
    }
    if (g[0] == NULL || g[1] == NULL || g[2] == NULL)
        goto done;
    T_EQ_INT(wait_leader(g, -1, &leader, 10000), 0);

    T_CASE("group writes from every node");
    for (i = 0; i < N3; i++) {
        char val[16];
        snprintf(val, sizeof val, "v%d", i);
        T_EQ_INT(store_config_set(group_store(g[i]), "WELCOME_MESSAGE", val), 0);
        T_EQ_INT(group_barrier(g[(i + 1) % N3]), 0);
        T_EQ_INT(store_config_get(group_local_store(g[(i + 1) % N3]), "WELCOME_MESSAGE", v, sizeof v), 0);
        T_EQ_STR(v, val);
    }
    for (i = 0; i < 100; i++) /* past a snapshot */
        T_EQ_INT(store_config_set(group_store(g[i % N3]), "FSD_SERVER_LOCATION", "x"), 0);

    T_CASE("group sectors and keys");
    T_EQ_INT(group_sector_claim(g[0], "EDWW", 100, 11, "EDWW_CTR", 60, &sec), 0);
    T_EQ_INT(group_sector_claim(g[1], "EDWW", 200, 22, "EDWW_N_CTR", 60, &sec), STORE_CONFLICT);
    T_ASSERT(sec.owner_session == 11);
    T_EQ_INT(group_sector_hold(g[2], "EDWW", 11, 30, &sec), 0);
    T_EQ_INT(group_sector_release(g[2], "EDWW", 11), 0);
    T_EQ_INT(group_sector_claim(g[1], "EDWW", 200, 22, "EDWW_N_CTR", 60, &sec), 0);
    T_ASSERT(sec.owner_session == 22);
    {
        long long end = loop_now_ms() + 5000; /* the leader creates the first key */
        while (group_token_keys(g[2], keys, 4) == 0 && loop_now_ms() < end)
            thread_sleep_ms(20);
    }
    T_EQ_INT((int)group_token_keys(g[2], keys, 4), 1);
    T_EQ_INT(group_token_key_rotate(g[2]), 0);
    T_EQ_INT(group_barrier(g[0]), 0);
    T_EQ_INT((int)group_token_keys(g[0], &keys[1], 3), 2);
    T_ASSERT(memcmp(keys[1].key, keys[0].key, 32) == 0); /* the first one still signs */
    T_ASSERT(keys[2].id == keys[1].id + 1u);

    T_CASE("group failover");
    {
        int li = (int)leader - 1;
        uint64_t nl = 0;
        group_stop(g[li]);
        g[li] = NULL;
        T_EQ_INT(wait_leader(g, li, &nl, 10000), 0);
        T_ASSERT(nl != leader);
        rc = store_config_set(group_store(g[(li + 1) % N3]), "FSD_SERVER_LOCATION", "after");
        T_EQ_INT(rc, 0);

        T_CASE("group read-only without a majority");
        group_stop(g[(li + 1) % N3]);
        g[(li + 1) % N3] = NULL;
        i = (li + 2) % N3;
        T_EQ_INT(store_config_set(group_store(g[i]), "FSD_SERVER_LOCATION", "lost"), -1);
        T_ASSERT(store_unavailable(group_store(g[i])) != NULL);
        T_EQ_INT(store_config_get(group_store(g[i]), "FSD_SERVER_LOCATION", v, sizeof v), 0); /* local */
        T_EQ_STR(v, "after");
        {
            store_user u;
            T_ASSERT(store_user_get(group_store(g[i]), 1, &u) < 0); /* authority read refused */
        }
        {
            char why[128];
            T_EQ_INT(group_ready(g[i], why, sizeof why), 0);
        }
    }
done:
    for (i = 0; i < N3; i++)
        group_stop(g[i]);
    for (i = 0; i < N3; i++) {
        char p[2048];
        static const char *files[] = {"raft.log", "raft.snap", "raft.snap.tmp", "raft.hs", "store.db",
                                      "store.db-wal", "store.db-shm", "store.db-journal", "raft.log.tmp"};
        size_t k;
        for (k = 0; k < sizeof files / sizeof files[0]; k++) {
            snprintf(p, sizeof p, "%s/%s", dirs[i], files[k]);
            remove(p);
        }
        remove(dirs[i]);
    }
}

/* A rolling update across a level: the group stays at the old level while
 * any member lacks the new one, rises once all have it, and a member that
 * goes back to the old release stops instead of misreading the group. */
static int wait_level(group *g, int level, long long ms)
{
    long long end = loop_now_ms() + ms;
    group_status st;
    while (loop_now_ms() < end) {
        group_status_get(g, &st);
        if (st.level == level)
            return 0;
        thread_sleep_ms(20);
    }
    return -1;
}

/* why says: the group runs at this level, which is above this release's. */
static int halted_by_level(const char *why, int level)
{
    log_args a;
    return log_args_get(why, TE(server_cluster_log_halt_level_new), &a) && atoi(a.a[0]) == level;
}

static void test_group_level(void)
{
    char dirs[N3][512];
    cnet_peer peers[N3];
    group_config cfg[N3];
    group *g[N3];
    const char *tmp = tmp_root();
    uint16_t base;
    uint64_t leader = 0, r;
    int i;
    group_status st;
    char why[256];
    log_args la;

    T_CASE("group level: held while a member lacks it");
    memset(g, 0, sizeof g);
    if (crypto_random(&r, sizeof r) != 0)
        return;
    base = (uint16_t)(20000 + (r % 20000));
    for (i = 0; i < N3; i++) {
        group_config_defaults(&cfg[i]);
        T_EQ_INT(noise_keypair_generate(&cfg[i].key), 0);
        peers[i].id = (uint64_t)i + 1;
        peers[i].role = CNET_ROLE_VOTER;
        memcpy(peers[i].host, "127.0.0.1", 10);
        peers[i].port = (uint16_t)(base + i);
        memcpy(peers[i].pub, cfg[i].key.pub, 32);
        snprintf(dirs[i], sizeof dirs[i], "%s/openfsd-level-%llu-%d", tmp, (unsigned long long)(r >> 20), i + 1);
    }
    for (i = 0; i < N3; i++) {
        cfg[i].cluster_id = "unit";
        cfg[i].node_id = (uint64_t)i + 1;
        cfg[i].dir = dirs[i];
        cfg[i].peers = peers;
        cfg[i].n_peers = N3;
        cfg[i].bootstrap = 1;
        cfg[i].heartbeat_ms = 50;
        cfg[i].election_ms = 300;
        cfg[i].write_timeout_ms = 3000;
        cfg[i].read_timeout_ms = 3000;
        cfg[i].level_after_ms = 400;
        cfg[i].compat = i == 0 ? 1 : 2; /* node 1 still runs the older release */
        g[i] = group_start(&cfg[i]);
        T_ASSERT(g[i] != NULL);
    }
    if (g[0] == NULL || g[1] == NULL || g[2] == NULL)
        goto done;
    T_EQ_INT(wait_leader(g, -1, &leader, 10000), 0);
    T_EQ_INT(store_config_set(group_store(g[1]), "WELCOME_MESSAGE", "one"), 0);
    thread_sleep_ms(1500); /* well past level_after_ms */
    for (i = 0; i < N3; i++) {
        group_status_get(g[i], &st);
        T_EQ_INT(st.level, 1);
        T_EQ_INT(st.halted[0], 0);
    }
    group_status_get(g[leader - 1], &st);
    T_EQ_INT(st.level_target, 1);
    /* What needs the next level says so, and nothing reaches the log. */
    {
        store_user u;
        char tag[STORE_LANGUAGE_MAX];
        memset(&u, 0, sizeof u);
        u.cid = 77;
        memcpy(u.password_hash, "h", 2);
        u.network_rating = 1;
        T_EQ_INT(store_user_create(group_store(g[1]), &u), 0);
        T_EQ_INT(group_level(g[1]), 1);
        T_EQ_INT(store_language_set(group_store(g[1]), 77, "de"), STORE_TOO_OLD);
        T_EQ_INT(store_language_get(group_store(g[1]), 77, tag, sizeof tag), 0);
        T_EQ_STR(tag, "");
    }
    {
        int seen = 0;
        size_t k;
        for (k = 0; k < st.n_members; k++)
            if (st.members[k].id == 1 && st.members[k].compat == 1 && st.members[k].version[0])
                seen = 1;
        T_ASSERT(seen);
    }

    T_CASE("group level: rises once every member has it");
    group_stop(g[0]);
    cfg[0].compat = 2; /* node 1 updated */
    g[0] = group_start(&cfg[0]);
    T_ASSERT(g[0] != NULL);
    if (g[0] == NULL)
        goto done;
    for (i = 0; i < N3; i++)
        T_EQ_INT(wait_level(g[i], 2, 10000), 0);
    T_EQ_INT(store_config_set(group_store(g[0]), "WELCOME_MESSAGE", "two"), 0);
    T_EQ_INT(store_language_set(group_store(g[0]), 78, "de"), STORE_NOT_FOUND);
    T_EQ_INT(store_language_set(group_store(g[0]), 77, "de"), 0);
    for (i = 0; i < N3; i++) {
        char tag[STORE_LANGUAGE_MAX];
        T_EQ_INT(group_barrier(g[i]), 0);
        T_EQ_INT(store_language_get(group_store(g[i]), 77, tag, sizeof tag), 0);
        T_EQ_STR(tag, "de");
    }

    T_CASE("group level: a member put back on the older release stops");
    T_EQ_INT(wait_leader(g, -1, &leader, 10000), 0);
    i = leader == 3 ? 1 : 2; /* a follower */
    group_stop(g[i]);
    cfg[i].compat = 1;
    g[i] = group_start(&cfg[i]);
    T_ASSERT(g[i] != NULL);
    if (g[i] == NULL)
        goto done;
    {
        long long end = loop_now_ms() + 10000;
        do {
            group_status_get(g[i], &st);
            if (st.failed)
                break;
            thread_sleep_ms(20);
        } while (loop_now_ms() < end);
    }
    T_EQ_INT(st.failed, 1);
    T_ASSERT(halted_by_level(st.halted, 2));
    T_EQ_INT(group_ready(g[i], why, sizeof why), 0);
    T_ASSERT(log_args_get(why, TE(server_cluster_log_not_ready_halted), &la));
    T_EQ_STR(la.a[0], st.halted);
    {
        buf j;
        buf_init(&j, 1 << 14);
        group_status_json(&st, &j);
        buf_putc(&j, '\0');
        T_ASSERT(strstr(j.p, "\"halted\":") != NULL && strstr(j.p, "\"compat\":1") != NULL);
        buf_free(&j);
    }
    /* the others carry on */
    T_EQ_INT(store_config_set(group_store(g[(i + 1) % N3]), "WELCOME_MESSAGE", "three"), 0);
done:
    for (i = 0; i < N3; i++)
        group_stop(g[i]);
    for (i = 0; i < N3; i++) {
        char p[2048];
        static const char *files[] = {"raft.log", "raft.snap", "raft.snap.tmp", "raft.hs", "store.db",
                                      "store.db-wal", "store.db-shm", "store.db-journal", "raft.log.tmp"};
        size_t k;
        for (k = 0; k < sizeof files / sizeof files[0]; k++) {
            snprintf(p, sizeof p, "%s/%s", dirs[i], files[k]);
            remove(p);
        }
        remove(dirs[i]);
    }
}

/* From three members to one, the leader leaving each time: whoever stays
 * takes over and still takes writes. With two members the one that stays
 * needs the vote of the one that leaves, so they have to keep talking until
 * the configuration has let it go. */
static void test_group_remove(void)
{
    char dirs[N3][512];
    cnet_peer peers[N3];
    group_config cfg[N3];
    group *g[N3];
    const char *tmp = tmp_root();
    uint16_t base;
    uint64_t leader = 0, r;
    int i, left, rc;

    T_CASE("group members leave, the leader first");
    if (crypto_random(&r, sizeof r) != 0)
        return;
    base = (uint16_t)(20000 + (r % 20000));
    for (i = 0; i < N3; i++) {
        group_config_defaults(&cfg[i]);
        T_EQ_INT(noise_keypair_generate(&cfg[i].key), 0);
        peers[i].id = (uint64_t)i + 1;
        peers[i].role = CNET_ROLE_VOTER;
        memcpy(peers[i].host, "127.0.0.1", 10);
        peers[i].port = (uint16_t)(base + i);
        memcpy(peers[i].pub, cfg[i].key.pub, 32);
        snprintf(dirs[i], sizeof dirs[i], "%s/openfsd-remove-%llu-%d", tmp, (unsigned long long)(r >> 20), i + 1);
    }
    for (i = 0; i < N3; i++) {
        cfg[i].cluster_id = "unit";
        cfg[i].node_id = (uint64_t)i + 1;
        cfg[i].dir = dirs[i];
        cfg[i].peers = peers;
        cfg[i].n_peers = N3;
        cfg[i].bootstrap = 1;
        cfg[i].heartbeat_ms = 50;
        cfg[i].election_ms = 300;
        cfg[i].write_timeout_ms = 3000;
        cfg[i].read_timeout_ms = 3000;
        g[i] = group_start(&cfg[i]);
        T_ASSERT(g[i] != NULL);
    }
    if (g[0] == NULL || g[1] == NULL || g[2] == NULL)
        goto done;
    T_EQ_INT(wait_leader(g, -1, &leader, 10000), 0);
    T_EQ_INT(store_config_set(group_store(g[0]), "WELCOME_MESSAGE", "three"), 0);
    for (left = 2; left >= 1; left--) {
        long long end = loop_now_ms() + 10000;
        int gone = (int)leader - 1, ok = 0;
        group_status st;
        char why[256];
        /* refused until the leader has recorded the founding members */
        while ((rc = group_member_remove(g[gone], leader)) == 1 && loop_now_ms() < end)
            thread_sleep_ms(50);
        T_EQ_INT(rc, 0);
        while (!ok && loop_now_ms() < end) {
            thread_sleep_ms(20);
            for (i = 0; i < N3 && !ok; i++) {
                if (g[i] == NULL || i == gone)
                    continue;
                group_status_get(g[i], &st);
                ok = st.leader == (uint64_t)i + 1 && st.n_members == (size_t)left &&
                     group_ready(g[i], why, sizeof why) == 1;
                if (ok)
                    leader = (uint64_t)i + 1;
            }
        }
        T_ASSERT(ok);
        group_stop(g[gone]);
        g[gone] = NULL;
        if (!ok)
            goto done;
        T_EQ_INT(store_config_set(group_store(g[leader - 1]), "WELCOME_MESSAGE", left == 2 ? "two" : "one"), 0);
    }
done:
    for (i = 0; i < N3; i++)
        group_stop(g[i]);
    for (i = 0; i < N3; i++) {
        char p[2048];
        static const char *files[] = {"raft.log", "raft.snap", "raft.snap.tmp", "raft.hs", "store.db",
                                      "store.db-wal", "store.db-shm", "store.db-journal", "raft.log.tmp"};
        size_t k;
        for (k = 0; k < sizeof files / sizeof files[0]; k++) {
            snprintf(p, sizeof p, "%s/%s", dirs[i], files[k]);
            remove(p);
        }
        remove(dirs[i]);
    }
}

/* ---- seeding a group from a database ---- */

static char seed_tmp[512];

static const char *tpath(char *out, size_t cap, const char *name)
{
    if (snprintf(out, cap, "%s/%s", seed_tmp, name) >= (int)cap)
        out[0] = '\0';
    return out;
}

static void rm_db(const char *path)
{
    static const char *const sfx[] = {"", "-wal", "-shm", "-journal", ".tmp"};
    char p[1100];
    size_t i;
    for (i = 0; i < sizeof sfx / sizeof sfx[0]; i++) {
        if (snprintf(p, sizeof p, "%s%s", path, sfx[i]) < (int)sizeof p)
            remove(p);
    }
}

static void rm_node_dir(const char *dir)
{
    static const char *const files[] = {"raft.log", "raft.snap", "raft.snap.tmp", "raft.log.tmp", "store.db",
                                        "store.db-wal", "store.db-shm", "store.db-journal", "seed-source.db",
                                        "seed-source.db-wal", "seed-source.db-shm", "seed-source.db.tmp"};
    char p[1100];
    size_t k;
    for (k = 0; k < sizeof files / sizeof files[0]; k++) {
        if (snprintf(p, sizeof p, "%s/%s", dir, files[k]) < (int)sizeof p)
            remove(p);
    }
    remove(dir);
}

/* A row in every table a single server writes, n accounts. */
static void seed_fill(store *d, int n)
{
    store_user u;
    unsigned char h[32], c[32];
    store_flightplan fp;
    store_booking b;
    store_ban ban;
    store_audit a;
    store_sector sc, out;
    long long id;
    int i, first = 0;
    for (i = 0; i < n; i++) {
        memset(&u, 0, sizeof u);
        u.network_rating = 1 + i % 12;
        memcpy(u.password_hash, "$2a$10$hash", 12);
        snprintf(u.first_name, sizeof u.first_name, "First%d", i);
        memcpy(u.email, "pilot@example.org", 18);
        T_EQ_INT(store_user_create(d, &u), 0);
        if (i == 0)
            first = u.cid;
    }
    T_EQ_INT(store_config_set(d, "WELCOME_MESSAGE", "hello \xe2\x9c\x88"), 0);
    T_EQ_INT(store_config_set(d, "JWT_SECRET", "0123456789abcdef0123456789abcdef"), 0);
    memset(h, 0xa5, sizeof h);
    memset(c, 0x11, sizeof c);
    T_EQ_INT(store_session_create(d, h, first, c, 1LL << 40), 0);
    T_EQ_INT(store_token_create(d, first, "ci", h, 0, &id), 0);
    memset(&fp, 0, sizeof fp);
    fp.cid = first;
    fp.session_id = 77;
    memcpy(fp.callsign, "DLH4", 5);
    memcpy(fp.plan, "EDDF-EGLL", 10);
    T_EQ_INT(store_fp_put(d, &fp, 10), 0);
    memset(&b, 0, sizeof b);
    b.cid = first;
    memcpy(b.callsign, "EDDF_TWR", 9);
    b.starts_at = 10;
    b.ends_at = 20;
    b.created_at = 1;
    T_EQ_INT(store_booking_create(d, &b), 0);
    memset(&ban, 0, sizeof ban);
    memcpy(ban.kind, "cid", 4);
    memcpy(ban.target, "1234567", 8);
    memcpy(ban.reason, "drill", 6);
    T_EQ_INT(store_ban_add(d, &ban), 0);
    memset(&a, 0, sizeof a);
    memcpy(a.action, "user.create", 12);
    T_EQ_INT(store_audit_append(d, &a), 0);
    memset(&sc, 0, sizeof sc);
    memcpy(sc.name, "EDGG_X", 7);
    sc.owner_cid = first;
    sc.owner_session = 9;
    memcpy(sc.callsign, "EDGG_CTR", 9);
    sc.lease_until = 100;
    T_EQ_INT(store_sector_claim(d, &sc, 1, &out), 0);
    if (n > 1)
        T_EQ_INT(store_block_set(d, first, first + 1, 1, 5), 0);
    T_EQ_INT(store_language_set(d, first, "de"), 0);
}

static int seed_sql(const char *path, const char *sql)
{
    sqlite3 *h = NULL;
    int rc = sqlite3_open(path, &h) == SQLITE_OK && sqlite3_exec(h, sql, NULL, NULL, NULL) == SQLITE_OK ? 0 : -1;
    sqlite3_close(h);
    return rc;
}

static int user_version_of(const char *path)
{
    sqlite3 *h = NULL;
    sqlite3_stmt *st = NULL;
    int v = -1;
    if (sqlite3_open_v2(path, &h, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK &&
        sqlite3_prepare_v2(h, "PRAGMA user_version", -1, &st, NULL) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW)
        v = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    sqlite3_close(h);
    return v;
}

static void test_rsm_seed(void)
{
    char src[600], work[600], p[600];
    rsm_member dir[3], got[4];
    rsm *m, *b;
    store *s;
    buf snap;
    long long rows[64];
    rsm_key keys[2];
    int i;
    unsigned char *junk;

    for (i = 0; i < 3; i++) {
        memset(&dir[i], 0, sizeof dir[i]);
        dir[i].id = (uint64_t)(3 - i); /* out of order: stored sorted */
        dir[i].role = i == 0 ? RSM_ROLE_WITNESS : RSM_ROLE_VOTER;
        snprintf(dir[i].addr, sizeof dir[i].addr, "127.0.0.1:%d", 7100 + i);
        memset(dir[i].pub, i + 1, 32);
    }
    tpath(src, sizeof src, "single.db");
    tpath(work, sizeof work, "work.db");

    T_CASE("rsm seed: every table of a single server's database");
    rm_db(src);
    s = store_open(src);
    T_ASSERT(s != NULL);
    if (s == NULL)
        return;
    seed_fill(s, 50);
    store_close(s);
    m = rsm_open(":memory:", NULL);
    T_ASSERT(m != NULL);
    if (m == NULL)
        return;
    T_EQ_INT(rsm_seed(m, src, work, dir, 3, 1, rows), 0);
    T_EQ_INT((int)rows[0], 50);
    T_EQ_INT((int)rows[1], 2);
    for (i = 2; i < (int)store_n_tables; i++)
        T_ASSERT(rows[i] == 1); /* one of everything else */
    s = store_open(src);
    T_ASSERT(s != NULL);
    if (s) {
        T_EQ_INT(store_compare(s, rsm_local(m), NULL), 0);
        store_close(s);
    }
    T_EQ_INT((int)rsm_members(m, got, 4), 3);
    T_ASSERT(got[0].id == 1 && got[1].id == 2 && got[2].id == 3 && got[2].role == RSM_ROLE_WITNESS);
    T_EQ_INT((int)rsm_keys(m, keys, 2), 0);
    T_ASSERT(rsm_applied(m) == 1);
    T_EQ_INT(user_version_of(work), -1); /* the work copy is gone */
    T_EQ_INT(rsm_seed(m, src, work, dir, 3, 1, NULL), -1); /* only once */

    T_CASE("rsm seed: the first snapshot restores the same state");
    buf_init(&snap, (size_t)64 << 20);
    T_EQ_INT(rsm_sm.save(m, &snap), 0);
    b = rsm_open(":memory:", NULL);
    T_ASSERT(b != NULL);
    if (b) {
        T_EQ_INT(rsm_sm.restore(b, (const unsigned char *)snap.p, snap.len), 0);
        T_EQ_INT(store_compare(rsm_local(m), rsm_local(b), NULL), 0);
        T_EQ_INT((int)rsm_members(b, got, 4), 3);
        T_ASSERT(rsm_applied(b) == 1 && rsm_chain(b) == rsm_chain(m));
        rsm_close(b);
    }
    buf_free(&snap);
    rsm_close(m);

    T_CASE("rsm seed: refuses a missing, foreign, legacy or newer database");
    m = rsm_open(":memory:", NULL);
    T_ASSERT(m != NULL);
    if (m == NULL)
        return;
    tpath(p, sizeof p, "missing.db");
    rm_db(p);
    T_EQ_INT(rsm_seed(m, p, work, dir, 3, 1, NULL), -1);
    T_EQ_INT(user_version_of(p), -1); /* not created */
    tpath(p, sizeof p, "foreign.db");
    rm_db(p);
    T_EQ_INT(seed_sql(p, "CREATE TABLE other (x INTEGER);"), 0);
    T_EQ_INT(rsm_seed(m, p, work, dir, 3, 1, NULL), -1);
    rm_db(p);
    tpath(p, sizeof p, "legacy.db");
    T_EQ_INT(seed_sql(p, "CREATE TABLE users (cid INTEGER PRIMARY KEY, password TEXT);"), 0);
    T_EQ_INT(rsm_seed(m, p, work, dir, 3, 1, NULL), -1);
    T_EQ_INT(user_version_of(p), 0); /* left unchanged */
    rm_db(p);
    tpath(p, sizeof p, "newer.db");
    s = store_open(p);
    T_ASSERT(s != NULL);
    store_close(s);
    {
        char sql[64];
        snprintf(sql, sizeof sql, "PRAGMA user_version = %d;", DB_SCHEMA_VERSION + 1);
        T_EQ_INT(seed_sql(p, sql), 0);
    }
    T_EQ_INT(rsm_seed(m, p, work, dir, 3, 1, NULL), -1);
    T_EQ_INT(user_version_of(p), DB_SCHEMA_VERSION + 1);
    rm_db(p);
    junk = calloc(1, 4096);
    tpath(p, sizeof p, "junk.db");
    {
        FILE *f = fopen(p, "wb");
        if (f && junk) {
            memset(junk, 'x', 4096);
            fwrite(junk, 1, 4096, f);
        }
        if (f)
            fclose(f);
    }
    free(junk);
    T_EQ_INT(rsm_seed(m, p, work, dir, 3, 1, NULL), -1);
    rm_db(p);
    T_ASSERT(rsm_applied(m) == 0); /* nothing taken */
    T_EQ_INT((int)rsm_members(m, got, 4), 0);
    {
        int cnt = -1;
        T_EQ_INT(store_user_count(rsm_local(m), &cnt), 0);
        T_EQ_INT(cnt, 0);
    }

    T_CASE("rsm seed: an older schema is migrated on a copy, the source untouched");
    tpath(p, sizeof p, "v1.db");
    rm_db(p);
    T_EQ_INT(seed_sql(p, "CREATE TABLE users (cid INTEGER PRIMARY KEY AUTOINCREMENT, password_hash TEXT NOT NULL,"
                         " first_name TEXT NOT NULL DEFAULT '', last_name TEXT NOT NULL DEFAULT '',"
                         " email TEXT NOT NULL DEFAULT '', network_rating INTEGER NOT NULL,"
                         " pilot_rating INTEGER NOT NULL DEFAULT 0, created_at INTEGER NOT NULL,"
                         " updated_at INTEGER NOT NULL);"
                         "CREATE TABLE config (key TEXT PRIMARY KEY, value TEXT NOT NULL) WITHOUT ROWID;"
                         "CREATE TABLE web_sessions (id_hash BLOB PRIMARY KEY,"
                         " cid INTEGER NOT NULL REFERENCES users(cid) ON DELETE CASCADE, csrf BLOB NOT NULL,"
                         " expires_at INTEGER NOT NULL) WITHOUT ROWID;"
                         "CREATE TABLE api_tokens (id INTEGER PRIMARY KEY,"
                         " cid INTEGER NOT NULL REFERENCES users(cid) ON DELETE CASCADE, name TEXT NOT NULL,"
                         " token_hash BLOB NOT NULL UNIQUE, created_at INTEGER NOT NULL, expires_at INTEGER,"
                         " last_used_at INTEGER);"
                         "INSERT INTO users (cid, password_hash, first_name, network_rating, created_at, updated_at)"
                         " VALUES (1234567, 'h', 'Old', 5, 1, 2);"
                         "INSERT INTO config VALUES ('WELCOME_MESSAGE', 'from v1');"
                         "PRAGMA user_version = 1;"),
             0);
    T_EQ_INT(rsm_seed(m, p, work, dir, 3, 1, rows), 0);
    T_EQ_INT(user_version_of(p), 1); /* the source was not migrated */
    {
        store_user u;
        char v[64];
        T_EQ_INT(store_user_get(rsm_local(m), 1234567, &u), 0);
        T_EQ_STR(u.first_name, "Old");
        T_EQ_INT(u.token_epoch, 0);
        T_EQ_INT(store_config_get(rsm_local(m), "WELCOME_MESSAGE", v, sizeof v), 0);
        T_EQ_STR(v, "from v1");
    }
    rm_db(p);
    rsm_close(m);

#ifdef OPENFSD_PG
    if (tstore_backends() > 1) {
        tstore t;
        char spec[1200];
        int n;
        T_CASE("rsm seed: from PostgreSQL");
        if (tstore_open(&t, 1) != NULL) {
            seed_fill(t.s, 20);
            if (strncmp(t.spec, "pg:", 3) == 0)
                n = snprintf(spec, sizeof spec, "%s options='-csearch_path=%s'", t.spec, t.schema);
            else
                n = snprintf(spec, sizeof spec, "%s%soptions=-csearch_path%%3D%s", t.spec,
                             strchr(t.spec, '?') ? "&" : "?", t.schema);
            T_ASSERT(n > 0 && n < (int)sizeof spec);
            m = rsm_open(":memory:", NULL);
            T_ASSERT(m != NULL);
            if (m) {
                T_EQ_INT(rsm_seed(m, spec, work, dir, 3, 1, rows), 0);
                T_EQ_INT((int)rows[0], 20);
                T_EQ_INT(store_compare(t.s, rsm_local(m), NULL), 0);
                rsm_close(m);
            }
        } else {
            T_ASSERT(0);
        }
        tstore_close(&t);
    }
#endif
    rm_db(src);
}

static int all_voters(group *g, size_t n)
{
    group_status st;
    size_t i, v = 0;
    group_status_get(g, &st);
    for (i = 0; i < st.n_members; i++)
        if (st.members[i].kind == RAFT_VOTER)
            v++;
    return st.raft_role == RAFT_LEADER && v == n && st.applied == st.commit;
}

static void test_group_seed(void)
{
    char dirs[N3][512], src[600];
    cnet_peer peers[N3];
    group_config cfg[N3];
    group *g[N3];
    uint16_t base;
    uint64_t r, leader = 0, bytes = 0;
    long long rows[64];
    store *s;
    int i;

    memset(g, 0, sizeof g);
    if (crypto_random(&r, sizeof r) != 0)
        return;
    base = (uint16_t)(20000 + (r % 20000));
    tpath(src, sizeof src, "group-single.db");
    rm_db(src);
    s = store_open(src);
    T_ASSERT(s != NULL);
    if (s == NULL)
        return;
    seed_fill(s, 300);
    for (i = 0; i < N3; i++) {
        group_config_defaults(&cfg[i]);
        T_EQ_INT(noise_keypair_generate(&cfg[i].key), 0);
        peers[i].id = (uint64_t)i + 1;
        peers[i].role = CNET_ROLE_VOTER;
        memcpy(peers[i].host, "127.0.0.1", 10);
        peers[i].port = (uint16_t)(base + i);
        memcpy(peers[i].pub, cfg[i].key.pub, 32);
        T_ASSERT(snprintf(dirs[i], sizeof dirs[i], "%s/n%d", seed_tmp, i + 1) < (int)sizeof dirs[i]);
        rm_node_dir(dirs[i]);
        cfg[i].cluster_id = "seeded";
        cfg[i].node_id = (uint64_t)i + 1;
        cfg[i].dir = dirs[i];
        cfg[i].peers = peers;
        cfg[i].n_peers = N3;
        cfg[i].heartbeat_ms = 50;
        cfg[i].election_ms = 300;
        cfg[i].write_timeout_ms = 3000;
        cfg[i].read_timeout_ms = 3000;
        cfg[i].snapshot_every = 64;
    }

    T_CASE("group seed: refusals");
    cfg[1].node_id = 9; /* not in the peers */
    T_EQ_INT(group_seed(&cfg[1], src, rows, &bytes), -1);
    cfg[1].node_id = 2;
    peers[1].role = CNET_ROLE_WITNESS; /* a witness holds no store */
    T_EQ_INT(group_seed(&cfg[1], src, rows, &bytes), -1);
    peers[1].role = CNET_ROLE_VOTER;
    {
        char bad[600];
        tpath(bad, sizeof bad, "no-such.db");
        T_EQ_INT(group_seed(&cfg[0], bad, rows, &bytes), -1);
    }

    T_CASE("group seed: the first snapshot");
    T_EQ_INT(group_seed(&cfg[0], src, rows, &bytes), 0);
    T_EQ_INT((int)rows[0], 300);
    T_ASSERT(bytes > 0);
    T_EQ_INT(group_seed(&cfg[0], src, rows, &bytes), -1); /* a log exists now: never twice */

    T_CASE("group seed: one seeded node founds the group, the others join");
    cfg[0].bootstrap = 1; /* harmless: the node has a log */
    for (i = 0; i < N3; i++) {
        g[i] = group_start(&cfg[i]);
        T_ASSERT(g[i] != NULL);
    }
    if (g[0] == NULL || g[1] == NULL || g[2] == NULL)
        goto done;
    T_EQ_INT(wait_leader(g, -1, &leader, 10000), 0);
    {
        long long end = loop_now_ms() + 20000;
        while (!all_voters(g[leader - 1], N3) && loop_now_ms() < end)
            thread_sleep_ms(50);
        T_ASSERT(all_voters(g[leader - 1], N3));
    }
    for (i = 0; i < N3; i++) {
        rsm_key keys[2];
        T_EQ_INT(group_barrier(g[i]), 0);
        T_EQ_INT(store_compare(s, group_local_store(g[i]), NULL), 0);
        T_ASSERT(group_token_keys(g[i], keys, 2) >= 1);
    }
    {
        store_user u;
        T_EQ_INT(store_user_get(group_store(g[2]), 1, &u), 0); /* an authority read on a joined member */
        T_EQ_STR(u.first_name, "First0");
    }

    T_CASE("group seed: writes, restart and failover keep the data");
    T_EQ_INT(store_config_set(group_store(g[1]), "FSD_SERVER_LOCATION", "group"), 0);
    T_EQ_INT(store_config_set(s, "FSD_SERVER_LOCATION", "group"), 0); /* the source, for comparing */
    group_stop(g[2]); /* a joined member rebuilds its copy from the snapshot and the log */
    g[2] = group_start(&cfg[2]);
    T_ASSERT(g[2] != NULL);
    if (g[2] == NULL)
        goto done;
    T_EQ_INT(group_barrier(g[2]), 0);
    T_EQ_INT(store_compare(s, group_local_store(g[2]), NULL), 0);
    {
        int li = (int)leader - 1;
        uint64_t nl = 0;
        group_stop(g[li]);
        g[li] = NULL;
        T_EQ_INT(wait_leader(g, li, &nl, 10000), 0);
        T_ASSERT(nl != leader);
        T_EQ_INT(group_barrier(g[nl - 1]), 0);
        T_EQ_INT(store_compare(s, group_local_store(g[nl - 1]), NULL), 0);
        g[li] = group_start(&cfg[li]); /* the seeded node, restarted as a follower */
        T_ASSERT(g[li] != NULL);
        if (g[li]) {
            T_EQ_INT(group_barrier(g[li]), 0);
            T_EQ_INT(store_compare(s, group_local_store(g[li]), NULL), 0);
        }
    }
done:
    for (i = 0; i < N3; i++)
        group_stop(g[i]);
    store_close(s);
    for (i = 0; i < N3; i++)
        rm_node_dir(dirs[i]);
    rm_db(src);
}

static void test_seed(void)
{
    const char *tmp = tmp_root();
    uint64_t r = 0;
    (void)crypto_random(&r, sizeof r);
    if (snprintf(seed_tmp, sizeof seed_tmp, "%s/openfsd-seed-%llu", tmp,
                 (unsigned long long)(r >> 24)) >= (int)sizeof seed_tmp) {
        T_ASSERT(0); /* the temporary directory's path is too long */
        return;
    }
    if (fs_mkdir(seed_tmp) != 0) {
        T_CASE("seed: temporary directory");
        T_ASSERT(0);
        return;
    }
    test_rsm_seed();
    test_group_seed();
    {
        char p[600];
        tpath(p, sizeof p, "work.db");
        rm_db(p);
    }
    remove(seed_tmp);
}

/* ---- compatibility levels ---- */

static void level_op(buf *op, uint32_t level, uint64_t seq)
{
    buf_reset(op);
    rsm_op_begin(op, RSM_LEVEL_SET);
    rsm_put_u32(op, level);
    rsm_op_set_id(op, 9, seq);
}

static void test_rsm_level(void)
{
    rsm *a = rsm_open(":memory:", NULL), *b = rsm_open(":memory:", NULL), *c = rsm_open(":memory:", NULL);
    buf op, res, snap;
    char why[200];
    log_args la;
    int schema = -1, level = -1;
    uint64_t applied;

    T_CASE("compat levels: schema per level");
    T_EQ_INT(db_schema_for_level(OPENFSD_COMPAT), DB_SCHEMA_VERSION);
    T_EQ_INT(db_schema_for_level(0), -1);
    T_EQ_INT(db_schema_for_level(OPENFSD_COMPAT + 1), -1);
    T_ASSERT(OPENFSD_COMPAT_MIN >= 1 && OPENFSD_COMPAT_MIN <= OPENFSD_COMPAT);
    T_EQ_INT(rsm_op_level(RSM_USER_INSERT), 1);
    T_EQ_INT(rsm_op_level(RSM_FP_DEL), 1);
    T_EQ_INT(rsm_op_level(RSM_LANGUAGE_SET), 2);
    T_EQ_INT(rsm_op_level(RSM_LEVEL_SET), 1);
    T_EQ_INT(rsm_op_level(RSM_LEVEL_SET + 1), 0);
    T_EQ_INT(rsm_op_level(RSM_OP_STORE_MAX + 1), 0);

    T_ASSERT(a != NULL && b != NULL && c != NULL);
    if (a == NULL || b == NULL || c == NULL)
        return;
    next_index = 0;
    buf_init(&op, 1 << 16);
    buf_init(&res, 1 << 16);
    buf_init(&snap, 1 << 24);

    T_CASE("compat levels: a new group is at level 1");
    T_EQ_INT(rsm_level(a), 1);
    T_EQ_INT(rsm_sm.save(a, &snap), 0);
    {
        /* the image is the tail of the snapshot: find its header */
        const char *p = snap.p;
        size_t i;
        for (i = 0; i + 16 <= snap.len && memcmp(p + i, "SQLite format 3", 16) != 0; i++)
            ;
        T_EQ_INT(db_image_info(p + i, snap.len - i, &schema, &level), 0);
        T_EQ_INT(schema, db_schema_for_level(1));
        T_EQ_INT(level, 0); /* not recorded yet: level 1 */
    }

    T_CASE("compat levels: raising needs every member's support");
    rsm_set_compat(a, 2, 1);
    level_op(&op, 2, 1);
    apply_op(a, &op, &res);
    T_EQ_INT(rc_of(&res), 0);
    T_EQ_INT(rsm_level(a), 2);
    T_EQ_INT(rsm_halted(a, NULL, 0), 0);
    apply_op(a, &op, &res); /* the same record again (another origin): no change */
    level_op(&op, 1, 2);
    apply_op(a, &op, &res); /* never lower */
    T_EQ_INT(rc_of(&res), 0);
    T_EQ_INT(rsm_level(a), 2);
    buf_reset(&snap);
    T_EQ_INT(rsm_sm.save(a, &snap), 0);

    T_CASE("compat levels: a snapshot carries the level");
    rsm_set_compat(c, 2, 1);
    T_EQ_INT(rsm_sm.restore(c, (const unsigned char *)snap.p, snap.len), 0);
    T_EQ_INT(rsm_level(c), 2);

    T_CASE("compat levels: an older member stops before it misreads");
    rsm_set_compat(b, 1, 1);
    T_EQ_INT(rsm_sm.restore(b, (const unsigned char *)snap.p, snap.len), -1);
    T_EQ_INT(rsm_halted(b, why, sizeof why), 1);
    T_ASSERT(halted_by_level(why, 2));
    T_EQ_INT(rsm_level(b), 1); /* nothing taken from the snapshot */
    rsm_close(b);
    b = rsm_open(":memory:", NULL);
    T_ASSERT(b != NULL);
    if (b == NULL)
        goto out;
    rsm_set_compat(b, 1, 1);
    applied = rsm_applied(b);
    level_op(&op, 2, 3);
    apply_op(b, &op, &res);
    T_EQ_INT(rsm_halted(b, why, sizeof why), 1);
    T_ASSERT(halted_by_level(why, 2));
    T_ASSERT(rsm_applied(b) == applied); /* the record does not count */
    buf_reset(&op);
    rsm_enc_config_set(&op, "WELCOME_MESSAGE", "x");
    apply_op(b, &op, &res); /* nor anything after it */
    T_ASSERT(rsm_applied(b) == applied);
    buf_reset(&snap);
    T_EQ_INT(rsm_sm.save(b, &snap), -1); /* no snapshot of state it lacks */

    T_CASE("compat levels: a record of a newer release stops the member");
    rsm_close(b);
    b = rsm_open(":memory:", NULL);
    T_ASSERT(b != NULL);
    if (b == NULL)
        goto out;
    buf_reset(&op);
    rsm_op_begin(&op, RSM_LEVEL_SET + 1);
    rsm_put_u32(&op, 7);
    rsm_op_set_id(&op, 9, 4);
    apply_op(b, &op, &res);
    T_EQ_INT(rsm_halted(b, why, sizeof why), 1);
    T_ASSERT(log_args_get(why, TE(server_cluster_log_halt_unknown_write), &la));
    T_EQ_INT(atoi(la.a[0]), RSM_LEVEL_SET + 1);
    rsm_close(b);
    b = rsm_open(":memory:", NULL);
    T_ASSERT(b != NULL);
    if (b == NULL)
        goto out;
    buf_reset(&op);
    rsm_op_begin(&op, RSM_NOP);
    rsm_op_set_id(&op, 9, 5);
    ((unsigned char *)op.p)[0] = 2; /* record format 2 */
    apply_op(b, &op, &res);
    T_EQ_INT(rsm_halted(b, NULL, 0), 1);

    T_CASE("compat levels: a member that dropped the group's level stops");
    rsm_close(b);
    b = rsm_open(":memory:", NULL);
    T_ASSERT(b != NULL);
    if (b == NULL)
        goto out;
    rsm_set_compat(b, 3, 2); /* no longer runs level 1 */
    buf_reset(&op);
    rsm_enc_config_set(&op, "WELCOME_MESSAGE", "x");
    rsm_op_set_id(&op, 9, 6);
    apply_op(b, &op, &res);
    T_EQ_INT(rsm_halted(b, why, sizeof why), 1);
    T_ASSERT(log_args_get(why, TE(server_cluster_log_halt_level_old), &la));
    T_EQ_STR(la.a[2], "2"); /* the lowest level it runs */
out:
    buf_free(&op);
    buf_free(&res);
    buf_free(&snap);
    rsm_close(a);
    if (b)
        rsm_close(b);
    rsm_close(c);
}

void suite_cluster(void)
{
    log_level lvl = log_get_level();
    log_set_level(LOG_ERROR);
    test_cnet();
    test_rsm();
    log_set_level((log_level)(LOG_ERROR + 1)); /* the halts below log errors on purpose */
    test_rsm_level();
    test_group_level();
    log_set_level(LOG_ERROR);
    test_group();
    test_group_remove();
    test_seed();
    log_set_level(lvl);
}
