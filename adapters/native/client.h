/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the own part of a native client adapter implements, and what it may
 * call. The generic part (this directory) finds, checks and starts the
 * client's official program, loads the adapter DLL into it before its first
 * instruction runs, resolves the targets, installs the hooks, runs the
 * openfsd session (adapter/adapter.h) and hands its events to the client's
 * own user-interface thread. Nothing here knows any client.
 *
 * Words that people read are not in the code: they are texts of locale/ (core/text.h), the generic ones in
 * "text/adapters.h", and a client's own in "text/ID.h".
 *
 * That part is compiled by build.sh (see there) and defines
 *   const oan_product oan_product_info;   product.c: in the launcher and the DLL
 *   const oan_client oan_client_glue;     the DLL
 *
 * Order of events in the client's process:
 *   1. The DLL is loaded. The client's static imports are loaded and
 *      initialised; its entry point has not run and its main thread is
 *      suspended.
 *   2. Every target is resolved, on_loaded() runs, every hook is installed.
 *      If any of it fails, the client is stopped before it ran, with a
 *      message that names the target. on_loaded may only set up the glue's
 *      own state: the client's constructors have not run, call none of its
 *      code there.
 *   3. The client runs. When its main thread first handles window messages,
 *      on_start() runs on it, and from then on on_event() for every event of
 *      the session, on the same thread (the "home" thread: oan_home_here).
 *   4. When the process exits in an orderly way, on_shutdown() runs on the
 *      thread that ends it, and the session logs off.
 *
 * Calling conventions: a detour must have exactly the convention, argument
 * sizes and return type of what it replaces. OAN_THISCALL and the others are
 * for x86 and mean nothing on x64, where there is one. `this` is an ordinary
 * first argument. A C++ member that returns a struct takes a hidden pointer
 * to it after `this`.
 *
 * Faults: put the glue's own work in a detour between OAN_TRY and OAN_END.
 * A fault in the adapter's code there turns the adapter off (oan_disable)
 * and execution goes on after OAN_END, so call the original outside:
 *
 *   static int OAN_THISCALL on_send(void *self, const char *text)
 *   {
 *       volatile int ours = 0;
 *       OAN_TRY {
 *           ours = glue_send(self, text);
 *       } OAN_END;
 *       return ours ? 1 : send_orig(self, text);
 *   }
 *
 * Once the adapter is off, the OAN_TRY bodies are skipped, so a hook written
 * like this one behaves like the original: right for a pass, and impossible
 * for a gate.
 *
 * Gates and passes: "off" never means "the original client" while the process
 * runs. The user started it for openfsd; its own Connect button would log in
 * to the client's own network with the account saved there. So every hook
 * says in its target what it is:
 *   OAN_GATE  what connects, logs in, opens a session, contacts the client's
 *             own servers (timers and downloads too), or reads or writes the
 *             account saved in the client. Once the adapter is off, whatever
 *             the reason, calls go to `refuse` for the rest of the process's
 *             life, and so does `original`, also for a call that is inside the
 *             detour at that moment. Until on_start has run, `original` leads
 *             to `refuse` as well.
 *   OAN_PASS  everything else: it may go back to the original.
 * Closing changes one aligned pointer for each way in, so it is safe while
 * other threads are calling. But nothing can stop a call that is inside the
 * original already when the adapter is turned off: put the gate at the function where a connection starts, not
 * at one in the middle of it, and use `original` of a gate only for what
 * cannot reach the client's own servers.
 * Something else in the client (a plug-in, an overlay) can take a hook out
 * again without any error: by putting back what was there before, or by its own
 * hook in the same place. The adapter looks once a second. Where the client's
 * own function runs again, a gate ends the client and a pass turns the adapter
 * off, both with the hook's name in the log and in what the user reads; another
 * hook over ours, which may well go on to it, is only logged. So up to a second
 * can pass, and a pointer (oan_hook_pointer) in memory that is not part of a
 * module is not watched, because the client may free it.
 * There is no default; a hook that does not say it stops the start. In doubt
 * it is a gate. A gate that cannot be placed stops the start too, or ends the
 * client if that happens while it runs.
 *
 * A local changed in the body and read after it
 * must be volatile (as with setjmp). on_* callbacks are guarded already.
 * GetLastError() is after OAN_END what it was before OAN_TRY: a hook that
 * stands in for a system call sets its error code after OAN_END. */
#ifndef OPENFSD_ADAPTERS_NATIVE_CLIENT_H
#define OPENFSD_ADAPTERS_NATIVE_CLIENT_H

#include <stddef.h>
#include <stdint.h>

#include "adapter/adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OAN_ABI 1

#if defined(__GNUC__) && defined(__i386__)
#define OAN_CDECL __attribute__((cdecl))
#define OAN_STDCALL __attribute__((stdcall))
#define OAN_THISCALL __attribute__((thiscall))
#define OAN_FASTCALL __attribute__((fastcall))
#else
#define OAN_CDECL
#define OAN_STDCALL
#define OAN_THISCALL
#define OAN_FASTCALL
#endif

/* Any function; cast to and from the real type. */
typedef void (*oan_fn)(void);

/* ---- the product: what the launcher needs to know ------------------------ */

/* Where the install directory may be: tried in order, the first one that has
 * the program wins. --client DIR overrides all of it. */
enum {
    OAN_FIND_REG = 1,       /* registry value: root, path (key), name (value; NULL: the default one) */
    OAN_FIND_UNINSTALL = 2, /* an installed program whose DisplayName begins with `name` (either view) */
    OAN_FIND_DIR = 3        /* root is a folder below, path the rest */
};
enum {
    OAN_ROOT_HKCU = 1, OAN_ROOT_HKLM = 2, OAN_ROOT_HKLM32 = 3, /* HKLM32: the 32-bit view */
    OAN_ROOT_LOCALAPPDATA = 10, OAN_ROOT_APPDATA = 11, OAN_ROOT_PROGRAMFILES = 12, OAN_ROOT_PROGRAMFILES_X86 = 13,
    OAN_ROOT_DOCUMENTS = 14, OAN_ROOT_SYSTEMDRIVE = 15,
    OAN_ROOT_INSTALL = 20 /* the install directory: for oan_product.start_in only */
};
typedef struct {
    int kind, root;
    const char *path;
    const char *name;
} oan_find;

/* A file of a build that has to be this one too (a DLL with targets). */
typedef struct {
    const char *path;       /* relative to the install directory, with \ */
    const char *sha256;
} oan_file;

typedef struct {
    const char *version;    /* as the user knows it: "3.12.1" */
    const char *sha256;     /* of the program, 64 lower-case hex digits */
    uint32_t bit;           /* one bit: oan_target.builds selects by it */
    const oan_file *files;  /* NULL: none */
    size_t nfiles;
} oan_build;

/* A program of the client's that has to run once before the client itself is
 * started, such as its own first set-up. It runs as it is, without the adapter.
 * The launcher checks the build first, shows `text`, runs the program once,
 * waits until it ends, checks the build again and starts the client, whatever
 * the program's result was. status.json has "preparing": true and `text` as
 * "message" meanwhile. --headless changes nothing here: it is about the
 * launcher's own windows. --no-prepare leaves the program out, with a line in
 * the log (for scripts and tests). */
typedef struct {
    /* Is it needed now? Runs in the launcher; paths in UTF-8. */
    int (*needed)(const char *client_dir, const char *state_dir);
    const char *const *text; /* TR(key): one plain sentence for the user */
    const char *exe;        /* relative to the install directory; list it in oan_build.files, so that it is checked */
    const char *const *args;
    size_t nargs;
} oan_prepare;

typedef struct {
    uint32_t abi;           /* OAN_ABI */
    const char *id;         /* "example": names the files and the default state directory */
    const char *name;       /* "Example Radar": in messages */
    const char *exe;        /* the program, relative to the install directory */
    const oan_find *find;
    size_t nfind;
    const oan_build *builds;
    size_t nbuilds;
    const char *const *args;     /* always passed to the client, before the user's options */
    size_t nargs;
    const char *const *refused;  /* client options that do not work with the adapter ("-host") */
    size_t nrefused;
    uint32_t position_ms;        /* oa_config.position_ms */
    /* added later: 0 or NULL when left out */
    const char *const *unsupported; /* TR(key), for a build that is not supported: a sentence after the one that
                                     * names the supported versions, such as where to get them */
    const oan_prepare *prepare;
    /* The folder that the client's own shortcut starts it in, when it is not the
     * install directory and the client looks for files relative to it. One
     * OAN_FIND_DIR: a folder below the user's own (APPDATA, LOCALAPPDATA,
     * DOCUMENTS, wherever Windows has them for this user) or below INSTALL. The
     * client and the program of `prepare` both start there. NULL, or the folder
     * is not there or closed to this user (the log says so; it is never
     * created): the install directory.
     * Where the programs are and which builds are supported stays as it is. */
    const oan_find *start_in;
} oan_product;

extern const oan_product oan_product_info;

/* ---- targets: addresses in the client, as data --------------------------- */

/* A target is found by a list of steps. The first ones give a set of
 * addresses, each later one maps every address to others or drops it; equal
 * addresses are one. In the end there must be exactly one: none or two is an
 * error that stops the client. Patterns are hex bytes, "??" for any byte and
 * "4?" or "?5" for half of one: "55 8B EC 83 EC ?? 56". x86 code holds
 * absolute addresses that change with the load address: wildcard them. */
typedef enum {
    OAN_S_END = 0,
    /* starts */
    OAN_S_SYMBOL,   /* s: exported name, decorated as exported */
    OAN_S_IMPORT,   /* s: "library.dll!name" or "library.dll!#ordinal": this module's import cell */
    OAN_S_CODE,     /* s: pattern, in executable sections */
    OAN_S_DATA,     /* s: pattern, in the other sections */
    OAN_S_STRING,   /* s: text, with its NUL, in any section */
    OAN_S_WSTRING,  /* s: the same in UTF-16 */
    OAN_S_ANCHOR,   /* s: the name of an earlier target */
    OAN_S_VTABLE,   /* s: ".?AVname@@": the class's virtual table, from its RTTI (MSVC); n: offset of the base */
    /* maps */
    OAN_S_XREF,     /* the operands in code that refer to it; n: bytes of the instruction after the operand (x64) */
    OAN_S_DREF,     /* the aligned pointers to it in data */
    OAN_S_ADD,      /* + n */
    OAN_S_BACK,     /* s: nearest match of the pattern beginning at most n bytes before it (or at it) */
    OAN_S_FWD,      /* s: the same, after it */
    OAN_S_FUNC,     /* the start of the function it is in (x64, from the unwind table) */
    OAN_S_REL32,    /* it is a 32-bit displacement (of a call or jump): where that goes; n as for XREF */
    OAN_S_PTR       /* it holds a pointer: that */
} oan_step_op;

typedef struct {
    int op;
    const char *s;
    int64_t n;
} oan_step;

enum { OAN_GATE = 1, OAN_PASS = 2 };

enum {
    OAN_HOOK_NONE = 0,
    OAN_HOOK_INLINE = 1,    /* the address is a function: calls to it go to detour */
    OAN_HOOK_POINTER = 2    /* the address holds a function pointer (import cell, virtual table slot): replaced */
};

typedef struct {
    const char *name;       /* for messages and anchors; the log and the user see it */
    const char *module;     /* loaded library, "client.dll"; NULL: the program */
    uint32_t builds;        /* bits of the builds it is for; 0: all */
    const oan_step *steps;  /* ends with OAN_S_END */
    const char *expect;     /* pattern the bytes there must match. May be NULL only after SYMBOL or IMPORT.
                             * For OAN_HOOK_POINTER: what the function it points to begins with. */
    void *where;            /* NULL, or a variable of pointer type that receives the address */
    int hook;               /* OAN_HOOK_* */
    oan_fn detour;
    void *original;         /* a function pointer variable: set to what calls the original. May be NULL for a gate */
    int kind;               /* OAN_GATE or OAN_PASS: required for every hook, see "Gates and passes" above */
    /* GATE: what runs instead once the adapter is off: the detour's exact
     * signature, and it uses nothing of the session or of the glue's state. It
     * returns what the client takes for "failed" or "nothing saved"; for what
     * the user does, it calls oan_refused() first. If it does more than that,
     * it does it between OAN_TRY_ALWAYS and OAN_END. */
    oan_fn refuse;
    /* GATE: a function pointer variable for `refuse` alone: the real function,
     * always. Only for one that does harmless things too, such as reading any
     * setting: refuse the account, let the rest through. NULL: not needed. */
    void *real;
} oan_target;

/* ---- the glue ------------------------------------------------------------ */

typedef struct {
    uint32_t abi;           /* OAN_ABI */
    const oan_target *targets;
    size_t ntargets;
    int (*on_loaded)(void);               /* 0; or -1 after oan_log: the client is stopped. May be NULL */
    void (*on_start)(void);               /* home thread, first messages. May be NULL */
    void (*on_event)(const oa_event *ev); /* home thread; ev is valid during the call */
    void (*on_shutdown)(void);            /* the process ends. May be NULL */
    /* The adapter was turned off after a fault, and the session is gone: bring
     * the client to its disconnected state if that is safe. Home thread. May be NULL.
     * Not called when that happened before on_start was through: the client then
     * has nothing to undo, and perhaps no window yet. Undo only what was really
     * done: tell the client "disconnected" only if it was told "connected"
     * (oan_was_online says whether that can be), and use windows only if they
     * exist. A fault in here is caught, but one the client gets later from a
     * state it does not know is not. */
    void (*on_disabled)(const char *why);
} oan_client;

extern const oan_client oan_client_glue;

/* ---- what the glue may call (any thread unless it says otherwise) -------- */

typedef struct {
    const char *client_dir; /* the install directory; never write there */
    const char *state_dir;  /* the adapter's own directory */
    const char *version;    /* the build's */
    uint32_t build;         /* the build's bit */
    uint32_t cid;           /* 0: not given */
    const char *real_name;  /* the user's name, "" when not given */
    const char *network;    /* the network's name for display, cleaned (oan_clean_text); "" when not given */
    /* The user's settings for voice (--voice FILE), for oa_voice_config.settings_file; NULL when not given. */
    const char *voice_file;
} oan_settings;

const oan_settings *oan_get_settings(void);

/* The session, from on_loaded on. Do not oa_free it or call oa_next. */
oa *oan_session(void);
/* oa_connect with the account the user saved: cid, password and real_name of
 * l are filled in; the rest is the glue's. Allowed again after OFFLINE. */
int oan_connect(const oa_login *l);

/* Run fn(arg) on the home thread, in order. 0, or -1: the adapter is off or
 * the queue is full (then fn never runs). */
int oan_post(void (*fn)(void *arg), void *arg);
/* The calling thread becomes the home thread, for a client whose logic does
 * not live on its main thread. It must handle window messages (every thread
 * with a Qt event loop does). Normally from a hook, once. */
int oan_home_here(void);
/* Is this the home thread? */
int oan_is_home(void);

/* The address of a resolved target, or NULL. */
void *oan_address(const char *name);
/* More targets, for a library the client loaded later or addresses only known
 * at run time: all are resolved and hooked, or none. 0, or -1 with the reason
 * in the log. The array must stay valid. If one of them is a gate and it fails,
 * the client does not start, or is ended when it runs already. */
int oan_hooks_add(const oan_target *t, size_t n);
/* Replace one function pointer at run time, such as a slot of an object's
 * virtual table. original receives the old one before the new one is seen.
 * kind and refuse as in oan_target; a gate that fails has the same result as
 * with oan_hooks_add. */
int oan_hook_pointer(void *cell, oan_fn detour, void *original, int kind, oan_fn refuse);

/* What a gate says once the adapter is off: "openfsd stopped working in
 * this window. Close it and start NAME again from the openfsd client." (UTF-8) */
const char *oan_refusal(void);
/* Show it in a message box. It has a thread of its own: this returns at once
 * and never holds up the client. For what the user does; it helps where a
 * refusal cannot tell: after the first time it is shown only within a moment
 * of a press in the client (a mouse button, Enter, a function key, or a key
 * with Ctrl or Alt), and once for each, so a timer or a reconnect does not
 * repeat it. While the adapter still runs the sentence would be wrong: it is
 * only logged then. Any thread; it needs no guard. */
void oan_refused(void);

/* adapter.log in the state directory. Never log a password. */
#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
void oan_log(const char *fmt, ...);

/* Turn the adapter off for good: gates close, passes behave like the
 * originals, the session ends, status.json and the user are told why. The
 * client keeps running. When this returns, no gate leads to an original. */
void oan_disable(const char *why);
void oan_disable_exception(void); /* for OAN_END in C++ */
int oan_enabled(void);
/* 1: on_event has been given OA_EV_ONLINE, and no OA_EV_OFFLINE after it. Stays
 * as it was when the adapter is turned off. The fault may have been in that very
 * on_event: whether the client was told, only the glue knows. */
int oan_was_online(void);

/* ---- fault guard (see above) --------------------------------------------- */

typedef struct oan_guard { /* guard.c knows the layout */
    uintptr_t regs[12];
    unsigned char xmm[10 * 16];
    struct oan_guard *prev;
    unsigned long last_error;
    int active;
} oan_guard;

int oan_guard_begin(oan_guard *g);  /* 0: the adapter is off */
int oan_guard_begin_always(oan_guard *g);
void oan_guard_end(oan_guard *g);
#if defined(__GNUC__)
__attribute__((returns_twice))
#endif
int oan_guard_mark(oan_guard *g);   /* 0; again with 1 after a fault */

/* OAN_TRY_ALWAYS: the same, and it also runs while the adapter is off, for a
 * refusal that does something of its own. */
#if defined(__GNUC__) && !defined(__cplusplus)
#define OAN_TRY_IF_(begin)                                        \
    {                                                             \
        oan_guard oan_g_ __attribute__((cleanup(oan_guard_end))); \
        if (begin(&oan_g_) && oan_guard_mark(&oan_g_) == 0)
#define OAN_END \
    }           \
    (void)0
#elif defined(__GNUC__) /* C++: an exception must not leave the hook either */
#define OAN_TRY_IF_(begin)                                        \
    {                                                             \
        oan_guard oan_g_ __attribute__((cleanup(oan_guard_end))); \
        if (begin(&oan_g_) && oan_guard_mark(&oan_g_) == 0) try
#define OAN_END                                       \
    catch (...) {                                     \
        oan_disable_exception();                      \
    }                                                 \
    }                                                 \
    (void)0
#endif
#define OAN_TRY OAN_TRY_IF_(oan_guard_begin)
#define OAN_TRY_ALWAYS OAN_TRY_IF_(oan_guard_begin_always)

#ifdef __cplusplus
}
#endif

#endif
