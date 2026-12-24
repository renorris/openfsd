/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Faults in the adapter's own code, while it runs inside a hook, end that
 * piece of work instead of the client. GCC has no __try, so: OAN_TRY saves
 * the registers a function must preserve, and a vectored exception handler
 * sends the thread back there when the faulting code is the adapter's (or a
 * system function the adapter called). A fault in the client's own code is
 * never touched: the client may handle it, and if not, that is its crash. */
#include "guard.h"

#include <stdio.h>
#include <string.h>

/* oan_guard.regs: x64 rbx rbp rsi rdi r12-r15 rsp rip; x86 ebx ebp esi edi esp eip, the SEH chain.
 * regs[10] exception code, regs[11] its address. */
#define REG_CODE 10
#define REG_ADDR 11

void oan_guard_land(oan_guard *g);

#ifdef __x86_64__
__asm__(".text\n"
        ".globl oan_guard_mark\n"
        "oan_guard_mark:\n"
        "  movq %rbx, 0(%rcx)\n"
        "  movq %rbp, 8(%rcx)\n"
        "  movq %rsi, 16(%rcx)\n"
        "  movq %rdi, 24(%rcx)\n"
        "  movq %r12, 32(%rcx)\n"
        "  movq %r13, 40(%rcx)\n"
        "  movq %r14, 48(%rcx)\n"
        "  movq %r15, 56(%rcx)\n"
        "  leaq 8(%rsp), %rax\n"
        "  movq %rax, 64(%rcx)\n"
        "  movq (%rsp), %rax\n"
        "  movq %rax, 72(%rcx)\n"
        "  movups %xmm6, 96(%rcx)\n"
        "  movups %xmm7, 112(%rcx)\n"
        "  movups %xmm8, 128(%rcx)\n"
        "  movups %xmm9, 144(%rcx)\n"
        "  movups %xmm10, 160(%rcx)\n"
        "  movups %xmm11, 176(%rcx)\n"
        "  movups %xmm12, 192(%rcx)\n"
        "  movups %xmm13, 208(%rcx)\n"
        "  movups %xmm14, 224(%rcx)\n"
        "  movups %xmm15, 240(%rcx)\n"
        "  xorl %eax, %eax\n"
        "  ret\n"
        ".globl oan_guard_land\n"
        "oan_guard_land:\n"
        "  cld\n"
        "  movq 0(%rcx), %rbx\n"
        "  movq 8(%rcx), %rbp\n"
        "  movq 16(%rcx), %rsi\n"
        "  movq 24(%rcx), %rdi\n"
        "  movq 32(%rcx), %r12\n"
        "  movq 40(%rcx), %r13\n"
        "  movq 48(%rcx), %r14\n"
        "  movq 56(%rcx), %r15\n"
        "  movups 96(%rcx), %xmm6\n"
        "  movups 112(%rcx), %xmm7\n"
        "  movups 128(%rcx), %xmm8\n"
        "  movups 144(%rcx), %xmm9\n"
        "  movups 160(%rcx), %xmm10\n"
        "  movups 176(%rcx), %xmm11\n"
        "  movups 192(%rcx), %xmm12\n"
        "  movups 208(%rcx), %xmm13\n"
        "  movups 224(%rcx), %xmm14\n"
        "  movups 240(%rcx), %xmm15\n"
        "  movq 64(%rcx), %rsp\n"
        "  movl $1, %eax\n"
        "  jmpq *72(%rcx)\n");
#else
__asm__(".text\n"
        ".globl _oan_guard_mark\n"
        "_oan_guard_mark:\n"
        "  movl 4(%esp), %ecx\n"
        "  movl %ebx, 0(%ecx)\n"
        "  movl %ebp, 4(%ecx)\n"
        "  movl %esi, 8(%ecx)\n"
        "  movl %edi, 12(%ecx)\n"
        "  leal 4(%esp), %eax\n"
        "  movl %eax, 16(%ecx)\n"
        "  movl (%esp), %eax\n"
        "  movl %eax, 20(%ecx)\n"
        "  movl %fs:0, %eax\n"
        "  movl %eax, 24(%ecx)\n"
        "  xorl %eax, %eax\n"
        "  ret\n"
        ".globl _oan_guard_land\n" /* the guard is in ecx */
        "_oan_guard_land:\n"
        "  cld\n"
        "  emms\n" /* an empty x87 stack, as at any function call */
        "  movl 24(%ecx), %eax\n"
        "  movl %eax, %fs:0\n"
        "  movl 0(%ecx), %ebx\n"
        "  movl 4(%ecx), %ebp\n"
        "  movl 8(%ecx), %esi\n"
        "  movl 12(%ecx), %edi\n"
        "  movl 16(%ecx), %esp\n"
        "  movl $1, %eax\n"
        "  jmp *20(%ecx)\n");
#endif

static DWORD tls = TLS_OUT_OF_INDEXES;

/* ---- whose code an address is -------------------------------------------- */

typedef struct {
    uintptr_t lo, hi;
} range;

static range ours[4];
static volatile LONG nours;
static wchar_t windir[MAX_PATH];
static size_t windir_n;

enum { NOWHERE, OURS, SYSTEM, CLIENT };

static size_t image_size(HMODULE m)
{
    const unsigned char *p = (const unsigned char *)m;
    LONG pe;
    DWORD size;
    memcpy(&pe, p + 0x3c, sizeof pe);
    memcpy(&size, p + pe + 24 + 56, sizeof size);
    return size;
}

void oan_guard_add_module(HMODULE m)
{
    LONG i = nours;
    if (m == NULL || i >= (LONG)(sizeof ours / sizeof ours[0]))
        return;
    ours[i].lo = (uintptr_t)m;
    ours[i].hi = (uintptr_t)m + image_size(m);
    InterlockedIncrement(&nours);
}

static HMODULE module_at(uintptr_t p)
{
    HMODULE m = NULL;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)p, &m))
        return NULL;
    return m;
}

static int whose(uintptr_t p)
{
    wchar_t path[MAX_PATH];
    HMODULE m;
    LONG i;
    DWORD n;
    for (i = 0; i < nours; i++)
        if (p >= ours[i].lo && p < ours[i].hi)
            return OURS;
    m = module_at(p);
    if (m == NULL)
        return NOWHERE;
    n = GetModuleFileNameW(m, path, MAX_PATH);
    if (n > windir_n && n < MAX_PATH && _wcsnicmp(path, windir, windir_n) == 0 && path[windir_n] == L'\\')
        return SYSTEM;
    return CLIENT;
}

/* Is it the adapter's fault? The first caller that is not a system library decides. */
static int ours_to_handle(const CONTEXT *ctx, const oan_guard *g)
{
#ifdef __x86_64__
    CONTEXT c = *ctx;
    int depth;
    for (depth = 0; depth < 64; depth++) {
        DWORD64 base = 0, frame = 0;
        PVOID data = NULL;
        PRUNTIME_FUNCTION f;
        int w = whose((uintptr_t)c.Rip);
        if (w == OURS || w == CLIENT)
            return w == OURS;
        if (c.Rsp >= g->regs[8] || c.Rsp < ctx->Rsp)
            return 0;
        f = w == NOWHERE ? NULL : RtlLookupFunctionEntry(c.Rip, &base, NULL);
        if (f != NULL) {
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, f, &c, &data, &frame, NULL);
        } else { /* a leaf, or a call to an address where there is no code */
            memcpy(&c.Rip, (const void *)(uintptr_t)c.Rsp, 8);
            c.Rsp += 8;
        }
    }
    return 0;
#else
    /* No unwind data on x86: the first thing on the stack that looks like a
     * return address (code after a call instruction) outside the system. */
    uintptr_t sp = ctx->Esp & ~(uintptr_t)3;
    int w = whose(ctx->Eip);
    if (w == OURS || w == CLIENT)
        return w == OURS;
    for (; sp < g->regs[4]; sp += 4) {
        MEMORY_BASIC_INFORMATION mi;
        uintptr_t ra = *(const uintptr_t *)sp;
        const unsigned char *b = (const unsigned char *)ra;
        if (ra < 0x10000u)
            continue;
        w = whose(ra);
        if (w != OURS && w != CLIENT)
            continue;
        if (VirtualQuery((LPCVOID)(ra - 7u), &mi, sizeof mi) == 0 || mi.State != MEM_COMMIT ||
            (mi.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) == 0 ||
            (uintptr_t)mi.BaseAddress + mi.RegionSize < ra)
            continue;
        if (b[-5] == 0xe8 || (b[-2] == 0xff && (b[-1] & 0x38) == 0x10) || (b[-3] == 0xff && (b[-2] & 0x38) == 0x10) ||
            (b[-6] == 0xff && (b[-5] & 0x38) == 0x10) || (b[-7] == 0xff && (b[-6] & 0x38) == 0x10))
            return w == OURS;
    }
    return 0;
#endif
}

static int is_fault(DWORD code)
{
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:
    case EXCEPTION_IN_PAGE_ERROR:
    case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_PRIV_INSTRUCTION:
    case EXCEPTION_DATATYPE_MISALIGNMENT:
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case EXCEPTION_INT_OVERFLOW:
    case EXCEPTION_FLT_DIVIDE_BY_ZERO:
    case EXCEPTION_FLT_INVALID_OPERATION:
    case EXCEPTION_FLT_OVERFLOW:
    case EXCEPTION_FLT_STACK_CHECK:
    case EXCEPTION_STACK_OVERFLOW: return 1;
    default: return 0;
    }
}

static LONG CALLBACK on_exception(EXCEPTION_POINTERS *x)
{
    DWORD code = x->ExceptionRecord->ExceptionCode;
    CONTEXT *c = x->ContextRecord;
    oan_guard *g;
    DWORD err;
    if (!is_fault(code))
        return EXCEPTION_CONTINUE_SEARCH;
    err = GetLastError();
    g = TlsGetValue(tls);
    SetLastError(err);
    if (g == NULL || !g->active || g->regs[REG_CODE] != 0)
        return EXCEPTION_CONTINUE_SEARCH;
    /* almost no stack is left after an overflow: no walk then */
    if (code == EXCEPTION_STACK_OVERFLOW) {
        uintptr_t p = (uintptr_t)x->ExceptionRecord->ExceptionAddress;
        LONG i;
        for (i = 0; i < nours; i++)
            if (p >= ours[i].lo && p < ours[i].hi)
                break;
        if (i == nours)
            return EXCEPTION_CONTINUE_SEARCH;
    } else if (!ours_to_handle(c, g)) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    g->regs[REG_CODE] = code;
    g->regs[REG_ADDR] = (uintptr_t)x->ExceptionRecord->ExceptionAddress;
#ifdef __x86_64__
    c->Rcx = (DWORD64)(uintptr_t)g;
    c->Rsp = g->regs[8];
    c->Rip = (DWORD64)(uintptr_t)oan_guard_land;
#else
    c->Ecx = (DWORD)(uintptr_t)g;
    c->Esp = (DWORD)g->regs[4];
    c->Eip = (DWORD)(uintptr_t)oan_guard_land;
#endif
    return EXCEPTION_CONTINUE_EXECUTION;
}

int oan_guard_init(HMODULE self)
{
    windir_n = GetWindowsDirectoryW(windir, MAX_PATH);
    if (windir_n == 0 || windir_n >= MAX_PATH || (tls = TlsAlloc()) == TLS_OUT_OF_INDEXES)
        return -1;
    oan_guard_add_module(self);
    return AddVectoredExceptionHandler(1, on_exception) != NULL ? 0 : -1;
}

int oan_guard_begin_always(oan_guard *g)
{
    DWORD err = GetLastError();
    g->active = 0;
    g->regs[REG_CODE] = 0;
    g->last_error = err;
    if (tls == TLS_OUT_OF_INDEXES)
        return 0;
    g->prev = TlsGetValue(tls);
    g->active = 1;
    (void)TlsSetValue(tls, g);
    SetLastError(err);
    return 1;
}

int oan_guard_begin(oan_guard *g)
{
    if (!oan_enabled()) {
        g->active = 0;
        g->regs[REG_CODE] = 0;
        return 0;
    }
    return oan_guard_begin_always(g);
}

/* Out of the guard. 1 and what happened, if there was a fault. */
static int leave(oan_guard *g, char *why, size_t cap)
{
    DWORD code = (DWORD)g->regs[REG_CODE];
    char at[160];
    g->active = 0;
    (void)TlsSetValue(tls, g->prev);
    if (code == 0)
        return 0;
    if (code == EXCEPTION_STACK_OVERFLOW)
        (void)_resetstkoflw();
    oan_describe_address((const void *)g->regs[REG_ADDR], at, sizeof at);
    (void)snprintf(why, cap, "fault 0x%08lX at %s", (unsigned long)code, at);
    return 1;
}

void oan_guard_end(oan_guard *g)
{
    char why[200];
    if (!g->active)
        return;
    if (leave(g, why, sizeof why))
        oan_disable(why);
    SetLastError(g->last_error); /* a hook leaves the client's error code alone */
}

int oan_soft_begin(oan_soft *s, volatile LONG *broken)
{
    s->broken = broken;
    s->g.active = 0;
    return *broken == 0 && oan_guard_begin(&s->g);
}

int oan_soft_begin_always(oan_soft *s, volatile LONG *broken)
{
    s->broken = broken;
    s->g.active = 0;
    return *broken == 0 && oan_guard_begin_always(&s->g);
}

void oan_soft_end(oan_soft *s)
{
    char why[200];
    if (!s->g.active)
        return;
    if (leave(&s->g, why, sizeof why)) {
        InterlockedExchange(s->broken, 1);
        oan_log("adapter: %s; the client's windows are changed no further", why);
    }
    SetLastError(s->g.last_error);
}

void oan_describe_address(const void *p, char *out, size_t cap)
{
    char path[MAX_PATH];
    HMODULE m = module_at((uintptr_t)p);
    const char *base = path;
    if (m == NULL || GetModuleFileNameA(m, path, sizeof path) == 0) {
        (void)snprintf(out, cap, "0x%llx", (unsigned long long)(uintptr_t)p);
        return;
    }
    path[sizeof path - 1u] = '\0';
    if (strrchr(path, '\\') != NULL)
        base = strrchr(path, '\\') + 1;
    (void)snprintf(out, cap, "%s+0x%llx", base, (unsigned long long)((uintptr_t)p - (uintptr_t)m));
}
