// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: see SampleClient.csproj. Prints what it shows to sample-client.log beside the state
// directory it is given (its first argument), then quits after the seconds in its second.
using System;
using System.Collections.Generic;
using System.IO;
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

    public sealed class MainForm : Form
    {
        public readonly Network Net = new Network();
        public readonly HashSet<string> Traffic = new HashSet<string>();
        private readonly string log;

        public MainForm(string log, double seconds)
        {
            this.log = log;
            Text = "Sample client";
            Name = "SampleClientForm";
            int ui = System.Threading.Thread.CurrentThread.ManagedThreadId;
            Action<string> say = s => Say((System.Threading.Thread.CurrentThread.ManagedThreadId == ui ? "" : "WRONG THREAD ") + s);
            Net.Connected += () =>
            {
                say("connected");
                Net.SendText("SRV", "hello");
            };
            Net.Disconnected += why => say("disconnected: " + why + "; traffic left " + Traffic.Count);
            Net.Appeared += cs => say(Traffic.Add(cs) ? "appeared " + cs : "APPEARED TWICE " + cs);
            Net.Left += cs => say(Traffic.Remove(cs) ? "left " + cs : "LEFT UNKNOWN " + cs);
            Net.Text += t => say("text " + t);
            Shown += (o, e) => Net.Connect("SMP1");
            var quit = new Timer { Interval = Math.Max(1, (int)(seconds * 1000)) };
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
            Application.Run(new MainForm(Path.Combine(args[0], "sample-client.log"), double.Parse(args[1], System.Globalization.CultureInfo.InvariantCulture)));
            return 7;
        }
    }
}
