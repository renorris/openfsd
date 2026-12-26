/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* EuroScope glue: its windows.
 *
 * The connect dialog, by ids and labels only, no address of the program. The
 * fields openfsd does not use (name, certificate, password, server, VATSIM)
 * are hidden in every mode, and the remaining rows are spread over the same
 * frame. The mode list keeps the network and playback; the proxy and the
 * simulator box become one box that says which network and account this is,
 * and the state. The buttons for a shift change go.
 * All positions come from where the program put things, so any scaling is
 * right. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "glue.h"
#include "text/adapters.h"
#include "text/euroscope.h"
#include "ui.h"
#include "winutil.h"

enum {
    C_MODE = 1016, C_CALLSIGN = 1037, C_FACILITY = 1018, C_NAME = 1078, C_RATING = 1019, C_CERT = 1079, C_SERVER = 1020,
    C_PASSWORD = 1080, C_VATSIM = 1116, C_LOGOFF = 1090, C_INFO2 = 1086, C_INFO3 = 1087, C_INFO4 = 1088,
    C_SAVE = 1034, C_DELETE = 1035, C_RANGE = 1033, C_RANGE_TEXT = 1089, C_STATUS = 1085,
    C_PROXY = 1081, C_PROXY_STATUS = 1025, C_PROXY_START = 1024, C_PROXY_STOP = 1028,
    C_SCENARIO = 1082, C_SCENARIO_FILE = 1023, C_PUBLISH = 2099,
    C_SHIFT_PREPARE = 1036, C_SHIFT_READY = 1038, C_SHIFT_CANCEL = 1039,
    C_CONNECT = 1021, C_DISCONNECT = 1022,
    MODE_NETWORK = 1, MODE_PLAYBACK = 4
};

/* The rows of the server box: the control that marks each one. */
static const int anchor[] = {C_CALLSIGN, C_NAME, C_CERT, C_PASSWORD, C_LOGOFF, C_INFO2, C_INFO3, C_INFO4, C_RANGE, C_STATUS};
enum { ROWS = sizeof anchor / sizeof *anchor, NET_ROWS = 8 };

/* id, or 0 and the label's text; the program's row; ours, -1: hidden. */
static const struct {
    int id;
    const char *label;
    int row, net;
} items[] = {
    {0, "Callsign", 0, 0}, {C_CALLSIGN, NULL, 0, 0}, {0, "Facility", 0, 0}, {C_FACILITY, NULL, 0, 0},
    {0, "Real name", 1, -1}, {C_NAME, NULL, 1, -1}, {0, "Rating", 1, 1}, {C_RATING, NULL, 1, 1},
    {0, "Certificate ID", 2, -1}, {C_CERT, NULL, 2, -1}, {0, "Server", 2, -1}, {C_SERVER, NULL, 2, -1},
    {0, "Password", 3, -1}, {C_PASSWORD, NULL, 3, -1}, {C_VATSIM, NULL, 3, -1},
    {0, "Logoff time", 4, 1}, {C_LOGOFF, NULL, 4, 1}, {0, "(4 digits in Z)", 4, 1},
    {C_SAVE, NULL, 4, 2}, {C_DELETE, NULL, 4, 2},
    {0, "INFO line 2", 5, 3}, {C_INFO2, NULL, 5, 3}, {0, "INFO line 3", 6, 4}, {C_INFO3, NULL, 6, 4},
    {0, "INFO line 4", 7, 5}, {C_INFO4, NULL, 7, 5},
    {0, "Range", 8, 6}, {C_RANGE, NULL, 8, 6}, {C_RANGE_TEXT, NULL, 8, 6}, {0, "Status", 9, 7}, {C_STATUS, NULL, 9, 7},
};
enum { ITEMS = sizeof items / sizeof *items };

static struct {
    HWND w;                 /* the open dialog */
    HWND item[ITEMS];
    RECT at[ITEMS];         /* where the program put it */
    int row[ROWS];          /* the rows' y */
    HWND line[4];           /* network, hint, state, what does not exist here */
} d;

/* The program wants these filled in before it connects. On openfsd they are
 * not used: the adapter logs in with the launcher's account, and nothing of
 * them is sent or kept. */
static void fill_unused(void)
{
    static const int unused[4] = {C_NAME, C_CERT, C_PASSWORD, C_SERVER};
    const oan_settings *s = oan_get_settings();
    int i;
    for (i = 0; i < 4; i++) {
        wchar_t t[96] = L"openfsd";
        if (unused[i] == C_NAME && s->real_name[0])
            oan_clean_wide(s->real_name, t, 96, 48);
        else if (unused[i] == C_CERT)
            _snwprintf_s(t, 96, _TRUNCATE, L"%u", (unsigned)s->cid);
        SetWindowTextW(GetDlgItem(d.w, unused[i]), t);
    }
}

static RECT place(HWND w, HWND c)
{
    RECT r;
    GetWindowRect(c, &r);
    MapWindowPoints(NULL, w, (POINT *)&r, 2);
    return r;
}

/* The direct child with this class and text whose left edge is in [from, to). */
static HWND by_text(HWND w, const char *cls, const char *text, int from, int to)
{
    HWND c;
    char s[80];
    for (c = GetWindow(w, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        RECT r = place(w, c);
        if (r.left < from || r.left >= to)
            continue;
        if (GetClassNameA(c, s, sizeof s) && _stricmp(s, cls) == 0 && GetWindowTextA(c, s, sizeof s) && strcmp(s, text) == 0)
            return c;
    }
    return NULL;
}

static void order(int id, int after)
{
    SetWindowPos(GetDlgItem(d.w, id), GetDlgItem(d.w, after), 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

static void arrange(void)
{
    int i, top = d.row[0], height = d.row[ROWS - 1] - top;
    fill_unused();
    for (i = 0; i < ITEMS; i++) {
        if (items[i].net < 0)
            ShowWindow(d.item[i], SW_HIDE);
        else
            SetWindowPos(d.item[i], NULL, d.at[i].left,
                         d.at[i].top + top + items[i].net * height / (NET_ROWS - 1) - d.row[items[i].row], 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    order(C_LOGOFF, C_FACILITY); /* row by row: the time stands before the rating now */
    order(C_RATING, C_LOGOFF);
    order(C_SAVE, C_RATING);
    order(C_DELETE, C_SAVE);
}

static LRESULT CALLBACK watch(HWND w, UINT m, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    (void)ref;
    if (m == WM_NCDESTROY) {
        RemoveWindowSubclass(w, watch, id);
        SecureZeroMemory(&d, sizeof d);
    }
    return DefSubclassProc(w, m, wp, lp);
}

static void network_line(wchar_t *out, size_t cap)
{
    const oan_settings *s = oan_get_settings();
    wchar_t net[80], name[80];
    oan_clean_wide(s->network[0] ? s->network : "openfsd", net, 80, 48);
    oan_clean_wide(s->real_name, name, 80, 48);
    if (name[0] && s->cid)
        _snwprintf_s(out, cap, _TRUNCATE, L"%ls \u00b7 %ls (%u)", net, name, (unsigned)s->cid);
    else if (name[0])
        _snwprintf_s(out, cap, _TRUNCATE, L"%ls \u00b7 %ls", net, name);
    else if (s->cid)
        _snwprintf_s(out, cap, _TRUNCATE, L"%ls \u00b7 %u", net, (unsigned)s->cid);
    else
        _snwprintf_s(out, cap, _TRUNCATE, L"%ls", net);
}

void es_ui_state(void)
{
    wchar_t t[400];
    if (!d.w || !d.line[2])
        return;
    oan_clean_wide(es_state_text(), t, 400, 380);
    SetWindowTextW(d.line[2], t);
}

void es_ui_box(const char *text)
{
    wchar_t *t = oan_wide(text);
    if (t)
        MessageBoxW(GetActiveWindow(), t, L"EuroScope", MB_OK | MB_ICONINFORMATION);
    free(t);
}

/* The modes: the network by its name, and playback. */
static void modes(HWND c)
{
    wchar_t net[80];
    LRESULT sel = SendMessageW(c, CB_GETCURSEL, 0, 0), i, n = SendMessageW(c, CB_GETCOUNT, 0, 0);
    LRESULT chosen = sel < 0 ? MODE_NETWORK : SendMessageW(c, CB_GETITEMDATA, (WPARAM)sel, 0);
    const char *name = oan_get_settings()->network;
    oan_clean_wide(name[0] ? name : "openfsd", net, 80, 48);
    if (chosen != MODE_PLAYBACK)
        chosen = MODE_NETWORK;
    for (i = n - 1; i >= 0; i--) {
        LRESULT data = SendMessageW(c, CB_GETITEMDATA, (WPARAM)i, 0);
        if (data == MODE_PLAYBACK)
            continue;
        SendMessageW(c, CB_DELETESTRING, (WPARAM)i, 0);
        if (data == MODE_NETWORK) {
            LRESULT at = SendMessageW(c, CB_INSERTSTRING, (WPARAM)i, (LPARAM)net);
            if (at >= 0)
                SendMessageW(c, CB_SETITEMDATA, (WPARAM)at, MODE_NETWORK);
        }
    }
    n = SendMessageW(c, CB_GETCOUNT, 0, 0);
    for (i = 0; i < n; i++)
        if (SendMessageW(c, CB_GETITEMDATA, (WPARAM)i, 0) == chosen)
            SendMessageW(c, CB_SETCURSEL, (WPARAM)i, 0);
}

static void hide(HWND c)
{
    if (c)
        ShowWindow(c, SW_HIDE);
}

/* The proxy box grows over the simulator box below it and says where we are. */
static void box(HWND w, HWND frame, HWND simulator)
{
    static const int gone[] = {C_PROXY, C_PROXY_STATUS, C_PROXY_START, C_PROXY_STOP, C_SCENARIO, C_SCENARIO_FILE, C_PUBLISH,
                               C_SHIFT_PREPARE, C_SHIFT_READY, C_SHIFT_CANCEL};
    static const char *const labels[] = {"Status", "Scenario", "Publish simulation data:"};
    RECT f = place(w, frame), s = place(w, simulator), a = place(w, GetDlgItem(w, C_PROXY)),
         b = place(w, GetDlgItem(w, C_PROXY_STATUS));
    HWND server = by_text(w, "Static", "Server", f.left, f.right);
    HFONT font = (HFONT)SendMessageW(w, WM_GETFONT, 0, 0);
    int i, left = server ? place(w, server).left : f.left + (a.top - f.top) / 2;
    int step = (b.bottom - a.top) / 3, high = step > 2 ? step - 1 : step, last = s.bottom - (a.top - f.top) / 2 - 2 * high;
    wchar_t text[200], *hint = oan_wide(T(adapters_account_change)), *missing = oan_wide(T(euroscope_missing_in_connect_window));
    for (i = 0; i < (int)(sizeof gone / sizeof *gone); i++)
        hide(GetDlgItem(w, gone[i]));
    hide(server);
    for (i = 0; i < (int)(sizeof labels / sizeof *labels); i++)
        hide(by_text(w, "Static", labels[i], f.left, f.right));
    hide(simulator);
    SetWindowPos(frame, NULL, 0, 0, f.right - f.left, s.bottom - f.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowTextW(frame, L"openfsd");
    network_line(text, 200);
    for (i = 0; i < 4; i++) {
        const wchar_t *says = i == 0 ? text : i == 1 ? hint : i == 3 ? missing : NULL;
        d.line[i] = CreateWindowExW(0, L"Static", says ? says : L"",
                                    WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX | (i < 3 ? SS_ENDELLIPSIS : 0), left,
                                    i < 3 ? a.top + i * step : last, f.right - (left - f.left) - left, i < 3 ? high : 2 * high,
                                    w, NULL, GetModuleHandleW(NULL), NULL);
        if (d.line[i])
            SendMessageW(d.line[i], WM_SETFONT, (WPARAM)font, FALSE);
    }
    free(hint);
    free(missing);
}

/* The program has set the dialog up; it is not visible yet. */
static void opened(HWND w)
{
    HWND frame = by_text(w, "Button", "Proxy connection", 0, 100000), group = by_text(w, "Button", "Server connection", 0, 100000);
    HWND simulator = by_text(w, "Button", "Simulator server", 0, 100000);
    RECT g;
    int i;
    memset(&d, 0, sizeof d);
    if (!frame || !group || !simulator) {
        oan_log(TE(euroscope_log_box_missing));
        return;
    }
    g = place(w, group);
    for (i = 0; i < ROWS; i++)
        d.row[i] = place(w, GetDlgItem(w, anchor[i])).top;
    for (i = 0; i < ITEMS; i++) {
        d.item[i] = items[i].id ? GetDlgItem(w, items[i].id) : by_text(w, "Static", items[i].label, g.left, g.right);
        if (!d.item[i]) {
            oan_log(TE(euroscope_log_item_missing), i);
            memset(&d, 0, sizeof d);
            return;
        }
        d.at[i] = place(w, d.item[i]);
    }
    if (!SetWindowSubclass(w, watch, 1, 0)) {
        memset(&d, 0, sizeof d);
        return;
    }
    d.w = w;
    modes(GetDlgItem(w, C_MODE));
    box(w, frame, simulator);
    arrange();
    es_ui_state();
}

static const oan_ctl connect_has[] = {
    {C_MODE, "ComboBox", NULL}, {C_CALLSIGN, "ComboBox", NULL}, {C_FACILITY, "ComboBox", NULL}, {C_RATING, "ComboBox", NULL},
    {C_SERVER, "ComboBox", NULL}, {C_NAME, "Edit", NULL}, {C_CERT, "Edit", NULL}, {C_PASSWORD, "Edit", NULL},
    {C_VATSIM, "Button", "Connect to VATSIM"}, {C_LOGOFF, "Edit", NULL}, {C_INFO2, "Edit", NULL}, {C_INFO3, "Edit", NULL},
    {C_INFO4, "Edit", NULL}, {C_SAVE, "Button", "Save Profile"}, {C_DELETE, "Button", "Delete Profile"},
    {C_RANGE, "msctls_trackbar32", NULL}, {C_RANGE_TEXT, "Edit", NULL}, {C_STATUS, "Edit", NULL}, {C_PROXY, "Edit", NULL},
    {C_PROXY_STATUS, "Edit", NULL}, {C_PROXY_START, "Button", "Start Proxy Server"}, {C_PROXY_STOP, "Button", "Stop Proxy Server"},
    {C_CONNECT, "Button", "Connect"}, {C_DISCONNECT, "Button", "Disconnect"}, {C_SCENARIO, "Edit", NULL},
    {C_SCENARIO_FILE, "Button", "Browse"}, {C_PUBLISH, "ComboBox", NULL}, {C_SHIFT_PREPARE, "Button", "Prepare for shiftchange"},
    {C_SHIFT_READY, "Button", "Ready for shiftchange"}, {C_SHIFT_CANCEL, "Button", "Cancel shiftchange"},
};
static const oan_ui_edit connect_edits[] = {
    {.op = OAN_UI_FOCUS, .ctl = {C_CALLSIGN, "ComboBox", NULL}},
    {.op = OAN_UI_DEFAULT, .ctl = {C_CONNECT, "Button", "Connect"}},
};
static const oan_ui_dialog dialogs[] = {
    {.name = "connect", .title = "Connect dialog", .has = connect_has, .nhas = sizeof connect_has / sizeof *connect_has,
     .edits = connect_edits, .nedits = sizeof connect_edits / sizeof *connect_edits, .keep_gaps = 1, .opened = opened, .gate = 1},
};

/* No title bar and no menu of Windows': the sweatbox gets a cell of the bar at the top, before the three that minimise,
 * restore and close the program. The bar is drawn in these colours and sizes, whatever the settings say. */
static const oan_sweatbox_look bar = {.right = 74, .top = 0, .width = 84, .height = 24, .taken = 908, .face = RGB(0x0b, 0x41, 0x36),
                                      .over = RGB(0x1a, 0x5c, 0x4e), .light = RGB(0x7d, 0x9a, 0x94), .dark = RGB(0x08, 0x30, 0x28),
                                      .text = RGB(255, 255, 255)};

/* A look that fails to change is logged, never a reason not to start. */
void es_ui_init(void)
{
    const char *net = oan_get_settings()->network;
    if (oan_dialogs_adapt(dialogs, sizeof dialogs / sizeof *dialogs) != 0)
        oan_log(TE(euroscope_log_dialog_as_is));
    if (oan_title_add("#32770", "EuroScope v", net[0] ? net : "openfsd") != 0)
        oan_log(TE(euroscope_log_title_as_is));
    oan_sweatbox_use();
    if (oan_sweatbox_button("#32770", "EuroScope v", &bar) != 0)
        oan_log(TE(euroscope_log_no_sweatbox_entry));
}
