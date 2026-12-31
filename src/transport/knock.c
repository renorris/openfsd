/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Who gets an answer from a server that has no connection with them: whoever
 * has its public key (the knock in an INITIAL), and whoever brings back what
 * this server gave out itself (its marks on cookies and connection IDs). All
 * others hear nothing, as if nobody listened on the port. Format:
 * docs/protocol-v2-transport.md, "The knock". */
#include <string.h>

#include "crypto/aead.h"
#include "transport/internal.h"

#define KNOCK_LABEL "openfsd-v2 knock" /* and the public key: the key of its knocks */
#define MARK_LABEL "openfsd-v2 marks"  /* under the private key: the key of the marks */
#define LABEL_LEN 16u
#define TOKEN_AT (V2_LONG_HEADER_LEN + 1u) /* after its length */

void knock_key(uint8_t key[32], const uint8_t server_pub[32])
{
    uint8_t m[LABEL_LEN + 32u];
    memcpy(m, KNOCK_LABEL, LABEL_LEN);
    memcpy(m + LABEL_LEN, server_pub, 32);
    blake2b(key, 32, NULL, 0, m, sizeof m);
}

/* Over the header, the kind, and what follows the MAC in the token. */
static void knock_mac(uint8_t mac[16], const uint8_t key[32], const uint8_t header[V2_LONG_HEADER_LEN],
                      const uint8_t *rest, size_t n)
{
    uint8_t m[V2_LONG_HEADER_LEN + V2_MAX_TOKEN];
    memcpy(m, header, V2_LONG_HEADER_LEN);
    m[V2_LONG_HEADER_LEN] = TP_KNOCK_KIND;
    if (n)
        memcpy(m + V2_LONG_HEADER_LEN + 1u, rest, n);
    cookie_mac(mac, key, m, V2_LONG_HEADER_LEN + 1u + n);
}

int knock_make(uint8_t out[TP_KNOCK_LEN], const uint8_t server_pub[32], uint32_t version, uint64_t scid)
{
    uint8_t pkt[V2_INITIAL_SIZE], key[32];
    if (v2_write_initial(pkt, sizeof pkt, version, 0, scid, NULL, 0, NULL, 0) == 0)
        return -1;
    knock_key(key, server_pub);
    out[0] = TP_KNOCK_KIND;
    knock_mac(out + 1, key, pkt, NULL, 0);
    return 0;
}

int knock_ok(const uint8_t key[32], const uint8_t *pkt, size_t len)
{
    uint8_t mac[16];
    const uint8_t *tok = pkt + TOKEN_AT;
    size_t n;
    if (len != V2_INITIAL_SIZE || pkt[0] != V2_FORM_LONG) /* the type INITIAL is 0 */
        return 0;
    n = pkt[V2_LONG_HEADER_LEN];
    if (n < TP_KNOCK_LEN || n > V2_MAX_TOKEN || tok[0] != TP_KNOCK_KIND)
        return 0;
    knock_mac(mac, key, pkt, tok + TP_KNOCK_LEN, n - TP_KNOCK_LEN);
    return crypto_ct_equal(mac, tok + 1, 16);
}

void mark_key(uint8_t key[32], const uint8_t static_priv[32])
{
    blake2b(key, 32, static_priv, 32, (const uint8_t *)MARK_LABEL, LABEL_LEN);
}

void mark_make(uint8_t *out, size_t out_len, const uint8_t key[32], uint8_t what, const uint8_t *data, size_t n)
{
    uint8_t m[1u + V2_MAX_TOKEN], mac[16];
    m[0] = what;
    memcpy(m + 1, data, n);
    cookie_mac(mac, key, m, 1u + n);
    memcpy(out, mac, out_len);
}

int mark_ok(const uint8_t *mark, size_t mark_len, const uint8_t key[32], uint8_t what, const uint8_t *data, size_t n)
{
    uint8_t want[16];
    mark_make(want, mark_len, key, what, data, n);
    return crypto_ct_equal(want, mark, mark_len);
}
