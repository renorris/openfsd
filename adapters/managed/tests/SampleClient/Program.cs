// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: see SampleClient.csproj. Prints what it shows to sample-client.log beside the state
// directory it is given (its first argument), then quits after the seconds in its second (20). With a third,
// "restart", it first starts itself again, once, and closes; with "restart-catch" it does so in a catch
// block and stays; with "restart-com" it has COM objects that let go when it is unloaded, and with
// "restart-stuck" a finalizer that never ends; with "press" it disconnects once online and presses Connect again and again; with
// "crash" its simulator crashes once it is online; with
// "settings" it only writes its user settings; with "sweatbox-classic" its controls look as they did before
// Windows XP. SAMPLE_CLIENT_PLUGIN names a plug-in to load
// (tests/SamplePlugin).
using System;
using System.Collections.Generic;
using System.Configuration;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows.Forms;

namespace SampleClient
{
    public sealed class Network
    {
        public event Action<string> Appeared, Left, Text;
        public event Action Connected;
        public event Action<string> Disconnected;

        // A method that only throws is one that older versions of Harmony cannot hook.
        private static void Reached()
        {
            throw new InvalidOperationException("the sample client reached its own network code");
        }

        public void Connect(string callsign)
        {
            Reached();
        }

        public void Disconnect()
        {
            Reached();
        }

        public void SendText(string to, string text)
        {
            Reached();
        }

        public void SimulatorCrashed()
        {
            Reached();
        }

        public void OnAppeared(string cs) { Appeared?.Invoke(cs); }
        public void OnLeft(string cs) { Left?.Invoke(cs); }
        public void OnText(string s) { Text?.Invoke(s); }
        public void OnConnected() { Connected?.Invoke(); }
        public void OnDisconnected(string why) { Disconnected?.Invoke(why); }
    }

    public sealed class Prefs : ApplicationSettingsBase
    {
        [UserScopedSetting, DefaultSettingValue("")]
        public string Note
        {
            get { return (string)this["Note"]; }
            set { this["Note"] = value; }
        }

        public static string File
        {
            get { return ConfigurationManager.OpenExeConfiguration(ConfigurationUserLevel.PerUserRoamingAndLocal).FilePath; }
        }
    }

    public static class Restarter
    {
        public static void StartAgain()
        {
            throw new InvalidOperationException("the sample client started itself");
        }
    }

    // Belongs to the thread that made it, and calls it when it is finalized.
    public sealed class ComObject
    {
        public static readonly List<ComObject> All = new List<ComObject>();
        private readonly object com = Activator.CreateInstance(Type.GetTypeFromProgID("Scripting.Dictionary", true));

        ~ComObject()
        {
            try
            {
                com.GetType().InvokeMember("RemoveAll", System.Reflection.BindingFlags.InvokeMethod, null, com, null);
            }
            catch (Exception)
            {
                // it can be gone already
            }
        }
    }

    public sealed class Stuck
    {
        public static Stuck One;

        ~Stuck()
        {
            Thread.Sleep(Timeout.Infinite);
        }
    }

    public sealed class MainForm : Form
    {
        public readonly Network Net = new Network();
        public readonly HashSet<string> Traffic = new HashSet<string>();
        private readonly string log;

        private delegate bool Each(IntPtr window, IntPtr arg);

        [DllImport("user32.dll")]
        private static extern bool EnumWindows(Each each, IntPtr arg);

        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        private static extern int GetWindowTextW(IntPtr window, StringBuilder text, int cap);

        [DllImport("user32.dll")]
        private static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);

        // Windows of another start of this program.
        private int Others()
        {
            int n = 0, me = System.Diagnostics.Process.GetCurrentProcess().Id;
            Each each = (w, arg) =>
            {
                var t = new StringBuilder(100);
                uint process;
                GetWindowThreadProcessId(w, out process);
                if (process != me && GetWindowTextW(w, t, t.Capacity) > 0 && t.ToString() == Text)
                    n++;
                return true;
            };
            EnumWindows(each, IntPtr.Zero);
            return n;
        }

        private void Again(bool inCatch)
        {
            if (!inCatch)
            {
                Restarter.StartAgain();
                Close();
                return;
            }
            try
            {
                throw new InvalidOperationException();
            }
            catch (InvalidOperationException)
            {
                Restarter.StartAgain();
            }
        }

        public void Press()
        {
            Say("press");
            Try(() => Net.Connect("SMP1"));
        }

        private void Try(Action a)
        {
            try
            {
                a();
            }
            catch (Exception e)
            {
                Say("WRONG: " + e.Message);
            }
        }

        public MainForm(string log, double seconds, string restart, bool press, bool crash)
        {
            this.log = log;
            this.Text = "Sample client";
            Name = "SampleClientForm";
            var bar = new MenuStrip();
            bar.Items.Add(new ToolStripMenuItem("&File", null, (o, e) => Close()));
            bar.Items.Add(new ToolStripMenuItem("&Help"));
            Controls.Add(bar);
            MainMenuStrip = bar;
            int ui = Thread.CurrentThread.ManagedThreadId;
            Action<string> say = s => Say((Thread.CurrentThread.ManagedThreadId == ui ? "" : "WRONG THREAD ") + s);
            var prefs = new Prefs();
            Say("base " + AppDomain.CurrentDomain.BaseDirectory);
            Say("settings note [" + prefs.Note + "] in " + Prefs.File);
            prefs.Note = "openfsd";
            prefs.Save();
            Net.Connected += () =>
            {
                say("connected");
                Try(() => Net.SendText("SRV", "hello"));
                if (press)
                    Try(Net.Disconnect);
                if (crash)
                    BeginInvoke((Action)(() => Try(Net.SimulatorCrashed)));
                if (restart.Length > 0)
                    BeginInvoke((Action)(() => Again(restart == "restart-catch")));
            };
            Net.Disconnected += why => say("disconnected: " + why + "; traffic left " + Traffic.Count);
            Net.Appeared += cs => say(Traffic.Add(cs) ? "appeared " + cs : "APPEARED TWICE " + cs);
            Net.Left += cs => say(Traffic.Remove(cs) ? "left " + cs : "LEFT UNKNOWN " + cs);
            Net.Text += t => say("text " + t);
            Shown += (o, e) =>
            {
                if (Others() > 0)
                    Say("WRONG: a window of the start before is still there");
                Press();
            };
            if (press)
            {
                var again = new System.Windows.Forms.Timer { Interval = 1000 };
                again.Tick += (o, e) => Press();
                again.Start();
            }
            var quit = new System.Windows.Forms.Timer { Interval = Math.Max(1, (int)(seconds * 1000)) };
            quit.Tick += (o, e) => Close();
            quit.Start();
        }

        private void Say(string s)
        {
            File.AppendAllText(log, s + Environment.NewLine);
        }
    }

    public static class Program
    {
        [STAThread]
        public static int Main(string[] args)
        {
            string log = Path.Combine(args[0], "sample-client.log");
            string what = args.Length > 2 ? args[2] : "";
            if (what == "settings")
            {
                new Prefs { Note = "normal" }.Save();
                File.WriteAllText(log, Prefs.File + Environment.NewLine + AppDomain.CurrentDomain.BaseDirectory);
                return 0;
            }
            bool first;
            using (new Mutex(true, "openfsd-sample-client", out first))
            {
                if (!first)
                    File.AppendAllText(log, "WRONG: already running" + Environment.NewLine);
                string restart = what.StartsWith("restart", StringComparison.Ordinal) && !File.Exists(log) ? what : "";
                for (int i = 0; restart == "restart-com" && i < 10; i++)
                    ComObject.All.Add(new ComObject());
                if (restart == "restart-stuck")
                    Stuck.One = new Stuck();
                // A client that connects, or keeps its account, on its way out.
                foreach (var way in new[] { "exit", "unload" })
                {
                    EventHandler late = (o, e) =>
                    {
                        File.AppendAllText(log, way + Environment.NewLine);
                        try
                        {
                            new Network().Connect("LATE");
                        }
                        catch (Exception x)
                        {
                            File.AppendAllText(log, "WRONG: " + x.Message + Environment.NewLine);
                        }
                    };
                    if (way == "exit")
                        AppDomain.CurrentDomain.ProcessExit += late;
                    else
                        AppDomain.CurrentDomain.DomainUnload += late;
                }
                string plugin = Environment.GetEnvironmentVariable("SAMPLE_CLIENT_PLUGIN");
                if (!string.IsNullOrEmpty(plugin))
                    System.Reflection.Assembly.LoadFrom(plugin).GetType("SamplePlugin.Plugin").GetMethod("Start")
                        .Invoke(null, new object[] { (Action<string>)(s => File.AppendAllText(log, s + Environment.NewLine)) });
                if (what != "sweatbox-classic")
                    Application.EnableVisualStyles();
                Application.Run(new MainForm(log, args.Length > 1 ? double.Parse(args[1], System.Globalization.CultureInfo.InvariantCulture) : 20, restart, what == "press", what == "crash"));
            }
            return 7;
        }
    }
}
