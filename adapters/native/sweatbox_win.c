/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox's window (sweatbox.h). Everything here runs on the window's own
 * thread and touches the adapter library and this window's controls, nothing
 * of the client. A few times a second it looks at what the library has, and
 * changes only what is not on the screen already. What is shown and what can
 * be done is decided in sweatbox_view.c. */
#include "sweatbox_int.h"

#include <commctrl.h>
#include <objbase.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "client.h"
#include "guard.h"
#include "sweatbox_view.h"
#include "text/adapters.h"
#include "ui.h"
#include "wire.h"

#define POLL_MS 250u
#define FILE_SHOWN_MS 12000u  /* how a file's way ended stays to be seen */
#define HOLD_MS 3000u         /* buttons under the mouse stay as they are this long at most */
#define LOG_CHARS 120000      /* of the conversation; the older half goes then */
#define LIST_LINES 8          /* of completions */
#define ACTIVE_ID 101         /* sweatbox.rc */
#define PLACE_FILE L"sweatbox-window.txt"
#define TEXT_MAX 1200u
#define HELP 200u             /* commands */

typedef struct {
    uint32_t cmd;              /* 0: none was sent yet */
    int up, kind;
    char name[OA_SBX_NAME_MAX + 1u];
    wchar_t *to;               /* fetched: where it goes on this computer */
    ULONGLONG ended;           /* 0: on its way */
} transfer;

static struct {
    HWND h, part[OSW_PARTS], list; /* list: the completions */
    HFONT font, bold;
    int dpi, text_h;
    osw_box box[OSW_PARTS];
    osw_place place;
    char seen_place[400], stored_place[400]; /* its text at the last look, and in the file */
    /* what the library had at the last look */
    oa_sbx_status st;
    oa_sbx_session *sessions;
    oa_sbx_aircraft *aircraft;
    oa_sbx_file *files;
    size_t nsessions, naircraft, nfiles, csessions, caircraft, cfiles;
    int looked;
    osw_state state;
    osw_table table;
    uint64_t seen;             /* the newest line shown */
    transfer file;
    char pick[4][OA_SBX_NAME_MAX + 1u]; /* by kind: to be chosen in its list once it is there */
    oa_sbx_action action[OSW_ACTIONS];
    int nactions;
    uint64_t actions_of;       /* the aircraft they are for */
    HWND focus;                /* to have it again when the user comes back */
    ULONGLONG held;            /* since when the buttons wait */
    osw_history history;
    oa_sbx_completion comp[16];
    size_t ncomp;
    int comp_moved;            /* the user has chosen among them */
    oa_sbx_command *help;
    size_t nhelp;
    int quiet;                 /* the window itself changes a control: its messages mean nothing */
} W;

static volatile LONG broken;   /* a fault in here: the window closes and does not come back */
static WNDPROC line_below;

int osw_broken(void) { return broken != 0; }

static const struct {
    const wchar_t *cls;
    text_ref text;             /* NULL: none, or it comes later */
    DWORD style, ex;
} parts[OSW_PARTS] = {
#define LABEL(t) WC_STATICW, t, SS_OWNERDRAW, 0
#define PUSH(t) WC_BUTTONW, t, BS_PUSHBUTTON | WS_TABSTOP, 0
#define CHOICE WC_COMBOBOXW, NULL, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0
    [OSW_STATUS] = {LABEL(NULL)},
    [OSW_ON_TOP] = {WC_BUTTONW, TR(adapters_sweatbox_keep_on_top), BS_AUTOCHECKBOX | WS_TABSTOP, 0},
    [OSW_SWITCH] = {PUSH(NULL)},
    [OSW_SESSION_LABEL] = {LABEL(TR(adapters_sweatbox_session))},
    [OSW_SESSION] = {CHOICE},
    [OSW_JOIN] = {PUSH(TR(adapters_sweatbox_join))},
    [OSW_NEW] = {PUSH(TR(adapters_sweatbox_new))},
    [OSW_LEAVE] = {PUSH(TR(adapters_sweatbox_leave))},
    [OSW_CLOSE] = {PUSH(TR(adapters_sweatbox_close))},
    [OSW_PAUSE] = {PUSH(TR(adapters_sweatbox_pause))},
    [OSW_BACK] = {PUSH(TR(adapters_sweatbox_back))},
    [OSW_SKIP] = {PUSH(TR(adapters_sweatbox_skip))},
    [OSW_CLOCK] = {LABEL(NULL)},
    [OSW_AIRPORT_LABEL] = {LABEL(TR(adapters_sweatbox_airport))},
    [OSW_AIRPORT] = {CHOICE},
    [OSW_AIRPORT_LOAD] = {PUSH(TR(adapters_sweatbox_load))},
    [OSW_AIRPORT_UPLOAD] = {PUSH(TR(adapters_sweatbox_upload))},
    [OSW_AIRPORT_MORE] = {PUSH(NULL)},
    [OSW_SCENARIO_LABEL] = {LABEL(TR(adapters_sweatbox_scenario))},
    [OSW_SCENARIO] = {CHOICE},
    [OSW_SCENARIO_LOAD] = {PUSH(TR(adapters_sweatbox_load))},
    [OSW_SCENARIO_UPLOAD] = {PUSH(TR(adapters_sweatbox_upload))},
    [OSW_SCENARIO_MORE] = {PUSH(NULL)},
    [OSW_SAVED_LABEL] = {LABEL(TR(adapters_sweatbox_saved))},
    [OSW_SAVED] = {CHOICE},
    [OSW_SAVED_LOAD] = {PUSH(TR(adapters_sweatbox_resume))},
    [OSW_SAVED_SAVE] = {PUSH(TR(adapters_sweatbox_save))},
    [OSW_SAVED_MORE] = {PUSH(NULL)},
    [OSW_FILE_TEXT] = {LABEL(NULL)},
    [OSW_FILE_BAR] = {PROGRESS_CLASSW, NULL, PBS_SMOOTH, 0},
    [OSW_FILE_CANCEL] = {PUSH(TR(adapters_sweatbox_cancel))},
    [OSW_LIST] = {WC_LISTVIEWW, TR(adapters_sweatbox_aircraft_table),
                  LVS_REPORT | LVS_OWNERDATA | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP, WS_EX_CLIENTEDGE},
    [OSW_CHOSEN] = {LABEL(NULL)},
#define ACTION(i) [OSW_ACTION + i] = {PUSH(NULL)}
    ACTION(0), ACTION(1), ACTION(2), ACTION(3), ACTION(4), ACTION(5),
    ACTION(6), ACTION(7), ACTION(8), ACTION(9), ACTION(10), ACTION(11),
    [OSW_LOG] = {WC_EDITW, NULL, ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE},
    [OSW_LINE_LABEL] = {LABEL(NULL)},
    [OSW_LINE] = {WC_EDITW, NULL, ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE},
    [OSW_SEND] = {WC_BUTTONW, TR(adapters_sweatbox_send), BS_DEFPUSHBUTTON | WS_TABSTOP, 0},
    [OSW_HINT] = {LABEL(NULL)},
};

/* ---- what Windows has only since some version ---------------------------- */

static FARPROC from(const wchar_t *dll, const char *name)
{
    HMODULE m = GetModuleHandleW(dll);
    return m != NULL ? GetProcAddress(m, name) : NULL;
}

#define FROM(var, dll, name)            \
    do {                                \
        FARPROC p_ = from(dll, name);   \
        memcpy(&(var), &p_, sizeof p_); \
    } while (0)

/* This thread's windows are drawn at the monitor's own size, whatever the client is made for. */
static void own_dpi(void)
{
    HANDLE(WINAPI * set)(HANDLE);
    FROM(set, L"user32.dll", "SetThreadDpiAwarenessContext");
    if (set != NULL && set((HANDLE)(LONG_PTR)-4) == NULL) /* per monitor, version 2 */
        (void)set((HANDLE)(LONG_PTR)-3);
}

static int dpi_of(HWND h)
{
    UINT(WINAPI * f)(HWND);
    FROM(f, L"user32.dll", "GetDpiForWindow");
    if (f != NULL && f(h) != 0)
        return (int)f(h);
    {
        HDC dc = GetDC(h);
        int d = dc != NULL ? GetDeviceCaps(dc, LOGPIXELSY) : 96;
        if (dc != NULL)
            (void)ReleaseDC(h, dc);
        return d;
    }
}

static int px(int at96) { return MulDiv(at96, W.dpi, 96); }

/* ---- text ---------------------------------------------------------------- */

static void set_text(int part, const char *s)
{
    static wchar_t want[TEXT_MAX], have[TEXT_MAX];
    oan_clean_wide(s, want, TEXT_MAX, TEXT_MAX - 1u);
    (void)GetWindowTextW(W.part[part], have, (int)TEXT_MAX);
    if (wcscmp(want, have) != 0)
        (void)SetWindowTextW(W.part[part], want);
}

/* A button's: the server may have put a '&' into it. */
static void set_button(int part, const char *s)
{
    char t[2u * sizeof W.action[0].label + 1u];
    size_t n = 0;
    for (; *s != '\0' && n + 2u < sizeof t; s++) {
        if (*s == '&')
            t[n++] = '&';
        t[n++] = *s;
    }
    t[n] = '\0';
    set_text(part, t);
}

/* Into out, UTF-8. 0, or -1: it does not fit. */
static int get_text(HWND h, char *out, size_t cap)
{
    wchar_t w[OA_SBX_LINE_MAX + 2u];
    out[0] = '\0';
    (void)GetWindowTextW(h, w, (int)(OA_SBX_LINE_MAX + 2u));
    return WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL) > 0 ? 0 : -1;
}

/* The labels are drawn in one go, so that a clock does not flicker. */
static void draw_label(const DRAWITEMSTRUCT *d)
{
    wchar_t t[TEXT_MAX];
    RECT r = d->rcItem;
    int n = GetWindowTextW(d->hwndItem, t, (int)TEXT_MAX);
    int part = (int)d->CtlID - OSW_ID;
    HDC dc = CreateCompatibleDC(d->hDC);
    HBITMAP b = dc != NULL ? CreateCompatibleBitmap(d->hDC, r.right, r.bottom) : NULL;
    if (b != NULL) {
        HGDIOBJ was = SelectObject(dc, b), font = SelectObject(dc, part == OSW_CHOSEN || part == OSW_CLOCK ? W.bold : W.font);
        (void)FillRect(dc, &r, GetSysColorBrush(COLOR_BTNFACE));
        (void)SetBkMode(dc, TRANSPARENT);
        (void)SetTextColor(dc, GetSysColor(part == OSW_HINT ? COLOR_GRAYTEXT : COLOR_BTNTEXT));
        (void)DrawTextW(dc, t, n, &r, DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS | DT_VCENTER);
        (void)BitBlt(d->hDC, 0, 0, r.right, r.bottom, dc, 0, 0, SRCCOPY);
        (void)SelectObject(dc, font);
        (void)SelectObject(dc, was);
        (void)DeleteObject(b);
    }
    if (dc != NULL)
        (void)DeleteDC(dc);
}

/* ---- where things are ---------------------------------------------------- */

static void lay_out(void)
{
    osw_size s;
    osw_box b[OSW_PARTS];
    RECT r;
    HDWP d;
    HDC dc;
    HGDIOBJ was;
    int i;
    if (!GetClientRect(W.h, &r) || r.right == 0) /* minimized */
        return;
    memset(&s, 0, sizeof s);
    s.w = r.right;
    s.h = r.bottom;
    s.dpi = W.dpi;
    s.text_h = W.text_h;
    s.file = W.file.cmd == 0 ? 0 : W.file.ended == 0 ? 1 : 2;
    s.nactions = W.nactions;
    dc = GetDC(W.h);
    was = SelectObject(dc, W.font);
    for (i = 0; i < W.nactions; i++) {
        wchar_t t[2u * sizeof W.action[0].label];
        SIZE z = {0, 0};
        int n = GetWindowTextW(W.part[OSW_ACTION + i], t, (int)(sizeof t / sizeof t[0]));
        (void)GetTextExtentPoint32W(dc, t, n, &z);
        s.action_w[i] = z.cx;
    }
    (void)SelectObject(dc, was);
    (void)ReleaseDC(W.h, dc);
    osw_layout(&s, b);
    d = BeginDeferWindowPos(OSW_PARTS);
    for (i = 0; i < OSW_PARTS && d != NULL; i++) {
        UINT f = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
        int h = b[i].h;
        if (memcmp(&b[i], &W.box[i], sizeof b[i]) == 0)
            continue;
        if (!b[i].shown && !W.box[i].shown)
            continue;
        if (!b[i].shown && GetFocus() == W.part[i])
            (void)SetFocus(W.part[OSW_LINE]);
        if (i == OSW_SESSION || i == OSW_AIRPORT || i == OSW_SCENARIO || i == OSW_SAVED)
            h = 14 * W.text_h; /* of the list that drops down: the field has its own height */
        d = DeferWindowPos(d, W.part[i], NULL, b[i].x, b[i].y, b[i].w, h,
                           f | (b[i].shown ? SWP_SHOWWINDOW : SWP_HIDEWINDOW | SWP_NOMOVE | SWP_NOSIZE));
    }
    if (d != NULL)
        (void)EndDeferWindowPos(d);
    memcpy(W.box, b, sizeof b);
    for (i = 0; i < 4; i++) { /* the fields of the lists as high as the buttons beside them */
        static const int lists[] = {OSW_SESSION, OSW_AIRPORT, OSW_SCENARIO, OSW_SAVED};
        HWND h = W.part[lists[i]];
        LRESULT inner = SendMessageW(h, CB_GETITEMHEIGHT, (WPARAM)-1, 0);
        if (GetWindowRect(h, &r) && r.bottom - r.top != b[lists[i]].h && inner > 0)
            (void)SendMessageW(h, CB_SETITEMHEIGHT, (WPARAM)-1, inner + b[lists[i]].h - (r.bottom - r.top));
    }
}

static int is_on_top(HWND h) { return (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0; }

/* Windows may refuse it to a program that is not in front: once more when the window is activated. */
static void on_top(HWND h)
{
    int is;
    (void)SetWindowPos(h, W.place.on_top ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    is = is_on_top(h);
    if (is != (W.place.on_top != 0))
        oan_log(is ? TE(adapters_sweatbox_log_still_on_top) : TE(adapters_sweatbox_log_not_kept_on_top), (unsigned)GetLastError());
}

static void columns(int read)
{
    int i;
    for (i = 0; i < OSW_COLS; i++) {
        if (read) {
            int w = (int)SendMessageW(W.part[OSW_LIST], LVM_GETCOLUMNWIDTH, (WPARAM)i, 0);
            W.place.width[i] = MulDiv(w, 96, W.dpi);
        } else {
            (void)SendMessageW(W.part[OSW_LIST], LVM_SETCOLUMNWIDTH, (WPARAM)i, MAKELPARAM(px(W.place.width[i]), 0));
        }
    }
}

static void fonts(void)
{
    NONCLIENTMETRICSW m;
    BOOL(WINAPI * f)(UINT, UINT, PVOID, UINT, UINT);
    HFONT old = W.font, old_bold = W.bold;
    TEXTMETRICW t;
    HDC dc;
    HGDIOBJ was;
    int i;
    memset(&m, 0, sizeof m);
    m.cbSize = sizeof m;
    FROM(f, L"user32.dll", "SystemParametersInfoForDpi");
    if (f == NULL || !f(SPI_GETNONCLIENTMETRICS, sizeof m, &m, 0, (UINT)W.dpi))
        (void)SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof m, &m, 0);
    W.font = CreateFontIndirectW(&m.lfMessageFont);
    m.lfMessageFont.lfWeight = FW_SEMIBOLD;
    W.bold = CreateFontIndirectW(&m.lfMessageFont);
    dc = GetDC(W.h);
    was = SelectObject(dc, W.font);
    W.text_h = GetTextMetricsW(dc, &t) ? (int)t.tmHeight : px(15);
    (void)SelectObject(dc, was);
    (void)ReleaseDC(W.h, dc);
    for (i = 0; i < OSW_PARTS; i++)
        (void)SendMessageW(W.part[i], WM_SETFONT, (WPARAM)W.font, TRUE);
    (void)SendMessageW(W.list, WM_SETFONT, (WPARAM)W.font, TRUE);
    if (old != NULL)
        (void)DeleteObject(old);
    if (old_bold != NULL)
        (void)DeleteObject(old_bold);
}

static void new_dpi(int dpi)
{
    int tab;
    if (W.dpi != 0)
        columns(1);
    W.dpi = dpi;
    fonts();
    columns(0);
    tab = 4 * 14; /* quarters of a letter */
    (void)SendMessageW(W.list, LB_SETTABSTOPS, 1, (LPARAM)&tab);
    memset(W.box, 0, sizeof W.box);
}

/* ---- commands ------------------------------------------------------------ */

/* The number, 0: the library did not take it. */
static uint32_t command(uint64_t aircraft, const char *line)
{
    oa *k = osw_session();
    uint32_t n;
    if (k == NULL)
        return 0;
    n = oa_sweatbox_command(k, aircraft, line);
    osw_done();
    if (n == 0) {
        set_text(OSW_HINT, T(adapters_sweatbox_not_sent));
        MessageBeep(MB_ICONWARNING);
    }
    return n;
}

static void command_named(const char *word, const char *name)
{
    char t[140];
    (void)snprintf(t, sizeof t, "%s %s", word, name);
    (void)command(0, t);
}

static int box(const char *what, UINT kind)
{
    wchar_t *w = oan_wide(what), *title = oan_wide(T(adapters_sweatbox_title));
    int r;
    osw_asking(1);
    r = MessageBoxW(W.h, w, title, kind);
    osw_asking(-1);
    free(w);
    free(title);
    return r;
}

/* A question with "no" as the answer that a careless Enter gives. */
static int sure(const char *what) { return box(what, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES; }

/* The beginning of a command, for the user to finish. */
static void begin_line(const char *s)
{
    wchar_t w[OA_SBX_LINE_MAX + 2u];
    oan_clean_wide(s, w, OA_SBX_LINE_MAX, OA_SBX_LINE_MAX);
    if (s[0] != '\0' && s[strlen(s) - 1u] == ' ') /* cleaning trims it */
        (void)wcscat_s(w, OA_SBX_LINE_MAX + 2u, L" ");
    (void)SetWindowTextW(W.part[OSW_LINE], w);
    (void)SetFocus(W.part[OSW_LINE]);
    (void)SendMessageW(W.part[OSW_LINE], EM_SETSEL, wcslen(w), (LPARAM)wcslen(w));
}

static const oa_sbx_aircraft *chosen(void)
{
    return osw_table_at(&W.table, osw_table_find(&W.table, W.table.chosen));
}

/* a: a copy, because a question runs a message loop and the buttons may change then. */
static void act(const oa_sbx_action a)
{
    const oa_sbx_aircraft *ac = chosen();
    uint64_t id;
    if (ac == NULL || !W.state.can[OSW_ACTION])
        return;
    id = ac->session;
    if (a.more) {
        begin_line(a.line);
        return;
    }
    if (a.danger) {
        char cs[32], what[300];
        oan_clean_text(ac->callsign, cs, sizeof cs, 31);
        (void)text_snprintf(what, sizeof what, T(adapters_sweatbox_question_remove_aircraft), cs);
        if (!sure(what))
            return;
    }
    (void)command(id, a.line);
}

static void hide_list(void)
{
    W.ncomp = 0;
    W.comp_moved = 0;
    (void)ShowWindow(W.list, SW_HIDE);
}

static void send_line(void)
{
    char t[OA_SBX_LINE_MAX + 4u];
    size_t n;
    uint64_t id = 0;
    if (get_text(W.part[OSW_LINE], t, sizeof t) != 0 || t[0] == '\0' || !W.state.can[OSW_LINE])
        return;
    for (n = strlen(t); n > 0 && t[n - 1u] == ' ';)
        t[--n] = '\0';
    if (osw_for_aircraft(W.help, W.nhelp, t))
        id = W.table.chosen;
    if (command(id, t) == 0)
        return;
    osw_history_add(&W.history, t);
    (void)SetWindowTextW(W.part[OSW_LINE], L"");
    hide_list();
}

/* ---- files on this computer ---------------------------------------------- */

static void say(const char *what)
{
    (void)box(what, MB_OK | MB_ICONWARNING);
}

static void new_transfer(uint32_t cmd, int up, int kind, const char *name, wchar_t *to)
{
    if (W.file.to != NULL)
        osw_file_free(W.file.to);
    memset(&W.file, 0, sizeof W.file);
    W.file.cmd = cmd;
    W.file.up = up;
    W.file.kind = kind;
    W.file.to = to;
    (void)snprintf(W.file.name, sizeof W.file.name, "%s", name);
    (void)SendMessageW(W.part[OSW_FILE_BAR], PBM_SETPOS, 0, 0);
}

static int file_under_way(void) { return W.file.cmd != 0 && W.file.ended == 0; }

static void upload(int kind)
{
    wchar_t *path = osw_file_ask(W.h, kind, NULL), *base;
    const char *why = NULL;
    char *utf = NULL, *data = NULL, name[OA_SBX_NAME_MAX + 1u], what[400];
    size_t n = 0;
    int is, replace;
    oa *k;
    uint32_t cmd;
    if (path == NULL)
        return;
    base = wcsrchr(path, L'\\');
    utf = oan_utf8(base != NULL ? base + 1 : path);
    if (utf == NULL || osw_library_name(utf, name, &is) != 0)
        why = T(adapters_sweatbox_file_needs_name);
    else if (is != 0 && is != kind)
        why = is == OA_SBX_AIRPORT ? T(adapters_sweatbox_file_is_airport) : T(adapters_sweatbox_file_is_scenario);
    else
        data = osw_file_read(path, &n, &why);
    osw_file_free(path);
    free(utf);
    if (data == NULL) {
        say(why);
        return;
    }
    replace = osw_free_name(name, kind, W.files, W.nfiles);
    (void)text_snprintf(what, sizeof what, T(adapters_sweatbox_question_replace), name);
    if ((!replace || sure(what)) && !file_under_way() && (k = osw_session()) != NULL) {
        cmd = oa_sweatbox_upload(k, kind, name, data, n);
        osw_done();
        if (cmd != 0) {
            new_transfer(cmd, 1, kind, name, NULL);
            oan_log(TE(adapters_sweatbox_log_file_goes), osw_kind_word(kind), name, (unsigned)n);
        } else {
            say(T(adapters_sweatbox_file_not_sent));
        }
    }
    free(data);
}

static void download(int kind, const char *name)
{
    char d[OA_SBX_NAME_MAX + 20u];
    wchar_t w[OA_SBX_NAME_MAX + 20u], *path;
    oa *k;
    uint32_t cmd = 0;
    osw_disk_name(name, kind, d, sizeof d);
    oan_clean_wide(d, w, OA_SBX_NAME_MAX + 20u, OA_SBX_NAME_MAX + 19u);
    path = osw_file_ask(W.h, kind, w);
    if (path == NULL)
        return;
    if (!file_under_way() && (k = osw_session()) != NULL) {
        cmd = oa_sweatbox_download(k, kind, name);
        osw_done();
    }
    if (cmd != 0) {
        new_transfer(cmd, 0, kind, name, path);
    } else {
        osw_file_free(path);
        say(T(adapters_sweatbox_file_not_fetched));
    }
}

/* What was fetched goes where the user said. data: freed here. */
static void store_file(char *data, size_t n)
{
    int r = osw_file_write(W.file.to, data, n);
    free(data);
    if (r != 0)
        say(T(adapters_sweatbox_file_not_written));
}

/* ---- the lists to choose from -------------------------------------------- */

static LRESULT combo(int part, UINT m, WPARAM w, LPARAM l) { return SendMessageW(W.part[part], m, w, l); }

/* What is chosen: its number in W.sessions or W.files, or -1. */
static int choice_of(int part)
{
    LRESULT i = combo(part, CB_GETCURSEL, 0, 0);
    LRESULT v = i >= 0 ? combo(part, CB_GETITEMDATA, (WPARAM)i, 0) : -1;
    return v >= 0 && v < 100000 ? (int)v : -1;
}

static uint32_t chosen_session(void)
{
    int i = choice_of(OSW_SESSION);
    return i >= 0 && (size_t)i < W.nsessions ? W.sessions[i].id : 0;
}

static const oa_sbx_file *chosen_file(int part)
{
    int i = choice_of(part);
    return i >= 0 && (size_t)i < W.nfiles ? &W.files[i] : NULL;
}

/* Puts the entry at place i of a list unless it is there. 1: it was not. */
static int entry_at(int part, int i, const char *text, int value)
{
    wchar_t want[300], have[300];
    oan_clean_wide(text, want, 300, 299);
    have[0] = L'\0';
    if (i < combo(part, CB_GETCOUNT, 0, 0) && combo(part, CB_GETLBTEXTLEN, (WPARAM)i, 0) < 300)
        (void)combo(part, CB_GETLBTEXT, (WPARAM)i, (LPARAM)have);
    if (wcscmp(want, have) == 0 && want[0] != L'\0') {
        (void)combo(part, CB_SETITEMDATA, (WPARAM)i, value);
        return 0;
    }
    if (i < combo(part, CB_GETCOUNT, 0, 0))
        (void)combo(part, CB_DELETESTRING, (WPARAM)i, 0);
    (void)combo(part, CB_INSERTSTRING, (WPARAM)i, (LPARAM)want);
    (void)combo(part, CB_SETITEMDATA, (WPARAM)i, value);
    return 1;
}

static void end_entries(int part, int n, int select)
{
    while (combo(part, CB_GETCOUNT, 0, 0) > n)
        (void)combo(part, CB_DELETESTRING, (WPARAM)n, 0);
    if (combo(part, CB_GETCURSEL, 0, 0) != select)
        (void)combo(part, CB_SETCURSEL, (WPARAM)select, 0);
}

static void show_sessions(uint32_t was)
{
    char t[300];
    size_t i;
    int select = -1;
    if (was == 0)
        was = W.st.session;
    for (i = 0; i < W.nsessions; i++) {
        osw_session_text(&W.sessions[i], t, sizeof t);
        (void)entry_at(OSW_SESSION, (int)i, t, (int)i);
        if (W.sessions[i].id == was)
            select = (int)i;
    }
    end_entries(OSW_SESSION, (int)W.nsessions, select < 0 && W.nsessions > 0 ? 0 : select);
}

static void show_files(int part, int kind, const char *was)
{
    size_t i;
    int n = 0, select = -1;
    if (W.pick[kind][0] != '\0')
        was = W.pick[kind];
    for (i = 0; i < W.nfiles; i++) {
        const oa_sbx_file *f = &W.files[i];
        const char *icao = f->icao[0] ? f->icao : "?";
        char t[300], count[100];
        if (f->kind != kind)
            continue;
        (void)text_snprintf(count, sizeof count, TN(adapters_sweatbox_aircraft, f->aircraft), (unsigned)f->aircraft);
        if (kind == OA_SBX_SCENARIO)
            (void)snprintf(t, sizeof t, "%s  (%s, %s)", f->name, icao, count);
        else
            (void)snprintf(t, sizeof t, "%s  (%s)", f->name, icao);
        (void)entry_at(part, n, t, (int)i);
        if (strcmp(f->name, was) == 0) {
            select = n;
            W.pick[kind][0] = '\0';
        }
        n++;
    }
    end_entries(part, n, select < 0 && n > 0 ? 0 : select);
}

/* ---- the aircraft -------------------------------------------------------- */

static LRESULT list(UINT m, WPARAM w, LPARAM l) { return SendMessageW(W.part[OSW_LIST], m, w, l); }

static void select_row(size_t i)
{
    LVITEMW v;
    memset(&v, 0, sizeof v);
    v.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
    W.quiet++;
    (void)list(LVM_SETITEMSTATE, (WPARAM)-1, (LPARAM)&v);
    if (i < W.table.n) {
        v.state = LVIS_SELECTED | LVIS_FOCUSED;
        (void)list(LVM_SETITEMSTATE, i, (LPARAM)&v);
    }
    W.quiet--;
}

/* The table has changed: the same aircraft stay chosen and at the top, and only the rows that are new
 * are drawn. top: the aircraft that was the first one to be seen. */
static void show_rows(size_t was_n, uint64_t top, int was_top)
{
    osw_table *t = &W.table;
    size_t i, k, sel;
    if (was_n != t->n)
        (void)list(LVM_SETITEMCOUNT, t->n, LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);
    sel = osw_table_find(t, t->chosen);
    if ((LRESULT)(sel < t->n ? (int)sel : -1) != list(LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED))
        select_row(sel);
    i = osw_table_find(t, top);
    if (i < t->n && (int)i != was_top) {
        RECT r;
        memset(&r, 0, sizeof r);
        if (list(LVM_GETITEMRECT, 0, (LPARAM)&r))
            (void)list(LVM_SCROLL, 0, ((int)i - (int)list(LVM_GETTOPINDEX, 0, 0)) * (r.bottom - r.top));
    }
    for (i = 0; i < t->n; i = k + 1u) {
        for (k = i; k < t->n && t->changed[k]; k++) {
        }
        if (k > i)
            (void)list(LVM_REDRAWITEMS, i, (LPARAM)(k - 1u));
    }
}

static void remember_top(uint64_t *top, int *at)
{
    *at = (int)list(LVM_GETTOPINDEX, 0, 0);
    *top = *at > 0 && (size_t)*at < W.table.n ? W.table.row[*at].id : 0; /* at the very top it stays there */
}

static void show_aircraft(void)
{
    size_t was = W.table.n;
    uint64_t top;
    int at;
    remember_top(&top, &at);
    if (osw_table_set(&W.table, W.aircraft, W.naircraft) == 0)
        show_rows(was, top, at);
}

static void arrow(void)
{
    HWND head = (HWND)list(LVM_GETHEADER, 0, 0);
    int i;
    for (i = 0; i < OSW_COLS; i++) {
        HDITEMW d;
        memset(&d, 0, sizeof d);
        d.mask = HDI_FORMAT;
        if (!SendMessageW(head, HDM_GETITEMW, (WPARAM)i, (LPARAM)&d))
            continue;
        d.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
        if (i == W.table.col)
            d.fmt |= W.table.down ? HDF_SORTDOWN : HDF_SORTUP;
        (void)SendMessageW(head, HDM_SETITEMW, (WPARAM)i, (LPARAM)&d);
    }
}

/* May the buttons change now? Not while the mouse is about to press one. */
static int buttons_free(void)
{
    POINT p;
    RECT r;
    ULONGLONG now = GetTickCount64();
    int i, over = 0;
    if (!GetCursorPos(&p) || GetForegroundWindow() != W.h)
        return 1;
    for (i = 0; i < W.nactions && !over; i++)
        over = GetWindowRect(W.part[OSW_ACTION + i], &r) && PtInRect(&r, p);
    if (!over) {
        W.held = 0;
        return 1;
    }
    if (W.held == 0)
        W.held = now;
    return now - W.held > HOLD_MS && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0;
}

static void show_chosen(int now)
{
    const oa_sbx_aircraft *ac = chosen();
    oa_sbx_action a[OSW_ACTIONS];
    char t[300];
    size_t n = 0;
    int i, same;
    memset(a, 0, sizeof a);
    if (ac == NULL) {
        (void)snprintf(t, sizeof t, "%s", W.table.n > 0 ? T(adapters_sweatbox_choose_aircraft) : "");
        set_text(OSW_LINE_LABEL, T(adapters_sweatbox_command));
    } else {
        (void)snprintf(t, sizeof t, "%s  %s  %s", ac->callsign, ac->type, ac->status);
        n = oa_sweatbox_actions(ac, sizeof *ac, a, sizeof a[0], OSW_ACTIONS);
        if (n > OSW_ACTIONS)
            n = OSW_ACTIONS;
    }
    set_text(OSW_CHOSEN, t);
    if (ac != NULL) {
        (void)text_snprintf(t, sizeof t, T(adapters_sweatbox_command_for), ac->callsign);
        set_text(OSW_LINE_LABEL, t);
    }
    same = (int)n == W.nactions && memcmp(a, W.action, sizeof a) == 0;
    if (same || (!now && W.actions_of == W.table.chosen && !buttons_free()))
        return;
    W.actions_of = W.table.chosen;
    memcpy(W.action, a, sizeof a);
    W.nactions = (int)n;
    for (i = 0; i < W.nactions; i++)
        set_button(OSW_ACTION + i, a[i].label);
    lay_out();
}

/* ---- the conversation ---------------------------------------------------- */

static int local_seconds(int64_t unix_s)
{
    ULARGE_INTEGER u;
    FILETIME f;
    SYSTEMTIME t, l;
    u.QuadPart = (ULONGLONG)(unix_s + 11644473600LL) * 10000000ULL;
    f.dwLowDateTime = u.LowPart;
    f.dwHighDateTime = u.HighPart;
    if (!FileTimeToSystemTime(&f, &t) || !SystemTimeToTzSpecificLocalTime(NULL, &t, &l))
        return 0;
    return l.wHour * 3600 + l.wMinute * 60 + l.wSecond;
}

/* At the end; a user who has scrolled up or marked something stays where they are. */
static void append(const wchar_t *text)
{
    HWND h = W.part[OSW_LOG];
    SCROLLINFO s;
    DWORD a = 0, b = 0;
    int len = GetWindowTextLengthW(h), first = (int)SendMessageW(h, EM_GETFIRSTVISIBLELINE, 0, 0), end, stay, still;
    memset(&s, 0, sizeof s);
    s.cbSize = sizeof s;
    s.fMask = SIF_ALL;
    end = !GetScrollInfo(h, SB_VERT, &s) || s.nPos + (int)s.nPage >= s.nMax;
    (void)SendMessageW(h, EM_GETSEL, (WPARAM)&a, (LPARAM)&b);
    stay = !end || a != b;
    still = stay || len > LOG_CHARS;
    if (still)
        (void)SendMessageW(h, WM_SETREDRAW, FALSE, 0);
    if (len > LOG_CHARS) {
        LRESULT cut = SendMessageW(h, EM_LINEINDEX, (WPARAM)SendMessageW(h, EM_LINEFROMCHAR, LOG_CHARS / 2, 0), 0);
        if (cut > 0) {
            first -= (int)SendMessageW(h, EM_LINEFROMCHAR, (WPARAM)cut, 0);
            (void)SendMessageW(h, EM_SETSEL, 0, cut);
            (void)SendMessageW(h, EM_REPLACESEL, FALSE, (LPARAM)L"");
            len = GetWindowTextLengthW(h);
            a = a > (DWORD)cut ? a - (DWORD)cut : 0;
            b = b > (DWORD)cut ? b - (DWORD)cut : 0;
        }
    }
    (void)SendMessageW(h, EM_SETSEL, (WPARAM)len, len);
    (void)SendMessageW(h, EM_REPLACESEL, FALSE, (LPARAM)text);
    if (stay) {
        (void)SendMessageW(h, EM_SETSEL, a, (LPARAM)b);
        (void)SendMessageW(h, EM_LINESCROLL, 0, (first < 0 ? 0 : first) - (int)SendMessageW(h, EM_GETFIRSTVISIBLELINE, 0, 0));
    }
    if (still) {
        (void)SendMessageW(h, WM_SETREDRAW, TRUE, 0);
        (void)InvalidateRect(h, NULL, FALSE);
    }
}

static void show_lines(void)
{
    static oa_sbx_line l[32];
    static wchar_t w[TEXT_MAX + 2u];
    static char t[TEXT_MAX];
    size_t i, n;
    int rounds;
    for (rounds = 0; rounds < 40; rounds++) {
        oa *k = osw_session();
        if (k == NULL)
            return;
        n = oa_sweatbox_lines(k, W.seen, l, sizeof l[0], 32);
        osw_done();
        if (n == 0)
            return;
        for (i = 0; i < n; i++) {
            W.seen = l[i].seq;
            osw_line_text(&l[i], local_seconds(l[i].at), t, sizeof t);
            if (t[0] == '\0')
                continue;
            w[0] = L'\r';
            w[1] = L'\n';
            { /* "13:05  ": cleaning makes one blank of two, and the text is what needs it */
                size_t head = strspn(t, "0123456789: "), k2;
                int first = GetWindowTextLengthW(W.part[OSW_LOG]) == 0;
                for (k2 = 0; k2 < head; k2++)
                    w[2u + k2] = (wchar_t)(unsigned char)t[k2];
                oan_clean_wide(t + head, w + 2u + head, TEXT_MAX - head, TEXT_MAX - head - 1u);
                append(first ? w + 2 : w);
            }
        }
    }
}

/* ---- completion ---------------------------------------------------------- */

static size_t cursor_of(const wchar_t *w)
{
    DWORD a = 0, b = 0;
    int n;
    (void)SendMessageW(W.part[OSW_LINE], EM_GETSEL, (WPARAM)&a, (LPARAM)&b);
    n = b > 0 ? WideCharToMultiByte(CP_UTF8, 0, w, (int)b, NULL, 0, NULL, NULL) : 0;
    return n > 0 ? (size_t)n : 0u;
}

static void list_hint(void)
{
    LRESULT i = SendMessageW(W.list, LB_GETCURSEL, 0, 0);
    if (i >= 0 && (size_t)i < W.ncomp)
        set_text(OSW_HINT, W.comp[i].hint);
}

static void complete(void)
{
    wchar_t w[OA_SBX_LINE_MAX + 2u];
    char t[OA_SBX_LINE_MAX + 4u];
    size_t i, n = 0, at;
    oa *k;
    const osw_box *b = &W.box[OSW_LINE];
    int rows, row_h;
    W.ncomp = 0;
    W.comp_moved = 0;
    (void)GetWindowTextW(W.part[OSW_LINE], w, (int)(OA_SBX_LINE_MAX + 2u));
    at = cursor_of(w);
    if (get_text(W.part[OSW_LINE], t, sizeof t) == 0 && t[0] != '\0' && W.state.can[OSW_LINE] &&
        (k = osw_session()) != NULL) {
        n = oa_sweatbox_complete(k, W.table.chosen, t, at, W.comp, sizeof W.comp[0], 16);
        osw_done();
    }
    if (n == 0) {
        set_text(OSW_HINT, t[0] != '\0' ? "" : T(adapters_sweatbox_hint));
        (void)ShowWindow(W.list, SW_HIDE);
        return;
    }
    set_text(OSW_HINT, W.comp[0].hint);
    if (W.comp[0].kind == 5) {
        (void)ShowWindow(W.list, SW_HIDE);
        return;
    }
    W.ncomp = n;
    (void)SendMessageW(W.list, WM_SETREDRAW, FALSE, 0);
    (void)SendMessageW(W.list, LB_RESETCONTENT, 0, 0);
    for (i = 0; i < n; i++) {
        wchar_t s[300], hint[220];
        oan_clean_wide(W.comp[i].text, s, 70, 69);
        oan_clean_wide(W.comp[i].hint, hint, 220, 219);
        (void)wcscat_s(s, 300, L"\t");
        (void)wcscat_s(s, 300, hint);
        (void)SendMessageW(W.list, LB_ADDSTRING, 0, (LPARAM)s);
    }
    (void)SendMessageW(W.list, LB_SETCURSEL, 0, 0);
    (void)SendMessageW(W.list, WM_SETREDRAW, TRUE, 0);
    row_h = (int)SendMessageW(W.list, LB_GETITEMHEIGHT, 0, 0);
    rows = n < LIST_LINES ? (int)n : LIST_LINES;
    rows = rows * row_h + 2;
    (void)SetWindowPos(W.list, HWND_TOP, b->x, b->y - rows, b->w, rows, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    (void)InvalidateRect(W.list, NULL, TRUE);
}

static void accept(void)
{
    LRESULT i = SendMessageW(W.list, LB_GETCURSEL, 0, 0);
    wchar_t w[OA_SBX_LINE_MAX + 4u];
    char t[OA_SBX_LINE_MAX + 4u], out[OA_SBX_LINE_MAX + 4u];
    size_t at;
    int chars;
    (void)GetWindowTextW(W.part[OSW_LINE], w, (int)(OA_SBX_LINE_MAX + 2u));
    if (i < 0 || (size_t)i >= W.ncomp || get_text(W.part[OSW_LINE], t, sizeof t) != 0 ||
        osw_complete(t, cursor_of(w), &W.comp[i], out, sizeof out, &at) != 0)
        return;
    chars = MultiByteToWideChar(CP_UTF8, 0, out, (int)at, NULL, 0);
    if (MultiByteToWideChar(CP_UTF8, 0, out, -1, w, (int)(sizeof w / sizeof w[0])) == 0)
        return;
    W.quiet++;
    (void)SetWindowTextW(W.part[OSW_LINE], w);
    (void)SendMessageW(W.part[OSW_LINE], EM_SETSEL, (WPARAM)chars, chars);
    W.quiet--;
    (void)SetFocus(W.part[OSW_LINE]);
    complete();
}

/* A key in the command line. 1: it is done with. */
static int line_key(WPARAM key)
{
    int open = W.ncomp > 0, step = key == VK_UP ? -1 : 1;
    char now[OA_SBX_LINE_MAX + 4u];
    const char *s;
    switch (key) {
    case VK_RETURN:
        if (open && W.comp_moved)
            accept();
        else
            send_line();
        return 1;
    case VK_TAB:
        if (!open)
            return 0;
        accept();
        return 1;
    case VK_ESCAPE:
        if (open)
            hide_list();
        else
            (void)SetWindowTextW(W.part[OSW_LINE], L"");
        return 1;
    case VK_UP:
    case VK_DOWN:
        if (open) {
            int i = (int)SendMessageW(W.list, LB_GETCURSEL, 0, 0) + step;
            if (i >= 0 && (size_t)i < W.ncomp)
                (void)SendMessageW(W.list, LB_SETCURSEL, (WPARAM)i, 0);
            W.comp_moved = 1;
            list_hint();
            return 1;
        }
        if (get_text(W.part[OSW_LINE], now, sizeof now) == 0 && (s = osw_history_step(&W.history, step, now)) != NULL) {
            W.quiet++;
            begin_line(s);
            W.quiet--;
        }
        return 1;
    default: return 0;
    }
}

/* ---- one look ------------------------------------------------------------ */

/* Room for n items, in place of what was there; without memory it stays as it is. */
static void *room(void *was, size_t *cap, size_t n, size_t item)
{
    size_t want = n + n / 2u + 8u;
    void *p = malloc(want * item);
    if (p == NULL)
        return was;
    free(was);
    *cap = want;
    return p;
}

#define COPY(what, call)                                                                                     \
    do {                                                                                                     \
        size_t n_ = call(k, W.what, sizeof *W.what, W.c##what);                                              \
        if (n_ > W.c##what) {                                                                                \
            W.what = room(W.what, &W.c##what, n_, sizeof *W.what);                                           \
            n_ = call(k, W.what, sizeof *W.what, W.c##what);                                                 \
        }                                                                                                    \
        W.n##what = n_ < W.c##what ? n_ : W.c##what;                                                         \
    } while (0)

static const oa_sbx_session *joined(void)
{
    size_t i;
    for (i = 0; W.st.session != 0 && i < W.nsessions; i++)
        if (W.sessions[i].id == W.st.session)
            return &W.sessions[i];
    return NULL;
}

static void show_state(void)
{
    int i;
    osw_state_of(&W.st, joined(), chosen_session(), &W.state);
    if (W.state.can[OSW_ACTION] && chosen() == NULL)
        for (i = 0; i < OSW_ACTIONS; i++)
            W.state.can[OSW_ACTION + i] = 0;
    if (file_under_way())
        W.state.can[OSW_AIRPORT_UPLOAD] = W.state.can[OSW_SCENARIO_UPLOAD] = 0;
    W.state.can[OSW_FILE_CANCEL] = file_under_way();
    W.state.can[OSW_AIRPORT_LOAD] &= chosen_file(OSW_AIRPORT) != NULL;
    W.state.can[OSW_SCENARIO_LOAD] &= chosen_file(OSW_SCENARIO) != NULL;
    W.state.can[OSW_SAVED_LOAD] &= chosen_file(OSW_SAVED) != NULL;
    W.state.can[OSW_AIRPORT_MORE] &= chosen_file(OSW_AIRPORT) != NULL;
    W.state.can[OSW_SCENARIO_MORE] &= chosen_file(OSW_SCENARIO) != NULL;
    W.state.can[OSW_SAVED_MORE] &= chosen_file(OSW_SAVED) != NULL;
    set_text(OSW_STATUS, W.state.status);
    set_text(OSW_CLOCK, W.state.clock);
    if (W.state.button[0]) /* no switch for who may not use it */
        set_text(OSW_SWITCH, W.state.button);
    set_text(OSW_PAUSE, W.state.paused ? T(adapters_sweatbox_go_on) : T(adapters_sweatbox_pause));
    for (i = 0; i < OSW_PARTS; i++) {
        int can = W.state.can[i];
        if (parts[i].cls == NULL || (parts[i].style & WS_TABSTOP) == 0 || i == OSW_LOG || i == OSW_LIST)
            continue;
        if ((IsWindowEnabled(W.part[i]) != 0) == can)
            continue;
        if (!can && GetFocus() == W.part[i]) /* the keyboard must not get lost */
            (void)SetFocus(W.part[W.state.can[OSW_LINE] && i != OSW_LINE ? OSW_LINE : OSW_ON_TOP]);
        (void)EnableWindow(W.part[i], can);
    }
    if (((GetWindowLongPtrW(W.part[OSW_SWITCH], GWL_STYLE) & WS_VISIBLE) != 0) != (W.state.button[0] != '\0'))
        (void)ShowWindow(W.part[OSW_SWITCH], W.state.button[0] ? SW_SHOWNA : SW_HIDE); /* after the focus has left it */
}

/* How far the file is. */
static void show_transfer(void)
{
    oa_sbx_progress p;
    char t[400], *data = NULL;
    size_t n = 0;
    oa *k;
    int got = 0;
    if (W.file.cmd == 0)
        return;
    if (W.file.ended != 0) {
        if (GetTickCount64() - W.file.ended > FILE_SHOWN_MS) {
            W.file.cmd = 0;
            lay_out();
        }
        return;
    }
    memset(&p, 0, sizeof p);
    p.size = (uint32_t)sizeof p;
    if ((k = osw_session()) == NULL)
        return;
    oa_sweatbox_progress(k, W.file.cmd, &p);
    if (p.state == OA_SBX_P_DONE && !W.file.up && oa_sweatbox_take(k, W.file.cmd, NULL, 0, &n) == -1 && n <= OA_SBX_FILE_MAX &&
        (data = malloc(n)) != NULL)
        got = oa_sweatbox_take(k, W.file.cmd, data, n, &n) == 1;
    osw_done();
    osw_file_text(W.file.up, W.file.name, &p, t, sizeof t);
    set_text(OSW_FILE_TEXT, t);
    (void)SendMessageW(W.part[OSW_FILE_BAR], PBM_SETRANGE32, 0, 1000);
    (void)SendMessageW(W.part[OSW_FILE_BAR], PBM_SETPOS,
                       p.state == OA_SBX_P_DONE ? 1000u : p.all > 0 ? (WPARAM)((uint64_t)p.done * 1000u / p.all) : 0u, 0);
    if (p.state == OA_SBX_P_RUNNING) {
        free(data);
        if (!W.box[OSW_FILE_BAR].shown)
            lay_out();
        return;
    }
    W.file.ended = GetTickCount64();
    if (W.file.up && p.state == OA_SBX_P_DONE)
        (void)snprintf(W.pick[W.file.kind], sizeof W.pick[0], "%s", W.file.name);
    lay_out();    /* the bar goes: a full one would look like success */
    show_state(); /* the next file can go at once */
    if (got)
        store_file(data, n); /* the last thing: it may ask, and run a message loop */
    else
        free(data);
}

static void look(void)
{
    oa_sbx_status st;
    uint32_t session = chosen_session();
    int sessions, aircraft, files, kind;
    char was[4][OA_SBX_NAME_MAX + 1u];
    static const int part_of[4] = {0, OSW_AIRPORT, OSW_SCENARIO, OSW_SAVED};
    oa *k = osw_session();
    if (k == NULL)
        return;
    for (kind = 1; kind < 4; kind++) { /* before the files behind the choices change */
        const oa_sbx_file *f = chosen_file(part_of[kind]);
        (void)snprintf(was[kind], sizeof was[kind], "%.*s", (int)OA_SBX_NAME_MAX, f != NULL ? f->name : "");
    }
    memset(&st, 0, sizeof st);
    st.size = (uint32_t)sizeof st;
    oa_sweatbox_status(k, &st);
    /* A list that is open under the user's eyes stays as it is. */
    sessions = (!W.looked || st.gen_sessions != W.st.gen_sessions || st.session != W.st.session) &&
               !combo(OSW_SESSION, CB_GETDROPPEDSTATE, 0, 0);
    aircraft = !W.looked || st.gen_aircraft != W.st.gen_aircraft;
    files = (!W.looked || st.gen_files != W.st.gen_files) && !combo(OSW_AIRPORT, CB_GETDROPPEDSTATE, 0, 0) &&
            !combo(OSW_SCENARIO, CB_GETDROPPEDSTATE, 0, 0) && !combo(OSW_SAVED, CB_GETDROPPEDSTATE, 0, 0);
    if (sessions)
        COPY(sessions, oa_sweatbox_sessions);
    else
        st.gen_sessions = W.st.gen_sessions; /* the next time */
    if (aircraft)
        COPY(aircraft, oa_sweatbox_aircraft);
    if (files)
        COPY(files, oa_sweatbox_files);
    else
        st.gen_files = W.st.gen_files;
    osw_done();
    if (st.session != W.st.session)
        session = st.session;
    W.st = st;
    W.looked = 1;
    if (sessions)
        show_sessions(session);
    if (files)
        for (kind = 1; kind < 4; kind++)
            show_files(part_of[kind], kind, was[kind]);
    if (aircraft)
        show_aircraft();
    show_chosen(0);
    show_state();
    show_lines();
    show_transfer();
}

/* ---- what the user does -------------------------------------------------- */

/* Menu ids, above those of the parts. */
enum { M_DISK = 1, M_REMOVE = 2, M_COPY = 3, M_ACTION = 10 };

static void menu_text(HMENU m, UINT flags, UINT_PTR id, const char *text)
{
    wchar_t *w = oan_wide(text);
    if (w != NULL)
        (void)AppendMenuW(m, MF_STRING | flags, id, w);
    free(w);
}

static void more(int part, int list_part, int kind)
{
    const oa_sbx_file *f = chosen_file(list_part);
    char name[OA_SBX_NAME_MAX + 9u], word[64];
    HMENU m;
    RECT r;
    int id, mine;
    if (f == NULL || (m = CreatePopupMenu()) == NULL)
        return;
    (void)snprintf(name, sizeof name, "%s", f->name);
    mine = f->mine;
    if (kind != OA_SBX_SAVED)
        menu_text(m, file_under_way() ? MF_GRAYED : 0u, M_DISK, T(adapters_sweatbox_file_save_here));
    menu_text(m, mine ? 0u : MF_GRAYED, M_REMOVE, T(adapters_sweatbox_file_delete));
    (void)GetWindowRect(W.part[part], &r);
    id = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTALIGN, r.right, r.bottom, 0, W.h, NULL);
    (void)DestroyMenu(m);
    if (id == M_DISK) {
        download(kind, name);
    } else if (id == M_REMOVE) {
        char what[400], clean[OA_SBX_NAME_MAX + 9u];
        oan_clean_text(name, clean, sizeof clean, 63);
        (void)text_snprintf(what, sizeof what, T(adapters_sweatbox_question_delete), clean);
        if (sure(what)) {
            (void)snprintf(word, sizeof word, "rm %s", osw_kind_word(kind));
            command_named(word, name);
        }
    }
}

/* The same as the buttons, all of them. */
static void aircraft_menu(int x, int y)
{
    const oa_sbx_aircraft *ac = chosen();
    oa_sbx_action a[OSW_ACTIONS];
    HMENU m;
    size_t n, i;
    uint64_t who;
    int id;
    if (ac == NULL || !W.state.can[OSW_ACTION] || (m = CreatePopupMenu()) == NULL)
        return;
    show_chosen(1);
    who = W.table.chosen;
    n = (size_t)W.nactions;
    memcpy(a, W.action, sizeof a);
    for (i = 0; i < n; i++) {
        wchar_t w[60];
        oan_clean_wide(a[i].label, w, 60, 59);
        (void)AppendMenuW(m, MF_STRING, M_ACTION + i, w);
    }
    if (x == -1 && y == -1) { /* the keyboard */
        RECT r;
        POINT p = {0, 0};
        r.left = LVIR_BOUNDS;
        if (list(LVM_GETITEMRECT, osw_table_find(&W.table, W.table.chosen), (LPARAM)&r)) {
            p.x = r.left + px(20);
            p.y = r.bottom;
        }
        (void)ClientToScreen(W.part[OSW_LIST], &p);
        x = p.x;
        y = p.y;
    }
    id = (int)TrackPopupMenu(m, TPM_RETURNCMD, x, y, 0, W.h, NULL);
    (void)DestroyMenu(m);
    if (id >= M_ACTION && (size_t)(id - M_ACTION) < n && W.table.chosen == who)
        act(a[id - M_ACTION]);
}

static void press(int part)
{
    const oa_sbx_file *f;
    char t[60];
    switch (part) {
    case OSW_ON_TOP:
        W.place.on_top = SendMessageW(W.part[part], BM_GETCHECK, 0, 0) == BST_CHECKED;
        on_top(W.h);
        break;
    case OSW_SWITCH:
        if (!W.st.enabled)
            (void)command(0, "sweatbox on");
        else if (W.st.sessions == 0 || sure(T(adapters_sweatbox_question_turn_off)))
            (void)command(0, "sweatbox off");
        break;
    case OSW_JOIN:
        if (chosen_session() != 0) {
            (void)snprintf(t, sizeof t, "%u", (unsigned)chosen_session());
            command_named("join", t);
        }
        break;
    case OSW_NEW: (void)command(0, "open"); break;
    case OSW_LEAVE: (void)command(0, "leave"); break;
    case OSW_CLOSE:
        if (sure(T(adapters_sweatbox_question_close)))
            (void)command(0, "close");
        break;
    case OSW_PAUSE: (void)command(0, W.state.paused ? "un" : "p"); break;
    case OSW_BACK: (void)command(0, "back 30"); break;
    case OSW_SKIP: (void)command(0, "skip 30"); break;
    case OSW_AIRPORT_LOAD:
        if ((f = chosen_file(OSW_AIRPORT)) != NULL)
            command_named("airport", f->name);
        break;
    case OSW_SCENARIO_LOAD:
        if ((f = chosen_file(OSW_SCENARIO)) != NULL)
            command_named("scenario", f->name);
        break;
    case OSW_SAVED_LOAD:
        if ((f = chosen_file(OSW_SAVED)) != NULL)
            command_named("resume", f->name);
        break;
    case OSW_SAVED_SAVE: begin_line("save "); break; /* the name is the user's */
    case OSW_AIRPORT_UPLOAD: upload(OA_SBX_AIRPORT); break;
    case OSW_SCENARIO_UPLOAD: upload(OA_SBX_SCENARIO); break;
    case OSW_AIRPORT_MORE: more(part, OSW_AIRPORT, OA_SBX_AIRPORT); break;
    case OSW_SCENARIO_MORE: more(part, OSW_SCENARIO, OA_SBX_SCENARIO); break;
    case OSW_SAVED_MORE: more(part, OSW_SAVED, OA_SBX_SAVED); break;
    case OSW_FILE_CANCEL:
        if (file_under_way()) {
            oa *k = osw_session();
            if (k != NULL) {
                oa_sweatbox_cancel(k, W.file.cmd);
                osw_done();
            }
        }
        break;
    case OSW_SEND: send_line(); break;
    default:
        if (part >= OSW_ACTION && part < OSW_ACTION + W.nactions)
            act(W.action[part - OSW_ACTION]);
        break;
    }
}

static LRESULT notify(NMHDR *n)
{
    switch (n->code) {
    case LVN_GETDISPINFOW: {
        LVITEMW *i = &((NMLVDISPINFOW *)n)->item;
        if ((i->mask & LVIF_TEXT) != 0 && i->cchTextMax > 0) {
            i->pszText[0] = L'\0';
            if (i->iItem >= 0 && (size_t)i->iItem < W.table.n && i->iSubItem >= 0 && i->iSubItem < OSW_COLS)
                oan_clean_wide(W.table.row[i->iItem].cell[i->iSubItem], i->pszText, (size_t)i->cchTextMax, OSW_CELL);
        }
        return 0;
    }
    case LVN_ODFINDITEMW: {
        const NMLVFINDITEMW *f = (const NMLVFINDITEMW *)n;
        char t[40];
        size_t r;
        if ((f->lvfi.flags & (LVFI_STRING | LVFI_PARTIAL)) == 0 || f->lvfi.psz == NULL ||
            WideCharToMultiByte(CP_UTF8, 0, f->lvfi.psz, -1, t, sizeof t, NULL, NULL) == 0)
            return -1;
        r = osw_table_type(&W.table, f->iStart > 0 ? (size_t)f->iStart : 0u, t);
        return r < W.table.n ? (LRESULT)r : -1;
    }
    case LVN_ITEMCHANGED: {
        const NMLISTVIEW *v = (const NMLISTVIEW *)n;
        LRESULT i;
        if (W.quiet || (v->uChanged & LVIF_STATE) == 0)
            return 0;
        i = list(LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
        W.table.chosen = i >= 0 && (size_t)i < W.table.n ? W.table.row[i].id : 0;
        show_chosen(1);
        show_state();
        return 0;
    }
    case LVN_COLUMNCLICK:
        (void)osw_table_sort(&W.table, ((const NMLISTVIEW *)n)->iSubItem);
        show_rows(W.table.n, 0, 0);
        arrow();
        return 0;
    case NM_DBLCLK:
        if (n->idFrom == OSW_ID + OSW_LIST)
            (void)SetFocus(W.part[OSW_LINE]);
        return 0;
    default: return 0;
    }
}

/* ---- the window ---------------------------------------------------------- */

static LRESULT line_handle(HWND h, UINT m, WPARAM w, LPARAM l, int *done)
{
    *done = 1;
    if (m == WM_GETDLGCODE && l != 0) {
        const MSG *g = (const MSG *)l;
        if (g->message == WM_KEYDOWN && (g->wParam == VK_RETURN || g->wParam == VK_ESCAPE || (g->wParam == VK_TAB && W.ncomp > 0)))
            return DLGC_WANTALLKEYS;
    }
    if (m == WM_KEYDOWN && line_key(w))
        return 0;
    if (m == WM_CHAR && (w == L'\r' || w == 27 || w == L'\t'))
        return 0;
    if (m == WM_KILLFOCUS && (HWND)w != W.list)
        (void)ShowWindow(W.list, SW_HIDE);
    if (m == WM_SETFOCUS && W.ncomp > 0)
        (void)ShowWindow(W.list, SW_SHOWNA);
    *done = 0;
    (void)h;
    return 0;
}

static LRESULT CALLBACK line_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    volatile LRESULT r = 0;
    volatile int done = 0;
    {
        oan_soft s __attribute__((cleanup(oan_soft_end)));
        if (oan_soft_begin(&s, &broken) && oan_guard_mark(&s.g) == 0) {
            int d = 0;
            r = line_handle(h, m, w, l, &d);
            done = d;
        }
    }
    return done ? r : CallWindowProcW(line_below, h, m, w, l);
}

static void create(HWND h, HINSTANCE self)
{
    LVCOLUMNW c;
    int i;
    size_t n;
    LONG_PTR p;
    W.h = h;
    for (i = 0; i < OSW_PARTS; i++) {
        wchar_t *text = parts[i].text != NULL ? oan_wide(text_get(text_lang_now, parts[i].text)) : NULL;
        W.part[i] = CreateWindowExW(parts[i].ex, parts[i].cls, text != NULL ? text : L"", WS_CHILD | WS_CLIPSIBLINGS | parts[i].style,
                                    0, 0, 10, 10, h, (HMENU)(LONG_PTR)(OSW_ID + i), self, NULL);
        free(text);
    }
    W.list = CreateWindowExW(0, WC_LISTBOXW, L"", WS_CHILD | WS_BORDER | WS_VSCROLL | WS_CLIPSIBLINGS | LBS_NOTIFY | LBS_USETABSTOPS |
                             LBS_NOINTEGRALHEIGHT, 0, 0, 10, 10, h, (HMENU)(LONG_PTR)(OSW_ID + OSW_PARTS), self, NULL);
    (void)SetWindowTextW(W.part[OSW_AIRPORT_MORE], L"\x25BE");
    (void)SetWindowTextW(W.part[OSW_SCENARIO_MORE], L"\x25BE");
    (void)SetWindowTextW(W.part[OSW_SAVED_MORE], L"\x25BE");
    (void)list(LVM_SETEXTENDEDLISTVIEWSTYLE, 0,
               LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP | LVS_EX_HEADERDRAGDROP);
    memset(&c, 0, sizeof c);
    c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
    for (i = 0; i < OSW_COLS; i++) {
        wchar_t t[100];
        oan_clean_wide(text_get(text_lang_now, osw_col_name[i]), t, 100, 99);
        c.pszText = t;
        c.cx = 50;
        c.fmt = i == OSW_C_ALT || i == OSW_C_SPEED ? LVCFMT_RIGHT : LVCFMT_LEFT;
        (void)list(LVM_INSERTCOLUMNW, (WPARAM)i, (LPARAM)&c);
    }
    (void)SendMessageW(W.part[OSW_LINE], EM_SETLIMITTEXT, OA_SBX_LINE_MAX, 0);
    (void)SendMessageW(W.part[OSW_LOG], EM_SETLIMITTEXT, 4 * LOG_CHARS, 0);
    p = SetWindowLongPtrW(W.part[OSW_LINE], GWLP_WNDPROC, (LONG_PTR)line_proc);
    memcpy(&line_below, &p, sizeof line_below);
    for (n = 0; W.help != NULL && n < HELP && oa_sweatbox_help(n, &W.help[n], sizeof W.help[0]) == 0;)
        W.nhelp = ++n;
    W.table.col = W.place.col;
    W.table.down = W.place.down;
    new_dpi(dpi_of(h));
    arrow();
    (void)SendMessageW(W.part[OSW_ON_TOP], BM_SETCHECK, W.place.on_top ? BST_CHECKED : BST_UNCHECKED, 0);
    lay_out();
    look();
    complete();
    (void)SetTimer(h, 1, POLL_MS, NULL);
}

static void store_place(int now);

static LRESULT handle(HWND h, UINT m, WPARAM w, LPARAM l, int *done)
{
    *done = 1;
    switch (m) {
    case WM_CREATE: create(h, ((const CREATESTRUCTW *)l)->hInstance); return 0;
    case WM_SIZE:
        hide_list();
        lay_out();
        return 0;
    case WM_GETMINMAXINFO:
        if (W.dpi != 0) {
            RECT r = {0, 0, 0, 0};
            BOOL(WINAPI * f)(LPRECT, DWORD, BOOL, DWORD, UINT);
            int cw, ch;
            osw_smallest(W.dpi, W.text_h, &cw, &ch);
            r.right = cw;
            r.bottom = ch;
            FROM(f, L"user32.dll", "AdjustWindowRectExForDpi");
            if (f != NULL)
                (void)f(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, (UINT)W.dpi);
            else
                (void)AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, FALSE, 0);
            ((MINMAXINFO *)l)->ptMinTrackSize.x = r.right - r.left;
            ((MINMAXINFO *)l)->ptMinTrackSize.y = r.bottom - r.top;
        }
        return 0;
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)l;
        new_dpi(HIWORD(w));
        (void)SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        lay_out();
        (void)InvalidateRect(h, NULL, TRUE);
        return 0;
    }
    case WM_TIMER:
        look();
        store_place(0);
        return 0;
    case WM_DRAWITEM: draw_label((const DRAWITEMSTRUCT *)l); return TRUE;
    case WM_CTLCOLORSTATIC:
        if ((HWND)l == W.part[OSW_LOG]) { /* read-only, but there to be read */
            (void)SetTextColor((HDC)w, GetSysColor(COLOR_WINDOWTEXT));
            (void)SetBkColor((HDC)w, GetSysColor(COLOR_WINDOW));
            return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
        }
        break;
    case WM_COMMAND:
        if ((HWND)l == W.list && HIWORD(w) == LBN_SELCHANGE) {
            accept();
        } else if (l != 0 && HIWORD(w) == BN_CLICKED && LOWORD(w) >= OSW_ID && LOWORD(w) < OSW_ID + OSW_PARTS) {
            press(LOWORD(w) - OSW_ID);
        } else if (l == (LPARAM)W.part[OSW_LINE] && HIWORD(w) == EN_CHANGE) {
            if (W.quiet)
                hide_list();
            else
                complete();
        } else if (HIWORD(w) == CBN_SELCHANGE || HIWORD(w) == CBN_CLOSEUP) {
            show_state();
        }
        return 0;
    case DM_GETDEFID: {
        HWND f = GetFocus();
        LRESULT code = f != NULL ? SendMessageW(f, WM_GETDLGCODE, 0, 0) : 0;
        int id = (code & (DLGC_DEFPUSHBUTTON | DLGC_UNDEFPUSHBUTTON)) != 0 ? GetDlgCtrlID(f) : OSW_ID + OSW_SEND;
        return MAKELRESULT(id, DC_HASDEFID);
    }
    case WM_NOTIFY: return notify((NMHDR *)l);
    case WM_CONTEXTMENU:
        if ((HWND)w == W.part[OSW_LIST]) {
            aircraft_menu((short)LOWORD(l), (short)HIWORD(l));
            return 0;
        }
        break;
    case WM_ACTIVATE:
        if (LOWORD(w) != WA_INACTIVE && W.place.on_top && !is_on_top(h))
            on_top(h);
        if (LOWORD(w) == WA_INACTIVE) {
            HWND f = GetFocus();
            W.focus = f != NULL && f != W.list && IsChild(h, f) ? f : NULL;
        } else if (HIWORD(w) == 0) {
            HWND f = W.focus != NULL ? W.focus : W.part[OSW_LINE];
            (void)SetFocus(IsWindowEnabled(f) && IsWindowVisible(f) ? f : W.part[OSW_ON_TOP]);
            return 0;
        }
        break;
    case OSW_M_SHOW:
        if (IsIconic(h))
            (void)ShowWindow(h, SW_RESTORE);
        (void)SetForegroundWindow(h);
        return 0;
    case WM_CLOSE:
        osw_window(NULL); /* who wants it from now on wants a new one */
        store_place(1);
        (void)DestroyWindow(h);
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    default: break;
    }
    *done = 0;
    return 0;
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    volatile LRESULT r = 0;
    volatile int done = 0;
    {
        oan_soft s __attribute__((cleanup(oan_soft_end)));
        if (oan_soft_begin(&s, &broken) && oan_guard_mark(&s.g) == 0) {
            int d = 0;
            r = handle(h, m, w, l, &d);
            done = d;
        }
    }
    if (!done && m == WM_DESTROY) /* also when the guard is off */
        PostQuitMessage(0);
    return done ? r : DefWindowProcW(h, m, w, l);
}

/* ---- its place ----------------------------------------------------------- */

static wchar_t *place_path(void)
{
    wchar_t *dir = oan_wide(oan_get_settings()->state_dir), *p = dir != NULL && dir[0] != L'\0' ? oan_join(dir, PLACE_FILE) : NULL;
    free(dir);
    return p;
}

static void load_place(void)
{
    wchar_t *path = place_path();
    char t[400];
    DWORD n = 0;
    HANDLE h = path != NULL ? CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
    osw_place_default(&W.place);
    if (h != INVALID_HANDLE_VALUE) {
        if (ReadFile(h, t, sizeof t, &n, NULL))
            (void)osw_place_read(t, n, &W.place);
        (void)CloseHandle(h);
    }
    free(path);
}

/* While the window is open, too, once nothing of it moves: a client can end without letting it close. */
static void store_place(int now)
{
    WINDOWPLACEMENT p;
    RECT r;
    wchar_t *path;
    char t[400];
    int n, still;
    DWORD done;
    HANDLE h;
    memset(&p, 0, sizeof p);
    p.length = sizeof p;
    if (W.h == NULL || W.dpi == 0 || !GetWindowPlacement(W.h, &p))
        return;
    W.place.maximized = p.showCmd == SW_SHOWMAXIMIZED || (p.showCmd == SW_SHOWMINIMIZED && (p.flags & WPF_RESTORETOMAXIMIZED) != 0);
    r = p.rcNormalPosition;
    if (p.showCmd == SW_SHOWNORMAL) /* the other one does not count a taskbar at the top or on the left */
        (void)GetWindowRect(W.h, &r);
    W.place.x = r.left;
    W.place.y = r.top;
    W.place.w = r.right - r.left;
    W.place.h = r.bottom - r.top;
    W.place.dpi = W.dpi;
    W.place.col = W.table.col;
    W.place.down = W.table.down;
    columns(1);
    memset(t, 0, sizeof t);
    n = osw_place_write(&W.place, t, sizeof t);
    still = memcmp(t, W.seen_place, sizeof t) == 0;
    memcpy(W.seen_place, t, sizeof t);
    if (memcmp(t, W.stored_place, sizeof t) == 0 || (!now && !still))
        return;
    memcpy(W.stored_place, t, sizeof t);
    path = place_path();
    h = path != NULL ? CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
    if (h != INVALID_HANDLE_VALUE) {
        (void)WriteFile(h, t, (DWORD)n, &done, NULL);
        (void)CloseHandle(h);
    }
    free(path);
}

/* Where it was, on a monitor that is there now, and as large as it was to the eye. */
static void go_there(HWND h)
{
    osw_place *p = &W.place;
    MONITORINFO mi;
    RECT r;
    int cw, ch;
    memset(&mi, 0, sizeof mi);
    mi.cbSize = sizeof mi;
    if (p->w > 0) {
        SetRect(&r, p->x, p->y, p->x + p->w, p->y + p->h);
        if (GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi)) {
            /* first there, so that the scaling is that monitor's */
            (void)SetWindowPos(h, NULL, mi.rcWork.left, mi.rcWork.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            p->w = MulDiv(p->w, W.dpi, p->dpi);
            p->h = MulDiv(p->h, W.dpi, p->dpi);
            p->dpi = W.dpi;
            osw_place_fit(p, mi.rcWork.left, mi.rcWork.top, mi.rcWork.right, mi.rcWork.bottom);
            (void)SetWindowPos(h, NULL, p->x, p->y, p->w, p->h, SWP_NOZORDER | SWP_NOACTIVATE);
        }
    } else {
        osw_smallest(W.dpi, W.text_h, &cw, &ch);
        (void)SetWindowPos(h, NULL, 0, 0, cw + px(120), ch + px(140), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        if (GetWindowRect(h, &r) && GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi)) {
            p->x = r.left; /* where Windows puts it, but all of it on the screen */
            p->y = r.top;
            p->w = r.right - r.left;
            p->h = r.bottom - r.top;
            p->dpi = W.dpi;
            osw_place_fit(p, mi.rcWork.left, mi.rcWork.top, mi.rcWork.right, mi.rcWork.bottom);
            (void)SetWindowPos(h, NULL, p->x, p->y, p->w, p->h, SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
}

/* ---- the thread ---------------------------------------------------------- */

/* Newer controls for this thread's windows, whatever the client has. */
static ULONG_PTR newer_controls(HINSTANCE self, HANDLE *ctx)
{
    ACTCTXW a;
    ULONG_PTR cookie = 0;
    BOOL(WINAPI * init)(const INITCOMMONCONTROLSEX *);
    INITCOMMONCONTROLSEX c;
    HMODULE m;
    FARPROC p;
    memset(&a, 0, sizeof a);
    a.cbSize = sizeof a;
    a.dwFlags = ACTCTX_FLAG_HMODULE_VALID | ACTCTX_FLAG_RESOURCE_NAME_VALID;
    a.hModule = self;
    a.lpResourceName = MAKEINTRESOURCEW(ACTIVE_ID);
    *ctx = CreateActCtxW(&a);
    if (*ctx == INVALID_HANDLE_VALUE || !ActivateActCtx(*ctx, &cookie)) {
        oan_log(TE(adapters_sweatbox_log_old_controls), (unsigned)GetLastError());
        cookie = 0;
    }
    m = LoadLibraryW(L"comctl32.dll"); /* the one of the context; it stays loaded */
    p = m != NULL ? GetProcAddress(m, "InitCommonControlsEx") : NULL;
    memcpy(&init, &p, sizeof p);
    c.dwSize = sizeof c;
    c.dwICC = ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES;
    if (init != NULL)
        (void)init(&c);
    return cookie;
}

static void forget(void)
{
    osw_table_free(&W.table);
    osw_history_free(&W.history);
    free(W.sessions);
    free(W.aircraft);
    free(W.files);
    free(W.help);
    osw_file_free(W.file.to);
    if (W.font != NULL)
        (void)DeleteObject(W.font);
    if (W.bold != NULL)
        (void)DeleteObject(W.bold);
}

static int key_done(MSG *m)
{
    volatile int r = 0;
    oan_soft s __attribute__((cleanup(oan_soft_end)));
    if (oan_soft_begin(&s, &broken) && oan_guard_mark(&s.g) == 0)
        r = IsDialogMessageW(W.h, m) != 0;
    return r;
}

static HWND open_it(HINSTANCE self)
{
    WNDCLASSEXW c;
    HWND h;
    wchar_t *title = oan_wide(T(adapters_sweatbox_title));
    memset(&c, 0, sizeof c);
    c.cbSize = sizeof c;
    c.lpfnWndProc = proc;
    c.hInstance = self;
    c.hCursor = LoadCursorW(NULL, (const wchar_t *)IDC_ARROW);
    c.hIcon = LoadIconW(NULL, (const wchar_t *)IDI_APPLICATION);
    c.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    c.lpszClassName = OSW_CLASS;
    (void)RegisterClassExW(&c); /* fails when it is there already */
    memset(&W, 0, sizeof W);
    W.help = calloc(HELP, sizeof *W.help);
    load_place();
    h = CreateWindowExW(WS_EX_APPWINDOW | WS_EX_CONTROLPARENT | (W.place.on_top ? WS_EX_TOPMOST : 0u), OSW_CLASS, title, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                        CW_USEDEFAULT, CW_USEDEFAULT, 800, 640, NULL, NULL, self, NULL);
    if (h == NULL)
        oan_log(TE(adapters_sweatbox_log_no_window), (unsigned)GetLastError());
    free(title);
    if (h == NULL)
        return NULL;
    go_there(h);
    osw_window(h);
    (void)ShowWindow(h, W.place.maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
    (void)SetForegroundWindow(h);
    if (W.place.on_top)
        on_top(h);
    oan_log(TE(adapters_sweatbox_log_opened));
    return h;
}

/* It may have closed itself already; or the client ends, or the adapter is off. */
static void close_it(HWND h)
{
    if (h != NULL && IsWindow(h)) {
        store_place(1);
        (void)DestroyWindow(h);
    }
    forget();
}

static void loop(HINSTANCE self)
{
    HWND volatile h = NULL;
    MSG m;
    {
        oan_soft s __attribute__((cleanup(oan_soft_end)));
        if (oan_soft_begin(&s, &broken) && oan_guard_mark(&s.g) == 0)
            h = open_it(self);
    }
    while (h != NULL && broken == 0 && oan_enabled() && GetMessageW(&m, NULL, 0, 0) > 0) {
        if (key_done(&m))
            continue;
        (void)TranslateMessage(&m);
        (void)DispatchMessageW(&m);
    }
    osw_window(NULL);
    {
        oan_soft s __attribute__((cleanup(oan_soft_end)));
        if (oan_soft_begin_always(&s, &broken) && oan_guard_mark(&s.g) == 0)
            close_it(h);
    }
    if (broken) { /* what W has is not to be trusted: the little memory stays */
        if (h != NULL)
            (void)DestroyWindow(h); /* otherwise it goes with the thread */
        oan_log(TE(adapters_sweatbox_log_fault));
    } else if (h != NULL) {
        oan_log(TE(adapters_sweatbox_log_closed));
    }
}

void osw_run(HINSTANCE self)
{
    HANDLE ctx = INVALID_HANDLE_VALUE;
    ULONG_PTR cookie;
    HMODULE ole;
    HRESULT(WINAPI * begin)(LPVOID, DWORD) = NULL;
    void(WINAPI * end)(void) = NULL;
    HRESULT com = E_FAIL;
    if (broken)
        return;
    own_dpi();
    cookie = newer_controls(self, &ctx);
    ole = LoadLibraryW(L"ole32.dll"); /* for the file dialog */
    if (ole != NULL) {
        FROM(begin, L"ole32.dll", "CoInitializeEx");
        FROM(end, L"ole32.dll", "CoUninitialize");
        if (begin != NULL)
            com = begin(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    }
    loop(self);
    if (SUCCEEDED(com) && end != NULL)
        end();
    if (cookie != 0)
        (void)DeactivateActCtx(0, cookie);
    if (ctx != INVALID_HANDLE_VALUE)
        ReleaseActCtx(ctx);
}
