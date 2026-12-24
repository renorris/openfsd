/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "gate.h"

#include "winutil.h"

#include <string.h>

/* Two jumps for each gate: 2 * i is its entry, 2 * i + 1 its original. They
 * change no register and no stack, so they fit every calling convention. The
 * code itself never changes: each jump reads one aligned pointer, and aim()
 * writes it in one piece, so a thread that is in the jump at that moment goes
 * the old way or the new one. */
#define JUMPS "512" /* 2 * OAN_GATES */
#define JUMP_SIZE 8u

extern void *volatile oan_gate_to[2u * OAN_GATES];
void *volatile oan_gate_to[2u * OAN_GATES];
extern const unsigned char oan_gate_jumps[];

#ifdef __x86_64__
__asm__(".text\n"
        ".p2align 4\n"
        ".globl oan_gate_jumps\n"
        "oan_gate_jumps:\n"
        ".set oan_gate_i, 0\n"
        ".rept " JUMPS "\n"
        "  jmp *(oan_gate_to + 8 * oan_gate_i)(%rip)\n"
        "  .p2align 3, 0xcc\n"
        "  .set oan_gate_i, oan_gate_i + 1\n"
        ".endr\n");
#else
__asm__(".text\n"
        ".p2align 4\n"
        ".globl _oan_gate_jumps\n"
        "_oan_gate_jumps:\n"
        ".set oan_gate_i, 0\n"
        ".rept " JUMPS "\n"
        "  jmp *(_oan_gate_to + 4 * oan_gate_i)\n"
        "  .p2align 3, 0xcc\n"
        "  .set oan_gate_i, oan_gate_i + 1\n"
        ".endr\n");
#endif

typedef struct {
    void *detour, *refuse, *real;
} gate;

static gate gates[OAN_GATES];
static size_t ngates;
static int opened;
static volatile LONG closed;
static SRWLOCK lock = SRWLOCK_INIT;

static const void *jump(size_t i) { return oan_gate_jumps + i * JUMP_SIZE; }

static void aim(size_t i, void *to) { (void)InterlockedExchangePointer(&oan_gate_to[i], to); }

int oan_gate_new(oan_fn detour, oan_fn refuse, const void **entry, const void **original)
{
    int r = -1;
    AcquireSRWLockExclusive(&lock);
    if (ngates < OAN_GATES && !closed) {
        gate *g = &gates[ngates];
        memcpy(&g->detour, &detour, sizeof g->detour);
        memcpy(&g->refuse, &refuse, sizeof g->refuse);
        g->real = NULL;
        aim(2u * ngates, g->detour);
        aim(2u * ngates + 1u, g->refuse);
        *entry = jump(2u * ngates);
        *original = jump(2u * ngates + 1u);
        r = (int)ngates++;
    }
    ReleaseSRWLockExclusive(&lock);
    return r;
}

void oan_gate_real(int i, const void *real)
{
    AcquireSRWLockExclusive(&lock);
    memcpy(&gates[i].real, &real, sizeof real);
    if (opened && !closed)
        aim(2u * (size_t)i + 1u, gates[i].real);
    ReleaseSRWLockExclusive(&lock);
}

int oan_gate_is(const void *p, oan_fn detour)
{
    uintptr_t at = (uintptr_t)p - (uintptr_t)oan_gate_jumps;
    size_t i = at / (2u * JUMP_SIZE);
    void *d;
    int r;
    memcpy(&d, &detour, sizeof d);
    AcquireSRWLockShared(&lock);
    r = (uintptr_t)p >= (uintptr_t)oan_gate_jumps && at % (2u * JUMP_SIZE) == 0 && i < ngates && gates[i].detour == d;
    ReleaseSRWLockShared(&lock);
    return r;
}

void oan_gates_open(void)
{
    size_t i;
    AcquireSRWLockExclusive(&lock);
    if (!closed) {
        opened = 1;
        for (i = 0; i < ngates; i++)
            if (gates[i].real != NULL)
                aim(2u * i + 1u, gates[i].real);
    }
    ReleaseSRWLockExclusive(&lock);
}

void oan_gates_close(void)
{
    size_t i;
    AcquireSRWLockExclusive(&lock);
    if (!closed) {
        InterlockedExchange(&closed, 1);
        for (i = 0; i < ngates; i++) /* the originals first: a detour that is running now goes there next */
            aim(2u * i + 1u, gates[i].refuse);
        for (i = 0; i < ngates; i++)
            aim(2u * i, gates[i].refuse);
    }
    ReleaseSRWLockExclusive(&lock);
}

int oan_gates_closed(void) { return closed != 0; }
