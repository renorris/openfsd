/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Faults in the adapter's own code, while it runs inside a hook, end that
 * piece of work instead of the client. GCC has no __try, so: OAN_TRY saves
 * the registers a function must preserve, and a vectored exception handler
 * sends the thread back there when the faulting code is the adapter's (or a
 * system function the adapter called). A fault in the client's own code is
 * never touched: the client may handle it, and if not, that is its crash.
 *
 * The adapter library has threads of its own in the client: network, voice,
 * sound. Below all they do lies a frame of ours (oan_lib_watch); a fault that
 * nobody above handles ends in it, and with it the thread, the library and
 * the adapter, but not the client. What locks the thread had are given back,
 * and from then on nobody waits for the library: a thread that asks it for a
 * lock, or waits for one of its threads, is taken out of the call to the
 * guard it runs in, as after a fault. */
#include "guard.h"

#include <stdio.h>
#include <string.h>

#include "core/text.h"
#include "text/adapters.h"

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

/* Runs a thread of the library with oan_lib_handler as its last resort. */
DWORD oan_lib_run(LPTHREAD_START_ROUTINE fn, void *arg, oan_guard *g);
EXCEPTION_DISPOSITION __cdecl oan_lib_handler(EXCEPTION_RECORD *x, void *frame, CONTEXT *c, void *d);

#ifdef __x86_64__
void oan_lib_fell(void);
__asm__(".text\n"
        ".globl oan_lib_run\n"
        ".def oan_lib_run; .scl 2; .type 32; .endef\n"
        ".seh_proc oan_lib_run\n"
        "oan_lib_run:\n"
        "  subq $56, %rsp\n"
        "  .seh_stackalloc 56\n"
        "  .seh_handler oan_lib_handler, @except\n"
        "  .seh_endprologue\n"
        "  movq %r8, 40(%rsp)\n" /* the guard, for the handler */
        "  movq %rcx, %rax\n"
        "  movq %rdx, %rcx\n"
        "  call *%rax\n"
        "  nop\n"
        "  addq $56, %rsp\n"
        "  ret\n"
        ".globl oan_lib_fell\n"
        "oan_lib_fell:\n"
        "  movq 40(%rsp), %rcx\n"
        "  jmp oan_guard_land\n"
        ".seh_endproc\n");
static void go(oan_guard *g) { oan_guard_land(g); }
#else
void oan_lib_unwind(void *frame, EXCEPTION_RECORD *x, oan_guard *g);
void __attribute__((fastcall)) oan_lib_go(oan_guard *g);
__asm__(".text\n"
        ".globl _oan_lib_run\n"
        "_oan_lib_run:\n"
        "  pushl %ebp\n"
        "  movl %esp, %ebp\n"
        "  pushl 16(%ebp)\n" /* the guard, for the handler */
        "  pushl $_oan_lib_handler\n"
        "  pushl %fs:0\n"
        "  movl %esp, %fs:0\n"
        "  pushl 12(%ebp)\n"
        "  call *8(%ebp)\n"
        "  movl (%esp), %ecx\n"
        "  movl %ecx, %fs:0\n"
        "  leave\n"
        "  ret\n"
        ".globl _oan_lib_unwind\n"
        "_oan_lib_unwind:\n"
        "  pushl %ebp\n"
        "  movl %esp, %ebp\n"
        "  pushl $0\n"
        "  pushl 12(%ebp)\n"
        "  pushl $1f\n"
        "  pushl 8(%ebp)\n"
        "  call _RtlUnwind@16\n" /* what lies above our frame lets go of what it holds */
        "1:\n"
        "  movl 16(%ebp), %ecx\n"
        "  jmp _oan_guard_land\n"
        ".globl @oan_lib_go@4\n"
        "@oan_lib_go@4:\n"
        "  jmp _oan_guard_land\n");
static void go(oan_guard *g) { oan_lib_go(g); }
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

/* ---- the adapter library's threads and locks ------------------------------ */

#define LOCKS 256
#define SLIMS 8
#define LIB_GONE 0xE0A0FD01u            /* regs[REG_CODE]: no fault, but the library is gone */

static uintptr_t lib_lo, lib_hi;
static DWORD lib_tls = TLS_OUT_OF_INDEXES; /* a thread of the library: its guard at the bottom */
static volatile LONG dying, gone;
static char gone_why[400];              /* written before gone is set */
static HANDLE gone_event;               /* set for good */
static SRWLOCK table = SRWLOCK_INIT;
static CRITICAL_SECTION *locks[LOCKS];  /* all it has; whose one is, it says itself */
static struct {                         /* a slim one does not */
    SRWLOCK *volatile lock;
    volatile LONG owner;
} slims[SLIMS];

int oan_lib_gone(void) { return gone != 0; }
int oan_lib_thread(void) { return lib_tls != TLS_OUT_OF_INDEXES && TlsGetValue(lib_tls) != NULL; }

/* The library's locks that this thread has. give: they are free again. */
static int own_locks(int give)
{
    HANDLE me = (HANDLE)(ULONG_PTR)GetCurrentThreadId();
    int i, n = 0;
    AcquireSRWLockExclusive(&table);
    for (i = 0; i < LOCKS; i++)
        if (locks[i] != NULL && locks[i]->OwningThread == me) {
            n++;
            while (give && locks[i]->OwningThread == me)
                LeaveCriticalSection(locks[i]);
        }
    ReleaseSRWLockExclusive(&table);
    for (i = 0; i < SLIMS; i++)
        if (slims[i].owner == (LONG)GetCurrentThreadId()) {
            n++;
            if (give) {
                InterlockedExchange(&slims[i].owner, 0);
                ReleaseSRWLockExclusive(slims[i].lock);
            }
        }
    return n;
}

/* A fault in the library, on this thread: it is over for all. */
static void lib_dies(const char *why)
{
    if (InterlockedExchange(&dying, 1) == 0) {
        (void)snprintf(gone_why, sizeof gone_why, "%s", why);
        InterlockedExchange(&gone, 1);
        (void)SetEvent(gone_event);
    } else {
        while (gone == 0)
            Sleep(0);
    }
    (void)own_locks(1); /* whoever waits for one gets it now, and sees that the library is gone */
}

/* Out of a call of the library that is gone, if there is a way: a thread of its
 * own ends, one of the client's or ours lands in the guard it runs in. */
static void escape(void)
{
    oan_guard *g = TlsGetValue(lib_tls);
    if (g == NULL) {
        g = TlsGetValue(tls);
        if (g == NULL || !g->active || g->regs[REG_CODE] != 0)
            return;
    }
    g->regs[REG_CODE] = LIB_GONE;
    g->regs[REG_ADDR] = 0;
    (void)own_locks(1);
    go(g);
}

static VOID WINAPI lib_init(CRITICAL_SECTION *c)
{
    int i;
    InitializeCriticalSection(c);
    AcquireSRWLockExclusive(&table);
    for (i = 0; i < LOCKS && locks[i] != NULL; i++) {
    }
    if (i < LOCKS)
        locks[i] = c;
    ReleaseSRWLockExclusive(&table);
    if (i == LOCKS)
        oan_log(TE(adapters_log_library_locks));
}
static VOID WINAPI lib_delete(CRITICAL_SECTION *c)
{
    int i;
    AcquireSRWLockExclusive(&table);
    for (i = 0; i < LOCKS; i++)
        if (locks[i] == c)
            locks[i] = NULL;
    ReleaseSRWLockExclusive(&table);
    DeleteCriticalSection(c);
}
static VOID WINAPI lib_enter(CRITICAL_SECTION *c)
{
    if (gone)
        escape();
    EnterCriticalSection(c);
    if (gone)
        escape(); /* gives it back */
}
static BOOL WINAPI lib_cond(CONDITION_VARIABLE *v, CRITICAL_SECTION *c, DWORD ms)
{
    /* For ever, but looking now and then: a wait may always end too early. */
    BOOL r = SleepConditionVariableCS(v, c, ms == INFINITE ? 500u : ms);
    if (gone)
        escape();
    return r || (ms == INFINITE && GetLastError() == ERROR_TIMEOUT);
}
static VOID WINAPI lib_slim(SRWLOCK *s)
{
    int i;
    if (gone)
        escape();
    AcquireSRWLockExclusive(s);
    for (i = 0; i < SLIMS; i++)
        if (slims[i].lock == s || InterlockedCompareExchangePointer((void *volatile *)&slims[i].lock, s, NULL) == NULL ||
            slims[i].lock == s) {
            InterlockedExchange(&slims[i].owner, (LONG)GetCurrentThreadId());
            break;
        }
    if (gone)
        escape();
}
static VOID WINAPI lib_slim_release(SRWLOCK *s)
{
    int i;
    for (i = 0; i < SLIMS; i++)
        if (slims[i].lock == s)
            InterlockedExchange(&slims[i].owner, 0);
    ReleaseSRWLockExclusive(s);
}
static DWORD WINAPI lib_waits(DWORD n, const HANDLE *h, BOOL all, DWORD ms)
{
    HANDLE more[MAXIMUM_WAIT_OBJECTS];
    DWORD r;
    if (ms == 0 || all || n >= MAXIMUM_WAIT_OBJECTS)
        return WaitForMultipleObjects(n, h, all, ms);
    memcpy(more, h, n * sizeof h[0]);
    more[n] = gone_event;
    r = WaitForMultipleObjects(n + 1u, more, FALSE, ms);
    if (r != WAIT_OBJECT_0 + n)
        return r;
    escape();
    Sleep(ms < 100u ? ms : 100u); /* no guard here: whoever asks again and again must not spin */
    return WAIT_TIMEOUT;
}
static DWORD WINAPI lib_wait(HANDLE h, DWORD ms) { return lib_waits(1, &h, FALSE, ms); }

EXCEPTION_DISPOSITION __cdecl oan_lib_handler(EXCEPTION_RECORD *x, void *frame, CONTEXT *c, void *d)
{
    oan_guard *g;
    (void)c;
    (void)d;
    if ((x->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND)) != 0 || !is_fault(x->ExceptionCode))
        return ExceptionContinueSearch;
#ifdef __x86_64__
    memcpy(&g, (const char *)frame + 40, sizeof g);
#else
    memcpy(&g, (const char *)frame + 8, sizeof g);
#endif
    g->regs[REG_CODE] = x->ExceptionCode;
    g->regs[REG_ADDR] = (uintptr_t)x->ExceptionAddress;
#ifdef __x86_64__
    {
        union { void (*fn)(void); void *p; } to;
        to.fn = oan_lib_fell;
        RtlUnwind(frame, to.p, x, NULL);
    }
#else
    oan_lib_unwind(frame, x, g);
#endif
    return ExceptionContinueSearch; /* not reached */
}

typedef struct {
    LPTHREAD_START_ROUTINE fn;
    void *arg;
} job;

static DWORD WINAPI lib_thread(void *arg)
{
    job j = *(job *)arg;
    volatile DWORD r = 0;
    DWORD code;
    oan_guard g;
    (void)HeapFree(GetProcessHeap(), 0, arg);
    memset(&g, 0, sizeof g);
    (void)TlsSetValue(lib_tls, &g);
    if (oan_guard_mark(&g) == 0)
        r = oan_lib_run(j.fn, j.arg, &g);
    (void)TlsSetValue(lib_tls, NULL);
    code = (DWORD)g.regs[REG_CODE];
    if (code != 0 && code != LIB_GONE) {
        char at[160], number[16], why[400];
        if (code == EXCEPTION_STACK_OVERFLOW)
            (void)_resetstkoflw();
        oan_describe_address((const void *)g.regs[REG_ADDR], at, sizeof at);
        (void)snprintf(number, sizeof number, "0x%08lX", (unsigned long)code);
        (void)text_snprintf(why, sizeof why, T(adapters_off_fault_library), number, at);
        lib_dies(why);
        oan_disable(why);
    }
    return r;
}

static HANDLE WINAPI lib_create(SECURITY_ATTRIBUTES *a, SIZE_T stack, LPTHREAD_START_ROUTINE fn, void *arg, DWORD flags, DWORD *id)
{
    job *j = gone ? NULL : HeapAlloc(GetProcessHeap(), 0, sizeof *j);
    HANDLE t;
    if (j == NULL) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    j->fn = fn;
    j->arg = arg;
    t = CreateThread(a, stack, lib_thread, j, flags, id);
    if (t == NULL) {
        DWORD err = GetLastError();
        (void)HeapFree(GetProcessHeap(), 0, j);
        SetLastError(err);
    }
    return t;
}

oan_fn oan_lib_import(const char *name, oan_fn to)
{
    unsigned char *m = (unsigned char *)lib_lo;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(const void *)(m + ((const IMAGE_DOS_HEADER *)(const void *)m)->e_lfanew);
    const IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    const IMAGE_IMPORT_DESCRIPTOR *d;
    if (m == NULL || dir->VirtualAddress == 0)
        return NULL;
    for (d = (const IMAGE_IMPORT_DESCRIPTOR *)(const void *)(m + dir->VirtualAddress); d->Name != 0; d++) {
        const IMAGE_THUNK_DATA *n = (const IMAGE_THUNK_DATA *)(const void *)(m + d->OriginalFirstThunk);
        oan_fn volatile *cell = (oan_fn volatile *)(void *)(m + d->FirstThunk);
        if (d->OriginalFirstThunk == 0)
            continue;
        for (; n->u1.AddressOfData != 0; n++, cell++) {
            DWORD was;
            oan_fn old;
            if (IMAGE_SNAP_BY_ORDINAL(n->u1.Ordinal) ||
                strcmp((const char *)((const IMAGE_IMPORT_BY_NAME *)(const void *)(m + n->u1.AddressOfData))->Name, name) != 0)
                continue;
            if (to == NULL)
                return *cell;
            if (!VirtualProtect((void *)(uintptr_t)cell, sizeof *cell, PAGE_READWRITE, &was))
                return NULL;
            old = *cell;
            *cell = to;
            (void)VirtualProtect((void *)(uintptr_t)cell, sizeof *cell, was, &was);
            return old;
        }
    }
    return NULL;
}

int oan_lib_watch(HMODULE m)
{
    static const struct {
        const char *name;
        oan_fn to;
        int needed;
    } all[] = {
        {"InitializeCriticalSection", (oan_fn)lib_init, 1},
        {"DeleteCriticalSection", (oan_fn)lib_delete, 1},
        {"EnterCriticalSection", (oan_fn)lib_enter, 1},
        {"SleepConditionVariableCS", (oan_fn)lib_cond, 0},
        {"AcquireSRWLockExclusive", (oan_fn)lib_slim, 0},
        {"ReleaseSRWLockExclusive", (oan_fn)lib_slim_release, 0},
        {"WaitForSingleObject", (oan_fn)lib_wait, 0},
        {"WaitForMultipleObjects", (oan_fn)lib_waits, 0},
        {"CreateThread", (oan_fn)lib_create, 1},
    };
    size_t i;
    if (m == NULL || lib_lo != 0 || (lib_tls = TlsAlloc()) == TLS_OUT_OF_INDEXES ||
        (gone_event = CreateEventW(NULL, TRUE, FALSE, NULL)) == NULL)
        return -1;
    lib_lo = (uintptr_t)m;
    lib_hi = lib_lo + image_size(m);
    for (i = 0; i < sizeof all / sizeof all[0]; i++)
        if (oan_lib_import(all[i].name, all[i].to) == NULL && all[i].needed)
            return -1;
    return 0;
}

/* Out of the guard. 1 and what happened, if there was a fault. */
static int leave(oan_guard *g, char *why, size_t cap)
{
    DWORD code = (DWORD)g->regs[REG_CODE];
    char at[160], number[16];
    g->active = 0;
    (void)TlsSetValue(tls, g->prev);
    if (code == 0)
        return 0;
    if (code == LIB_GONE) {
        (void)snprintf(why, cap, "%s", gone_why);
        return 1;
    }
    if (code == EXCEPTION_STACK_OVERFLOW)
        (void)_resetstkoflw();
    oan_describe_address((const void *)g->regs[REG_ADDR], at, sizeof at);
    (void)snprintf(number, sizeof number, "0x%08lX", (unsigned long)code);
    (void)text_snprintf(why, cap, T(adapters_off_fault), number, at);
    /* in the middle of the library, on a thread that is not its own: the same end */
    if (lib_lo != 0 && ((g->regs[REG_ADDR] >= lib_lo && g->regs[REG_ADDR] < lib_hi) || own_locks(0) > 0)) {
        lib_dies(why);
        oan_disable(why);
    }
    return 1;
}

void oan_guard_end(oan_guard *g)
{
    char why[400];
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
    char why[400];
    if (!s->g.active)
        return;
    if (leave(&s->g, why, sizeof why)) {
        InterlockedExchange(s->broken, 1);
        oan_log(TE(adapters_log_part_off), why);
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
