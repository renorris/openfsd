// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The client's windows, when its domain is unloaded: the frameworks leave them to the system, which
// closes them with their thread or the process, and this process stays until the new start ends.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Threading;

namespace Openfsd.Adapters.Launcher
{
    internal static class ClientWindows
    {
        private delegate bool Each(IntPtr window, IntPtr arg);

        [DllImport("user32.dll")]
        private static extern bool EnumWindows(Each each, IntPtr arg);

        [DllImport("user32.dll")]
        private static extern bool EnumThreadWindows(uint thread, Each each, IntPtr arg);

        [DllImport("user32.dll")]
        private static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);

        [DllImport("user32.dll")]
        private static extern bool IsWindowVisible(IntPtr window);

        [DllImport("user32.dll")]
        private static extern bool ShowWindowAsync(IntPtr window, int show);

        [DllImport("user32.dll")]
        private static extern bool DestroyWindow(IntPtr window);

        [DllImport("kernel32.dll")]
        private static extern uint GetCurrentThreadId();

        [DllImport("kernel32.dll")]
        private static extern uint GetCurrentProcessId();

        // Every window of this process but those of the thread that made `own` (the launcher's; Zero: none).
        // Does not wait for the threads they belong to.
        public static void Hide(IntPtr own)
        {
            uint me = GetCurrentProcessId(), ignored;
            uint mine = own == IntPtr.Zero ? 0 : GetWindowThreadProcessId(own, out ignored);
            Each each = (w, arg) =>
            {
                uint process, thread = GetWindowThreadProcessId(w, out process);
                if (process == me && thread != mine && IsWindowVisible(w))
                    ShowWindowAsync(w, 0);
                return true;
            };
            EnumWindows(each, IntPtr.Zero);
        }

        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        private static extern IntPtr SendMessageTimeoutW(IntPtr window, uint message, IntPtr w, IntPtr l, uint flags, uint ms, out IntPtr result);

        private const uint Null = 0, AbortIfHung = 2;

        // Unloading a domain aborts its threads. One that is just closing or hiding a window is called back
        // by the system, and an abort in there ends the whole process. So: wait until the client has ended,
        // now that its message loop was told to, or else until its windows are hidden and their threads wait
        // for messages. Five seconds at most.
        public static void Settle(IntPtr own, WaitHandle ended)
        {
            var clock = Stopwatch.StartNew();
            if (ended.WaitOne(3000))
                return;
            while (clock.ElapsedMilliseconds < 5000 && !Idle(own))
                if (ended.WaitOne(100))
                    return;
        }

        [DllImport("user32.dll")]
        private static extern bool PostThreadMessageW(uint thread, uint message, IntPtr w, IntPtr l);

        // A thread that waits for messages notices an abort only when the next one comes. If that is one of
        // the client's own, say a timer, the abort strikes in the middle of handling it, where the frameworks
        // catch it. So threads with a window get empty messages until the result is disposed: these wake the
        // message loop and nothing else.
        public static IDisposable Wake(IntPtr own)
        {
            return new Timer(_ =>
            {
                bool shown;
                foreach (var t in Threads(own, out shown).Keys)
                    PostThreadMessageW(t, Null, IntPtr.Zero, IntPtr.Zero);
            }, null, 0, 20);
        }

        // The threads of this process that have a window, each with one of them; not that of the launcher's.
        private static Dictionary<uint, IntPtr> Threads(IntPtr own, out bool shown)
        {
            uint me = GetCurrentProcessId(), ignored;
            uint mine = own == IntPtr.Zero ? 0 : GetWindowThreadProcessId(own, out ignored);
            var threads = new Dictionary<uint, IntPtr>();
            bool visible = false;
            Each each = (w, arg) =>
            {
                uint process, thread = GetWindowThreadProcessId(w, out process);
                if (process != me || thread == mine)
                    return true;
                threads[thread] = w;
                visible |= IsWindowVisible(w);
                return true;
            };
            EnumWindows(each, IntPtr.Zero);
            shown = visible;
            return threads;
        }

        // False also when it has no window left: then it is about to end.
        private static bool Idle(IntPtr own)
        {
            bool shown;
            var threads = Threads(own, out shown);
            if (shown)
                Hide(own); // it has opened another one
            if (shown || threads.Count == 0)
                return false;
            foreach (var w in threads.Values)
            {
                IntPtr result;
                if (SendMessageTimeoutW(w, Null, IntPtr.Zero, IntPtr.Zero, AbortIfHung, 200, out result) == IntPtr.Zero)
                    return false;
            }
            return true;
        }

        // Those of the calling thread.
        public static void CloseMine()
        {
            var all = new List<IntPtr>();
            Each each = (w, arg) =>
            {
                all.Add(w);
                return true;
            };
            EnumThreadWindows(GetCurrentThreadId(), each, IntPtr.Zero);
            foreach (var w in all)
                DestroyWindow(w);
        }
    }
}
