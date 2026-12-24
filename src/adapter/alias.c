/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Callsign aliases (see alias.h). */
#include "adapter/alias.h"

#include <stdlib.h>
#include <string.h>

#include "v2/msg.h"

#define SUFFIX_MAX 999u

void alias_init(aliases *t, uint32_t hold_ms, uint32_t known_ms)
{
    memset(t, 0, sizeof *t);
    t->hold_ms = hold_ms;
    t->known_ms = known_ms;
}

void alias_free(aliases *t)
{
    free(t->e);
    memset(t, 0, sizeof *t);
}

static void copy_name(char dst[ALIAS_NAME_MAX + 1], slice s)
{
    size_t n = s.n < ALIAS_NAME_MAX ? s.n : ALIAS_NAME_MAX;
    memcpy(dst, s.p, n);
    dst[n] = '\0';
}

void alias_set_own(aliases *t, const char *callsign, uint64_t session)
{
    copy_name(t->own, slice_cstr(callsign));
    t->own_session = session;
}

size_t alias_form(const char *label, unsigned k, char out[ALIAS_NAME_MAX + 1])
{
    char suf[8];
    size_t sn = 0, ln = strlen(label), keep, i;
    char tmp[8];
    unsigned v = k;
    if (k < 2 || k > SUFFIX_MAX || ln < 1)
        return 0;
    while (v) {
        tmp[sn++] = (char)('0' + v % 10u);
        v /= 10u;
    }
    suf[0] = '_';
    for (i = 0; i < sn; i++)
        suf[1 + i] = tmp[sn - 1u - i];
    sn++;
    keep = ln + sn <= ALIAS_NAME_MAX ? ln : ALIAS_NAME_MAX - sn;
    memcpy(out, label, keep);
    memcpy(out + keep, suf, sn);
    out[keep + sn] = '\0';
    return v2_label_valid(slice_make(out, keep + sn)) ? keep + sn : 0;
}

alias *alias_find(aliases *t, uint64_t session)
{
    size_t i;
    if (session == 0)
        return NULL;
    for (i = 0; i < t->n; i++)
        if (t->e[i].session == session)
            return &t->e[i];
    return NULL;
}

/* Is `name` unavailable to `session` at now? Taken by the own callsign, by
 * another session in view, by another session that left recently (within
 * hold_ms; ghosts of renamed names are session 0), or by a session out of
 * view that still keeps it. Sessions out of view lose their name to a new
 * claimant only after hold_ms. */
static int taken(const aliases *t, const char *name, uint64_t session, uint32_t now)
{
    size_t i;
    if (strcmp(name, t->own) == 0)
        return 1;
    for (i = 0; i < t->n; i++) {
        const alias *a = &t->e[i];
        if (a->name[0] == '\0' || (session != 0 && a->session == session) || strcmp(a->name, name) != 0)
            continue;
        if (a->state == LA_VIEW)
            return 1;
        if (!a->gone && (uint32_t)(now - a->since) < t->hold_ms)
            return 1;
    }
    return 0;
}

/* Out-of-view entries that held `name` lose it (a new session takes it). */
static void evict_name(aliases *t, const char *name, uint64_t session)
{
    size_t i;
    for (i = 0; i < t->n; i++)
        if (t->e[i].state == LA_KNOWN && t->e[i].session != session && strcmp(t->e[i].name, name) == 0)
            t->e[i].name[0] = '\0';
}

/* Pick a free name for session with label: the label, else label_2, ... */
static int pick(aliases *t, uint64_t session, const char *label, uint32_t now, char out[ALIAS_NAME_MAX + 1])
{
    unsigned k;
    if (v2_label_valid(slice_cstr(label)) && !taken(t, label, session, now)) {
        copy_name(out, slice_cstr(label));
    } else {
        for (k = 2; k <= SUFFIX_MAX; k++)
            if (alias_form(label, k, out) > 0 && !taken(t, out, session, now))
                break;
        if (k > SUFFIX_MAX)
            return -1;
    }
    evict_name(t, out, session);
    return 0;
}

static alias *add(aliases *t)
{
    if (t->n == t->cap) {
        size_t nc = t->cap ? t->cap * 2u : 64u;
        alias *ne = realloc(t->e, nc * sizeof *ne);
        if (ne == NULL)
            return NULL;
        t->e = ne;
        t->cap = nc;
    }
    memset(&t->e[t->n], 0, sizeof t->e[t->n]);
    return &t->e[t->n++];
}

/* Keep a released name from other sessions for hold_ms: a ghost entry. */
static void ghost(aliases *t, const char *name, uint32_t now)
{
    alias *g = add(t);
    if (g == NULL)
        return;
    copy_name(g->name, slice_cstr(name));
    g->state = LA_KNOWN;
    g->since = now;
}

int alias_bind(aliases *t, uint64_t session, slice label, uint8_t kind, uint32_t now, const char **name,
                   char old_name[ALIAS_NAME_MAX + 1])
{
    alias *a = alias_find(t, session);
    char lab[ALIAS_NAME_MAX + 1];
    char nm[ALIAS_NAME_MAX + 1];
    int rc;
    old_name[0] = '\0';
    copy_name(lab, label);
    if (a != NULL && strcmp(a->label, lab) == 0 && a->name[0] != '\0') {
        rc = a->state == LA_VIEW ? LA_SAME : LA_NEW;
        if (a->state != LA_VIEW && taken(t, a->name, session, now)) {
            /* Someone else took the name while this session was away. */
            a->name[0] = '\0';
        } else {
            a->state = LA_VIEW;
            a->kind = kind;
            a->seen = 1;
            a->gone = 0;
            *name = a->name;
            return rc;
        }
    }
    if (pick(t, session, lab, now, nm) != 0)
        return LA_FAIL;
    a = alias_find(t, session); /* pick may not move entries, but add() below can */
    rc = LA_NEW;
    if (a != NULL && a->state == LA_VIEW && a->name[0] != '\0') {
        memcpy(old_name, a->name, sizeof a->name);
        rc = LA_RENAMED;
    }
    if (a == NULL) {
        a = add(t);
        if (a == NULL)
            return LA_FAIL;
        a->session = session;
    }
    memcpy(a->label, lab, sizeof lab);
    memcpy(a->name, nm, sizeof nm);
    a->state = LA_VIEW;
    a->kind = kind;
    a->seen = 1;
    a->gone = 0;
    a->since = now;
    if (rc == LA_RENAMED && strcmp(old_name, nm) != 0) {
        ghost(t, old_name, now); /* may move entries */
        a = alias_find(t, session);
        *name = a->name;
        return LA_RENAMED;
    }
    *name = a->name;
    return rc == LA_RENAMED ? LA_SAME : rc;
}

void alias_unbind(aliases *t, uint64_t session, uint32_t now)
{
    alias *a = alias_find(t, session);
    if (a == NULL || a->state != LA_VIEW)
        return;
    a->state = LA_KNOWN;
    a->since = now;
}

void alias_gone(aliases *t, uint64_t session, uint32_t now)
{
    alias *a = alias_find(t, session);
    alias_unbind(t, session, now);
    if (a != NULL)
        a->gone = 1;
}

const char *alias_learn(aliases *t, uint64_t session, slice label, uint8_t kind, uint32_t now)
{
    alias *a = alias_find(t, session);
    char lab[ALIAS_NAME_MAX + 1], nm[ALIAS_NAME_MAX + 1];
    if (session == 0)
        return NULL;
    copy_name(lab, label);
    if (a != NULL && a->name[0] != '\0' && (a->state == LA_VIEW || strcmp(a->label, lab) == 0)) {
        a->since = now;
        return a->name;
    }
    /* New, or known so far only by a placeholder (alias_stranger):
     * the real label gives it its proper name. */
    if (pick(t, session, lab, now, nm) != 0)
        return NULL;
    if (a == NULL) {
        a = add(t);
        if (a == NULL)
            return NULL;
        a->session = session;
        a->state = LA_KNOWN;
    }
    memcpy(a->label, lab, sizeof lab);
    memcpy(a->name, nm, sizeof nm);
    a->kind = kind;
    a->since = now;
    return a->name;
}

const char *alias_stranger(aliases *t, uint64_t session, uint32_t now)
{
    return alias_learn(t, session, slice_cstr("UNKNOWN"), 0, now);
}

void alias_move(aliases *t, uint64_t from, uint64_t to)
{
    alias *a = alias_find(t, from), *b = to != from ? alias_find(t, to) : NULL;
    if (a == NULL || to == from)
        return;
    if (b != NULL)
        b->session = 0; /* known only by a placeholder until now: its name is held a while */
    a->session = to;
}

void alias_forget_away(aliases *t)
{
    size_t i;
    for (i = 0; i < t->n; i++)
        if (t->e[i].state == LA_KNOWN)
            t->e[i].session = 0;
}

int alias_session(const aliases *t, slice name, uint64_t *session)
{
    size_t i;
    if (t->own_session != 0 && slice_eq_cstr(name, t->own)) {
        *session = t->own_session;
        return 0;
    }
    for (i = 0; i < t->n; i++)
        if (t->e[i].session != 0 && t->e[i].name[0] != '\0' && slice_eq_cstr(name, t->e[i].name)) {
            *session = t->e[i].session;
            return 0;
        }
    return -1;
}

const char *alias_name(const aliases *t, uint64_t session)
{
    size_t i;
    if (session != 0 && session == t->own_session)
        return t->own;
    for (i = 0; i < t->n; i++)
        if (t->e[i].session == session && session != 0)
            return t->e[i].name[0] ? t->e[i].name : NULL;
    return NULL;
}

void alias_expire(aliases *t, uint32_t now)
{
    size_t i = 0;
    while (i < t->n) {
        alias *a = &t->e[i];
        int drop = 0;
        if (a->state == LA_KNOWN) {
            uint32_t age = now - a->since;
            drop = a->session == 0 ? age >= t->hold_ms : (age >= t->known_ms || a->name[0] == '\0');
        }
        if (drop)
            t->e[i] = t->e[--t->n];
        else
            i++;
    }
}
