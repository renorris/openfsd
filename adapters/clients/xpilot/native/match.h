/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Where the client's voice is. Several of these functions are a few bytes long and look the same, so one pattern for
 * each would not do: a wrong one could open a microphone or press a key. Each is found in two ways that do not depend on each
 * other (tools/voicesig.py says which), and voice_match compares them. If anything is not as expected, nothing of
 * it is hooked and the adapter runs without voice. Pure: tests/match_test.c runs it over the official program. */
#ifndef XP_MATCH_H
#define XP_MATCH_H

#include "client.h"

/* All of them, twice; nothing here is a hook. */
extern const oan_target VOICE_FOUND[];
extern const size_t VOICE_NFOUND;

typedef struct {
    void *ud;
    uint64_t (*address)(void *ud, const char *name);              /* of a target, 0: not found */
    const uint8_t *(*bytes)(void *ud, uint64_t va, size_t n);     /* of the program, or NULL */
} voice_env;
/* Both ways end in the same places, all places are different, and the methods have the names they should have.
 * 0, or -1 and why. */
int voice_match(const voice_env *e, char *why, size_t cap);

#endif
