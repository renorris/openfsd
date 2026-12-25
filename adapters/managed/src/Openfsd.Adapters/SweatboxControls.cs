// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The controls of the sweatbox's window that WinForms does not have as they are needed: a list that
// draws only the rows that changed, a conversation that stays where the user reads it, a field with a
// list of completions, a line of text that does not flicker. And what the window needs of Windows itself.
using System;
using System.Drawing;
using System.Runtime.InteropServices;
using System.Windows.Forms;

namespace Openfsd.Adapters
{
    internal static unsafe class SbxNative
    {
        public const int WM_DESTROY = 2, WM_ACTIVATE = 6, WM_NOTIFY = 0x4E, WM_COMMAND = 0x111, WM_CONTEXTMENU = 0x7B, WM_GETOBJECT = 0x3D, WM_GETMINMAXINFO = 0x24, WM_SETREDRAW = 0xB, WM_QUIT = 0x12,
            WM_LBUTTONDOWN = 0x201, WM_LBUTTONDBLCLK = 0x203, WM_DPICHANGED = 0x2E0, WM_REFLECT = 0x2000;

        [StructLayout(LayoutKind.Sequential)]
        public struct RECT
        {
            public int left, top, right, bottom;
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct NMHDR
        {
            public IntPtr from, id;
            public int code;
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct LVITEM
        {
            public uint mask;
            public int item, sub;
            public uint state, stateMask;
            public char* text;
            public int max, image;
            public IntPtr param;
            public int indent, groupId;
            public uint columns;
            public IntPtr pcolumns, pfmt;
            public int group;
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct NMLVDISPINFO
        {
            public NMHDR hdr;
            public LVITEM item;
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct NMLISTVIEW
        {
            public NMHDR hdr;
            public int item, sub;
            public uint now, was, changed;
            public int x, y;
            public IntPtr param;
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct NMLVFINDITEM
        {
            public NMHDR hdr;
            public int start;
            public uint flags;
            public char* text;
            public IntPtr param;
            public int x, y;
            public uint direction;
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct LVCOLUMN
        {
            public uint mask;
            public int fmt, cx;
            public char* text;
            public int max, sub, image, order, min, normal, ideal;
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct HDITEM
        {
            public uint mask;
            public int cxy;
            public char* text;
            public IntPtr bitmap;
            public int max, fmt;
            public IntPtr param;
            public int image, order;
            public uint type;
            public IntPtr filter;
            public uint state;
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct SCROLLINFO
        {
            public uint size, mask;
            public int min, max;
            public uint page;
            public int pos, track;
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct MONITORINFO
        {
            public int size;
            public RECT monitor, work;
            public uint flags;
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct WINDOWPLACEMENT
        {
            public uint length, flags, show;
            public int minX, minY, maxX, maxY;
            public RECT normal;
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct LOGFONT
        {
            public int height, width, escapement, orientation, weight;
            public byte italic, underline, strikeOut, charSet, outPrecision, clipPrecision, quality, pitch;
            public fixed ushort face[32]; // of char, .NET would not pass a pointer to it
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct NONCLIENTMETRICS
        {
            public int size, border, scrollWidth, scrollHeight, captionWidth, captionHeight;
            public LOGFONT caption;
            public int smallWidth, smallHeight;
            public LOGFONT small;
            public int menuWidth, menuHeight;
            public LOGFONT menu, status, message;
            public int padded;
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct MSG
        {
            public IntPtr window;
            public int message;
            public IntPtr w, l;
            public uint time;
            public int x, y;
        }

        public delegate bool EachWindow(IntPtr h, IntPtr l);

        [DllImport("user32.dll")] public static extern IntPtr SendMessageW(IntPtr h, int m, IntPtr w, IntPtr l);
        [DllImport("user32.dll")] public static extern bool PostThreadMessageW(uint thread, int m, IntPtr w, IntPtr l);
        [DllImport("kernel32.dll")] public static extern uint GetCurrentThreadId();
        [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
        [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
        [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int how);
        [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
        [DllImport("user32.dll")] public static extern bool GetWindowPlacement(IntPtr h, ref WINDOWPLACEMENT p);
        [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int w, int hh, uint flags);
        [DllImport("user32.dll")] public static extern IntPtr MonitorFromRect(ref RECT r, uint flags);
        [DllImport("user32.dll")] public static extern bool GetMonitorInfoW(IntPtr monitor, ref MONITORINFO i);
        [DllImport("user32.dll")] public static extern bool GetScrollInfo(IntPtr h, int bar, ref SCROLLINFO i);
        [DllImport("user32.dll")] private static extern bool AdjustWindowRectEx(ref RECT r, uint style, bool menu, uint ex);
        [DllImport("user32.dll")] private static extern bool AdjustWindowRectExForDpi(ref RECT r, uint style, bool menu, uint ex, uint dpi);
        [DllImport("user32.dll")] private static extern uint GetDpiForWindow(IntPtr h);
        [DllImport("user32.dll")] private static extern IntPtr SetThreadDpiAwarenessContext(IntPtr c);
        [DllImport("user32.dll")] private static extern bool SystemParametersInfoW(uint what, uint n, NONCLIENTMETRICS* m, uint flags);
        [DllImport("user32.dll")] private static extern bool SystemParametersInfoForDpi(uint what, uint n, NONCLIENTMETRICS* m, uint flags, uint dpi);
        [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, int m, IntPtr w, IntPtr l);
        [DllImport("user32.dll")] public static extern bool PeekMessageW(out MSG m, IntPtr h, int from, int to, uint remove);
        [DllImport("user32.dll")] public static extern bool EnumThreadWindows(uint thread, EachWindow each, IntPtr l);
        [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
        [DllImport("user32.dll")] public static extern IntPtr GetWindow(IntPtr h, uint which);
        [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr h, int id);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassNameW(IntPtr h, char* name, int cap);
        [DllImport("user32.dll")] public static extern int GetWindowLongW(IntPtr h, int which);
        [DllImport("user32.dll")] public static extern int SetWindowLongW(IntPtr h, int which, int v);
        [DllImport("user32.dll")] public static extern IntPtr CreatePopupMenu();
        [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern bool AppendMenuW(IntPtr menu, uint flags, UIntPtr id, string text);
        [DllImport("user32.dll")] public static extern int TrackPopupMenu(IntPtr menu, uint flags, int x, int y, int none, IntPtr h, IntPtr rect);
        [DllImport("user32.dll")] public static extern bool DestroyMenu(IntPtr menu);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern int DrawTextW(IntPtr dc, string text, int n, ref RECT r, uint flags);
        [DllImport("user32.dll")] private static extern IntPtr GetDC(IntPtr h);
        [DllImport("user32.dll")] private static extern int ReleaseDC(IntPtr h, IntPtr dc);
        [DllImport("gdi32.dll")] private static extern IntPtr SelectObject(IntPtr dc, IntPtr o);
        [DllImport("gdi32.dll")] private static extern bool DeleteObject(IntPtr o);
        [DllImport("gdi32.dll")] private static extern int SetBkMode(IntPtr dc, int mode);
        [DllImport("gdi32.dll")] private static extern int SetTextColor(IntPtr dc, int color);
        [DllImport("comctl32.dll")] public static extern bool InitCommonControlsEx(uint* sizeAndClasses);

        public static int Send(this Control c, int m, long w = 0, long l = 0)
        {
            return (int)(long)SendMessageW(c.Handle, m, (IntPtr)w, (IntPtr)l);
        }

        public static int Send(this Control c, int m, long w, void* l)
        {
            return (int)(long)SendMessageW(c.Handle, m, (IntPtr)w, (IntPtr)l);
        }

        // For what Windows has only since some version.
        private static T Newer<T>(Func<T> newer, Func<T> older)
        {
            try
            {
                return newer();
            }
            catch (EntryPointNotFoundException)
            {
                return older();
            }
        }

        // For a thread's start: its windows are drawn at the monitor's own size, whatever the client is made for.
        // The client's threads stay as they are.
        public static void OwnDpi()
        {
            Newer(() => SetThreadDpiAwarenessContext((IntPtr)(-4)) != IntPtr.Zero || // per monitor, version 2
                        SetThreadDpiAwarenessContext((IntPtr)(-3)) != IntPtr.Zero, () => false);
        }

        // One line of text as Windows' own controls draw it, cut off with dots; `measure`: only its size.
        public static Size Text(IntPtr dc, Font font, string text, ref RECT r, Color color, bool measure)
        {
            IntPtr f = font.ToHfont(), was = SelectObject(dc, f);
            SetBkMode(dc, 1);
            SetTextColor(dc, ColorTranslator.ToWin32(color));
            // DT_SINGLELINE | NOPREFIX, and CALCRECT, or VCENTER | END_ELLIPSIS: to measure what is centred gives half the height
            DrawTextW(dc, text, text.Length, ref r, 0x20u | 0x800 | (measure ? 0x400u : 4 | 0x8000));
            SelectObject(dc, was);
            DeleteObject(f);
            return new Size(r.right - r.left, r.bottom - r.top);
        }

        public static Size Measure(IntPtr window, Font font, string text)
        {
            var r = new RECT();
            IntPtr dc = GetDC(window);
            var s = Text(dc, font, text, ref r, Color.Black, true);
            ReleaseDC(window, dc);
            return s;
        }

        public static int DpiOf(IntPtr window)
        {
            return Newer(() => (int)GetDpiForWindow(window), () =>
            {
                using (var g = Graphics.FromHwnd(window))
                    return (int)g.DpiY;
            });
        }

        public static Font MessageFont(int dpi)
        {
            var m = new NONCLIENTMETRICS { size = sizeof(NONCLIENTMETRICS) };
            var p = &m;
            const uint get = 0x29; // SPI_GETNONCLIENTMETRICS
            bool ok = Newer(() => SystemParametersInfoForDpi(get, (uint)sizeof(NONCLIENTMETRICS), p, 0, (uint)dpi),
                () => SystemParametersInfoW(get, (uint)sizeof(NONCLIENTMETRICS), p, 0));
            string face = ok ? new string((char*)m.message.face) : "Segoe UI";
            int px = ok && m.message.height < 0 ? -m.message.height : 12 * dpi / 96;
            return new Font(face, px, FontStyle.Regular, GraphicsUnit.Pixel);
        }

        // A window's size for a client area.
        public static Size Outer(Size client, uint style, uint ex, int dpi)
        {
            var r = new RECT { right = client.Width, bottom = client.Height };
            Newer(() => AdjustWindowRectExForDpi(ref r, style, false, ex, (uint)dpi), () => AdjustWindowRectEx(ref r, style, false, ex));
            return new Size(r.right - r.left, r.bottom - r.top);
        }
    }

    // The list of aircraft: Windows' own list, which asks for the text of the rows it draws. WinForms' ListView
    // can do that too, but draws all of it again whenever the number of rows changes, and may scroll.
    internal sealed unsafe class SweatboxList : Control
    {
        private const int First = 0x1000, GetItemCount = First + 4, GetNextItem = First + 12, GetItemRect = First + 14, Scroll = First + 20,
            RedrawItems = First + 21, GetColumnWidth = First + 29, SetColumnWidth = First + 30, GetHeader = First + 31, GetTopIndex = First + 39,
            SetItemState = First + 43, SetItemCount = First + 47, SetExStyle = First + 54, InsertColumn = First + 97, SetUnicode = 0x2005;
        private const int HeaderGetItem = 0x120B, HeaderSetItem = 0x120C;
        private const int ItemChanged = -101, ColumnClick = -108, GetDispInfo = -177, FindItem = -179, DoubleClicked = -3;
        private const uint Selected = 3; // LVIS_FOCUSED | LVIS_SELECTED

        public Func<int, int, string> Cell;     // row, column
        public Func<int, string, int> Typed;    // the row from this one on whose name begins with that, or -1
        public Action Moved, Opened;            // another row is chosen; a double click
        public Action<int> Heading;             // a click on a column's
        public Action<Point> Menu;
        private readonly string[] names;
        private readonly bool[] right;
        private bool quiet;

        public SweatboxList(string[] names, bool[] right)
        {
            this.names = names;
            this.right = right;
            SetStyle(ControlStyles.UserPaint | ControlStyles.StandardClick, false);
            SetStyle(ControlStyles.Selectable, true);
            TabStop = true;
        }

        protected override CreateParams CreateParams
        {
            get
            {
                uint* init = stackalloc uint[2];
                init[0] = 8;
                init[1] = 1; // ICC_LISTVIEW_CLASSES
                SbxNative.InitCommonControlsEx(init);
                var p = base.CreateParams;
                p.ClassName = "SysListView32";
                p.Style |= 0x1 | 0x4 | 0x8 | 0x1000; // LVS_REPORT, SINGLESEL, SHOWSELALWAYS, OWNERDATA
                p.ExStyle |= 0x200; // WS_EX_CLIENTEDGE
                return p;
            }
        }

        protected override Size DefaultSize { get { return new Size(100, 100); } }

        protected override bool IsInputKey(Keys k)
        {
            switch (k & Keys.KeyCode)
            {
                case Keys.Up: case Keys.Down: case Keys.Left: case Keys.Right: case Keys.Home: case Keys.End: case Keys.PageUp: case Keys.PageDown:
                    return true;
                default:
                    return base.IsInputKey(k);
            }
        }

        protected override void OnHandleCreated(EventArgs e)
        {
            base.OnHandleCreated(e);
            this.Send(SetUnicode, 1);
            this.Send(SetExStyle, 0, 0x20 | 0x10000 | 0x4000 | 0x10); // full rows, double-buffered, tips for cut text, columns can be moved
            for (int i = 0; i < names.Length; i++)
                fixed (char* t = names[i])
                {
                    var c = new SbxNative.LVCOLUMN { mask = 7, fmt = right[i] ? 1 : 0, cx = 50, text = t }; // LVCF_FMT, WIDTH, TEXT
                    this.Send(InsertColumn, i, &c);
                }
        }

        protected override void WndProc(ref Message m)
        {
            switch (m.Msg)
            {
                case SbxNative.WM_REFLECT + SbxNative.WM_NOTIFY:
                    if (Notify((SbxNative.NMHDR*)m.LParam, ref m))
                        return;
                    break;
                case SbxNative.WM_GETOBJECT: // its own answers know the rows
                    DefWndProc(ref m);
                    return;
                case SbxNative.WM_CONTEXTMENU:
                    long at = (long)m.LParam;
                    Menu?.Invoke(at == -1 || at == 0xFFFFFFFF ? BelowChosen() : PointToClient(new Point((short)at, (short)(at >> 16))));
                    return;
            }
            base.WndProc(ref m);
        }

        private bool Notify(SbxNative.NMHDR* n, ref Message m)
        {
            m.Result = IntPtr.Zero;
            switch (n->code)
            {
                case GetDispInfo:
                    var i = &((SbxNative.NMLVDISPINFO*)n)->item;
                    if ((i->mask & 1) != 0 && i->max > 0) // LVIF_TEXT
                    {
                        string t = Cell(i->item, i->sub) ?? "";
                        int k = 0;
                        for (; k < t.Length && k < i->max - 1; k++)
                            i->text[k] = t[k];
                        i->text[k] = '\0';
                    }
                    return true;
                case FindItem:
                    var f = (SbxNative.NMLVFINDITEM*)n;
                    m.Result = (IntPtr)((f->flags & 0xA) != 0 && f->text != null ? Typed(f->start, new string(f->text)) : -1); // LVFI_STRING, PARTIAL
                    return true;
                case ItemChanged:
                    if (!quiet && (((SbxNative.NMLISTVIEW*)n)->changed & 8) != 0) // LVIF_STATE
                        Moved?.Invoke();
                    return true;
                case ColumnClick:
                    Heading?.Invoke(((SbxNative.NMLISTVIEW*)n)->sub);
                    return true;
                case DoubleClicked:
                    Opened?.Invoke();
                    return true;
                default:
                    return false;
            }
        }

        private Point BelowChosen()
        {
            var r = new SbxNative.RECT();
            return Row >= 0 && this.Send(GetItemRect, Row, &r) != 0 ? new Point(r.left + Font.Height, r.bottom) : new Point(0, 0);
        }

        public int Rows { get { return this.Send(GetItemCount); } }
        public int Top0 { get { return this.Send(GetTopIndex); } }

        // The row that is chosen, -1.
        public int Row
        {
            get { return this.Send(GetNextItem, -1, 2); } // LVNI_SELECTED
            set
            {
                var v = new SbxNative.LVITEM { stateMask = Selected };
                quiet = true;
                this.Send(SetItemState, -1, &v);
                v.state = Selected;
                if (value >= 0)
                    this.Send(SetItemState, value, &v);
                quiet = false;
            }
        }

        // The rows are others now: only those that changed are drawn, the same one stays chosen, and `top`, the
        // place now of the row that was the first to be seen (-1: whatever is there), is it again.
        public void Show(bool[] changed, int chosen, int top)
        {
            int first = Top0;
            if (Rows != changed.Length)
            {
                quiet = true;
                this.Send(SetItemCount, changed.Length, 3); // LVSICF_NOINVALIDATEALL, NOSCROLL
                quiet = false;
            }
            if (Row != chosen)
                Row = chosen;
            if (top >= 0 && top != first)
            {
                var r = new SbxNative.RECT();
                if (this.Send(GetItemRect, 0, &r) != 0)
                    this.Send(Scroll, 0, (top - Top0) * (r.bottom - r.top));
            }
            for (int i = 0, k; i < changed.Length; i = k + 1)
            {
                for (k = i; k < changed.Length && changed[k]; k++)
                {
                }
                if (k > i)
                    this.Send(RedrawItems, i, k - 1);
            }
        }

        public int GetWidth(int column)
        {
            return this.Send(GetColumnWidth, column);
        }

        public void SetWidth(int column, int px)
        {
            this.Send(SetColumnWidth, column, px & 0xFFFF);
        }

        // The arrow in the heading of the column it is sorted by.
        public void Arrow(int column, bool down)
        {
            IntPtr header = SbxNative.SendMessageW(Handle, GetHeader, IntPtr.Zero, IntPtr.Zero);
            for (int i = 0; i < names.Length; i++)
            {
                var d = new SbxNative.HDITEM { mask = 4 }; // HDI_FORMAT
                if (SbxNative.SendMessageW(header, HeaderGetItem, (IntPtr)i, (IntPtr)(&d)) == IntPtr.Zero)
                    continue;
                d.fmt = d.fmt & ~0x600 | (i != column ? 0 : down ? 0x200 : 0x400); // HDF_SORTDOWN, HDF_SORTUP
                SbxNative.SendMessageW(header, HeaderSetItem, (IntPtr)i, (IntPtr)(&d));
            }
        }
    }

    // Drawn in one go, so that a clock does not flicker.
    internal sealed class SweatboxLabel : Control
    {
        public SweatboxLabel()
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            SetStyle(ControlStyles.Selectable, false);
            TabStop = false;
            AccessibleRole = AccessibleRole.StaticText;
        }

        protected override void OnTextChanged(EventArgs e)
        {
            base.OnTextChanged(e);
            Invalidate();
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            e.Graphics.Clear(BackColor);
            var r = new SbxNative.RECT { right = Width, bottom = Height };
            IntPtr dc = e.Graphics.GetHdc();
            SbxNative.Text(dc, Font, Text, ref r, ForeColor, false);
            e.Graphics.ReleaseHdc(dc);
        }
    }

    // The conversation: text that is added at the end. A user who has scrolled up or marked something stays
    // where they are.
    internal sealed unsafe class SweatboxLog : TextBox
    {
        private const int Most = 120000; // characters; the older half goes then
        private const int GetSel = 0xB0, SetSel = 0xB1, LineScroll = 0xB6, LineIndex = 0xBB, ReplaceSel = 0xC2, LineFromChar = 0xC9, FirstVisible = 0xCE;

        public SweatboxLog()
        {
            Multiline = ReadOnly = true;
            ScrollBars = ScrollBars.Vertical;
            BackColor = SystemColors.Window; // read-only, but there to be read
            ForeColor = SystemColors.WindowText;
            MaxLength = 4 * Most;
        }

        private void Put(string s)
        {
            fixed (char* p = s)
                this.Send(ReplaceSel, 0, p);
        }

        public void Add(string text)
        {
            var s = new SbxNative.SCROLLINFO { size = (uint)sizeof(SbxNative.SCROLLINFO), mask = 0x17 }; // SIF_ALL
            int a = 0, b = 0, len = TextLength, first = this.Send(FirstVisible);
            bool end = !SbxNative.GetScrollInfo(Handle, 1, ref s) || s.pos + (int)s.page >= s.max;
            SbxNative.SendMessageW(Handle, GetSel, (IntPtr)(&a), (IntPtr)(&b));
            bool stay = !end || a != b, still = stay || len > Most;
            if (still)
                this.Send(SbxNative.WM_SETREDRAW);
            if (len > Most)
            {
                int cut = this.Send(LineIndex, this.Send(LineFromChar, Most / 2));
                if (cut > 0)
                {
                    first -= this.Send(LineFromChar, cut);
                    this.Send(SetSel, 0, cut);
                    Put("");
                    len = TextLength;
                    a = Math.Max(0, a - cut);
                    b = Math.Max(0, b - cut);
                }
            }
            this.Send(SetSel, len, len);
            Put(len > 0 ? "\r\n" + text : text);
            if (stay)
            {
                this.Send(SetSel, a, b);
                this.Send(LineScroll, 0, Math.Max(0, first) - this.Send(FirstVisible));
            }
            if (still)
            {
                this.Send(SbxNative.WM_SETREDRAW, 1);
                Invalidate();
            }
        }
    }

    // The command line. Key: true, it is done with.
    internal sealed class SweatboxField : TextBox
    {
        public Func<Keys, bool> Key;
        public Func<bool> TakesTab;

        public SweatboxField()
        {
            AutoSize = false; // as high as it is told
        }

        protected override bool IsInputKey(Keys k)
        {
            return k == Keys.Enter || k == Keys.Escape || k == Keys.Up || k == Keys.Down || k == Keys.Tab && TakesTab() || base.IsInputKey(k);
        }

        protected override void OnKeyDown(KeyEventArgs e)
        {
            if (e.Modifiers == Keys.None && Key(e.KeyCode))
                e.SuppressKeyPress = true;
            base.OnKeyDown(e);
        }
    }

    // The completions: the command line keeps the keyboard, also when one is clicked.
    internal sealed class SweatboxChoices : ListBox
    {
        public Action Picked;

        public SweatboxChoices()
        {
            BorderStyle = BorderStyle.FixedSingle;
            IntegralHeight = false;
            UseCustomTabOffsets = true;
            CustomTabOffsets.Add(4 * 14); // quarters of a letter
            TabStop = Visible = false;
        }

        protected override void WndProc(ref Message m)
        {
            if (m.Msg != SbxNative.WM_LBUTTONDOWN && m.Msg != SbxNative.WM_LBUTTONDBLCLK)
            {
                base.WndProc(ref m);
                return;
            }
            long at = (long)m.LParam;
            int i = IndexFromPoint((short)at, (short)(at >> 16));
            if (i < 0 || i >= Items.Count)
                return;
            SelectedIndex = i;
            Picked();
        }
    }
}
