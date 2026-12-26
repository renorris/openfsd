/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "match.h"

#include <stdio.h>
#include <string.h>

#include "voice_302.inc"

#define AGAIN ", again"
#define BOTH(id, plain) \
    {plain, NULL, 1u, A_##id, E_##id, NULL, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL}, \
    {plain AGAIN, NULL, 1u, B_##id, E_##id, NULL, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
const oan_target VOICE_FOUND[] = {
    VOICE_PLACES(BOTH)
    {"voice names", NULL, 1u, A_names, E_names, NULL, OAN_HOOK_NONE, NULL, NULL, 0, NULL, NULL},
};
const size_t VOICE_NFOUND = sizeof VOICE_FOUND / sizeof VOICE_FOUND[0];

#define PLAIN(id, plain) plain,
static const char *const PLACES[] = {VOICE_PLACES(PLAIN)};
enum { NPLACES = sizeof PLACES / sizeof PLACES[0] };
static const struct { uint32_t number; const char *name; } NAMES[] = {
#define NAME(number, name) {number, name},
    VOICE_NAMES(NAME)
};

static int u32_at(const voice_env *e, uint64_t va, uint32_t *v)
{
    const uint8_t *p = e->bytes(e->ud, va, 4);
    if (p == NULL)
        return -1;
    *v = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    return 0;
}
static int u64_at(const voice_env *e, uint64_t va, uint64_t *v)
{
    uint32_t lo, hi;
    if (u32_at(e, va, &lo) != 0 || u32_at(e, va + 4, &hi) != 0)
        return -1;
    *v = (uint64_t)hi << 32 | lo;
    return 0;
}
/* Method `number` of the object is called `name`: cell holds the address of the names, the next one that of a table of
 * numbers. In that, number 5 says where the methods begin, six numbers for each; the first is its name's. The names begin
 * with where each one is and how long. */
static int named(const voice_env *e, uint64_t cell, uint32_t number, const char *name)
{
    uint64_t names, table;
    uint32_t first, which, at, len;
    const uint8_t *p;
    if (u64_at(e, cell, &names) != 0 || u64_at(e, cell + 8, &table) != 0 || u32_at(e, table + 20, &first) != 0 || first > 0xffff ||
        u32_at(e, table + 4u * (first + 6u * number), &which) != 0 || which > 0xffff ||
        u32_at(e, names + 8u * which, &at) != 0 || u32_at(e, names + 8u * which + 4, &len) != 0 || at > 0xffffff)
        return 0;
    if (len != strlen(name) || (p = e->bytes(e->ud, names + at, len)) == NULL)
        return 0;
    return memcmp(p, name, len) == 0;
}
int voice_match(const voice_env *e, char *why, size_t cap)
{
    uint64_t va[NPLACES], cell = e->address(e->ud, "voice names");
    size_t i, k;
    for (i = 0; i < NPLACES; i++) {
        char again[80];
        (void)snprintf(again, sizeof again, "%s" AGAIN, PLACES[i]);
        va[i] = e->address(e->ud, PLACES[i]);
        if (va[i] == 0 || va[i] != e->address(e->ud, again)) {
            (void)snprintf(why, cap, "%s: two ways to find it do not agree", PLACES[i]);
            return -1;
        }
        for (k = 0; k < i; k++)
            if (va[k] == va[i]) {
                (void)snprintf(why, cap, "%s: the same place as %s", PLACES[i], PLACES[k]);
                return -1;
            }
    }
    for (i = 0; i < sizeof NAMES / sizeof NAMES[0]; i++)
        if (cell == 0 || !named(e, cell, NAMES[i].number, NAMES[i].name)) {
            (void)snprintf(why, cap, "voice object: its part %u has another name than expected", (unsigned)NAMES[i].number);
            return -1;
        }
    return 0;
}
