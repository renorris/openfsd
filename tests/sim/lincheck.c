/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Wing-Gong-Lowe linearizability search. See lincheck.h. */
#include "lincheck.h"

#include <stdlib.h>
#include <string.h>

typedef struct node {
    struct node *prev, *next, *match;
    size_t op;
    int is_call;
    uint64_t t;
} node;

typedef struct {
    node *call;
    uint64_t state;
} frame;

typedef struct {
    uint64_t *words; /* nw words per entry, then state */
    size_t nw, n, cap_slots;
    uint32_t *slots; /* 0 empty, else entry index + 1 */
} cache;

static uint64_t hash_words(const uint64_t *w, size_t nw, uint64_t st)
{
    uint64_t h = 0x9e3779b97f4a7c15ull ^ st;
    size_t i;
    for (i = 0; i < nw; i++) {
        h ^= w[i];
        h *= 0xff51afd7ed558ccdull;
        h ^= h >> 33;
    }
    return h;
}

/* 1 inserted, 0 already present, -1 full. */
static int cache_insert(cache *c, const uint64_t *w, uint64_t st, size_t max)
{
    size_t mask, i, k;
    uint64_t h;
    if (c->n * 2 >= c->cap_slots) {
        size_t nc = c->cap_slots ? c->cap_slots * 2 : 1024, j;
        uint32_t *ns;
        uint64_t *nw;
        if (c->n >= max)
            return -1;
        ns = calloc(nc, sizeof *ns);
        nw = realloc(c->words, (nc / 2 + 1) * (c->nw + 1) * sizeof(uint64_t));
        if (ns == NULL || nw == NULL) {
            free(ns);
            if (nw)
                c->words = nw;
            return -1;
        }
        c->words = nw;
        for (j = 0; j < c->n; j++) {
            const uint64_t *e = c->words + j * (c->nw + 1);
            size_t s = (size_t)hash_words(e, c->nw, e[c->nw]) & (nc - 1);
            while (ns[s])
                s = (s + 1) & (nc - 1);
            ns[s] = (uint32_t)(j + 1);
        }
        free(c->slots);
        c->slots = ns;
        c->cap_slots = nc;
    }
    mask = c->cap_slots - 1;
    h = hash_words(w, c->nw, st);
    i = (size_t)h & mask;
    while (c->slots[i]) {
        const uint64_t *e = c->words + (size_t)(c->slots[i] - 1) * (c->nw + 1);
        if (e[c->nw] == st && memcmp(e, w, c->nw * sizeof(uint64_t)) == 0)
            return 0;
        i = (i + 1) & mask;
    }
    k = c->n++;
    memcpy(c->words + k * (c->nw + 1), w, c->nw * sizeof(uint64_t));
    c->words[k * (c->nw + 1) + c->nw] = st;
    c->slots[i] = (uint32_t)(k + 1);
    return 1;
}

static int cmp_node(const void *a, const void *b)
{
    const node *x = a, *y = b;
    if (x->t != y->t)
        return x->t < y->t ? -1 : 1;
    /* At equal times calls come first: such operations overlap. */
    if (x->is_call != y->is_call)
        return x->is_call ? -1 : 1;
    if (x->op != y->op)
        return x->op < y->op ? -1 : 1;
    return 0;
}

/* Apply op to state: 1 if consistent with what the op observed. */
static int step(const lin_op *op, uint64_t st, uint64_t *out)
{
    int pending = op->ret == LIN_PENDING;
    switch (op->kind) {
    case LIN_READ:
        *out = st;
        return st == op->out;
    case LIN_WRITE:
        *out = op->a;
        return 1;
    case LIN_CAS:
        if (st == op->a) {
            *out = op->b;
            return pending || (op->ok && op->out == st);
        }
        *out = st;
        return pending || (!op->ok && (op->any_out || op->out == st));
    default:
        return 0;
    }
}

int lin_check(const lin_op *ops, size_t n, size_t max_states)
{
    node *nodes, head, *e;
    frame *stack;
    size_t ns = 0, i, remaining = 0;
    uint64_t *bits, state = 0;
    size_t *pos;
    cache c;
    int result = -1;

    if (n == 0)
        return 1;
    nodes = calloc(2 * n, sizeof *nodes);
    stack = calloc(n, sizeof *stack);
    pos = calloc(2 * n, sizeof *pos);
    memset(&c, 0, sizeof c);
    c.nw = (n + 63) / 64;
    bits = calloc(c.nw, sizeof *bits);
    if (!nodes || !stack || !bits || !pos)
        goto out;
    for (i = 0; i < n; i++) {
        nodes[2 * i].op = i;
        nodes[2 * i].is_call = 1;
        nodes[2 * i].t = ops[i].call;
        nodes[2 * i + 1].op = i;
        nodes[2 * i + 1].is_call = 0;
        nodes[2 * i + 1].t = ops[i].ret;
        if (ops[i].ret != LIN_PENDING)
            remaining++;
    }
    qsort(nodes, 2 * n, sizeof *nodes, cmp_node);
    /* Link calls to their returns. */
    for (i = 0; i < 2 * n; i++)
        pos[2 * nodes[i].op + (nodes[i].is_call ? 0 : 1)] = i;
    for (i = 0; i < n; i++)
        nodes[pos[2 * i]].match = &nodes[pos[2 * i + 1]];
    head.prev = NULL;
    head.next = &nodes[0];
    head.match = NULL;
    for (i = 0; i < 2 * n; i++) {
        nodes[i].prev = i ? &nodes[i - 1] : &head;
        nodes[i].next = i + 1 < 2 * n ? &nodes[i + 1] : NULL;
    }

    e = head.next;
    while (remaining > 0) {
        if (e == NULL) {
            result = 0; /* cannot happen: a finite return is always ahead */
            goto out;
        }
        if (e->is_call) {
            const lin_op *op = &ops[e->op];
            uint64_t nst;
            if (step(op, state, &nst)) {
                int ins;
                bits[e->op / 64] |= 1ull << (e->op % 64);
                ins = cache_insert(&c, bits, nst, max_states);
                if (ins < 0)
                    goto out; /* gave up */
                if (ins == 1) {
                    node *m = e->match;
                    stack[ns].call = e;
                    stack[ns].state = state;
                    ns++;
                    state = nst;
                    /* lift the call and its return */
                    e->prev->next = e->next;
                    if (e->next)
                        e->next->prev = e->prev;
                    m->prev->next = m->next;
                    if (m->next)
                        m->next->prev = m->prev;
                    if (op->ret != LIN_PENDING)
                        remaining--;
                    e = head.next;
                    continue;
                }
                bits[e->op / 64] &= ~(1ull << (e->op % 64));
            }
            e = e->next;
        } else if (ops[e->op].ret == LIN_PENDING) {
            e = e->next;
        } else {
            node *m;
            if (ns == 0) {
                result = 0;
                goto out;
            }
            ns--;
            e = stack[ns].call;
            state = stack[ns].state;
            bits[e->op / 64] &= ~(1ull << (e->op % 64));
            if (ops[e->op].ret != LIN_PENDING)
                remaining++;
            /* unlift: return first, then the call */
            m = e->match;
            m->prev->next = m;
            if (m->next)
                m->next->prev = m;
            e->prev->next = e;
            if (e->next)
                e->next->prev = e;
            e = e->next;
        }
    }
    result = 1;
out:
    free(nodes);
    free(stack);
    free(pos);
    free(bits);
    free(c.words);
    free(c.slots);
    return result;
}
