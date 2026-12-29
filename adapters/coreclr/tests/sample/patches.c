/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* TEST ONLY: what is replaced in the sample client. */
#include "coreclr.h"

#define SESSION "SampleClient.dll", "Sample.Session"
static const ocr_patch PATCHES[] = {
    {"constructor", SESSION, ".ctor", 2, "Session"},
    {"send", SESSION, "Send", 1, "Send"},
    {"send several", SESSION, "Send", 2, "SendTimes"},
    {"names", SESSION, "Names", 2, "Names"},
    {"connect", SESSION, "ConnectAsync", 2, "ConnectAsync"},
    {"many", SESSION, "Many", 10, "Many"},
    {"folder", SESSION, "Folder", 0, "Folder"},
    {"online", SESSION, "get_Online", 0, "Online"},
    {"who", SESSION, "Sample.ISession.Who", 0, "Who"},
    {"dispose", SESSION, "Dispose", 0, "Dispose"},
    {"provider", "SampleClient.dll", "Sample.Provider", "Sample.IProvider<Sample.ISession>.Get", 0, "Provide"},
#ifdef SAMPLE_MISSING
    {"not there", SESSION, "NotThere", 0, "Dispose"},
#endif
};
const ocr_client ocr_client_patches = {
    "SampleClient.dll", "Sample.Program", "Main", "Openfsd.Adapter.sample", "Openfsd.Adapter.Sample.Hooks", "Start",
    PATCHES, sizeof PATCHES / sizeof PATCHES[0]
};
