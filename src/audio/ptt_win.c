/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Keys, mouse buttons and joysticks on Windows: platform code (AGENTS.md).
 *
 * Keys and mouse buttons: GetAsyncKeyState for the one asked for. ptt.c asks
 * for bound ones only, and for all while the user binds one.
 *
 * Joysticks: their HID reports, read straight from the device. Raw Input would
 * have to be registered for the whole process, where the program we are in may
 * have registered already; winmm knows 32 buttons. Only the wanted ones are
 * read. Finding and opening them takes time, so a thread of its own does that,
 * from the first joystick wanted on; the thread that polls reads the open
 * ones without waiting. */
#include "audio/ptt.h"

#ifndef _WIN32

const ptt_source *const ptt_system = NULL;

#else

#include <windows.h>
/* these need windows.h */
#include <cfgmgr32.h>
#include <hidsdi.h>

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "audio/backend.h"
#include "core/log.h"
#include "core/thread.h"

#define PATH_CHARS 512u
#define RANGES_MAX 16u
#define DEVICES_MAX 512u      /* HID interfaces looked at */
#define LOOK_MS 2000u         /* a wanted joystick is not there: look again */

/* hid.dll and cfgmgr32.dll are loaded when a joystick is first wanted. */
typedef struct {
    HMODULE hid, cfgmgr;
    void(NTAPI *guid)(LPGUID);
    BOOLEAN(NTAPI *attributes)(HANDLE, PHIDD_ATTRIBUTES);
    BOOLEAN(NTAPI *product)(HANDLE, PVOID, ULONG);
    BOOLEAN(NTAPI *prepare)(HANDLE, PHIDP_PREPARSED_DATA *);
    BOOLEAN(NTAPI *unprepare)(PHIDP_PREPARSED_DATA);
    BOOLEAN(NTAPI *buffers)(HANDLE, ULONG);
    NTSTATUS(NTAPI *caps)(PHIDP_PREPARSED_DATA, PHIDP_CAPS);
    NTSTATUS(NTAPI *button_caps)(HIDP_REPORT_TYPE, PHIDP_BUTTON_CAPS, PUSHORT, PHIDP_PREPARSED_DATA);
    NTSTATUS(NTAPI *usages)(HIDP_REPORT_TYPE, USAGE, USHORT, PUSAGE, PULONG, PHIDP_PREPARSED_DATA, PCHAR, ULONG);
    CONFIGRET(WINAPI *list_size)(PULONG, LPGUID, DEVINSTID_W, ULONG);
    CONFIGRET(WINAPI *list)(LPGUID, DEVINSTID_W, PWCHAR, ULONG, ULONG);
} hid_fns;

enum { FREE = 0, OPEN = 1, DEAD = 2 };

/* Buttons that come in one kind of report. */
typedef struct {
    UCHAR report;
    USAGE first, last;
} range;

/* FREE and DEAD ones are the finder's alone; OPEN ones belong to whoever
 * holds the lock. */
typedef struct {
    int state;
    WCHAR path[PATH_CHARS];
    HANDLE h, ev;
    PHIDP_PREPARSED_DATA pp;
    char *report;
    DWORD len;
    OVERLAPPED ov;
    int reading;              /* a read is out */
    int aborted;              /* reads in a row that were called off */
    range r[RANGES_MAX];
    size_t nr;
    ptt_joy joy;
} stick;

typedef struct {
    mutex_t mu;
    stick st[PTT_JOYS_MAX];
    char ids[PTT_BINDINGS_MAX][PTT_ID_MAX]; /* wanted */
    size_t nids;
    int all, stopping;
    ptt_joy view[PTT_JOYS_MAX]; /* a copy for ptt.c, made in read; under its lock */
    HANDLE wake;              /* for the finder */
    thread_t finder;
    int running;
    hid_fns f;                /* the finder fills it before it opens any */
} win;

/* ---- keys -------------------------------------------------------------------- */

static int vk_of(unsigned code)
{
    static const struct {
        uint16_t code;
        uint8_t vk;
    } map[] = {
        {32, VK_SPACE},         {39, VK_OEM_7},      {44, VK_OEM_COMMA}, {45, VK_OEM_MINUS}, {46, VK_OEM_PERIOD},
        {47, VK_OEM_2},         {59, VK_OEM_1},      {61, VK_OEM_PLUS},  {91, VK_OEM_4},     {92, VK_OEM_5},
        {93, VK_OEM_6},         {96, VK_OEM_3},      {161, VK_OEM_8},    {162, VK_OEM_102},  {256, VK_ESCAPE},
        {257, VK_RETURN},       {258, VK_TAB},       {259, VK_BACK},     {260, VK_INSERT},   {261, VK_DELETE},
        {262, VK_RIGHT},        {263, VK_LEFT},      {264, VK_DOWN},     {265, VK_UP},       {266, VK_PRIOR},
        {267, VK_NEXT},         {268, VK_HOME},      {269, VK_END},      {280, VK_CAPITAL},  {281, VK_SCROLL},
        {282, VK_NUMLOCK},      {283, VK_SNAPSHOT},  {284, VK_PAUSE},    {330, VK_DECIMAL},  {331, VK_DIVIDE},
        {332, VK_MULTIPLY},     {333, VK_SUBTRACT},  {334, VK_ADD},      {340, VK_LSHIFT},   {341, VK_LCONTROL},
        {342, VK_LMENU},        {343, VK_LWIN},      {344, VK_RSHIFT},   {345, VK_RCONTROL}, {346, VK_RMENU},
        {347, VK_RWIN},         {348, VK_APPS},
    };
    size_t i;
    if ((code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9'))
        return (int)code;
    if (code >= 290 && code <= 313)
        return (int)(VK_F1 + (code - 290));
    if (code >= 320 && code <= 329)
        return (int)(VK_NUMPAD0 + (code - 320));
    for (i = 0; i < sizeof map / sizeof map[0]; i++)
        if (map[i].code == code)
            return map[i].vk;
    return 0;
}

static int win_down(void *ctx, ptt_kind kind, unsigned code)
{
    int vk = 0;
    (void)ctx;
    if (kind == PTT_KEY)
        vk = vk_of(code);
    else if (kind == PTT_MOUSE)
        vk = code == 3 ? VK_MBUTTON : code == 4 ? VK_XBUTTON1 : code == 5 ? VK_XBUTTON2 : 0;
    return vk != 0 && (GetAsyncKeyState(vk) & 0x8000) != 0;
}

static int win_label(void *ctx, unsigned key, char *out, size_t cap)
{
    /* The top bit marks an accent that waits for its letter. */
    UINT c = MapVirtualKeyW((UINT)vk_of(key), MAPVK_VK_TO_CHAR) & 0x7fffffffu;
    WCHAR w[2];
    int n;
    (void)ctx;
    if (c <= 0x20 || c > 0xffff || (c >= 0x7f && c < 0xa1))
        return 0;
    w[0] = (WCHAR)c;
    w[1] = 0;
    CharUpperW(w);
    n = WideCharToMultiByte(CP_UTF8, 0, w, 1, out, (int)cap - 1, NULL, NULL);
    if (n <= 0)
        return 0;
    out[n] = '\0';
    return 1;
}

/* ---- finding joysticks (the finder's thread) ------------------------------------- */

static FARPROC fn(HMODULE m, const char *name, int *ok)
{
    FARPROC p = m != NULL ? GetProcAddress(m, name) : NULL;
    if (p == NULL)
        *ok = 0;
    return p;
}

#define LOAD(to, type, m, name) ((to) = (type)(void (*)(void))fn((m), (name), &ok))

static int load_fns(hid_fns *f)
{
    typedef void(NTAPI * guid_fn)(LPGUID);
    typedef BOOLEAN(NTAPI * attributes_fn)(HANDLE, PHIDD_ATTRIBUTES);
    typedef BOOLEAN(NTAPI * product_fn)(HANDLE, PVOID, ULONG);
    typedef BOOLEAN(NTAPI * prepare_fn)(HANDLE, PHIDP_PREPARSED_DATA *);
    typedef BOOLEAN(NTAPI * unprepare_fn)(PHIDP_PREPARSED_DATA);
    typedef BOOLEAN(NTAPI * buffers_fn)(HANDLE, ULONG);
    typedef NTSTATUS(NTAPI * caps_fn)(PHIDP_PREPARSED_DATA, PHIDP_CAPS);
    typedef NTSTATUS(NTAPI * button_caps_fn)(HIDP_REPORT_TYPE, PHIDP_BUTTON_CAPS, PUSHORT, PHIDP_PREPARSED_DATA);
    typedef NTSTATUS(NTAPI * usages_fn)(HIDP_REPORT_TYPE, USAGE, USHORT, PUSAGE, PULONG, PHIDP_PREPARSED_DATA, PCHAR,
                                        ULONG);
    typedef CONFIGRET(WINAPI * size_fn)(PULONG, LPGUID, DEVINSTID_W, ULONG);
    typedef CONFIGRET(WINAPI * list_fn)(LPGUID, DEVINSTID_W, PWCHAR, ULONG, ULONG);
    int ok = 1;
    /* From the system's directory only: this runs inside other programs. */
    f->hid = LoadLibraryExW(L"hid.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    f->cfgmgr = LoadLibraryExW(L"cfgmgr32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    LOAD(f->guid, guid_fn, f->hid, "HidD_GetHidGuid");
    LOAD(f->attributes, attributes_fn, f->hid, "HidD_GetAttributes");
    LOAD(f->product, product_fn, f->hid, "HidD_GetProductString");
    LOAD(f->prepare, prepare_fn, f->hid, "HidD_GetPreparsedData");
    LOAD(f->unprepare, unprepare_fn, f->hid, "HidD_FreePreparsedData");
    LOAD(f->buffers, buffers_fn, f->hid, "HidD_SetNumInputBuffers");
    LOAD(f->caps, caps_fn, f->hid, "HidP_GetCaps");
    LOAD(f->button_caps, button_caps_fn, f->hid, "HidP_GetButtonCaps");
    LOAD(f->usages, usages_fn, f->hid, "HidP_GetUsages");
    LOAD(f->list_size, size_fn, f->cfgmgr, "CM_Get_Device_Interface_List_SizeW");
    LOAD(f->list, list_fn, f->cfgmgr, "CM_Get_Device_Interface_ListW");
    return ok;
}

/* Of a stick that is not OPEN. Its place, if it has one, is freed after. */
static void close_stick(win *w, stick *s)
{
    if (s->reading) {
        DWORD got;
        CancelIoEx(s->h, &s->ov);
        GetOverlappedResult(s->h, &s->ov, &got, TRUE); /* the buffer is the driver's until then */
    }
    if (s->h != INVALID_HANDLE_VALUE)
        CloseHandle(s->h);
    if (s->ev != NULL)
        CloseHandle(s->ev);
    if (s->pp != NULL)
        w->f.unprepare(s->pp);
    free(s->report);
}

static void hex4(unsigned v, char out[4])
{
    static const char digit[] = "0123456789abcdef";
    int i;
    for (i = 3; i >= 0; i--, v >>= 4)
        out[i] = digit[v & 15];
}

/* The number after "vid_" or "vid&" in a path, whose last four digits count
 * (Bluetooth puts more before them); -1 without one. */
static long path_number(const WCHAR *path, const char *what)
{
    size_t i, k;
    for (i = 0; path[i] != 0; i++) {
        long v = 0;
        for (k = 0; k < 3 && (path[i + k] | 0x20) == what[k]; k++) {
        }
        if (k < 3 || (path[i + 3] != '_' && path[i + 3] != '&'))
            continue;
        for (k = 0; k < 8; k++) {
            WCHAR c = path[i + 4 + k];
            if (c >= '0' && c <= '9')
                v = v << 4 | (c - '0');
            else if ((c | 0x20) >= 'a' && (c | 0x20) <= 'f')
                v = v << 4 | ((c | 0x20) - 'a' + 10);
            else
                break;
            v &= 0xffff;
        }
        if (k > 0)
            return v;
    }
    return -1;
}

typedef struct {
    char ids[PTT_BINDINGS_MAX][PTT_ID_MAX];
    size_t n;
    int all;
} wishes;

/* Is a joystick of this maker and product wanted? id: at least its "vvvv:pppp". */
static int wanted(const wishes *x, const char *id, size_t len)
{
    size_t i;
    if (x->all)
        return 1;
    for (i = 0; i < x->n; i++)
        if (strncmp(x->ids[i], id, len) == 0 && (len > 9 || x->ids[i][9] == '\0' || x->ids[i][9] == ':'))
            return 1;
    return 0;
}

static void model_id(unsigned vid, unsigned pid, char out[PTT_ID_MAX])
{
    memset(out, 0, PTT_ID_MAX);
    hex4(vid, out);
    out[4] = ':';
    hex4(pid, out + 5);
}

/* What this device is, without reading from it: 1 and its id (without the
 * number), name, buttons and report length in *s when it is a joystick. */
static int probe(win *w, const WCHAR *path, stick *s)
{
    HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    HIDD_ATTRIBUTES at;
    HIDP_CAPS caps;
    WCHAR name[127];
    int ok;
    memset(s, 0, sizeof *s);
    s->h = INVALID_HANDLE_VALUE;
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    memset(&at, 0, sizeof at);
    at.Size = sizeof at;
    memset(&caps, 0, sizeof caps);
    ok = w->f.attributes(h, &at) && w->f.prepare(h, &s->pp) && w->f.caps(s->pp, &caps) == HIDP_STATUS_SUCCESS;
    /* Generic desktop: joystick, game pad, multi-axis controller. */
    ok = ok && caps.UsagePage == 1 && (caps.Usage == 4 || caps.Usage == 5 || caps.Usage == 8) &&
         caps.NumberInputButtonCaps > 0 && caps.InputReportByteLength > 0;
    if (ok) {
        USHORT n = caps.NumberInputButtonCaps, i;
        HIDP_BUTTON_CAPS *b = calloc(n, sizeof *b);
        ok = b != NULL && w->f.button_caps(HidP_Input, b, &n, s->pp) == HIDP_STATUS_SUCCESS;
        for (i = 0; ok && i < n && s->nr < RANGES_MAX; i++) {
            range *r = &s->r[s->nr];
            if (b[i].UsagePage != HID_USAGE_PAGE_BUTTON)
                continue;
            r->report = b[i].ReportID;
            r->first = b[i].Range.UsageMin; /* also where NotRange.Usage is */
            r->last = b[i].IsRange ? b[i].Range.UsageMax : r->first;
            s->nr++;
        }
        free(b);
        ok = ok && s->nr > 0;
    }
    if (ok) {
        s->len = caps.InputReportByteLength;
        model_id(at.VendorID, at.ProductID, s->joy.id);
        memset(name, 0, sizeof name);
        if (w->f.product(h, name, sizeof name - sizeof name[0])) {
            char utf8[384];
            int n = WideCharToMultiByte(CP_UTF8, 0, name, -1, utf8, sizeof utf8, NULL, NULL);
            if (n > 1)
                audio_copy_name(s->joy.name, sizeof s->joy.name, utf8, (size_t)n - 1);
        }
    } else if (s->pp != NULL) {
        w->f.unprepare(s->pp);
        s->pp = NULL;
    }
    CloseHandle(h);
    return ok;
}

static int by_path(const void *a, const void *b)
{
    const WCHAR *const *x = a, *const *y = b;
    return wcscmp(*x, *y);
}

static int is_open(win *w, const WCHAR *path)
{
    size_t i;
    int r = 0;
    mutex_lock(&w->mu);
    for (i = 0; i < PTT_JOYS_MAX; i++)
        r |= w->st[i].state == OPEN && wcscmp(w->st[i].path, path) == 0;
    mutex_unlock(&w->mu);
    return r;
}

/* Opens *s for reading and hands it over. */
static void publish(win *w, stick *s, const WCHAR *path)
{
    size_t i, len = wcslen(path);
    s->h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                       FILE_FLAG_OVERLAPPED, NULL);
    s->ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    s->report = malloc(s->len);
    if (s->h != INVALID_HANDLE_VALUE && s->ev != NULL && s->report != NULL && len < PATH_CHARS) {
        w->f.buffers(s->h, 64);
        memcpy(s->path, path, (len + 1) * sizeof *path);
        mutex_lock(&w->mu);
        for (i = 0; i < PTT_JOYS_MAX; i++)
            if (w->st[i].state == FREE) {
                w->st[i] = *s;
                w->st[i].state = OPEN;
                break;
            }
        mutex_unlock(&w->mu);
        if (i < PTT_JOYS_MAX) {
            log_debug("voice: joystick %s (%s) is there", s->joy.name, s->joy.id);
            return;
        }
    }
    close_stick(w, s);
}

/* All HID devices there are, in an order that stays the same: numbers those
 * of one model by it, and opens the wanted ones. */
static void find(win *w, const wishes *x)
{
    GUID guid;
    ULONG chars = 0;
    WCHAR *all, *p;
    const WCHAR **path;
    char (*seen)[PTT_ID_MAX];
    size_t n = 0, nseen = 0, i, k;
    w->f.guid(&guid);
    if (w->f.list_size(&chars, &guid, NULL, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || chars < 2 ||
        chars > 1u << 20)
        return;
    all = calloc(chars + 2, sizeof *all);
    path = calloc(DEVICES_MAX, sizeof *path);
    seen = calloc(DEVICES_MAX, sizeof *seen);
    if (all != NULL && path != NULL && seen != NULL &&
        w->f.list(&guid, NULL, all, chars, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) == CR_SUCCESS)
        for (p = all; *p != 0 && n < DEVICES_MAX; p += wcslen(p) + 1)
            path[n++] = p;
    if (n > 0)
        qsort(path, n, sizeof *path, by_path);
    for (i = 0; i < n; i++) {
        long vid = path_number(path[i], "vid"), pid = path_number(path[i], "pid");
        char id[PTT_ID_MAX];
        stick s;
        unsigned nth = 1;
        if (vid >= 0 && pid >= 0) {
            model_id((unsigned)vid, (unsigned)pid, id);
            if (!wanted(x, id, 9))
                continue;
        }
        if (!probe(w, path[i], &s))
            continue;
        for (k = 0; k < nseen; k++)
            nth += strcmp(seen[k], s.joy.id) == 0;
        memcpy(seen[nseen++], s.joy.id, PTT_ID_MAX);
        if (nth > 1 && nth < 100) {
            k = strlen(s.joy.id);
            s.joy.id[k++] = ':';
            if (nth >= 10)
                s.joy.id[k++] = (char)('0' + nth / 10);
            s.joy.id[k] = (char)('0' + nth % 10);
        }
        if (nth < 100 && wanted(x, s.joy.id, PTT_ID_MAX) && !is_open(w, path[i]))
            publish(w, &s, path[i]);
        else
            close_stick(w, &s);
    }
    free(seen);
    free((void *)path);
    free(all);
}

static void finder(void *arg)
{
    win *w = arg;
    int usable = load_fns(&w->f);
    if (!usable)
        log_debug("voice: joysticks cannot be read on this system");
    for (;;) {
        wishes x;
        size_t i, k;
        int missing, stop;
        mutex_lock(&w->mu);
        stop = w->stopping;
        memcpy(x.ids, w->ids, sizeof x.ids);
        x.n = w->nids;
        x.all = w->all;
        missing = x.all;
        for (i = 0; i < x.n; i++) {
            for (k = 0; k < PTT_JOYS_MAX && !(w->st[k].state == OPEN && strcmp(w->st[k].joy.id, x.ids[i]) == 0); k++) {
            }
            missing |= k == PTT_JOYS_MAX;
        }
        for (i = 0; i < PTT_JOYS_MAX; i++)
            if (w->st[i].state == OPEN && (stop || !wanted(&x, w->st[i].joy.id, PTT_ID_MAX)))
                w->st[i].state = DEAD;
        mutex_unlock(&w->mu);
        for (i = 0; i < PTT_JOYS_MAX; i++) {
            int dead;
            mutex_lock(&w->mu);
            dead = w->st[i].state == DEAD;
            mutex_unlock(&w->mu);
            if (!dead)
                continue;
            close_stick(w, &w->st[i]); /* without the lock: it may wait for the driver */
            mutex_lock(&w->mu);
            memset(&w->st[i], 0, sizeof w->st[i]);
            mutex_unlock(&w->mu);
        }
        if (stop)
            break;
        if (usable && missing)
            find(w, &x);
        WaitForSingleObject(w->wake, usable && missing ? LOOK_MS : INFINITE);
    }
    if (w->f.hid != NULL)
        FreeLibrary(w->f.hid);
    if (w->f.cfgmgr != NULL)
        FreeLibrary(w->f.cfgmgr);
}

/* ---- reading them (the thread that polls) ------------------------------------------- */

static void take_report(win *w, stick *s, DWORD got)
{
    USAGE on[PTT_BUTTONS_MAX];
    ULONG n = PTT_BUTTONS_MAX, i;
    size_t k;
    unsigned b;
    if (got == 0 || w->f.usages(HidP_Input, HID_USAGE_PAGE_BUTTON, 0, on, &n, s->pp, s->report, s->len) !=
                        HIDP_STATUS_SUCCESS)
        return; /* a report without buttons */
    for (k = 0; k < s->nr; k++)
        if (s->r[k].report == (UCHAR)s->report[0])
            for (b = s->r[k].first; b <= s->r[k].last && b <= PTT_BUTTONS_MAX; b++)
                if (b > 0)
                    s->joy.down[(b - 1) / 8] = (uint8_t)(s->joy.down[(b - 1) / 8] & ~(1u << ((b - 1) % 8)));
    for (i = 0; i < n; i++)
        if (on[i] > 0 && on[i] <= PTT_BUTTONS_MAX)
            s->joy.down[(on[i] - 1) / 8] = (uint8_t)(s->joy.down[(on[i] - 1) / 8] | 1u << ((on[i] - 1) % 8));
}

/* Takes all reports that have come; 0 when the joystick is gone. */
static int read_stick(win *w, stick *s)
{
    int k;
    for (k = 0; k < 64; k++) {
        DWORD got = 0, e;
        if (!s->reading) {
            memset(&s->ov, 0, sizeof s->ov);
            s->ov.hEvent = s->ev;
            if (!ReadFile(s->h, s->report, s->len, NULL, &s->ov) && GetLastError() != ERROR_IO_PENDING)
                return 0;
            s->reading = 1;
        }
        if (!GetOverlappedResult(s->h, &s->ov, &got, FALSE)) {
            e = GetLastError();
            if (e == ERROR_IO_INCOMPLETE)
                return 1;
            s->reading = 0;
            /* The thread that asked has ended, and its read with it. */
            if (e == ERROR_OPERATION_ABORTED && ++s->aborted < 4)
                continue;
            return 0;
        }
        s->reading = 0;
        s->aborted = 0;
        take_report(w, s, got);
    }
    return 1;
}

static void win_read(void *ctx)
{
    win *w = ctx;
    size_t i;
    int dead = 0;
    if (!w->running)
        return;
    mutex_lock(&w->mu);
    for (i = 0; i < PTT_JOYS_MAX; i++) {
        stick *s = &w->st[i];
        if (s->state == OPEN && !read_stick(w, s)) {
            s->state = DEAD;
            dead = 1;
        }
        if (s->state == OPEN)
            w->view[i] = s->joy;
        else
            w->view[i].id[0] = '\0';
    }
    mutex_unlock(&w->mu);
    if (dead)
        SetEvent(w->wake);
}

static const ptt_joy *win_joy(void *ctx, size_t i)
{
    win *w = ctx;
    return i < PTT_JOYS_MAX ? &w->view[i] : NULL;
}

static void win_want(void *ctx, const char ids[][PTT_ID_MAX], size_t n, int all)
{
    win *w = ctx;
    mutex_lock(&w->mu);
    memset(w->ids, 0, sizeof w->ids);
    if (n > 0)
        memcpy(w->ids, ids, n * sizeof w->ids[0]);
    w->nids = n;
    w->all = all;
    mutex_unlock(&w->mu);
    if (!w->running && (n > 0 || all))
        w->running = thread_start(&w->finder, finder, w) == 0;
    SetEvent(w->wake);
}

static void *win_open(void *arg)
{
    win *w = calloc(1, sizeof *w);
    (void)arg;
    if (w == NULL)
        return NULL;
    w->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (w->wake == NULL) {
        free(w);
        return NULL;
    }
    mutex_init(&w->mu);
    return w;
}

static void win_close(void *ctx)
{
    win *w = ctx;
    if (w->running) {
        mutex_lock(&w->mu);
        w->stopping = 1;
        mutex_unlock(&w->mu);
        SetEvent(w->wake);
        thread_join(w->finder); /* it closes them all */
    }
    CloseHandle(w->wake);
    mutex_destroy(&w->mu);
    free(w);
}

static const ptt_source source = {win_open, win_close, win_down, win_want, win_read, win_joy, win_label};
const ptt_source *const ptt_system = &source;

#endif
