/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* EuroScope glue: what the program fetches and reports on its own.
 *
 * - Crash reports to the vendor: not started. A crash with an adapter in the
 *   program is ours to look at, not the vendor's.
 * - VATSIM's status file (server list, data addresses): not fetched. The
 *   program does the same itself when it has no address for it, silently.
 * - Any other request to VATSIM: fails at once, as without a network, also in
 *   the simulator and playback modes. This is the second barrier.
 * - Weather: while we are online, a METAR request is answered by the network.
 * - A newer version of the program would have no adapter: it asks once, some
 *   20 s after its start, and here it believes it has asked already.
 * - Anything else, the vendor's offer of newer sector files included, is left
 *   alone. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "glue.h"
#include "text/euroscope.h"
#include "winutil.h"

enum { CURL_URL = 10002, CURL_WRITEDATA = 10001, CURL_WRITEFUNCTION = 20011, CURL_CODE = 0x200002 };
enum { W_PASS = 0, W_REFUSE, W_METAR };
#define NOT_CONNECTED 7 /* curl: could not connect */
static char NOWHERE[] = "http://127.0.0.1:9/";

typedef size_t(OAN_CDECL *write_fn)(char *, size_t, size_t, void *);
typedef struct {
    void *h;
    int what, answered;
    char station[8];
    write_fn write;
    void *data;
} request;

static request reqs[16];
static CRITICAL_SECTION lock;
static HANDLE metar_event;
static char metar_station[8], metar_text[600];

int(OAN_CDECL *o_curl_setopt)(void *, int, void *, void *);
int(OAN_CDECL *x_curl_setopt)(void *, int, void *, void *);
int(OAN_CDECL *o_curl_perform)(void *);
int(OAN_CDECL *x_curl_perform)(void *);
int(OAN_CDECL *o_curl_getinfo)(void *, int, void *);
void(OAN_CDECL *o_curl_cleanup)(void *);

int es_web_init(void)
{
    InitializeCriticalSection(&lock);
    metar_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    return metar_event ? 0 : -1;
}

void es_web_no_new_version(void)
{
    uint8_t *data = es_service_early(ES_CHAT);
    if (data && !data[ES_CHAT_VERSION_ASKED]) {
        data[ES_CHAT_VERSION_ASKED] = 1;
        oan_log(TE(euroscope_log_no_version_check));
    }
}

int OAN_CDECL d_sentry_init(void *options)
{
    (void)options;
    oan_log(TE(euroscope_log_no_crash_reports));
    return 1;
}
int OAN_CDECL r_sentry_init(void *options) { return d_sentry_init(options); }

/* On a thread of its own. +0x28: "a download is running", which the menu looks at. */
int OAN_THISCALL d_status_download(void *self)
{
    *((uint8_t *)self + 0x28) = 0;
    return 0;
}
int OAN_THISCALL r_status_download(void *self) { return d_status_download(self); }

/* the handle's entry; make: a new one if there is none. Under the lock. */
static request *req(void *h, int make)
{
    request *empty = NULL;
    size_t i;
    for (i = 0; i < sizeof reqs / sizeof *reqs; i++) {
        if (reqs[i].h == h)
            return &reqs[i];
        if (!reqs[i].h && !empty)
            empty = &reqs[i];
    }
    if (make && empty) {
        memset(empty, 0, sizeof *empty);
        empty->h = h;
        return empty;
    }
    return NULL;
}

/* The host of an address, lower case. */
static void host_of(const char *url, char *out, size_t cap)
{
    const char *p = strstr(url, "://"), *at;
    size_t n, i;
    p = p ? p + 3 : url;
    n = strcspn(p, "/?#");
    at = memchr(p, '@', n);
    if (at) {
        n -= (size_t)(at + 1 - p);
        p = at + 1;
    }
    for (i = 0; i < n && i + 1 < cap && p[i] != ':'; i++)
        out[i] = (char)(p[i] >= 'A' && p[i] <= 'Z' ? p[i] + 32 : p[i]);
    out[i] = '\0';
}

/* VATSIM's own servers, and those that pass its data on. */
static int is_vatsim(const char *url)
{
    char host[300];
    host_of(url, host, sizeof host);
    return strstr(host, "vatsim") != NULL;
}

/* What becomes of a request; station: for W_METAR. */
static int classify(const char *url, char *station, size_t cap)
{
    const char *slash = strrchr(url, '/');
    char host[300];
    if (!is_vatsim(url))
        return W_PASS;
    host_of(url, host, sizeof host);
    if (strcmp(host, "metar.vatsim.net") == 0 && es_online() && slash && strlen(slash + 1) >= 3 && strlen(slash + 1) < cap) {
        snprintf(station, cap, "%s", slash + 1);
        return W_METAR;
    }
    return W_REFUSE;
}

/* A variadic function of cdecl: the caller cleans up, and reading one word
 * more than it pushed is harmless (64-bit options push two). An address at
 * VATSIM never reaches the library, on or off. */
int OAN_CDECL d_curl_setopt(void *h, int opt, void *a, void *b)
{
    if (opt == CURL_URL || opt == CURL_WRITEDATA || opt == CURL_WRITEFUNCTION) {
        char station[8] = "";
        int what = opt == CURL_URL && a ? classify(a, station, sizeof station) : W_PASS;
        request *r;
        EnterCriticalSection(&lock);
        r = req(h, 1);
        if (r && opt == CURL_URL) {
            r->what = what;
            r->answered = 0;
            memcpy(r->station, station, sizeof r->station);
        } else if (r && opt == CURL_WRITEDATA) {
            r->data = a;
        } else if (r && opt == CURL_WRITEFUNCTION) {
            r->write = (write_fn)(uintptr_t)a;
        }
        LeaveCriticalSection(&lock);
        if (what != W_PASS)
            return o_curl_setopt(h, opt, NOWHERE, b);
    }
    return o_curl_setopt(h, opt, a, b);
}

/* Any thread but the home one, which has to take the answer. */
static int metar(const request *r)
{
    oa_msg m;
    char text[600];
    int ok = 0, i;
    if (!r->write || oan_is_home())
        return NOT_CONNECTED;
    EnterCriticalSection(&lock);
    snprintf(metar_station, sizeof metar_station, "%s", r->station);
    metar_text[0] = '\0';
    LeaveCriticalSection(&lock);
    ResetEvent(metar_event);
    memset(&m, 0, sizeof m);
    m.size = sizeof m;
    m.type = OA_MSG_METAR_REQUEST;
    m.name = r->station;
    if (oa_send(oan_session(), &m) != 0)
        return NOT_CONNECTED;
    for (i = 0; i < 2 && !ok; i++) {
        WaitForSingleObject(metar_event, 3000);
        EnterCriticalSection(&lock);
        ok = metar_text[0] && _stricmp(metar_station, r->station) == 0;
        snprintf(text, sizeof text, "%s\n", metar_text);
        LeaveCriticalSection(&lock);
    }
    if (!ok)
        return NOT_CONNECTED;
    r->write(text, 1, strlen(text), r->data);
    return 0;
}

int OAN_CDECL r_curl_setopt(void *h, int opt, void *a, void *b)
{
    return x_curl_setopt(h, opt, opt == CURL_URL && a && is_vatsim(a) ? NOWHERE : a, b);
}

int OAN_CDECL d_curl_perform(void *h)
{
    volatile int rc = NOT_CONNECTED;
    request r, *p;
    memset(&r, 0, sizeof r);
    EnterCriticalSection(&lock);
    p = req(h, 0);
    if (p)
        r = *p;
    LeaveCriticalSection(&lock);
    if (r.what == W_PASS)
        return o_curl_perform(h);
    if (r.what == W_METAR) {
        OAN_TRY {
            rc = metar(&r);
        } OAN_END;
        EnterCriticalSection(&lock);
        p = req(h, 0);
        if (p)
            p->answered = rc == 0;
        LeaveCriticalSection(&lock);
    }
    return rc;
}

/* What it fetches has no address at VATSIM: setopt saw to that. */
int OAN_CDECL r_curl_perform(void *h) { return x_curl_perform(h); }

int OAN_CDECL d_curl_getinfo(void *h, int info, void *out)
{
    request *p;
    int ours;
    EnterCriticalSection(&lock);
    p = req(h, 0);
    ours = p && p->answered && info == CURL_CODE && out;
    LeaveCriticalSection(&lock);
    if (!ours)
        return o_curl_getinfo(h, info, out);
    *(long *)out = 200;
    return 0;
}

void OAN_CDECL d_curl_cleanup(void *h)
{
    request *p;
    EnterCriticalSection(&lock);
    p = req(h, 0);
    if (p)
        memset(p, 0, sizeof *p);
    LeaveCriticalSection(&lock);
    o_curl_cleanup(h);
}

void es_metar_in(const char *station, const char *text)
{
    EnterCriticalSection(&lock);
    if (station && _stricmp(station, metar_station) == 0) {
        es_clean(metar_text, sizeof metar_text - 2, text, 0);
        SetEvent(metar_event);
    }
    LeaveCriticalSection(&lock);
}
