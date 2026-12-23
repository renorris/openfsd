/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* VATSIM client authentication (challenge/response), see docs/vatsim-auth.md.
 *
 * Each client build embeds a shared key. The client sends an initial
 * challenge in $ID; both sides derive init = round(key, challenge). Each later
 * $ZC challenge is answered with round(hex(curr), challenge), and then
 * curr = md5(hex(init) || response). Behavior matches main's fsd/vatsimauth.go.
 */
#include "crypto/crypto.h"

#include <string.h>

static const struct {
    uint16_t id;
    const char *key; /* 32 bytes used; shorter keys are zero-padded */
} KEYS[] = {
    {8464, "945507c4c50222c34687e742729252e6"},  /* vSTARS */
    {10452, "0ad74157c7f449c216bfed04f3af9fb9"}, /* vERAM */
    {24515, "3424cbcebcca6fe95f973b350ff85cef"}, /* vatSys */
    {27095, "3518a62c421937ffa46ac3316957da43"}, /* EuroScope */
    {33456, "52d9343020e9c7d0c6b04b0cca20ad3b"}, /* swift */
    {35044, "fe28334fb753cf0e3d19942197b9ce3e"}, /* vPilot */
    {48312, "bc2eb1ef4d96709c683084055dd5e83f"}, /* TWRTrainer */
    {55538, "ImuL1WbbhVuD8d3MuKpWn2rrLZRa9iVP"}, /* xPilot */
    {56862, "3518a62c421937ffa46ac3316957da43"}, /* VRC */
};

static const char *key_for(uint16_t id)
{
    size_t i;
    for (i = 0; i < sizeof KEYS / sizeof KEYS[0]; i++)
        if (KEYS[i].id == id)
            return KEYS[i].key;
    return NULL;
}

int vatsim_auth_known_client(uint16_t client_id)
{
    return key_for(client_id) != NULL;
}

/* md5 over the 32-byte state split as s1(12) s2(10) s3(10) interleaved with
 * the two challenge halves; order and half-swap depend on the client id. */
static void obfuscation_round(uint16_t id, const unsigned char state[32], slice ch,
                              unsigned char out[16])
{
    md5_ctx c;
    slice c1 = slice_make(ch.p, ch.n / 2u), c2 = slice_make(ch.p + ch.n / 2u, ch.n - ch.n / 2u);
    const unsigned char *s1 = state, *s2 = state + 12, *s3 = state + 22;
    if (id & 1u) {
        slice t = c1;
        c1 = c2;
        c2 = t;
    }
    md5_init(&c);
    switch (id % 3u) {
    case 0:
        md5_update(&c, s1, 12);
        md5_update(&c, c1.p, c1.n);
        md5_update(&c, s2, 10);
        md5_update(&c, c2.p, c2.n);
        md5_update(&c, s3, 10);
        break;
    case 1:
        md5_update(&c, s2, 10);
        md5_update(&c, c1.p, c1.n);
        md5_update(&c, s3, 10);
        md5_update(&c, c2.p, c2.n);
        md5_update(&c, s1, 12);
        break;
    default:
        md5_update(&c, s3, 10);
        md5_update(&c, c1.p, c1.n);
        md5_update(&c, s1, 12);
        md5_update(&c, c2.p, c2.n);
        md5_update(&c, s2, 10);
        break;
    }
    md5_final(&c, out);
}

int vatsim_auth_init(vatsim_auth *a, uint16_t client_id, slice initial_challenge)
{
    unsigned char key[32];
    const char *k = key_for(client_id);
    size_t klen;
    if (k == NULL)
        return -1;
    memset(key, 0, sizeof key);
    klen = strlen(k);
    memcpy(key, k, klen < 32u ? klen : 32u);
    a->client_id = client_id;
    obfuscation_round(client_id, key, initial_challenge, a->init);
    memcpy(a->curr, a->init, 16);
    return 0;
}

void vatsim_auth_respond(vatsim_auth *a, slice challenge, char out[32])
{
    unsigned char hexstate[32], digest[16], cat[64];
    hex_encode(a->curr, 16, (char *)hexstate);
    obfuscation_round(a->client_id, hexstate, challenge, digest);
    hex_encode(digest, 16, out);
    /* curr = md5(hex(init) || response) */
    hex_encode(a->init, 16, (char *)cat);
    memcpy(cat + 32, out, 32);
    md5(cat, sizeof cat, a->curr);
}
