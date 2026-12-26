/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Changes to the client's own windows (ui.h). A thread hook sees every
 * message after the client's window procedure has handled it: after
 * WM_INITDIALOG a dialog has its controls and the client's own set-up, and is
 * not visible yet. The hook has to be on a thread before its first dialog
 * opens, so the functions of user32 that every dialog comes from put it there. */
#include "ui.h"

#include <commctrl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "client.h"
#include "guard.h"
#include "hook.h"
#include "layout.h"
#include "ui_int.h"
#include "wire.h"

#include "core/text.h"
#include "text/adapters.h"

#define SETS 16u
#define TITLES 8u
#define LABEL_ID 0x6f00     /* ids of added labels: above what resource editors give out */
#define TEXT_MAX 512u

typedef struct {
    const oan_ui_dialog *d;
    size_t n;
} set;

static set sets[SETS];
static volatile LONG nsets;

typedef struct {
    wchar_t cls[128], begins[128], add[64];
} title;

static title titles[TITLES];
static volatile LONG ntitles;

static SRWLOCK lock = SRWLOCK_INIT;
static DWORD hooked_tls = TLS_OUT_OF_INDEXES;
static volatile LONG broken; /* a fault in here: no more changes, the adapter goes on */
static volatile LONG gates, gates_broken; /* dialogs that are gates; a fault while closing one */
static void *volatile open_gates[8];

/* ---- text ---------------------------------------------------------------- */

void oan_clean_wide(const char *in, wchar_t *out, size_t cap, size_t max_chars)
{
    char *b;
    wchar_t *w;
    size_t n = in != NULL ? strlen(in) + 1u : 1u;
    if (cap == 0)
        return;
    out[0] = L'\0';
    b = malloc(n);
    if (b == NULL)
        return;
    oan_clean_text(in, b, n, max_chars);
    w = oan_wide(b);
    if (w != NULL) {
        n = wcslen(w);
        if (n >= cap)
            n = cap - 1u;
        if (n > 0 && n < wcslen(w) && (w[n - 1u] & 0xfc00) == 0xd800)
            n--;
        memcpy(out, w, n * sizeof *w);
        out[n] = L'\0';
    }
    free(w);
    free(b);
}

/* ---- controls ------------------------------------------------------------ */

/* Does the window's text begin with s, '&' left out? */
static int text_begins(HWND h, const char *s)
{
    wchar_t have[TEXT_MAX], *want = oan_wide(s), *w;
    const wchar_t *p = have;
    int ok = want != NULL;
    have[0] = L'\0';
    (void)GetWindowTextW(h, have, TEXT_MAX);
    for (w = want; ok && *w != L'\0'; w++) {
        if (*w == L'&')
            continue;
        while (*p == L'&')
            p++;
        ok = *p == *w;
        p += ok;
    }
    free(want);
    return ok;
}

static int class_is(HWND h, const char *cls)
{
    char have[128];
    return GetClassNameA(h, have, sizeof have) > 0 && _stricmp(have, cls) == 0;
}

static int is_control(HWND h, const oan_ctl *c)
{
    return (c->cls == NULL || class_is(h, c->cls)) && (c->text == NULL || text_begins(h, c->text));
}

typedef struct {
    HWND found;
    int same_id, count;
} match;

/* The id of labels nobody refers to is -1, in 16 or in 32 bits. */
static int same_id(int a, int b)
{
    return a == b || ((a & 0xffff) == 0xffff && (b & 0xffff) == 0xffff);
}

/* Labels often share one id: then class and text have to tell them apart. */
static match find_control(HWND dialog, const oan_ctl *c)
{
    match m = {NULL, 0, 0};
    HWND h;
    for (h = GetWindow(dialog, GW_CHILD); h != NULL; h = GetWindow(h, GW_HWNDNEXT)) {
        if (!same_id(GetDlgCtrlID(h), c->id))
            continue;
        m.same_id++;
        if (!is_control(h, c))
            continue;
        m.found = h;
        m.count++;
    }
    return m;
}

HWND oan_ui_control(HWND dialog, const oan_ctl *c)
{
    match m = find_control(dialog, c);
    if (m.count == 1)
        return m.found;
    oan_log(m.count > 1     ? TE(adapters_window_log_control_twice)
            : m.same_id > 0 ? TE(adapters_window_log_control_other)
                            : TE(adapters_window_log_control_missing), c->id);
    return NULL;
}

/* ---- staying hidden ------------------------------------------------------ */

static const wchar_t old_proc[] = L"openfsd-adapter-proc";

static LRESULT call_old(WNDPROC old, HWND h, UINT m, WPARAM w, LPARAM l)
{
    return IsWindowUnicode(h) ? CallWindowProcW(old, h, m, w, l) : CallWindowProcA(old, h, m, w, l);
}

static WNDPROC get_proc(HWND h)
{
    HANDLE p = GetPropW(h, old_proc);
    WNDPROC f;
    memcpy(&f, &p, sizeof f);
    return f;
}

static int subclass(HWND h, WNDPROC to)
{
    LONG_PTR p, was;
    WNDPROC f;
    HANDLE keep;
    if (GetPropW(h, old_proc) != NULL)
        return 0;
    memcpy(&p, &to, sizeof p);
    /* the property first: a message may come between the two */
    was = IsWindowUnicode(h) ? GetWindowLongPtrW(h, GWLP_WNDPROC) : GetWindowLongPtrA(h, GWLP_WNDPROC);
    memcpy(&f, &was, sizeof f);
    memcpy(&keep, &f, sizeof keep);
    if (was == 0 || !SetPropW(h, old_proc, keep))
        return -1;
    if (IsWindowUnicode(h))
        (void)SetWindowLongPtrW(h, GWLP_WNDPROC, p);
    else
        (void)SetWindowLongPtrA(h, GWLP_WNDPROC, p);
    return 0;
}

static UINT hide_again; /* a message of our own */

static LRESULT CALLBACK hidden_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    WNDPROC old = get_proc(h);
    if (old == NULL)
        return DefWindowProcW(h, m, w, l);
    if (m == WM_WINDOWPOSCHANGING)
        ((WINDOWPOS *)l)->flags &= ~(UINT)SWP_SHOWWINDOW;
    if (m == WM_NCDESTROY)
        (void)RemovePropW(h, old_proc);
    /* While the dialog itself is not visible yet, a control is shown without
     * WM_WINDOWPOSCHANGING, and only after this message: hide it again then. */
    if (m == WM_SHOWWINDOW && w != 0)
        (void)PostMessageW(h, hide_again, 0, 0);
    if (m == hide_again && hide_again != 0) {
        (void)ShowWindow(h, SW_HIDE);
        return 0;
    }
    return call_old(old, h, m, w, l);
}

static void hide(HWND h)
{
    if (hide_again == 0)
        hide_again = RegisterWindowMessageW(L"openfsd-adapter-hide");
    (void)EnableWindow(h, FALSE);
    (void)ShowWindow(h, SW_HIDE);
    if (subclass(h, hidden_proc) != 0)
        oan_log(TE(adapters_window_log_control_may_return), GetDlgCtrlID(h));
}

/* ---- one dialog ---------------------------------------------------------- */

typedef struct {
    HWND h[OAN_BOXES];
    oan_box b[OAN_BOXES], was[OAN_BOXES];
    size_t n;
    int width, height;
} view;

static int is_frame(HWND h)
{
    return class_is(h, "Button") && (GetWindowLongW(h, GWL_STYLE) & BS_TYPEMASK) == BS_GROUPBOX;
}

static void add_box(view *v, HWND dialog, HWND h)
{
    RECT r;
    oan_box *b = &v->b[v->n];
    (void)GetWindowRect(h, &r);
    (void)MapWindowPoints(NULL, dialog, (POINT *)&r, 2);
    b->x = r.left;
    b->y = r.top;
    b->w = r.right - r.left;
    b->h = r.bottom - r.top;
    b->hidden = (GetWindowLongW(h, GWL_STYLE) & WS_VISIBLE) == 0;
    b->frame = is_frame(h);
    v->was[v->n] = *b;
    v->h[v->n++] = h;
}

static size_t index_of(const view *v, HWND h)
{
    size_t i;
    for (i = 0; i < v->n; i++)
        if (v->h[i] == h)
            return i;
    return v->n;
}

static HWND add_label(HWND dialog, const oan_ui_edit *e, int id, int x, int y, int w, int h)
{
    wchar_t *text = oan_wide(e->text != NULL ? e->text : "");
    HFONT font = (HFONT)SendMessageW(dialog, WM_GETFONT, 0, 0);
    HINSTANCE inst = (HINSTANCE)GetWindowLongPtrW(dialog, GWLP_HINSTANCE);
    HWND s = text == NULL ? NULL
                          : CreateWindowExW(WS_EX_NOPARENTNOTIFY, L"STATIC", text,
                                            WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS | SS_NOTIFY, x, y, w, h,
                                            dialog, (HMENU)(INT_PTR)id, inst, NULL);
    free(text);
    if (s == NULL)
        return NULL;
    (void)SendMessageW(s, WM_SETFONT, (WPARAM)font, FALSE);
    if (e->hint != NULL) {
        wchar_t *hint = oan_wide(e->hint);
        INITCOMMONCONTROLSEX ic = {sizeof ic, ICC_BAR_CLASSES};
        HWND tip;
        (void)InitCommonControlsEx(&ic);
        tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, NULL, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT,
                              CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, dialog, NULL, inst, NULL);
        if (tip != NULL && hint != NULL) {
            TTTOOLINFOW t;
            memset(&t, 0, sizeof t);
            t.cbSize = (UINT)(offsetof(TTTOOLINFOW, lpszText) + sizeof t.lpszText); /* what every version of the library takes */
            t.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
            t.hwnd = dialog;
            t.uId = (UINT_PTR)s;
            t.lpszText = hint; /* copied */
            (void)SendMessageW(tip, TTM_ADDTOOLW, 0, (LPARAM)&t);
        }
        free(hint);
    }
    return s;
}

static int line_height(HWND dialog)
{
    HDC dc = GetDC(dialog);
    HGDIOBJ font = (HGDIOBJ)SendMessageW(dialog, WM_GETFONT, 0, 0), old = NULL;
    TEXTMETRICW t;
    memset(&t, 0, sizeof t);
    if (font != NULL)
        old = SelectObject(dc, font);
    (void)GetTextMetricsW(dc, &t);
    if (old != NULL)
        (void)SelectObject(dc, old);
    (void)ReleaseDC(dialog, dc);
    return t.tmHeight > 0 ? t.tmHeight : 13;
}

/* Dialog units, by the dialog's own font: right at any scaling. */
static void units(HWND dialog, int *x, int *y)
{
    RECT r;
    r.left = r.top = 0;
    r.right = *x;
    r.bottom = *y;
    (void)MapDialogRect(dialog, &r);
    *x = r.right;
    *y = r.bottom;
}

/* Out to the margin that the dialog's widest control leaves, or the end of the frame it is in. */
static int right_edge(const view *v, int x, int y)
{
    int edge = 0;
    size_t i;
    for (i = 0; i < v->n; i++)
        if (v->b[i].x + v->b[i].w > edge)
            edge = v->b[i].x + v->b[i].w;
    for (i = 0; i < v->n; i++) {
        const oan_box *b = &v->b[i];
        if (b->frame && !b->hidden && x >= b->x && x < b->x + b->w && y > b->y && y < b->y + b->h) {
            int in = b->x + b->w - (x - b->x);
            if (in < edge)
                edge = in;
        }
    }
    return edge < v->width ? edge : v->width;
}

static void apply(HWND dialog, const oan_ui_dialog *d)
{
    view *v = calloc(1, sizeof *v);
    RECT cr, wr;
    HWND h, focus = NULL;
    size_t i;
    int line = line_height(dialog), shrink = 0, grow = 0, labels = 0;
    if (v == NULL)
        return;
    (void)GetClientRect(dialog, &cr);
    v->width = cr.right;
    v->height = cr.bottom;
    for (i = 0; i < d->nedits; i++) /* hiding first: the rest builds on it */
        if (d->edits[i].op == OAN_UI_HIDE && (h = oan_ui_control(dialog, &d->edits[i].ctl)) != NULL)
            hide(h);
    for (h = GetWindow(dialog, GW_CHILD); h != NULL && v->n < OAN_BOXES - 32u; h = GetWindow(h, GW_HWNDNEXT))
        add_box(v, dialog, h);
    for (i = 0; i < d->nedits; i++) {
        const oan_ui_edit *e = &d->edits[i];
        size_t k;
        int x, y, w = e->w, unused = 0;
        if (e->op != OAN_UI_LABEL_INSTEAD || v->n >= OAN_BOXES || (h = oan_ui_control(dialog, &e->ctl)) == NULL ||
            (k = index_of(v, h)) == v->n)
            continue;
        hide(h);
        v->b[k].hidden = 1;
        x = v->b[k].x;
        y = v->b[k].y + (v->b[k].h - line) / 2;
        units(dialog, &w, &unused);
        h = add_label(dialog, e, LABEL_ID + labels++, x, y, w > 0 ? w : right_edge(v, x, y) - x, line);
        if (h != NULL) {
            (void)SetWindowPos(h, v->h[k], 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            add_box(v, dialog, h);
            v->b[v->n - 1u].hidden = 0;
        }
    }
    if (!d->keep_gaps)
        shrink = oan_close_gaps(v->b, v->n, v->height);
    for (i = 0; i < d->nedits; i++) {
        const oan_ui_edit *e = &d->edits[i];
        size_t k;
        int x, y, w = e->w, gap = 4;
        if (e->op != OAN_UI_LABEL_ABOVE || v->n >= OAN_BOXES || (h = oan_ui_control(dialog, &e->ctl)) == NULL ||
            (k = index_of(v, h)) == v->n)
            continue;
        x = v->b[k].x;
        y = v->b[k].y;
        units(dialog, &w, &gap);
        oan_make_room(v->b, v->n, y, line + gap);
        grow += line + gap;
        h = add_label(dialog, e, LABEL_ID + labels++, x, y, w > 0 ? w : right_edge(v, x, y) - x, line);
        if (h != NULL) {
            (void)SetWindowPos(h, GetWindow(v->h[k], GW_HWNDPREV) != NULL ? GetWindow(v->h[k], GW_HWNDPREV) : HWND_TOP, 0, 0, 0, 0,
                               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            add_box(v, dialog, h);
        }
    }
    for (i = 0; i < d->nedits; i++) {
        const oan_ui_edit *e = &d->edits[i];
        wchar_t *text;
        size_t k;
        int x = e->x, y = e->y, w = e->w, dh = e->h;
        if (e->op == OAN_UI_HIDE || e->op == OAN_UI_LABEL_INSTEAD || e->op == OAN_UI_LABEL_ABOVE)
            continue;
        if ((h = oan_ui_control(dialog, &e->ctl)) == NULL)
            continue;
        switch (e->op) {
        case OAN_UI_DISABLE: (void)EnableWindow(h, FALSE); break;
        case OAN_UI_TEXT:
            text = oan_wide(e->text != NULL ? e->text : "");
            if (text != NULL)
                (void)SetWindowTextW(h, text);
            free(text);
            break;
        case OAN_UI_MOVE:
            k = index_of(v, h);
            if (k < v->n) {
                units(dialog, &x, &y);
                units(dialog, &w, &dh);
                v->b[k].x += x;
                v->b[k].y += y;
                v->b[k].w += w;
                v->b[k].h += dh;
            }
            break;
        case OAN_UI_TAB_AFTER: {
            HWND after = GetDlgItem(dialog, e->other);
            if (after != NULL && after != h)
                (void)SetWindowPos(h, after, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            else
                oan_log(TE(adapters_window_log_no_control), d->name, e->other);
            break;
        }
        case OAN_UI_FOCUS: focus = h; break;
        case OAN_UI_DEFAULT:
            /* the frame moves with it */
            (void)SendMessageW(dialog, DM_SETDEFID, (WPARAM)e->ctl.id, 0);
            for (k = 0; k < v->n; k++)
                if (class_is(v->h[k], "Button") && (GetWindowLongW(v->h[k], GWL_STYLE) & BS_TYPEMASK) == BS_DEFPUSHBUTTON)
                    (void)SendMessageW(v->h[k], BM_SETSTYLE, BS_PUSHBUTTON, TRUE);
            (void)SendMessageW(h, BM_SETSTYLE, BS_DEFPUSHBUTTON, TRUE);
            break;
        default: oan_log(TE(adapters_window_log_unknown_change), d->name, e->op); break;
        }
    }
    /* The dialog first: a client that lays out its controls when the size changes has done it by then. */
    if (shrink != grow) {
        int less = shrink - grow;
        (void)GetWindowRect(dialog, &wr);
        if ((GetWindowLongW(dialog, GWL_STYLE) & WS_CHILD) != 0) /* a page of something larger keeps its place */
            (void)SetWindowPos(dialog, NULL, 0, 0, wr.right - wr.left, wr.bottom - wr.top - less,
                               SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        else /* where it was centred it stays centred */
            (void)SetWindowPos(dialog, NULL, wr.left, wr.top + less / 2, wr.right - wr.left, wr.bottom - wr.top - less,
                               SWP_NOZORDER | SWP_NOACTIVATE);
    }
    for (i = 0; i < v->n; i++) {
        const oan_box *b = &v->b[i], *was = &v->was[i];
        UINT f = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS;
        int high = b->h;
        if (b->w == was->w && b->h == was->h) {
            f |= SWP_NOSIZE;
        } else if (class_is(v->h[i], "ComboBox")) { /* its height is that of its open list */
            RECT list;
            if (SendMessageW(v->h[i], CB_GETDROPPEDCONTROLRECT, 0, (LPARAM)&list) != 0)
                high = list.bottom - list.top;
        }
        /* always: the client may have moved it when the dialog got smaller */
        (void)SetWindowPos(v->h[i], NULL, b->x, b->y, b->w, high, f);
    }
    h = GetFocus();
    if (focus == NULL && h != NULL && GetParent(h) == dialog && (!IsWindowEnabled(h) || (GetWindowLongW(h, GWL_STYLE) & WS_VISIBLE) == 0))
        focus = GetNextDlgTabItem(dialog, NULL, FALSE);
    if (focus != NULL) /* posted: the dialog manager sets its own choice after this */
        (void)PostMessageW(dialog, WM_NEXTDLGCTL, (WPARAM)focus, TRUE);
    free(v);
}

static int is_dialog(HWND dialog, const oan_ui_dialog *d)
{
    size_t i;
    if (d->title != NULL && !text_begins(dialog, d->title))
        return 0;
    for (i = 0; i < d->nhas; i++)
        if (find_control(dialog, &d->has[i]).count != 1)
            return 0;
    return d->title != NULL || d->nhas > 0;
}

/* ---- dialogs that are gates ---------------------------------------------- */

static void cancel(HWND dialog)
{
    (void)PostMessageW(dialog, WM_COMMAND, IDCANCEL, (LPARAM)GetDlgItem(dialog, IDCANCEL));
}

/* Its own thread, before it is shown. It stays unseen and dead to keys and
 * mouse even if the client does not take the Cancel. */
static void refuse_dialog(HWND dialog, const oan_ui_dialog *d)
{
    (void)SetWindowLongW(dialog, GWL_EXSTYLE, GetWindowLongW(dialog, GWL_EXSTYLE) | WS_EX_LAYERED);
    (void)SetLayeredWindowAttributes(dialog, 0, 0, LWA_ALPHA);
    (void)EnableWindow(dialog, FALSE);
    cancel(dialog);
    oan_log(TE(adapters_window_log_not_opened), d->name);
    oan_refused();
}

static void gate_opened(HWND dialog)
{
    LONG s, all = nsets;
    size_t i;
    for (s = 0; s < all; s++)
        for (i = 0; i < sets[s].n; i++)
            if (sets[s].d[i].gate && is_dialog(dialog, &sets[s].d[i])) {
                refuse_dialog(dialog, &sets[s].d[i]);
                return;
            }
}

static void remember_gate(HWND dialog)
{
    size_t i;
    for (i = 0; i < sizeof open_gates / sizeof open_gates[0]; i++)
        if (InterlockedCompareExchangePointer(&open_gates[i], dialog, NULL) == NULL)
            return;
}

static void forget_gate(HWND dialog)
{
    size_t i;
    for (i = 0; i < sizeof open_gates / sizeof open_gates[0]; i++)
        (void)InterlockedCompareExchangePointer(&open_gates[i], NULL, dialog);
}

/* Hidden first, then cancelled. Windows may take a posted Cancel before a hide
 * that was asked for earlier, so the Cancel waits until the window is out of
 * sight, or for this long. Not on the caller's thread: that may be the window's
 * own, in the middle of a fault. */
#define HIDE_MS 500u
static PVOID volatile closing[sizeof open_gates / sizeof open_gates[0]];
static volatile LONG closing_at;

void oan_ui_off(void)
{
    size_t i;
    int any = 0;
    for (i = 0; i < sizeof open_gates / sizeof open_gates[0]; i++) {
        HWND h = InterlockedExchangePointer(&open_gates[i], NULL);
        if (h == NULL || !IsWindow(h))
            continue;
        InterlockedExchange(&closing_at, (LONG)GetTickCount());
        (void)ShowWindowAsync(h, SW_HIDE);
        if (InterlockedCompareExchangePointer(&closing[i], h, NULL) != NULL)
            cancel(h);
        any = 1;
    }
    if (any) {
        oan_kick();
        oan_log(TE(adapters_window_log_closed));
        oan_refused();
    }
}

int oan_ui_close(void)
{
    size_t i;
    int left = 0;
    for (i = 0; i < sizeof closing / sizeof closing[0]; i++) {
        HWND h = closing[i];
        if (h == NULL)
            continue;
        if (IsWindow(h) && IsWindowVisible(h) && GetTickCount() - (DWORD)closing_at < HIDE_MS) {
            left = 1;
            continue;
        }
        (void)InterlockedExchangePointer(&closing[i], NULL);
        if (IsWindow(h))
            cancel(h);
    }
    return left;
}

static void dialog_opened(HWND dialog)
{
    LONG s, all = nsets;
    size_t i;
    for (s = 0; s < all; s++)
        for (i = 0; i < sets[s].n; i++) {
            const oan_ui_dialog *d = &sets[s].d[i];
            if (!is_dialog(dialog, d))
                continue;
            if (d->gate)
                remember_gate(dialog);
            if (d->prepare != NULL)
                d->prepare(dialog);
            apply(dialog, d);
            if (d->opened != NULL)
                d->opened(dialog);
            oan_log(TE(adapters_window_log_adapted), d->name);
            if (!oan_enabled()) /* turned off meanwhile: oan_ui_off may have come too early */
                oan_ui_off();
            return;
        }
}

/* ---- titles -------------------------------------------------------------- */

static const wchar_t title_prop[] = L"openfsd-adapter-title";

static LRESULT CALLBACK title_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    WNDPROC old = get_proc(h);
    size_t k = (size_t)(UINT_PTR)GetPropW(h, title_prop);
    if (old == NULL)
        return DefWindowProcW(h, m, w, l);
    if (m == WM_SETTEXT && l != 0 && k > 0 && k <= TITLES && oan_enabled()) {
        wchar_t have[TEXT_MAX], want[TEXT_MAX], now[TEXT_MAX];
        DWORD err = GetLastError();
        if (IsWindowUnicode(h))
            (void)wcsncpy_s(have, TEXT_MAX, (const wchar_t *)l, _TRUNCATE);
        else if (MultiByteToWideChar(CP_ACP, 0, (const char *)l, -1, have, (int)TEXT_MAX) == 0)
            have[TEXT_MAX - 1u] = L'\0';
        (void)oan_title_text((const uint16_t *)have, (const uint16_t *)titles[k - 1u].add, (uint16_t *)want, TEXT_MAX);
        now[0] = L'\0';
        (void)InternalGetWindowText(h, now, (int)TEXT_MAX);
        SetLastError(err);
        if (wcscmp(now, want) == 0) /* no flicker when the client sets the same title again and again */
            return TRUE;
        if (IsWindowUnicode(h))
            return CallWindowProcW(old, h, m, w, (LPARAM)want);
        return DefWindowProcW(h, m, w, (LPARAM)want); /* the name may have characters the client's code page has not */
    }
    if (m == WM_NCDESTROY) {
        (void)RemovePropW(h, old_proc);
        (void)RemovePropW(h, title_prop);
    }
    return call_old(old, h, m, w, l);
}

static void check_title(HWND h)
{
    wchar_t cls[128], text[TEXT_MAX];
    LONG i, all = ntitles;
    if ((GetWindowLongW(h, GWL_STYLE) & WS_CHILD) != 0 || GetPropW(h, title_prop) != NULL || GetClassNameW(h, cls, 128) == 0)
        return;
    text[0] = L'\0';
    (void)InternalGetWindowText(h, text, (int)TEXT_MAX);
    for (i = 0; i < all; i++) {
        if (_wcsicmp(cls, titles[i].cls) != 0 || wcsncmp(text, titles[i].begins, wcslen(titles[i].begins)) != 0)
            continue;
        if (!SetPropW(h, title_prop, (HANDLE)(UINT_PTR)(i + 1)))
            return;
        if (subclass(h, title_proc) != 0) {
            (void)RemovePropW(h, title_prop);
            oan_log(TE(adapters_window_log_title));
            return;
        }
        if (IsWindowUnicode(h)) {
            (void)SendMessageW(h, WM_SETTEXT, 0, (LPARAM)text);
        } else {
            char a[2u * TEXT_MAX];
            if (WideCharToMultiByte(CP_ACP, 0, text, -1, a, (int)sizeof a, NULL, NULL) > 0)
                (void)SendMessageA(h, WM_SETTEXT, 0, (LPARAM)a);
        }
        return;
    }
}

static BOOL CALLBACK each_window(HWND h, LPARAM l)
{
    (void)l;
    if (IsWindowVisible(h))
        check_title(h);
    return TRUE;
}

void oan_ui_home(void)
{
    oan_soft s __attribute__((cleanup(oan_soft_end)));
    s.g.active = 0; /* before any return */
    if (ntitles == 0)
        return;
    oan_ui_thread();
    if (oan_soft_begin(&s, &broken) && oan_guard_mark(&s.g) == 0)
        (void)EnumThreadWindows(GetCurrentThreadId(), each_window, 0);
}

static int have_tls(void)
{
    if (hooked_tls == TLS_OUT_OF_INDEXES)
        hooked_tls = TlsAlloc();
    return hooked_tls != TLS_OUT_OF_INDEXES;
}

int oan_title_add(const char *cls, const char *begins, const char *text)
{
    title t;
    wchar_t *c = cls != NULL ? oan_wide(cls) : NULL, *b = oan_wide(begins != NULL ? begins : "");
    int r = -1;
    memset(&t, 0, sizeof t);
    if (c != NULL && b != NULL && wcslen(c) < 128u && wcslen(b) < 128u) {
        (void)wcscpy_s(t.cls, 128, c);
        (void)wcscpy_s(t.begins, 128, b);
        oan_clean_wide(text, t.add, 64, OAN_NETWORK_CHARS);
        AcquireSRWLockExclusive(&lock);
        if (have_tls() && t.add[0] != L'\0' && ntitles < (LONG)TITLES) {
            titles[ntitles] = t;
            InterlockedIncrement(&ntitles);
            r = 0;
        }
        ReleaseSRWLockExclusive(&lock);
    }
    free(c);
    free(b);
    if (r == 0 && oan_is_home())
        oan_ui_home();
    return r;
}

/* ---- the hook ------------------------------------------------------------ */

/* What after_message does with a dialog or a window being shown, each guarded. */
static void window_event(HWND h, int dialog)
{
    oan_soft s __attribute__((cleanup(oan_soft_end)));
    if (oan_soft_begin(&s, &broken) && oan_guard_mark(&s.g) == 0) {
        if (dialog)
            dialog_opened(h);
        else if (ntitles > 0 && oan_is_home())
            check_title(h);
    }
}

static void window_event_off(HWND h)
{
    oan_soft s __attribute__((cleanup(oan_soft_end)));
    if (oan_soft_begin_always(&s, &gates_broken) && oan_guard_mark(&s.g) == 0)
        gate_opened(h);
}

static LRESULT CALLBACK after_message(int code, WPARAM w, LPARAM l)
{
    const CWPRETSTRUCT *m = (const CWPRETSTRUCT *)l;
    if (code == HC_ACTION) {
        /* m is the system's: keep what is needed */
        HWND h = m->hwnd;
        int dialog = m->message == WM_INITDIALOG;
        if (m->message == WM_NCDESTROY)
            forget_gate(h);
        else if (oan_enabled() && (dialog || (m->message == WM_SHOWWINDOW && m->wParam != 0)))
            window_event(h, dialog);
        else if (dialog && gates > 0)
            window_event_off(h);
    }
    return CallNextHookEx(NULL, code, w, l);
}

/* Once per thread. Hooks go away with their threads, and thread ids are used
 * again, so the thread itself remembers. */
void oan_ui_thread(void)
{
    DWORD err = GetLastError();
    if (hooked_tls != TLS_OUT_OF_INDEXES && TlsGetValue(hooked_tls) == NULL) {
        HHOOK h = SetWindowsHookExW(WH_CALLWNDPROCRET, after_message, NULL, GetCurrentThreadId());
        if (h != NULL)
            (void)TlsSetValue(hooked_tls, h);
        else
            oan_log(TE(adapters_window_log_no_hook), (unsigned)GetLastError());
    }
    SetLastError(err);
}

typedef HWND(WINAPI *create_fn)(HINSTANCE, LPCDLGTEMPLATEW, HWND, DLGPROC, LPARAM, DWORD);
typedef INT_PTR(WINAPI *box_fn)(HINSTANCE, LPCDLGTEMPLATEW, HWND, DLGPROC, LPARAM, DWORD);
static create_fn create_orig;
static box_fn box_orig;

static HWND WINAPI on_create(HINSTANCE i, LPCDLGTEMPLATEW t, HWND p, DLGPROC f, LPARAM l, DWORD fl)
{
    if (oan_enabled() || gates > 0)
        oan_ui_thread();
    return create_orig(i, t, p, f, l, fl);
}

static INT_PTR WINAPI on_box(HINSTANCE i, LPCDLGTEMPLATEW t, HWND p, DLGPROC f, LPARAM l, DWORD fl)
{
    if (oan_enabled() || gates > 0)
        oan_ui_thread();
    return box_orig(i, t, p, f, l, fl);
}

static int hook_user32(const char *name, oan_fn detour, void *original)
{
    FARPROC f = GetProcAddress(GetModuleHandleW(L"user32.dll"), name);
    void *p;
    memcpy(&p, &f, sizeof p);
    return p != NULL ? oan_hook_function(p, detour, original) : -1;
}

int oan_dialogs_adapt(const oan_ui_dialog *d, size_t n)
{
    int r = -1;
    size_t i;
    AcquireSRWLockExclusive(&lock);
    if (have_tls() &&
        (create_orig != NULL || hook_user32("CreateDialogIndirectParamAorW", (oan_fn)on_create, &create_orig) == 0) &&
        (box_orig != NULL || hook_user32("DialogBoxIndirectParamAorW", (oan_fn)on_box, &box_orig) == 0) && nsets < (LONG)SETS) {
        sets[nsets].d = d;
        sets[nsets].n = n;
        for (i = 0; i < n; i++)
            gates += d[i].gate != 0;
        InterlockedIncrement(&nsets);
        r = 0;
    }
    ReleaseSRWLockExclusive(&lock);
    if (r != 0)
        oan_log(TE(adapters_window_log_not_adapted));
    return r;
}
