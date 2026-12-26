/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "voicewin.h"

#include <commdlg.h>
#include <objbase.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "client.h"
#include "core/text.h"
#include "text/adapters.h"
#include "voicecore.h"

#define WM_CLOSE_NOW (WM_APP + 1)
#define SEEN_MS 50u               /* a level meter's pace */
#define UNSEEN_MS 250u
#define EDITS 2

#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02e0
#endif

static const wchar_t class_name[] = L"openfsd-voice";

typedef struct {
    COLORREF back, text, dim, good, warn, face, edge, field, on, heard, sends, on_text;
} palette;

static HWND volatile window;      /* for other threads: oan_voicewin_close */

/* Everything below belongs to the window's thread. */
static struct {
    HWND h, edit[EDITS];
    WNDPROC edit_proc[EDITS];
    int dark, dpi, shown;
    palette c;
    HFONT font[VV_FONTS];
    HBRUSH field;
    HDC measure;
    vv_metrics m;
    vv_state v;
    vlist l;
    vv_item it[VV_ITEMS];
    size_t n;
    int content;                  /* the items' height */
    int width, height;            /* of the client area */
    int scroll;
    int focus_id, focus_index, cue;   /* the keyboard's place; cue: it was used last, so it is shown */
    int over_id, over_index;      /* the mouse */
    int down_id, down_index;      /* a button is pressed on it */
    int holding;                  /* the button to talk: 0, or the VK_ code that holds it */
    int busy;                     /* a file dialog is open */
    UINT pace;
    int placing;                  /* our own SetWindowPos: not the user's */
} W;

/* ---- what older Windows does not have ------------------------------------ */

static void *user32(const char *name)
{
    FARPROC f = GetProcAddress(GetModuleHandleW(L"user32.dll"), name);
    void *p;
    memcpy(&p, &f, sizeof p);
    return p;
}

static int window_dpi(HWND h)
{
    UINT(WINAPI * get)(HWND) = NULL;
    void *p = user32("GetDpiForWindow");
    HDC dc;
    int d;
    memcpy(&get, &p, sizeof get);
    if (get != NULL && (d = (int)get(h)) > 0)
        return d;
    dc = GetDC(NULL);
    d = GetDeviceCaps(dc, LOGPIXELSY);
    (void)ReleaseDC(NULL, dc);
    return d > 0 ? d : 96;
}

/* The size of a window for this client area; with the scroll bar's room when there is one. */
static void frame(RECT *r)
{
    BOOL(WINAPI * adjust)(RECT *, DWORD, BOOL, DWORD, UINT) = NULL;
    void *p = user32("AdjustWindowRectExForDpi");
    DWORD style = (DWORD)GetWindowLongPtrW(W.h, GWL_STYLE) & ~(DWORD)(WS_VSCROLL | WS_MINIMIZE), ex = (DWORD)GetWindowLongPtrW(W.h, GWL_EXSTYLE);
    memcpy(&adjust, &p, sizeof adjust);
    if (adjust == NULL || !adjust(r, style, FALSE, ex, (UINT)W.dpi))
        (void)AdjustWindowRectEx(r, style, FALSE, ex);
}

static int scroll_width(void)
{
    int(WINAPI * get)(int, UINT) = NULL;
    void *p = user32("GetSystemMetricsForDpi");
    memcpy(&get, &p, sizeof get);
    return get != NULL ? get(SM_CXVSCROLL, (UINT)W.dpi) : GetSystemMetrics(SM_CXVSCROLL);
}

/* ---- fonts and colours --------------------------------------------------- */

static size_t wide(const char *s, wchar_t *out, size_t cap)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)cap);
    if (n <= 0) {
        out[0] = L'\0';
        return 0;
    }
    return (size_t)n - 1u;
}

static int text_width(void *ud, int font, const char *text)
{
    wchar_t t[256];
    SIZE s;
    size_t n = wide(text, t, 256);
    (void)ud;
    (void)SelectObject(W.measure, W.font[font]);
    return n > 0 && GetTextExtentPoint32W(W.measure, t, (int)n, &s) ? (int)s.cx : 0;
}

static void make_fonts(void)
{
    NONCLIENTMETRICSW nc;
    LOGFONTW f;
    int i, system = window_dpi(NULL), size;
    memset(&nc, 0, sizeof nc);
    nc.cbSize = sizeof nc;
    if (!SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof nc, &nc, 0)) {
        nc.cbSize = sizeof nc - sizeof nc.iPaddedBorderWidth;
        (void)SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, nc.cbSize, &nc, 0);
    }
    /* It is in the pixels of this thread's view of the system; 9 points when it says nothing useful. */
    size = nc.lfMessageFont.lfHeight < 0 ? MulDiv(-nc.lfMessageFont.lfHeight, 96, system) : 12;
    if (size < 10 || size > 40)
        size = 12;
    for (i = 0; i < VV_FONTS; i++) {
        TEXTMETRICW tm;
        f = nc.lfMessageFont;
        if (f.lfFaceName[0] == L'\0')
            memcpy(f.lfFaceName, L"Segoe UI", sizeof L"Segoe UI");
        f.lfHeight = -MulDiv(i == VV_SMALL ? size - 1 : size, W.dpi, 96);
        f.lfWidth = 0;
        f.lfWeight = i == VV_BOLD ? FW_SEMIBOLD : FW_NORMAL;
        if (W.font[i] != NULL)
            (void)DeleteObject(W.font[i]);
        W.font[i] = CreateFontIndirectW(&f);
        (void)SelectObject(W.measure, W.font[i]);
        W.m.height[i] = GetTextMetricsW(W.measure, &tm) ? (int)tm.tmHeight : -f.lfHeight * 5 / 4;
    }
    (void)SelectObject(W.measure, GetStockObject(SYSTEM_FONT));
    W.m.dpi = W.dpi;
    W.m.width = text_width;
}

static COLORREF between(COLORREF a, COLORREF b, int percent)
{
    return RGB(GetRValue(a) + (GetRValue(b) - GetRValue(a)) * percent / 100, GetGValue(a) + (GetGValue(b) - GetGValue(a)) * percent / 100,
               GetBValue(a) + (GetBValue(b) - GetBValue(a)) * percent / 100);
}

static void make_colours(void)
{
    HIGHCONTRASTW hc;
    palette *c = &W.c;
    memset(&hc, 0, sizeof hc);
    hc.cbSize = sizeof hc;
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof hc, &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON)) {
        c->back = c->face = c->field = GetSysColor(COLOR_WINDOW);
        c->text = c->dim = c->good = c->warn = c->edge = GetSysColor(COLOR_WINDOWTEXT);
        c->on = c->heard = c->sends = GetSysColor(COLOR_HIGHLIGHT);
        c->on_text = GetSysColor(COLOR_HIGHLIGHTTEXT);
    } else if (W.dark) {
        c->back = RGB(45, 48, 52);
        c->text = RGB(232, 232, 232);
        c->dim = RGB(170, 175, 180);
        c->good = RGB(110, 210, 120);
        c->warn = RGB(242, 182, 84);
        c->face = RGB(66, 70, 76);
        c->edge = RGB(98, 103, 111);
        c->field = RGB(30, 32, 35);
        c->on = RGB(40, 95, 150);
        c->heard = RGB(26, 128, 56);
        c->sends = RGB(190, 72, 14);
        c->on_text = RGB(255, 255, 255);
    } else {
        c->back = GetSysColor(COLOR_BTNFACE);
        c->text = GetSysColor(COLOR_BTNTEXT);
        c->dim = between(c->back, c->text, 65);
        c->good = RGB(0, 105, 28);
        c->warn = RGB(155, 60, 0);
        c->face = between(c->back, RGB(255, 255, 255), 45);
        c->edge = between(c->back, c->text, 35);
        c->field = GetSysColor(COLOR_WINDOW);
        c->on = RGB(40, 95, 150);
        c->heard = RGB(26, 128, 56);
        c->sends = RGB(190, 72, 14);
        c->on_text = RGB(255, 255, 255);
    }
    if (W.field != NULL)
        (void)DeleteObject(W.field);
    W.field = CreateSolidBrush(c->field);
}

/* ---- layout -------------------------------------------------------------- */

static int edit_of(int id) { return id == VV_ADD_KHZ ? 0 : id == VV_ATIS_KHZ ? 1 : -1; }

static void touch(const vv_item *i)
{
    RECT r;
    int edge = MulDiv(2, W.dpi, 96);
    r.left = i->x - edge;
    r.top = i->y - W.scroll - edge;
    r.right = i->x + i->w + edge;
    r.bottom = i->y - W.scroll + i->h + edge;
    (void)InvalidateRect(W.h, &r, FALSE);
}

static void touch_id(int id, int index)
{
    int i = vv_at(W.it, W.n, id, index);
    if (i >= 0)
        touch(&W.it[i]);
}

/* The fields to type in are Windows' own: where the items say. */
static void place_edits(void)
{
    int e, i;
    for (e = 0; e < EDITS; e++) {
        const vv_item *f = NULL;
        RECT now, want;
        int pad = MulDiv(4, W.dpi, 96);
        for (i = 0; i < (int)W.n; i++)
            if (W.it[i].kind == VV_EDIT && edit_of(W.it[i].id) == e)
                f = &W.it[i];
        if (f == NULL) {
            if (GetFocus() == W.edit[e])
                (void)SetFocus(W.h);
            (void)ShowWindow(W.edit[e], SW_HIDE);
            continue;
        }
        want.left = f->x + pad;
        want.top = f->y - W.scroll + (f->h - W.m.height[VV_NORMAL]) / 2;
        want.right = f->x + f->w - pad;
        want.bottom = want.top + W.m.height[VV_NORMAL];
        (void)GetWindowRect(W.edit[e], &now);
        (void)MapWindowPoints(NULL, W.h, (POINT *)&now, 2);
        if (!EqualRect(&now, &want))
            (void)MoveWindow(W.edit[e], want.left, want.top, want.right - want.left, want.bottom - want.top, TRUE);
        if (IsWindowEnabled(W.edit[e]) != !f->disabled) {
            if (f->disabled && GetFocus() == W.edit[e])
                (void)SetFocus(W.h);
            (void)EnableWindow(W.edit[e], !f->disabled);
        }
        (void)ShowWindow(W.edit[e], SW_SHOWNA);
    }
}

static void work_area(RECT *r)
{
    MONITORINFO mi;
    memset(&mi, 0, sizeof mi);
    mi.cbSize = sizeof mi;
    if (GetMonitorInfoW(MonitorFromWindow(W.h, MONITOR_DEFAULTTONEAREST), &mi))
        *r = mi.rcWork;
    else
        (void)SystemParametersInfoW(SPI_GETWORKAREA, 0, r, 0);
}

/* The window is as high as what it shows, and scrolls when the screen is not. */
static int window_height(void)
{
    RECT r, screen;
    r.left = r.top = 0;
    r.right = W.width > 0 ? W.width : 100;
    r.bottom = W.content;
    frame(&r);
    work_area(&screen);
    return r.bottom - r.top < screen.bottom - screen.top ? r.bottom - r.top : screen.bottom - screen.top;
}

static void scrollbar(void)
{
    SCROLLINFO si;
    memset(&si, 0, sizeof si);
    si.cbSize = sizeof si;
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMax = W.content - 1;
    si.nPage = (UINT)(W.height > 0 ? W.height : 0);
    si.nPos = W.scroll;
    (void)SetScrollInfo(W.h, SB_VERT, &si, TRUE);
}

static void scroll_to(int y)
{
    if (y > W.content - W.height)
        y = W.content - W.height;
    if (y < 0)
        y = 0;
    if (y == W.scroll)
        return;
    W.scroll = y;
    scrollbar();
    place_edits();
    (void)InvalidateRect(W.h, NULL, FALSE);
}

static void fit(void)
{
    RECT now, screen;
    int h;
    if (!W.shown || IsIconic(W.h))
        return;
    h = window_height();
    (void)GetWindowRect(W.h, &now);
    work_area(&screen);
    if (now.bottom - now.top != h) {
        int y = now.top;
        if (y + h > screen.bottom) /* it grows upwards when there is no room below */
            y = screen.bottom - h > screen.top ? screen.bottom - h : screen.top;
        W.placing++;
        (void)SetWindowPos(W.h, NULL, now.left, y, now.right - now.left, h, SWP_NOZORDER | SWP_NOACTIVATE);
        W.placing--;
    }
    scrollbar();
    scroll_to(W.scroll);
}

/* Everything anew from how things stand; only what looks different is painted. */
static void refresh(int all)
{
    static vv_item fresh[VV_ITEMS];
    static vv_state v;
    static vlist l;
    size_t n, i;
    int height, condition = oan_voice_condition(), atis;
    char *atis_was = NULL, atis_text[16] = "";
    if (condition != VOICE_RUNS)
        vc_over();
    vc_look(&v, &l);
    if (condition != VOICE_RUNS) {
        v.broken = 1;
        (void)snprintf(v.text, sizeof v.text, "%s", condition == VOICE_BROKEN ? "" : oan_refusal());
    }
    (void)snprintf(v.key, sizeof v.key, "%s", oan_voice_keys());
    v.top = W.v.top;
    v.hint = W.cue ? W.focus_id : W.over_id;
    if (!all && memcmp(&v, &W.v, sizeof v) == 0 && memcmp(&l, &W.l, sizeof l) == 0)
        return;
    W.v = v;
    W.l = l;
    n = vv_build(&v, &l, &W.m, W.width, fresh, VV_ITEMS, &height);
    for (i = 0; i < n && !all; i++)
        if (i >= W.n || memcmp(&fresh[i], &W.it[i], sizeof fresh[i]) != 0) {
            touch(&fresh[i]);
            if (i < W.n)
                touch(&W.it[i]);
        }
    for (; i < W.n && !all; i++)
        touch(&W.it[i]);
    if (all)
        (void)InvalidateRect(W.h, NULL, FALSE);
    atis = vv_at(W.it, W.n, VV_ATIS_KHZ, 0);
    if (atis >= 0) {
        memcpy(atis_text, W.it[atis].text, sizeof atis_text - 1u);
        atis_was = atis_text;
    }
    memcpy(W.it, fresh, n * sizeof fresh[0]);
    W.n = n;
    atis = vv_at(W.it, W.n, VV_ATIS_KHZ, 0);
    if (atis >= 0 && (atis_was == NULL || strcmp(atis_was, W.it[atis].text) != 0)) { /* it was set, not typed */
        wchar_t t[32];
        (void)wide(W.it[atis].text, t, 32);
        (void)SetWindowTextW(W.edit[1], t);
    }
    if (W.content != height) {
        W.content = height;
        fit();
    }
    place_edits();
}

/* ---- painting ------------------------------------------------------------ */

static void fill(HDC dc, int x, int y, int w, int h, COLORREF c)
{
    RECT r;
    r.left = x;
    r.top = y;
    r.right = x + w;
    r.bottom = y + h;
    (void)SetBkColor(dc, c);
    (void)ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &r, L"", 0, NULL);
}

static void box(HDC dc, int x, int y, int w, int h, int line, COLORREF c)
{
    fill(dc, x, y, w, line, c);
    fill(dc, x, y + h - line, w, line, c);
    fill(dc, x, y, line, h, c);
    fill(dc, x + w - line, y, line, h, c);
}

static void paint_item(HDC dc, const vv_item *i)
{
    const palette *c = &W.c;
    int y = i->y - W.scroll, thin = W.dpi >= 192 ? W.dpi / 96 : 1;
    COLORREF text = i->colour == VV_DIM ? c->dim : i->colour == VV_GOOD ? c->good : i->colour == VV_WARN ? c->warn : c->text;
    int focus = W.cue && i->id != VV_NONE && i->id == W.focus_id && i->index == W.focus_index && GetForegroundWindow() == W.h;
    switch (i->kind) {
    case VV_RULE: fill(dc, i->x, y, i->w, i->h, c->edge); return;
    case VV_METER: {
        int full = i->w - 2 * thin, w = full * i->value / 1000;
        box(dc, i->x, y, i->w, i->h, thin, c->edge);
        fill(dc, i->x + thin, y + thin, w, i->h - 2 * thin, i->value > 960 ? c->warn : c->good);
        fill(dc, i->x + thin + w, y + thin, full - w, i->h - 2 * thin, c->field);
        return;
    }
    case VV_EDIT:
        fill(dc, i->x, y, i->w, i->h, c->field);
        box(dc, i->x, y, i->w, i->h, thin, c->edge);
        return; /* the field itself paints the text */
    case VV_BUTTON: {
        COLORREF face = i->look == VV_ON ? c->on : i->look == VV_HEARD ? c->heard : i->look == VV_SENDS ? c->sends : c->face;
        int here = !i->disabled && i->id == W.over_id && i->index == W.over_index;
        text = i->disabled ? between(c->back, c->text, 45) : i->look != VV_PLAIN ? c->on_text : c->text;
        if (here && c->back != c->face)
            face = between(face, i->id == W.down_id && i->index == W.down_index ? RGB(0, 0, 0) : c->on_text, 12);
        fill(dc, i->x, y, i->w, i->h, face);
        box(dc, i->x, y, i->w, i->h, thin, c->edge);
        break;
    }
    default: break;
    }
    if (i->text[0] != '\0') {
        wchar_t t[256];
        RECT r;
        size_t n = wide(i->text, t, 256);
        r.left = i->x;
        r.top = y;
        r.right = i->x + i->w;
        r.bottom = y + i->h;
        (void)SelectObject(dc, W.font[i->font]);
        (void)SetTextColor(dc, text);
        (void)SetBkMode(dc, TRANSPARENT);
        (void)DrawTextW(dc, t, (int)n, &r, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_NOCLIP | (i->centred ? DT_CENTER : DT_LEFT));
    }
    if (focus) {
        int two = MulDiv(2, W.dpi, 96);
        box(dc, i->x - two, y - two, i->w + 2 * two, i->h + 2 * two, two, c->text);
    }
}

static void paint(HDC dc, const RECT *clip)
{
    size_t i;
    fill(dc, clip->left, clip->top, clip->right - clip->left, clip->bottom - clip->top, W.c.back);
    for (i = 0; i < W.n; i++)
        if (W.it[i].y - W.scroll < clip->bottom + 4 && W.it[i].y + W.it[i].h - W.scroll > clip->top - 4)
            paint_item(dc, &W.it[i]);
}

static void on_paint(void)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(W.h, &ps), mem;
    HBITMAP bmp;
    int w = ps.rcPaint.right - ps.rcPaint.left, h = ps.rcPaint.bottom - ps.rcPaint.top;
    if (dc != NULL && w > 0 && h > 0) {
        mem = CreateCompatibleDC(dc);
        bmp = CreateCompatibleBitmap(dc, w, h);
        if (mem != NULL && bmp != NULL) {
            HGDIOBJ old = SelectObject(mem, bmp), font = GetCurrentObject(mem, OBJ_FONT);
            (void)SetViewportOrgEx(mem, -ps.rcPaint.left, -ps.rcPaint.top, NULL);
            paint(mem, &ps.rcPaint);
            (void)BitBlt(dc, ps.rcPaint.left, ps.rcPaint.top, w, h, mem, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
            (void)SelectObject(mem, font);
            (void)SelectObject(mem, old);
        }
        if (bmp != NULL)
            (void)DeleteObject(bmp);
        if (mem != NULL)
            (void)DeleteDC(mem);
    }
    (void)EndPaint(W.h, &ps);
}

/* ---- the place ----------------------------------------------------------- */

static void keep_place(void)
{
    vv_place p;
    RECT r;
    vc_place(&p);
    if (!W.shown || W.placing)
        return;
    p.small = IsIconic(W.h) != 0;
    p.top = W.v.top;
    if (!p.small && GetWindowRect(W.h, &r)) {
        p.known = 1;
        p.x = r.left;
        p.y = r.top;
        p.w = MulDiv(W.width, 96, W.dpi);
    }
    vc_set_place(&p);
}

static void set_top(int top)
{
    W.v.top = top; /* refresh() takes it from here */
    (void)SetWindowPos(W.h, top ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

/* For the first time: where it was, or at the lower right beside the client. Never takes the focus. */
static void show(void)
{
    vv_place p;
    RECT r, screen, frame_of;
    MONITORINFO mi;
    HMONITOR m = NULL;
    int w, h, min = vv_min_width(&W.m);
    vc_place(&p);
    r.left = p.x;
    r.top = p.y;
    r.right = p.x + 200;
    r.bottom = p.y + 40; /* what one takes hold of has to be on a screen */
    if (p.known)
        m = MonitorFromRect(&r, MONITOR_DEFAULTTONULL);
    p.known = m != NULL;
    if (m == NULL) {
        HWND front = GetForegroundWindow();
        DWORD pid = 0;
        (void)GetWindowThreadProcessId(front, &pid);
        m = MonitorFromWindow(pid == GetCurrentProcessId() ? front : NULL, MONITOR_DEFAULTTOPRIMARY);
    }
    memset(&mi, 0, sizeof mi);
    mi.cbSize = sizeof mi;
    if (!GetMonitorInfoW(m, &mi))
        return;
    screen = mi.rcWork;
    W.placing++;
    /* there first, for the scaling of that screen (WM_DPICHANGED) */
    (void)SetWindowPos(W.h, NULL, p.known ? p.x : screen.left + 50, p.known ? p.y : screen.top + 50, 0, 0,
                       SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (window_dpi(W.h) != W.dpi) {
        W.dpi = window_dpi(W.h);
        make_fonts();
    }
    min = vv_min_width(&W.m);
    w = p.known ? MulDiv(p.w, W.dpi, 96) : min + MulDiv(40, W.dpi, 96);
    if (w < min)
        w = min;
    if (w > screen.right - screen.left)
        w = screen.right - screen.left;
    W.width = w;
    W.shown = 1;
    refresh(1);
    memset(&frame_of, 0, sizeof frame_of);
    frame_of.right = w;
    frame_of.bottom = W.content;
    frame(&frame_of);
    w = frame_of.right - frame_of.left;
    h = window_height();
    if (!p.known) {
        p.x = screen.right - w - MulDiv(24, W.dpi, 96);
        p.y = screen.bottom - h - MulDiv(24, W.dpi, 96);
        if (p.y < screen.top)
            p.y = screen.top;
        p.top = 1; /* the first click on the client would hide it otherwise; whoever switches it off keeps it off */
    }
    (void)SetWindowPos(W.h, NULL, p.x, p.y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    set_top(p.top);
    (void)ShowWindow(W.h, p.small ? SW_SHOWMINNOACTIVE : SW_SHOWNOACTIVATE);
    W.placing--;
    refresh(1);
    fit();
}

/* ---- what the user does -------------------------------------------------- */

static void hold(int key)
{
    if ((W.holding != 0) == (key != 0))
        return;
    W.holding = key;
    if (oan_voice_condition() != VOICE_RUNS)
        vc_over();
    vc_talk(key != 0);
    refresh(0);
}

static void choose_recording(void)
{
    static wchar_t file[520];     /* large, and one dialog at a time */
    wchar_t filter[128] = L"", title[128];
    char was[520], t[256];
    OPENFILENAMEW o;
    size_t n;
    if (W.busy)
        return;
    W.busy = 1;
    vc_atis_path(was, sizeof was);
    (void)wide(was, file, 520);
    if (GetFileAttributesW(file) == INVALID_FILE_ATTRIBUTES)
        file[0] = L'\0';
    (void)text_snprintf(t, sizeof t, T(adapters_voice_atis_recordings), "*.wav");
    n = wide(t, filter, 128 - 8); /* two strings, and an empty one at the end */
    memcpy(filter + n + 1u, L"*.wav\0", sizeof L"*.wav\0");
    (void)wide(T(adapters_voice_atis_choose_title), title, 128);
    memset(&o, 0, sizeof o);
    o.lStructSize = sizeof o;
    o.hwndOwner = W.h;
    o.lpstrFilter = filter;
    o.lpstrFile = file;
    o.nMaxFile = 520;
    o.lpstrTitle = title;
    /* the client's own files are relative to the current directory: it stays */
    o.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
    if (GetOpenFileNameW(&o) && oan_voice_condition() == VOICE_RUNS) {
        HCURSOR arrow = SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_WAIT));
        oan_voice_recording(file);
        (void)SetCursor(arrow);
    }
    W.busy = 0;
}

static void edit_text(int e, char *out, size_t cap)
{
    wchar_t t[32];
    size_t i;
    int n = GetWindowTextW(W.edit[e], t, 32);
    for (i = 0; i < (size_t)n && i + 1u < cap; i++)
        out[i] = t[i] < 0x7f ? (char)t[i] : '?';
    out[i] = '\0';
}

static void press(int id, int index)
{
    char t[32];
    switch (id) {
    case VV_NONE:
    case VV_TALK: return; /* held, not pressed: hold() */
    case VV_TOP:
        set_top(!W.v.top);
        keep_place();
        refresh(1);
        return;
    case VV_ADD_KHZ:
    case VV_ADD:
        edit_text(0, t, sizeof t);
        if (vc_add(t))
            (void)SetWindowTextW(W.edit[0], L"");
        break;
    case VV_ATIS_FILE: choose_recording(); break;
    case VV_ATIS_KHZ:
    case VV_ATIS_RUN:
        edit_text(1, t, sizeof t);
        vc_atis_run(t);
        break;
    default: vc_press(id, index); break;
    }
    refresh(0);
}

static void focus(int i)
{
    int e;
    if (i < 0 || (size_t)i >= W.n)
        return;
    touch_id(W.focus_id, W.focus_index);
    W.focus_id = W.it[i].id;
    W.focus_index = W.it[i].index;
    e = edit_of(W.focus_id);
    (void)SetFocus(e >= 0 ? W.edit[e] : W.h);
    if (e >= 0)
        (void)SendMessageW(W.edit[e], EM_SETSEL, 0, -1);
    if (W.it[i].y < W.scroll + MulDiv(8, W.dpi, 96))
        scroll_to(W.it[i].y - MulDiv(8, W.dpi, 96));
    else if (W.it[i].y + W.it[i].h > W.scroll + W.height - MulDiv(8, W.dpi, 96))
        scroll_to(W.it[i].y + W.it[i].h - W.height + MulDiv(8, W.dpi, 96));
    touch(&W.it[i]);
    refresh(0);
}

/* 1: taken. again: the key is held down and repeats. */
static int key(WPARAM k, int again, int in_edit)
{
    int now = vv_at(W.it, W.n, W.focus_id, W.focus_index), to = -1;
    if (GetKeyState(VK_CONTROL) < 0 || GetKeyState(VK_MENU) < 0)
        return 0;
    switch (k) {
    case VK_TAB: to = vv_next(W.it, W.n, now, GetKeyState(VK_SHIFT) < 0); break;
    case VK_UP: to = vv_beside(W.it, W.n, now, 0, -1); break;
    case VK_DOWN: to = vv_beside(W.it, W.n, now, 0, 1); break;
    case VK_LEFT:
    case VK_RIGHT:
        if (in_edit)
            return 0;
        to = vv_beside(W.it, W.n, now, k == VK_LEFT ? -1 : 1, 0);
        break;
    case VK_ESCAPE:
        if (!in_edit)
            return 0;
        (void)SetFocus(W.h);
        return 1;
    case VK_SPACE:
        if (in_edit)
            return 0;
        /* fall through */
    case VK_RETURN:
        W.cue = 1;
        if (now < 0 || W.it[now].disabled)
            return 1;
        if (W.focus_id == VV_TALK && k == VK_SPACE)
            hold(VK_SPACE);
        else if (!again || W.focus_id == VV_SOFTER || W.focus_id == VV_LOUDER)
            press(W.focus_id, W.focus_index);
        return 1;
    default: return 0;
    }
    W.cue = 1;
    focus(to);
    refresh(0);
    return 1;
}

static void mouse_over(int x, int y)
{
    int i = x < 0 ? -1 : vv_hit(W.it, W.n, x, y + W.scroll), id = i >= 0 ? W.it[i].id : VV_NONE, index = i >= 0 ? W.it[i].index : 0;
    if (id == W.over_id && index == W.over_index)
        return;
    touch_id(W.over_id, W.over_index);
    W.over_id = id;
    W.over_index = index;
    touch_id(id, index);
    if (x >= 0) {
        TRACKMOUSEEVENT t;
        memset(&t, 0, sizeof t);
        t.cbSize = sizeof t;
        t.dwFlags = TME_LEAVE;
        t.hwndTrack = W.h;
        (void)TrackMouseEvent(&t);
        if (id != VV_NONE)
            W.cue = 0;
    }
    refresh(0);
}

static LRESULT CALLBACK edit_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    volatile int taken = 0;
    int e = h == W.edit[1];
    VOICE_TRY {
        if (m == WM_KEYDOWN) {
            taken = key(w, (l & 0x40000000) != 0, 1);
        } else if (m == WM_CHAR && (w == VK_TAB || w == VK_RETURN || w == VK_ESCAPE)) {
            taken = 1; /* or it beeps */
        } else if (m == WM_SETFOCUS) {
            W.focus_id = e == 0 ? VV_ADD_KHZ : VV_ATIS_KHZ;
            W.focus_index = 0;
        }
    } VOICE_END;
    return taken ? 0 : CallWindowProcW(W.edit_proc[e], h, m, w, l);
}

/* ---- the window ---------------------------------------------------------- */

static void create(HWND h)
{
    int e;
    W.h = h;
    W.dpi = window_dpi(h);
    W.measure = CreateCompatibleDC(NULL);
    make_colours();
    make_fonts();
    for (e = 0; e < EDITS; e++) {
        W.edit[e] = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 10, 10, h, (HMENU)(INT_PTR)(100 + e),
                                    (HINSTANCE)GetWindowLongPtrW(h, GWLP_HINSTANCE), NULL);
        if (W.edit[e] == NULL)
            continue;
        (void)SendMessageW(W.edit[e], EM_SETLIMITTEXT, 10, 0);
        (void)SendMessageW(W.edit[e], WM_SETFONT, (WPARAM)W.font[VV_NORMAL], FALSE);
        W.edit_proc[e] = (WNDPROC)SetWindowLongPtrW(W.edit[e], GWLP_WNDPROC, (LONG_PTR)edit_proc);
    }
    W.pace = UNSEEN_MS;
    (void)SetTimer(h, 1, W.pace, NULL);
}

static void rescale(int dpi)
{
    int e;
    W.dpi = dpi;
    make_fonts();
    for (e = 0; e < EDITS; e++)
        (void)SendMessageW(W.edit[e], WM_SETFONT, (WPARAM)W.font[VV_NORMAL], TRUE);
}

static void tick(void)
{
    UINT pace;
    oan_voice_tick();
    if (oan_voice_condition() == VOICE_ENDS) {
        (void)DestroyWindow(W.h);
        return;
    }
    /* Whatever became of the message that says so: nobody talks without holding the button. */
    if (W.holding != 0) {
        int vk = W.holding == VK_LBUTTON && GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : W.holding;
        if (GetAsyncKeyState(vk) >= 0)
            hold(0);
    }
    if (!W.shown) {
        vv_state v;
        static vlist l;
        if (oan_voice_condition() == VOICE_RUNS) {
            vc_look(&v, &l);
            if (vv_wanted(&v, 0))
                show();
        }
    } else if (!IsIconic(W.h)) {
        refresh(0);
    }
    pace = W.shown && !IsIconic(W.h) ? SEEN_MS : UNSEEN_MS;
    if (pace != W.pace) {
        W.pace = pace;
        (void)SetTimer(W.h, 1, pace, NULL);
    }
}

/* 1: handled, with *r. */
static int handle(HWND h, UINT m, WPARAM w, LPARAM l, volatile LRESULT *r)
{
    int x = (short)LOWORD(l), y = (short)HIWORD(l), i;
    if (m == WM_CREATE) {
        create(h);
        return 1;
    }
    if (W.h == NULL)
        return 0;
    switch (m) {
    case WM_TIMER: tick(); return 1;
    case WM_CLOSE_NOW:
        oan_voice_tick(); /* what is not saved yet */
        (void)DestroyWindow(h);
        return 1;
    case WM_CLOSE: (void)ShowWindow(h, SW_MINIMIZE); return 1; /* it goes with the client; the taskbar has it */
    case WM_DESTROY:
        hold(0);
        (void)KillTimer(h, 1);
        window = NULL;
        PostQuitMessage(0);
        return 1;
    case WM_ERASEBKGND: *r = 1; return 1;
    case WM_PAINT: on_paint(); return 1;
    case WM_PRINTCLIENT: {
        RECT all;
        (void)GetClientRect(h, &all);
        paint((HDC)w, &all);
        return 1;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: /* a disabled one */
        (void)SetTextColor((HDC)w, m == WM_CTLCOLOREDIT ? W.c.text : W.c.dim);
        (void)SetBkColor((HDC)w, W.c.field);
        *r = (LRESULT)W.field;
        return 1;
    case WM_SYSCOLORCHANGE:
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
        make_colours();
        rescale(W.dpi);
        refresh(1);
        return 0;
    case WM_DPICHANGED: {
        const RECT *want = (const RECT *)l;
        rescale(LOWORD(w));
        W.placing++;
        (void)SetWindowPos(h, NULL, want->left, want->top, want->right - want->left, want->bottom - want->top, SWP_NOZORDER | SWP_NOACTIVATE);
        W.placing--;
        refresh(1);
        fit();
        keep_place();
        return 1;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mm = (MINMAXINFO *)l;
        RECT f;
        if (!W.shown || IsIconic(h))
            return 0;
        memset(&f, 0, sizeof f);
        f.right = vv_min_width(&W.m);
        f.bottom = 10;
        frame(&f);
        mm->ptMinTrackSize.x = f.right - f.left + (W.content > W.height ? scroll_width() : 0);
        mm->ptMinTrackSize.y = mm->ptMaxTrackSize.y = window_height();
        return 1;
    }
    case WM_SIZE:
        if (w == SIZE_MINIMIZED) {
            hold(0);
        } else if (W.shown) {
            W.width = LOWORD(l);
            W.height = HIWORD(l);
            refresh(1);
            scrollbar();
            scroll_to(W.scroll);
        }
        keep_place();
        return 1;
    case WM_EXITSIZEMOVE:
        fit();
        keep_place();
        return 1;
    case WM_VSCROLL: {
        SCROLLINFO si;
        memset(&si, 0, sizeof si);
        si.cbSize = sizeof si;
        si.fMask = SIF_TRACKPOS;
        (void)GetScrollInfo(h, SB_VERT, &si);
        i = LOWORD(w);
        scroll_to(i == SB_LINEUP     ? W.scroll - MulDiv(30, W.dpi, 96)
                  : i == SB_LINEDOWN ? W.scroll + MulDiv(30, W.dpi, 96)
                  : i == SB_PAGEUP   ? W.scroll - W.height
                  : i == SB_PAGEDOWN ? W.scroll + W.height
                  : i == SB_THUMBTRACK || i == SB_THUMBPOSITION ? si.nTrackPos
                                                                : W.scroll);
        return 1;
    }
    case WM_MOUSEWHEEL: scroll_to(W.scroll - (short)HIWORD(w) * MulDiv(60, W.dpi, 96) / WHEEL_DELTA); return 1;
    case WM_MOUSEACTIVATE: {
        POINT p;
        DWORD at = GetMessagePos();
        p.x = (short)LOWORD(at);
        p.y = (short)HIWORD(at);
        (void)ScreenToClient(h, &p);
        i = LOWORD(l) == HTCLIENT ? vv_hit(W.it, W.n, p.x, p.y + W.scroll) : -1;
        if (i < 0 || W.it[i].kind != VV_BUTTON)
            return 0;
        /* A switch is thrown with the client in front as before: what the user types stays there. */
        (void)SetWindowPos(h, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        *r = MA_NOACTIVATE;
        return 1;
    }
    case WM_MOUSEMOVE: mouse_over(x, y); return 1;
    case WM_MOUSELEAVE: mouse_over(-1, -1); return 1;
    case WM_LBUTTONDOWN:
        mouse_over(x, y);
        i = vv_hit(W.it, W.n, x, y + W.scroll);
        W.cue = 0;
        if (i < 0 || W.it[i].disabled)
            return 1;
        touch_id(W.focus_id, W.focus_index);
        W.focus_id = W.it[i].id;
        W.focus_index = W.it[i].index;
        W.down_id = W.focus_id;
        W.down_index = W.focus_index;
        (void)SetCapture(h);
        if (W.down_id == VV_TALK)
            hold(VK_LBUTTON);
        touch_id(W.down_id, W.down_index);
        return 1;
    case WM_LBUTTONUP: {
        int id = W.down_id, index = W.down_index;
        W.down_id = VV_NONE;
        if (GetCapture() == h)
            (void)ReleaseCapture();
        hold(0);
        i = vv_hit(W.it, W.n, x, y + W.scroll);
        touch_id(id, index);
        if (i >= 0 && id != VV_NONE && W.it[i].id == id && W.it[i].index == index && !W.it[i].disabled)
            press(id, index);
        return 1;
    }
    case WM_CAPTURECHANGED:
    case WM_CANCELMODE:
        W.down_id = VV_NONE;
        if (W.holding == VK_LBUTTON)
            hold(0);
        return m == WM_CAPTURECHANGED;
    case WM_KEYDOWN: return key(w, (l & 0x40000000) != 0, 0);
    case WM_KEYUP:
        if (w == VK_SPACE)
            hold(0);
        return 1;
    case WM_KILLFOCUS:
        if (W.holding == VK_SPACE)
            hold(0);
        touch_id(W.focus_id, W.focus_index);
        return 1;
    case WM_SETFOCUS: touch_id(W.focus_id, W.focus_index); return 1;
    default: return 0;
    }
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    static int blank;
    volatile LRESULT r = 0;
    volatile int done = 0;
    VOICE_TRY {
        done = handle(h, m, w, l, &r);
    } VOICE_END;
    if (oan_voice_check() == 2) { /* what it shows is not true any more, and it cannot paint: the title says so */
        if (!blank) {
            wchar_t title[128];
            int e;
            blank = 1;
            for (e = 0; e < EDITS; e++)
                if (GetDlgItem(h, 100 + e) != NULL)
                    (void)ShowWindow(GetDlgItem(h, 100 + e), SW_HIDE);
            (void)wide(T(adapters_voice_title_broken), title, 128);
            (void)SetWindowTextW(h, title);
            (void)InvalidateRect(h, NULL, TRUE);
        }
        if (m == WM_ERASEBKGND) {
            RECT all;
            (void)GetClientRect(h, &all);
            (void)FillRect((HDC)w, &all, GetSysColorBrush(COLOR_BTNFACE));
            return 1;
        }
    }
    if (done)
        return r;
    if (m == WM_CLOSE_NOW || (m == WM_TIMER && oan_voice_condition() == VOICE_ENDS)) { /* our part does not run any more */
        window = NULL;
        (void)DestroyWindow(h);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

/* The client's own icon, so that the taskbar shows what this belongs to. */
static BOOL CALLBACK first_icon(HMODULE m, LPCWSTR type, LPWSTR name, LONG_PTR arg)
{
    (void)type;
    *(HICON *)arg = LoadIconW(m, name);
    return FALSE;
}

DWORD WINAPI oan_voicewin_thread(void *arg)
{
    HANDLE(WINAPI * aware)(HANDLE) = NULL;
    void *p = user32("SetThreadDpiAwarenessContext");
    HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE); /* for the file dialog */
    HMODULE self = NULL;
    wchar_t title[128];
    WNDCLASSEXW c;
    HWND h;
    MSG m;
    memcpy(&aware, &p, sizeof aware);
    if (aware != NULL && aware((HANDLE)(LONG_PTR)-4) == NULL) /* sharp on every screen, whatever the client can do */
        (void)aware((HANDLE)(LONG_PTR)-3);
    W.dark = arg != NULL;
    (void)GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             (LPCWSTR)(const void *)class_name, &self);
    memset(&c, 0, sizeof c);
    c.cbSize = sizeof c;
    c.lpfnWndProc = proc;
    c.hInstance = self;
    c.lpszClassName = class_name;
    c.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    (void)EnumResourceNamesW(NULL, (LPCWSTR)RT_GROUP_ICON, first_icon, (LONG_PTR)&c.hIcon);
    (void)RegisterClassExW(&c);
    (void)wide(T(adapters_voice_title), title, 128);
    h = CreateWindowExW(WS_EX_APPWINDOW, class_name, title,
                        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_THICKFRAME, CW_USEDEFAULT, CW_USEDEFAULT, 500, 400, NULL, NULL,
                        self, NULL);
    if (h == NULL) {
        oan_log(TE(adapters_voice_log_no_window), (unsigned)GetLastError());
        if (SUCCEEDED(com))
            CoUninitialize();
        return 1;
    }
    window = h;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        (void)TranslateMessage(&m);
        (void)DispatchMessageW(&m);
    }
    window = NULL;
    if (SUCCEEDED(com))
        CoUninitialize();
    return 0;
}

void oan_voicewin_close(void)
{
    HWND h = window;
    if (h != NULL)
        (void)PostMessageW(h, WM_CLOSE_NOW, 0, 0);
}
