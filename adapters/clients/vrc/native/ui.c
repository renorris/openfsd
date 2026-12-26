/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */
/* The connect dialog and the window titles. A failure here is logged and
 * nothing else: the client still connects. */
#include "vrc.h"
#include "text/adapters.h"
#include "text/vrc.h"

#include <commctrl.h>
#include <stdio.h>
#include <string.h>

enum { C_CALLSIGN = 0x3f3, C_REALNAME, C_FACILITY, C_RATING, C_CID, C_PASSWORD, C_SERVER, C_CONNECT, C_CANCEL, C_SERVER_LABEL = 1190 };
enum { M_FORUMS = 182, C_PROFILES = 1002 };

INT_PTR (OAN_STDCALL *o_connect_dialog)(HWND, UINT, WPARAM, LPARAM);
void (OAN_THISCALL *o_title)(void *);
void (OAN_THISCALL *f_all_titles)(void *);

static void wide(WCHAR *out, int cap, const char *utf8)
{
    if (MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out, cap) <= 0)
        out[0] = 0;
}

typedef struct { const char *text; HWND found; } label;
static BOOL CALLBACK find_label(HWND w, LPARAM lp)
{
    label *l = (label *)lp;
    char cls[16], t[64];
    if (GetClassNameA(w, cls, sizeof cls) > 0 && lstrcmpiA(cls, "Static") == 0 &&
        GetWindowTextA(w, t, sizeof t) > 0 && strcmp(t, l->text) == 0) {
        l->found = w;
        return FALSE;
    }
    return TRUE;
}
static HWND label_of(HWND dlg, const char *text)
{
    label l;
    l.text = text;
    l.found = NULL;
    EnumChildWindows(dlg, find_label, (LPARAM)&l);
    return l.found;
}

/* Dialog units, as in the client's own template: right at every scaling. */
static void place(HWND dlg, HWND w, int x, int y, int cx, int cy)
{
    RECT r;
    r.left = x;
    r.top = y;
    r.right = x + cx;
    r.bottom = y + cy;
    MapDialogRect(dlg, &r);
    SetWindowPos(w, NULL, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

static void hint(HWND dlg, HWND w, WCHAR *text)
{
    INITCOMMONCONTROLSEX ic = {sizeof ic, ICC_WIN95_CLASSES};
    TOOLINFOW ti;
    HWND tip;
    InitCommonControlsEx(&ic);
    tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, NULL, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, CW_USEDEFAULT,
                          CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, dlg, NULL, NULL, NULL);
    if (tip == NULL)
        return;
    memset(&ti, 0, sizeof ti);
    ti.cbSize = TTTOOLINFOW_V1_SIZE; /* also without a version 6 manifest */
    ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    ti.hwnd = dlg;
    ti.uId = (UINT_PTR)w;
    ti.lpszText = text;
    SendMessageW(tip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
}

static int text_width(void *dc, const char *utf8)
{
    WCHAR w[600];
    SIZE z = {0, 0};
    wide(w, 600, utf8);
    (void)GetTextExtentPoint32W((HDC)dc, w, (int)wcslen(w), &z);
    return (int)z.cx;
}
/* Who is about to connect, and where: complete in the hint, shortened in the line when there is too little room. */
static void name_line(HWND dlg, HWND line)
{
    static WCHAR tip[1000];
    char t[600], full[600];
    WCHAR w[600];
    RECT r = {0, 0, 0, 0};
    HDC dc = GetDC(line);
    HFONT f = (HFONT)SendMessageA(line, WM_GETFONT, 0, 0);
    HGDIOBJ old = dc != NULL && f != NULL ? SelectObject(dc, f) : NULL;
    GetClientRect(line, &r);
    net_line(full, sizeof full, 0, text_width, dc);
    net_line(t, sizeof t, dc != NULL ? (int)r.right : 0, text_width, dc);
    if (old != NULL)
        SelectObject(dc, old);
    if (dc != NULL)
        ReleaseDC(line, dc);
    wide(w, 600, t);
    SetWindowTextW(line, w);
    if (strcmp(t, full) != 0) {
        wide(tip, 600, full);
        wcscat(tip, L". ");
    } else {
        tip[0] = 0;
    }
    wide(tip + wcslen(tip), (int)(1000 - wcslen(tip)), T(adapters_account_change));
    hint(dlg, line, tip);
}

void ui_connect_dialog(HWND dlg)
{
    static const int GONE[] = {C_REALNAME, C_CID, C_PASSWORD, C_SERVER};
    HWND line = GetDlgItem(dlg, C_SERVER_LABEL), callsign = GetDlgItem(dlg, C_CALLSIGN);
    HWND facility = GetDlgItem(dlg, C_FACILITY), rating = GetDlgItem(dlg, C_RATING);
    HWND ok = GetDlgItem(dlg, C_CONNECT), cancel = GetDlgItem(dlg, C_CANCEL);
    HWND l_name = label_of(dlg, "Real Name:"), l_cid = label_of(dlg, "Certificate ID:");
    HWND l_password = label_of(dlg, "Password:"), l_callsign = label_of(dlg, "Callsign:");
    HWND l_facility = label_of(dlg, "Facility:"), l_rating = label_of(dlg, "Rating:");
    char t[256];
    WCHAR w[256];
    RECT r, cut;
    size_t i;
    if (!line || !callsign || !facility || !rating || !ok || !cancel || !l_name || !l_cid || !l_password ||
        !l_callsign || !l_facility || !l_rating) {
        oan_log(TE(vrc_log_dialog_as_is));
        return;
    }
    /* The client still reads the hidden fields: profile.c filled them. */
    for (i = 0; i < sizeof GONE / sizeof GONE[0]; i++) {
        HWND c = GetDlgItem(dlg, GONE[i]);
        ShowWindow(c, SW_HIDE);
        EnableWindow(c, FALSE);
    }
    ShowWindow(l_name, SW_HIDE);
    ShowWindow(l_cid, SW_HIDE);
    ShowWindow(l_password, SW_HIDE);

    SetWindowLongA(line, GWL_STYLE, GetWindowLongA(line, GWL_STYLE) | SS_NOPREFIX | SS_NOTIFY | SS_ENDELLIPSIS);
    place(dlg, line, 7, 6, 172, 8);
    name_line(dlg, line);
    place(dlg, l_callsign, 7, 22, 84, 8);
    place(dlg, callsign, 6, 32, 174, 12);
    place(dlg, l_facility, 7, 48, 84, 8);
    place(dlg, facility, 6, 58, 84, 120);
    place(dlg, l_rating, 97, 48, 84, 8);
    place(dlg, rating, 96, 58, 84, 120);
    place(dlg, ok, 66, 80, 54, 15);
    place(dlg, cancel, 126, 80, 54, 15);
    cut.left = cut.top = cut.right = 0;
    cut.bottom = 30; /* what the dialog got shorter */
    MapDialogRect(dlg, &cut);
    GetWindowRect(dlg, &r);
    SetWindowPos(dlg, NULL, 0, 0, r.right - r.left, r.bottom - r.top - cut.bottom, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    text_snprintf(t, sizeof t, T(vrc_connect_title), net_name());
    wide(w, 256, t);
    SetWindowTextW(dlg, w);
    SendMessageA(callsign, EM_SETSEL, 0, -1);
    SetFocus(callsign);
}

/* "Choose a Session Profile" at the start. With one profile there is nothing
 * to choose: answered with the same OK a user presses. With several it stays,
 * and so it does when the user opens it from the menu later. */
int (OAN_CDECL *o_chooser)(void);
static BOOL CALLBACK find_only(HWND w, LPARAM lp)
{
    char cls[16];
    HWND list = GetDlgItem(w, C_PROFILES);
    if (list == NULL || GetClassNameA(list, cls, sizeof cls) <= 0 || lstrcmpiA(cls, "ListBox") != 0)
        return TRUE;
    if (SendMessageA(list, LB_GETCOUNT, 0, 0) == 1)
        *(HWND *)lp = w;
    return FALSE;
}
int OAN_CDECL d_chooser(void)
{
    static int asked;
    int r = o_chooser();
    if (asked++ == 0) {
        OAN_TRY {
            HWND dlg = NULL;
            (void)EnumThreadWindows(GetCurrentThreadId(), find_only, (LPARAM)&dlg);
            if (dlg != NULL) {
                SendMessageA(GetDlgItem(dlg, C_PROFILES), LB_SETCURSEL, 0, 0);
                PostMessageA(dlg, WM_COMMAND, IDOK, (LPARAM)GetDlgItem(dlg, IDOK));
                oan_log(TE(vrc_log_one_profile));
            }
        } OAN_END;
    }
    return r;
}

/* With the adapter off this dialog must not be seen: it would ask for the
 * user's VATSIM account, although nothing here connects any more. Closed when
 * it opens, or at the next message when it is open already. */
INT_PTR OAN_STDCALL r_connect_dialog(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    static HWND closed;
    (void)wp;
    (void)lp;
    if (msg == WM_INITDIALOG)
        closed = NULL;
    if (dlg != closed && msg != WM_DESTROY && msg != WM_NCDESTROY && (msg == WM_INITDIALOG || IsWindowVisible(dlg))) {
        closed = dlg;
        EndDialog(dlg, 0);
        oan_refused();
    }
    return FALSE;
}

INT_PTR OAN_STDCALL d_connect_dialog(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    INT_PTR r;
    int command = G.dialog_command;
    G.dialog++;
    G.dialog_command = msg == WM_COMMAND;
    r = o_connect_dialog(dlg, msg, wp, lp);
    G.dialog_command = command;
    G.dialog--;
    if (msg == WM_INITDIALOG) {
        OAN_TRY {
            TEST_FAULT("dialog");
            ui_connect_dialog(dlg);
        } OAN_END;
        if (!oan_enabled())
            return r_connect_dialog(dlg, msg, wp, lp);
        return FALSE; /* the focus is set */
    }
    return r;
}

void OAN_THISCALL d_title(void *wnd)
{
    static const text_ref SAY[] = {TR(vrc_state_offline), TR(vrc_state_connecting), TR(vrc_state_online),
                                   TR(vrc_state_reconnecting)}; /* by PH_* */
    o_title(wnd);
    OAN_TRY {
        HWND h = *(HWND *)((char *)wnd + WND_HWND);
        char t[1200], net[200], title[1600];
        WCHAR w[600];
        HMENU menu = GetMenu(h);
        if (menu != NULL) /* a VATSIM service that has nothing to do with this network */
            (void)RemoveMenu(menu, M_FORUMS, MF_BYCOMMAND);
        (void)oan_sweatbox_entry_in(h, OAN_MENU_BAR);
        /* the profile's name is in the system's code page, ours is UTF-8 */
        if (GetWindowTextW(h, w, 300) > 0 && WideCharToMultiByte(CP_UTF8, 0, w, -1, t, sizeof t, NULL, NULL) > 0) {
            (void)snprintf(net, sizeof net, "%s", net_name());
            if (ui_title(t, net, text_get(text_lang_now, SAY[G.phase]), title, sizeof title)) {
                wide(w, 600, title);
                SetWindowTextW(h, w);
            }
        }
    } OAN_END;
}

void ui_titles(void)
{
    if (p_main != NULL && *p_main != NULL)
        f_all_titles(*p_main);
}

/* Who is heard, in the title of the Communications window: the client keeps no
 * other place for it. Its own title comes back when it is quiet. */
void ui_comms_title(HWND h, const char *text)
{
    static HWND of;
    static WCHAR own[80], shown[300];
    WCHAR w[300];
    if (h != of) {
        of = h;
        shown[0] = 0;
        if (GetWindowTextW(h, own, 80) <= 0)
            own[0] = 0;
    }
    wide(w, 300, text);
    if (wcscmp(w, shown) == 0)
        return;
    memcpy(shown, w, sizeof shown);
    SetWindowTextW(h, w[0] != 0 ? w : own);
}
