/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Hooks: inline ones through MinHook (third_party/minhook), pointer cells
 * (import tables, virtual tables) here. */
#include "hook.h"

#include "winutil.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <MinHook.h>

#include "gate.h"
#include "scan.h"

#define ADDRESSES 1024u
#define MODULES 64u

typedef struct {
    const oan_target *t;
    uint64_t va;
    const void *old; /* what a pointer cell held */
} address;

/* Hooks that are in, to see whether they stay. */
#define BEFORE 5u           /* a jump may be in front of the function, with a short one to it at its start */
#define SEEN 12u

typedef struct {
    const char *name;
    const unsigned char *at;
    size_t n;
    unsigned char was[SEEN], ours[SEEN];
    unsigned char other[SEEN]; /* what somebody else had put there when it was logged last */
    int gate;
    int lost;               /* a pass that is gone: told once */
} watched;

static watched watch[ADDRESSES];
static size_t nwatch;

static address found[ADDRESSES];
static size_t nfound;

typedef struct {
    HMODULE h;
    oan_image im;
} module;

static module *modules[MODULES];
static size_t nmodules;

static SRWLOCK lock = SRWLOCK_INIT;

/* ---- the resolver's view of this process --------------------------------- */

static HMODULE module_handle(const char *name)
{
    wchar_t *w;
    HMODULE h;
    if (name == NULL)
        return GetModuleHandleW(NULL);
    w = oan_wide(name);
    h = w != NULL ? GetModuleHandleW(w) : NULL;
    free(w);
    return h;
}

/* Readable for all of [p, p + n)? */
static int readable(const void *p, size_t n)
{
    uintptr_t at = (uintptr_t)p, end = at + n;
    while (at < end) {
        MEMORY_BASIC_INFORMATION mi;
        if (VirtualQuery((LPCVOID)at, &mi, sizeof mi) == 0 || mi.State != MEM_COMMIT ||
            (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD | PAGE_EXECUTE)) != 0)
            return 0;
        at = (uintptr_t)mi.BaseAddress + mi.RegionSize;
    }
    return 1;
}

static int executable(const void *p)
{
    MEMORY_BASIC_INFORMATION mi;
    return VirtualQuery(p, &mi, sizeof mi) != 0 && mi.State == MEM_COMMIT &&
           (mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
}

static const oan_image *env_module(void *ud, const char *name)
{
    HMODULE h = module_handle(name);
    const unsigned char *p = (const unsigned char *)h;
    MEMORY_BASIC_INFORMATION mi;
    LONG pe;
    DWORD size;
    module *m;
    size_t i;
    (void)ud;
    if (h == NULL)
        return NULL;
    for (i = 0; i < nmodules; i++)
        if (modules[i]->h == h)
            return &modules[i]->im;
    if (nmodules == MODULES || VirtualQuery(p, &mi, sizeof mi) == 0 || mi.RegionSize < 0x400u || !readable(p, 0x400u))
        return NULL;
    memcpy(&pe, p + 0x3c, sizeof pe);
    if (pe < 0 || (size_t)pe > mi.RegionSize - 0x100u)
        return NULL;
    memcpy(&size, p + pe + 24 + 56, sizeof size);
    m = calloc(1, sizeof *m);
    if (m == NULL)
        return NULL;
    m->h = h;
    if (oan_image_init(&m->im, p, size, (uint64_t)(uintptr_t)h) != 0) {
        free(m);
        return NULL;
    }
    for (i = 0; i < m->im.nsec; i++) /* the headers may promise more than there is */
        if (m->im.sec[i].readable && !readable(p + m->im.sec[i].rva, m->im.sec[i].size))
            m->im.sec[i].readable = 0;
    modules[nmodules++] = m;
    return &m->im;
}

static int env_symbol(void *ud, const char *mod, const char *name, uint64_t *va)
{
    HMODULE h = module_handle(mod);
    FARPROC f = h != NULL ? GetProcAddress(h, name) : NULL;
    (void)ud;
    if (f == NULL)
        return -1;
    *va = (uint64_t)(uintptr_t)f;
    return 0;
}

static int env_anchor(void *ud, const char *name, uint64_t *va)
{
    size_t i;
    (void)ud;
    for (i = 0; i < nfound; i++)
        if (strcmp(found[i].t->name, name) == 0) {
            *va = found[i].va;
            return 0;
        }
    return -1;
}

static address *env_target(const oan_target *t)
{
    size_t i;
    for (i = 0; i < nfound; i++)
        if (found[i].t == t)
            return &found[i];
    return NULL;
}

void *oan_address(const char *name)
{
    uint64_t va = 0;
    AcquireSRWLockShared(&lock);
    (void)env_anchor(NULL, name, &va);
    ReleaseSRWLockShared(&lock);
    return (void *)(uintptr_t)va;
}

static int for_build(const oan_target *t, uint32_t build) { return t->builds == 0 || (t->builds & build) != 0; }

static void set_pointer(void *variable, const void *p)
{
    if (variable != NULL)
        memcpy(variable, &p, sizeof p);
}

int oan_hooks_resolve(const oan_target *t, size_t n, uint32_t build, char *why, size_t cap)
{
    oan_env env;
    size_t i, before;
    env.ud = NULL;
    env.module = env_module;
    env.symbol = env_symbol;
    env.anchor = env_anchor;
    if (oan_check_kinds(t, n, why, cap) != 0) {
        oan_log("adapter: %s", why);
        return -1;
    }
    AcquireSRWLockExclusive(&lock);
    before = nfound;
    for (i = 0; i < n; i++) {
        uint64_t va = 0, other;
        size_t k;
        if (!for_build(&t[i], build))
            continue;
        if (nfound == ADDRESSES || env_anchor(NULL, t[i].name, &other) == 0) {
            (void)snprintf(why, cap, "%s: %s", t[i].name, nfound == ADDRESSES ? "too many targets" : "named twice");
            goto fail;
        }
        if (oan_resolve(&env, &t[i], &va, why, cap) != 0)
            goto fail;
        if (t[i].hook != OAN_HOOK_NONE) {
            const void *fn = (const void *)(uintptr_t)va;
            if (t[i].hook == OAN_HOOK_POINTER) {
                oan_pat pat;
                memcpy(&fn, (const void *)(uintptr_t)va, sizeof fn);
                if (!executable(fn) ||
                    (t[i].expect != NULL && (oan_pat_parse(t[i].expect, &pat) != 0 || !readable(fn, pat.n) ||
                                             !oan_pat_at(&pat, fn, pat.n)))) {
                    (void)snprintf(why, cap, "%s: does not point to the expected function", t[i].name);
                    goto fail;
                }
            } else if (!executable(fn)) {
                (void)snprintf(why, cap, "%s: not in code", t[i].name);
                goto fail;
            }
            if (t[i].detour == NULL || (t[i].original == NULL && t[i].kind != OAN_GATE)) {
                (void)snprintf(why, cap, "%s: a hook needs a detour and a place for the original", t[i].name);
                goto fail;
            }
            for (k = 0; k < nfound; k++)
                if (found[k].va == va && found[k].t->hook != OAN_HOOK_NONE) {
                    (void)snprintf(why, cap, "%s: the same place as %s", t[i].name, found[k].t->name);
                    goto fail;
                }
        }
        found[nfound].t = &t[i];
        found[nfound].va = va;
        found[nfound].old = NULL;
        nfound++;
        set_pointer(t[i].where, (const void *)(uintptr_t)va);
    }
    ReleaseSRWLockExclusive(&lock);
    return 0;
fail:
    nfound = before;
    ReleaseSRWLockExclusive(&lock);
    return -1;
}

/* ---- installing ---------------------------------------------------------- */

static int start_minhook(void)
{
    static int up;
    if (!up) {
        MH_STATUS s = MH_Initialize();
        up = s == MH_OK || s == MH_ERROR_ALREADY_INITIALIZED;
    }
    return up ? 0 : -1;
}

static int swap_pointer(void *cell, const void *to, const void **old)
{
    DWORD was, unused;
    void *p = NULL, *next = NULL;
    memcpy(&next, &to, sizeof next);
    if (!VirtualProtect(cell, sizeof(void *), PAGE_READWRITE, &was))
        return -1;
    p = InterlockedExchangePointer(cell, next);
    (void)VirtualProtect(cell, sizeof(void *), was, &unused);
    if (old != NULL)
        *old = p;
    return 0;
}

/* What a hook leads to: the detour itself, or a new gate in front of it. */
typedef struct {
    int gate;               /* its number, or -1 */
    const void *entry, *original;
} way;

static int make_way(way *w, int kind, oan_fn detour, oan_fn refuse)
{
    w->gate = -1;
    w->original = NULL;
    memcpy(&w->entry, &detour, sizeof w->entry);
    if (kind == OAN_PASS)
        return 0;
    w->gate = kind == OAN_GATE && refuse != NULL ? oan_gate_new(detour, refuse, &w->entry, &w->original) : -1;
    return w->gate >= 0 ? 0 : -1;
}

/* The real original is known: tell the glue, before a call can arrive. */
static void set_originals(const way *w, const void *real, void *original, void *for_refuse)
{
    if (w->gate >= 0) {
        oan_gate_real(w->gate, real);
        set_pointer(for_refuse, real);
        set_pointer(original, w->original);
    } else {
        set_pointer(original, real);
    }
}

int oan_hook_cell(void *cell, oan_fn detour, void *original, int kind, oan_fn refuse, void *real, const void **was)
{
    const void *d, *old;
    way w;
    if (cell == NULL || detour == NULL || (original == NULL && kind != OAN_GATE) || !readable(cell, sizeof(void *)))
        return -1;
    memcpy(&d, &detour, sizeof d);
    memcpy(&old, cell, sizeof old);
    if (oan_gate_is(old, detour)) /* already ours: original is set */
        return 0;
    if (old == d) /* the same, but as a pass: nothing would close it */
        return kind == OAN_PASS ? 0 : -1;
    if (!executable(old) || make_way(&w, kind, detour, refuse) != 0)
        return -1;
    set_originals(&w, old, original, real);
    if (was != NULL)
        *was = old;
    return swap_pointer(cell, w.entry, NULL);
}

int oan_hook_function(void *fn, oan_fn detour, void *original)
{
    void *d, *tramp = NULL;
    memcpy(&d, &detour, sizeof d);
    if (start_minhook() != 0 || MH_CreateHook(fn, d, &tramp) != MH_OK)
        return -1;
    set_pointer(original, tramp);
    if (MH_EnableHook(fn) == MH_OK)
        return 0;
    (void)MH_RemoveHook(fn);
    return -1;
}

/* Under the lock. What is there before the hook: the function's first bytes and
 * those before it, or the pointer. */
static void watch_begin(const char *name, uint64_t va, int inline_hook, int gate)
{
    watched *w = &watch[nwatch];
    size_t before = inline_hook ? BEFORE : 0;
    if (nwatch >= ADDRESSES)
        return;
    memset(w, 0, sizeof *w);
    w->name = name;
    w->gate = gate;
    w->n = inline_hook ? 2u * BEFORE : sizeof(void *);
    w->at = (const unsigned char *)(uintptr_t)va - before;
    if (before != 0 && !readable(w->at, w->n)) { /* the function is the first thing in its section */
        w->at += before;
        w->n -= before;
    }
    memcpy(w->was, w->at, w->n);
    nwatch++;
}

/* The hooks from number `from` on are in. */
static void watch_ours(size_t from)
{
    for (; from < nwatch; from++) {
        watched *w = &watch[from];
        memcpy(w->ours, w->at, w->n);
        if (w->n > BEFORE && memcmp(w->was, w->ours, BEFORE) == 0) { /* not used: it belongs to something else */
            w->at += BEFORE;
            w->n -= BEFORE;
            memmove(w->was, w->was + BEFORE, w->n);
            memmove(w->ours, w->ours + BEFORE, w->n);
        }
    }
}

int oan_hooks_look(const char **name, int *gate)
{
    size_t i;
    int r = 0;
    AcquireSRWLockExclusive(&lock);
    for (i = 0; i < nwatch && r == 0; i++) {
        watched *w = &watch[i];
        unsigned char now[SEEN];
        int seen;
        if (w->lost || !readable(w->at, w->n)) /* its library was unloaded */
            continue;
        memcpy(now, w->at, w->n);
        seen = oan_seen(w->was, w->ours, now, w->n);
        if (seen == OAN_SEEN_OURS)
            continue;
        Sleep(20); /* someone may be in the middle of writing */
        if (!readable(w->at, w->n) || memcmp(now, w->at, w->n) != 0)
            continue;
        if (seen == OAN_SEEN_OTHER) { /* and go on looking: the original may come back when that hook goes */
            if (memcmp(w->other, now, w->n) != 0)
                oan_log("adapter: %s: something else in the client has put its own hook over ours", w->name);
            memcpy(w->other, now, w->n);
            continue;
        }
        w->lost = !w->gate;
        oan_log("adapter: %s: something else in the client has taken our hook out", w->name);
        *name = w->name;
        *gate = w->gate;
        r = 1;
    }
    ReleaseSRWLockExclusive(&lock);
    return r;
}

int oan_hooks_commit(const oan_target *t, size_t n, uint32_t build, char *why, size_t cap)
{
    size_t i, k;
    address *a;
    MH_STATUS s = MH_OK;
    size_t before;
    AcquireSRWLockExclusive(&lock);
    before = nwatch;
    if (start_minhook() != 0) {
        (void)snprintf(why, cap, "the hook engine did not start");
        ReleaseSRWLockExclusive(&lock);
        return -1;
    }
    for (i = 0; i < n; i++) { /* trampolines: nothing runs through them yet */
        void *d, *tramp = NULL;
        way w;
        if (!for_build(&t[i], build) || t[i].hook != OAN_HOOK_INLINE)
            continue;
        if ((a = env_target(&t[i])) == NULL || make_way(&w, t[i].kind, t[i].detour, t[i].refuse) != 0) {
            (void)snprintf(why, cap, "%s: %s", t[i].name, a == NULL ? "not resolved" : "no gate can be made");
            break;
        }
        memcpy(&d, &w.entry, sizeof d);
        watch_begin(t[i].name, a->va, 1, t[i].kind == OAN_GATE);
        s = MH_CreateHook((void *)(uintptr_t)a->va, d, &tramp);
        if (s == MH_OK)
            s = MH_QueueEnableHook((void *)(uintptr_t)a->va);
        if (s != MH_OK) {
            (void)snprintf(why, cap, "%s: cannot be hooked (%s)", t[i].name, MH_StatusToString(s));
            i++; /* this one too may have been created */
            break;
        }
        set_originals(&w, tramp, t[i].original, t[i].real);
    }
    if (i == n && s == MH_OK) {
        s = MH_ApplyQueued();
        if (s != MH_OK)
            (void)snprintf(why, cap, "the hooks cannot be installed (%s)", MH_StatusToString(s));
    } else {
        s = MH_ERROR_NOT_CREATED;
    }
    for (k = 0; s == MH_OK && k < n; k++) {
        if (!for_build(&t[k], build) || t[k].hook != OAN_HOOK_POINTER)
            continue;
        if ((a = env_target(&t[k])) != NULL)
            watch_begin(t[k].name, a->va, 0, t[k].kind == OAN_GATE);
        if ((a = env_target(&t[k])) == NULL || oan_hook_cell((void *)(uintptr_t)a->va, t[k].detour, t[k].original, t[k].kind,
                                                             t[k].refuse, t[k].real, &a->old) != 0) {
            (void)snprintf(why, cap, "%s: cannot be replaced", t[k].name);
            s = MH_ERROR_MEMORY_PROTECT;
            break;
        }
    }
    if (s != MH_OK) { /* none: undo what is there */
        while (k-- > 0) {
            if (for_build(&t[k], build) && t[k].hook == OAN_HOOK_POINTER && (a = env_target(&t[k])) != NULL && a->old != NULL)
                (void)swap_pointer((void *)(uintptr_t)a->va, a->old, NULL);
        }
        while (i-- > 0)
            if (for_build(&t[i], build) && t[i].hook == OAN_HOOK_INLINE && (a = env_target(&t[i])) != NULL) {
                (void)MH_DisableHook((void *)(uintptr_t)a->va);
                (void)MH_RemoveHook((void *)(uintptr_t)a->va);
            }
        nwatch = before;
    }
    watch_ours(before);
    ReleaseSRWLockExclusive(&lock);
    return s == MH_OK ? 0 : -1;
}
