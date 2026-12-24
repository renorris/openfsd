// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: see SampleClient.csproj. Prints what it shows to sample-client.log beside the state
// directory it is given (its first argument), then quits after the seconds in its second. With a third,
// "restart", it first starts itself again, once; with "settings" it only writes its user settings.
using System;
using System.Collections.Generic;
using System.Configuration;
using System.IO;
using System.Threading;
using System.Windows.Forms;

namespace SampleClient
{
    public sealed class Network
    {
        public event Action<string> Appeared, Left, Text;
        public event Action Connected;
        public event Action<string> Disconnected;

        public void Connect(string callsign)
        {
            throw new InvalidOperationException("the sample client reached its own network code");
        }

        public void SendText(string to, string text)
        {
            throw new InvalidOperationException("the sample client reached its own network code");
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

    public sealed class MainForm : Form
    {
        public readonly Network Net = new Network();
        public readonly HashSet<string> Traffic = new HashSet<string>();
        private readonly string log;

        public MainForm(string log, double seconds, bool restart)
        {
            this.log = log;
            Text = "Sample client";
            Name = "SampleClientForm";
            int ui = Thread.CurrentThread.ManagedThreadId;
            Action<string> say = s => Say((Thread.CurrentThread.ManagedThreadId == ui ? "" : "WRONG THREAD ") + s);
            var prefs = new Prefs();
            Say("settings note [" + prefs.Note + "] in " + Prefs.File);
            prefs.Note = "openfsd";
            prefs.Save();
            Net.Connected += () =>
            {
                say("connected");
                Net.SendText("SRV", "hello");
                if (restart)
                    BeginInvoke((Action)Restarter.StartAgain);
            };
            Net.Disconnected += why => say("disconnected: " + why + "; traffic left " + Traffic.Count);
            Net.Appeared += cs => say(Traffic.Add(cs) ? "appeared " + cs : "APPEARED TWICE " + cs);
            Net.Left += cs => say(Traffic.Remove(cs) ? "left " + cs : "LEFT UNKNOWN " + cs);
            Net.Text += t => say("text " + t);
            Shown += (o, e) => Net.Connect("SMP1");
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
                File.WriteAllText(log, Prefs.File);
                return 0;
            }
            bool first;
            using (new Mutex(true, "openfsd-sample-client", out first))
            {
                if (!first)
                    File.AppendAllText(log, "WRONG: already running" + Environment.NewLine);
                bool restart = what == "restart" && !File.Exists(log);
                Application.Run(new MainForm(log, double.Parse(args[1], System.Globalization.CultureInfo.InvariantCulture), restart));
            }
            return 7;
        }
    }
}
