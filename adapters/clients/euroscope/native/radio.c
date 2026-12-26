/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The program's list of frequencies, read five times a second on its own thread and never changed; and who is
 * heard, told to its plug-ins the way it tells them itself, and to a plug-in that shows directions. */
#include "radio.h"

#include <windows.h>

#include <string.h>

#include "glue.h"
#include "voice.h"

enum { A_ROWS = 0xac, A_COUNT = 0xb0, A_PRIMARY = 0xe0 };   /* ES_ACTIVE */
enum { SUPERVISOR = 11 };

typedef void(OAN_THISCALL *plugins_fn)(void *plugins, int what);

/* In the program's memory, in the system's code page. */
static void name_at(uint32_t at, char *out, size_t cap)
{
    wchar_t w[64];
    char t[64];
    const char *s = (const char *)(uintptr_t)at;
    size_t n;
    for (n = 0; n + 1u < sizeof t && s[n] != '\0'; n++)
        t[n] = s[n];
    t[n] = '\0';
    es_clean(t, sizeof t, t, 0);
    if (MultiByteToWideChar(CP_ACP, 0, t, -1, w, 64) <= 0)
        w[0] = 0;
    w[cap / 3u - 1u] = 0; /* no more than three bytes each: nothing is cut in the middle of one */
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL) <= 0)
        out[0] = '\0';
}

static void poll(void)
{
    static vl_row r[VL_MAX];
    const uint8_t *active = es_service(ES_ACTIVE), *state = es_service(ES_STATE);
    const uint8_t *rows = NULL;
    int32_t count = 0;
    uint32_t primary = 0;
    int anywhere = 0;
    double mhz;
    if (active != NULL) {
        memcpy(&rows, active + A_ROWS, sizeof rows);
        memcpy(&count, active + A_COUNT, sizeof count);
        memcpy(&mhz, active + A_PRIMARY, sizeof mhz);
        primary = es_radio_khz(mhz);
    }
    if (state != NULL) { /* an observer has no frequencies of its own, and a supervisor needs none */
        int facility, rating;
        memcpy(&facility, state + ES_ST_CONN + ES_C_FACILITY, sizeof facility);
        memcpy(&rating, state + ES_ST_CONN + ES_C_RATING, sizeof rating);
        if (facility <= 0)
            anywhere = OAN_VOICE_ANYWHERE | OAN_VOICE_NO_RECORDING;
        else if (rating >= SUPERVISOR)
            anywhere = OAN_VOICE_ANYWHERE;
    }
    oan_voice_rows(r, es_radio_rows(rows, count, name_at, r, VL_MAX), primary, anywhere);
}

static void announce(void)
{
    if (es_online())
        es_controller_changed(0);
}

static void tell(void *fn, int what)
{
    void *plugins = es_service(ES_PLUGINS);
    plugins_fn f;
    memcpy(&f, &fn, sizeof f);
    if (plugins != NULL && f != NULL)
        f(plugins, what);
}
static void receive(int row, int on) { tell(on ? a_heard_begins : a_heard_ends, row); }
static void transmit(int primary, int on) { tell(on ? a_talking_begins : a_talking_ends, primary); }

/* The radio direction finder's window takes the callsigns of all who are heard now, or none. Only one in this process. */
static void heard(const char *callsigns)
{
    HWND h = NULL;
    COPYDATASTRUCT c;
    memset(&c, 0, sizeof c);
    c.dwData = 666;
    c.cbData = (DWORD)strlen(callsigns) + 1u;
    c.lpData = (void *)(uintptr_t)callsigns;
    while ((h = FindWindowExW(NULL, h, L"RDFHiddenWindowClass", L"RDFHiddenWindow")) != NULL) {
        DWORD pid = 0;
        DWORD_PTR r;
        if (GetWindowThreadProcessId(h, &pid) != 0 && pid == GetCurrentProcessId())
            (void)SendMessageTimeoutW(h, WM_COPYDATA, 0, (LPARAM)&c, SMTO_ABORTIFHUNG, 100, &r);
    }
}

static const oan_voice_client voice = {
    .name = "EuroScope",
    .list_says = "PRIM, RCV and XMT in EuroScope's Voice Communication Setup switch text and voice together. "
                 "The switches here change voice alone.",
    .no_primary = "You have no primary frequency, so nobody can hear you. Choose one under PRIM in EuroScope's Voice Communication Setup.",
    .dark = 1,
    .poll = poll,
    .announce = announce,
    .receive = receive,
    .transmit = transmit,
    .heard = heard,
};

void es_radio_start(void) { oan_voice_begin(&voice); }
