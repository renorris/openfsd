/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The generic part of adapters for clients made with .NET (CoreCLR) on macOS. Three files are shipped:
 *
 *   openfsd-ID              the launcher (launch.c)
 *   libopenfsd_host.dylib   this library, which the client's own .NET runtime loads as its profiler (prof.c)
 *   Openfsd.Adapter.ID.dll  the glue: C#, what the client's methods are replaced with
 *
 * and beside them the adapter library, libopenfsd_adapter.dylib.
 *
 * The launcher checks that the client is a build the adapter knows, and starts it with the runtime's own setting for a
 * profiler. The runtime loads the library before any code of the client runs. For every assembly that the client loads
 * from then on, the library replaces the methods listed in ocr_client_patches: their code in memory becomes a call to
 * a static method of the glue with the same arguments, `this` first. No file of the client is changed, and macOS
 * allows it only where the client itself was signed with library validation off.
 *
 * Nothing leads back: a replaced method has no way to the client's own code, whatever happens to the adapter. So what
 * connects, logs in, downloads or contacts the client's own servers belongs in the list, and stays closed for as long
 * as the process lives. A method that is not found, or cannot be replaced, ends the process: at the start before the
 * client's first line has run, later before the assembly it is in is used. */
#ifndef OPENFSD_ADAPTERS_CORECLR_H
#define OPENFSD_ADAPTERS_CORECLR_H

#include <stddef.h>
#include <stdint.h>

#include "adapter/adapter.h"

typedef struct {
    const char *name;       /* for messages: "connect" */
    const char *module;     /* the assembly's file: "Client.dll" */
    const char *type;       /* with its namespace: "Example.Net.Session" */
    const char *method;     /* as the assembly names it; an interface's: "System.IDisposable.Dispose" */
    int args;               /* how many it takes, without `this`: tells overloads apart */
    const char *glue;       /* the static method of the hook class; `this` is its first argument, as object */
} ocr_patch;

typedef struct {
    const char *module, *type, *method; /* the entry point: void or int, with or without the arguments */
    const char *assembly;   /* the glue's name, without .dll: "Openfsd.Adapter.example" */
    const char *hooks;      /* its class with the static methods */
    const char *start;      /* of them the one that runs before the client: void, no arguments */
    const ocr_patch *patches;
    size_t npatches;
} ocr_client;

extern const ocr_client ocr_client_patches; /* the client's own part defines it */

/* ---- what the glue calls, through P/Invoke ------------------------------- */

#define OCR_API __attribute__((visibility("default")))

enum {
    OCR_JOIN = 0, OCR_CLIENT_DIR, OCR_STATE_DIR, OCR_VERSION, OCR_NAME, OCR_NETWORK, OCR_P2P_GROUP, OCR_PASSWORD,
    OCR_VOICE, OCR_LANGUAGE,
    OCR_OWN_DIR /* where the adapter's files are */
};
enum { OCR_P2P = 0, OCR_HOLD_S, OCR_CID, OCR_LANGUAGE_CHOSEN };

/* The settings from the launcher, in UTF-8; "" when not given. */
OCR_API const char *ocr_text(int which);
OCR_API uint32_t ocr_number(int which);
/* The session has it: gone from this memory. */
OCR_API void ocr_forget_password(void);
/* The glue runs: the launcher may count the client as started, and macOS must not slow it down from now on (nap.c). */
OCR_API void ocr_ready(void);
/* Once a second. v: NULL without voice. */
OCR_API void ocr_status(const oa_status *s, const oa_voice_status *v, int client_connected);
/* The adapter turned itself off; the client goes on without a network. */
OCR_API void ocr_disabled(const char *why);
/* The client must not go on: ends the process. */
OCR_API void ocr_fail(const char *why);

#endif
