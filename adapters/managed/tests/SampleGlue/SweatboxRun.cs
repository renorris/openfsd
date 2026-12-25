// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: a user at the sweatbox's window. The one who presses is the same as for the native adapters
// (adapters/native/tests/sample/drive.cpp), as a library beside the adapter; this starts it once the client is
// online, and ends the client when it is done. The options come from adapters/native/tests/run.c.
using System;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows.Forms;
using Openfsd.Adapters;

namespace SampleGlue
{
    internal static unsafe class SweatboxRun
    {
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void Do();

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate int Ask();

        [DllImport("sweatbox-drive.dll", CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Ansi)]
        private static extern int drive_start(IntPtr main, [MarshalAs(UnmanagedType.LPWStr)] string file, string mode, string files, int* ticks,
            Do fail, Ask entry, Do open, Do settle);

        [DllImport("sweatbox-drive.dll", CallingConvention = CallingConvention.Cdecl)]
        private static extern int drive_done();

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
        private static extern IntPtr LoadLibraryW(string path);

        private const string Variable = "OPENFSD_SAMPLE_RUN_";
        private static Do fail, open, settle; // the driver has them as long as it runs
        private static Ask entry;

        private static string Get(string name)
        {
            return Environment.GetEnvironmentVariable(Variable + name) ?? "";
        }

        public static string Mode { get { return Get("MODE"); } }

        // In the launcher: --mode, --out and --files, kept for the client's domain, which is in the same process.
        public static string[] Arguments(string[] given)
        {
            for (int i = 0; i + 1 < given.Length; i += 2)
                Environment.SetEnvironmentVariable(Variable + given[i].TrimStart('-').ToUpperInvariant(), given[i + 1]);
            return new[] { "600", Mode };
        }

        public static void Start(AdapterHost host)
        {
            var main = Application.OpenForms.Cast<Form>().First(f => f.Controls.OfType<MenuStrip>().Any());
            var item = main.Controls.OfType<MenuStrip>().First().Items["OpenfsdSweatbox"];
            if (LoadLibraryW(Path.Combine(host.Options.AdapterDir, "sweatbox-drive.dll")) == IntPtr.Zero)
                throw new InvalidOperationException("no sweatbox-drive.dll");
            var ticks = (int*)Marshal.AllocHGlobal(sizeof(int)); // until the process ends
            *ticks = 0;
            fail = () => host.Fail("a fault for the test: sweatbox");
            entry = () => item.Available ? 1 : 0;
            open = () => main.BeginInvoke((Action)item.PerformClick);
            settle = () =>
            {
                for (int i = 0; i < 2; i++) // what a finalizer lets go of goes with the second
                {
                    GC.Collect();
                    GC.WaitForPendingFinalizers();
                }
            };
            if (drive_start(main.Handle, Get("OUT"), Mode, Get("FILES"), ticks, fail, entry, open, settle) != 0)
                throw new InvalidOperationException("the driver does not start");
            var t = new System.Windows.Forms.Timer { Interval = 50 };
            t.Tick += (o, e) =>
            {
                ++*ticks;
                if (drive_done() == 0)
                    return;
                t.Stop();
                string once = Path.Combine(host.StateDir, "again.txt");
                if (Mode == "sweatbox-restart" && !File.Exists(once))
                {
                    File.WriteAllText(once, "");
                    host.RestartClient();
                }
                else if (Mode == "sweatbox-quit")
                    new Thread(() => Environment.Exit(7)).Start(); // the client's thread goes on until it is cut off
                else
                    main.Close();
            };
            t.Start();
        }
    }
}
