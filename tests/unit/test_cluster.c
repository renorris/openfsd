/* The cluster layer: framing and peer lists (cnet), the replicated state
 * machine (rsm: apply, results, retries applied once, snapshots), and a
 * three-node group over loopback (group: elections, forwarded writes,
 * linearizable reads, sector fencing, token keys, failover, read-only). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "cluster/cnet.h"
#include "cluster/group.h"
#include "cluster/raft_node.h"
#include "cluster/rsm.h"
#include "core/log.h"
#include "core/thread.h"
#include "crypto/crypto.h"
#include "crypto/keytext.h"
#include "net/loop.h"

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
    T_EQ_MEM(peers[0].pub, 32, (const char *)pub);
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

static void test_group(void)
{
    char dirs[N3][512];
    cnet_peer peers[N3];
    group_config cfg[N3];
    group *g[N3];
    const char *tmp = getenv("TMPDIR");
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
        snprintf(dirs[i], sizeof dirs[i], "%s/openfsd-group-%llu-%d", tmp && tmp[0] ? tmp : "/tmp",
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
    T_EQ_INT((int)group_token_keys(g[0], keys, 4), 2);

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

void suite_cluster(void)
{
    log_level lvl = log_get_level();
    log_set_level(LOG_ERROR);
    test_cnet();
    test_rsm();
    test_group();
    log_set_level(lvl);
}
