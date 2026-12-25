// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The sweatbox's window: when it is offered, how it is opened, and its thread. As in the native adapters
// (adapters/native/sweatbox.h): a window of our own, for training aircraft that the server flies, in clients
// for controllers. It runs on a thread of its own and touches nothing of the client, so whatever it does, a
// dialog for files too, the client goes on. The window itself is in SweatboxWindow.cs.
using System;
using System.Diagnostics;
using System.Linq;
using System.Threading;
using System.Windows.Forms;

namespace Openfsd.Adapters
{
    public sealed partial class AdapterHost
    {
        private Sweatbox sweatbox;

        // For a glue to use or not.
        public Sweatbox Sweatbox
        {
            get { return sweatbox ?? (sweatbox = new Sweatbox(this)); }
        }

        partial void EndSweatbox(bool wait)
        {
            sweatbox?.End(wait);
        }
    }

    public sealed class Sweatbox
    {
        public const string EntryText = "openfsd sweatbox...";
        private const int EndMs = 1500, AskMs = 1000, SlowMs = 400; // as in adapters/native/sweatbox.c

        private readonly AdapterHost host;
        private readonly object mu = new object();
        private Thread thread;          // of the window that is open
        private uint threadId;          // Windows' number of it, 0: it does not run yet
        private IntPtr window;          // where messages go, 0: it is not open yet, or closing
        private bool again;             // wanted while the last window was closing
        private bool ended;
        private bool used, seen, told;
        private volatile bool broken;   // a fault closed the window: there is none any more
        private int asking;             // the thread is in a dialog, whose messages are not ours to handle

        internal Sweatbox(AdapterHost host)
        {
            this.host = host;
        }

        // In the glue's Install: only then does a server learn that this client has a window for it.
        public void Use()
        {
            used = true;
            host.Session.SweatboxEnable(true);
        }

        // Does the server have one that this account may use, or that may be switched on?
        public bool Offered
        {
            get
            {
                if (!used || broken || host.Closed)
                    return false;
                var s = host.Session.SweatboxStatus().State;
                return seen = s >= OaSbxState.Off || seen && s == OaSbxState.Unknown && host.Session.Status().State == OaState.Reconnecting;
            }
        }

        // An entry at the end of the client's menu bar, there as long as the window is offered. On the bar's thread.
        public void Entry(ToolStrip bar)
        {
            var item = new ToolStripMenuItem(EntryText) { Name = "OpenfsdSweatbox", Available = false };
            var timer = new System.Windows.Forms.Timer { Interval = 1000 };
            item.Click += (o, e) => Open();
            bar.Items.Add(item);
            timer.Tick += (o, e) =>
            {
                try
                {
                    bool want = Offered;
                    if (want == item.Available)
                        return;
                    var beside = bar.Items.Cast<ToolStripItem>().LastOrDefault(i => i != item && i.Available && i is ToolStripMenuItem);
                    if (want && beside != null) // the client may have set them one by one
                    {
                        item.Font = beside.Font;
                        item.ForeColor = beside.ForeColor;
                        item.BackColor = beside.BackColor;
                        item.Margin = beside.Margin;
                        item.Padding = beside.Padding;
                    }
                    item.Available = want;
                }
                catch (Exception x)
                {
                    timer.Stop();
                    host.Log.Write("sweatbox: the entry in the menu bar: " + x);
                }
            };
            bar.Disposed += (o, e) => timer.Dispose();
            timer.Start();
        }

        // A sentence for the client's own messages the first time that there is one for this account, or null. On
        // OaEventType.Sweatbox.
        public string News()
        {
            if (!used || told || broken || host.Closed)
                return null;
            var s = host.Session.SweatboxStatus();
            if (!(s.State == OaSbxState.Ready && s.MayOperate) && !(s.State >= OaSbxState.Off && s.MayAdmin))
                return null;
            told = true;
            return "This network has a sweatbox: training aircraft that you control. Open it with \"" + EntryText + "\" in the menu bar.";
        }

        // Opens the window, or brings the one that is open to the front. Any thread; does not wait, does not throw.
        public void Open()
        {
            lock (mu)
            {
                if (!used || broken || ended || host.Closed)
                    return;
                if (thread == null)
                    Start();
                else if (window == IntPtr.Zero || !SbxNative.PostMessageW(window, SweatboxWindow.WM_SHOW_AGAIN, IntPtr.Zero, IntPtr.Zero))
                    again = true;
            }
        }

        private void Start()
        {
            again = false;
            window = IntPtr.Zero;
            threadId = 0;
            thread = new Thread(Run) { Name = "openfsd sweatbox", IsBackground = true };
            thread.SetApartmentState(ApartmentState.STA); // for the dialogs for files
            thread.Start();
        }

        private void Run()
        {
            try
            {
                lock (mu)
                    threadId = SbxNative.GetCurrentThreadId();
                SbxNative.OwnDpi();
                // Both for this thread alone. A fault in the window is not one of the client's, nor of the adapter's.
                Application.SetUnhandledExceptionMode(UnhandledExceptionMode.CatchException, true);
                Application.ThreadException += (o, e) => Fault(e.Exception);
                using (var w = new SweatboxWindow(host, this))
                    Application.Run(w);
            }
            catch (Exception e) when (!(e is ThreadAbortException))
            {
                Fault(e);
            }
            finally
            {
                if (!broken)
                    host.Log.Write("sweatbox: the window is closed");
                lock (mu)
                {
                    thread = null;
                    window = IntPtr.Zero;
                    if (again && !ended && !broken && !host.Closed)
                        Start();
                }
            }
        }

        private void Fault(Exception e)
        {
            if (broken)
                return;
            broken = true;
            host.Log.Write("sweatbox: its window closed after a fault, and does not open again: " + e);
            Application.ExitThread();
        }

        // ---- from the window ----

        internal void Opened(IntPtr h)
        {
            lock (mu)
            {
                window = h;
                again = false;
            }
            host.Log.Write("sweatbox: the window is open");
        }

        // Who wants it from now on wants a new one; and so does who asked after it had been told to close.
        internal void Closing(IntPtr h)
        {
            lock (mu)
            {
                SbxNative.MSG m;
                window = IntPtr.Zero;
                if (SbxNative.PeekMessageW(out m, h, SweatboxWindow.WM_SHOW_AGAIN, SweatboxWindow.WM_SHOW_AGAIN, 1))
                    again = true;
            }
        }

        // Around every dialog.
        internal T Asking<T>(Func<T> dialog)
        {
            Interlocked.Increment(ref asking);
            try
            {
                return dialog();
            }
            finally
            {
                Interlocked.Decrement(ref asking);
            }
        }

        // ---- the end ----

        // The adapter has failed, or the client ends: then before the session does, and wait.
        internal void End(bool wait)
        {
            Thread t;
            lock (mu)
            {
                ended = true;
                t = thread;
            }
            if (t == null || t == Thread.CurrentThread)
                return;
            if (wait)
                WaitFor(t);
            else
                new Thread(() => WaitFor(t)) { Name = "close the sweatbox", IsBackground = true }.Start();
        }

        private void WaitFor(Thread t)
        {
            var clock = Stopwatch.StartNew();
            long asked = -100;
            bool said = false;
            for (;;)
            {
                if (clock.ElapsedMilliseconds - asked >= 50)
                {
                    asked = clock.ElapsedMilliseconds;
                    Leave(asked < AskMs);
                }
                if (t.Join(10))
                {
                    if (said)
                        host.Log.Write("sweatbox: that took " + clock.ElapsedMilliseconds + " ms");
                    return;
                }
                string where = Volatile.Read(ref asking) != 0 ? ": it is in a dialog" : "";
                if (clock.ElapsedMilliseconds > EndMs) // it ends with the process, and the session answers it nothing any more
                {
                    host.Log.Write("sweatbox: its window does not close" + where);
                    return;
                }
                if (clock.ElapsedMilliseconds > SlowMs && !said)
                {
                    said = true;
                    host.Log.Write("sweatbox: its window takes long to close" + where);
                }
            }
        }

        // A step towards the thread's end. Its loops end by a message, but not while it is in a dialog: that one
        // is cancelled, as its user would do it, and one over another first.
        private void Leave(bool dialogs)
        {
            uint id;
            IntPtr top;
            lock (mu)
            {
                id = threadId;
                top = window;
            }
            if (id == 0)
                return;
            if (!dialogs || Volatile.Read(ref asking) == 0)
            {
                SbxNative.PostThreadMessageW(id, SbxNative.WM_QUIT, IntPtr.Zero, IntPtr.Zero);
                return;
            }
            IntPtr of = top;
            for (int deep = 0; of != IntPtr.Zero && deep < 8; deep++)
            {
                IntPtr found = DialogOf(id, of);
                if (found == IntPtr.Zero)
                    break;
                of = found;
            }
            const int cancel = 2, no = 7;
            if (of != top) // one that has a "no" has no "cancel"
                SbxNative.PostMessageW(of, SbxNative.WM_COMMAND, (IntPtr)(SbxNative.GetDlgItem(of, no) != IntPtr.Zero &&
                    SbxNative.GetDlgItem(of, cancel) == IntPtr.Zero ? no : cancel), IntPtr.Zero);
        }

        private static unsafe IntPtr DialogOf(uint thread, IntPtr owner)
        {
            IntPtr found = IntPtr.Zero;
            SbxNative.EachWindow each = (h, l) =>
            {
                char* name = stackalloc char[16];
                if (SbxNative.GetWindow(h, 4) == owner && SbxNative.IsWindowVisible(h) && SbxNative.GetClassNameW(h, name, 16) > 0 && new string(name) == "#32770")
                    found = h;
                return found == IntPtr.Zero;
            };
            SbxNative.EnumThreadWindows(thread, each, IntPtr.Zero);
            GC.KeepAlive(each);
            return found;
        }
    }
}
