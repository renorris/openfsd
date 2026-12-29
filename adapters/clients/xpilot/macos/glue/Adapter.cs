// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The adapter in xPilot 4 for macOS: the session, its clock, the log, and the way to the client's main thread.
//
// Threads. The client's windows, its list of aircraft and everything it is told of the network are on its main thread
// (Ui). The own aircraft comes on the thread that reads from the simulator and goes to the library from there. Voice
// has one lock (Voice.cs). The clock is a thread of its own, which only posts to the main thread.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Threading;
using Avalonia.Threading;
using Openfsd.Adapters;
using Vatsim.Xpilot.Events.EventBus;
using Vatsim.Xpilot.Ui.MessagesArea;

namespace Openfsd.Adapter.XPilot
{
    /// <summary>The client's main thread. Whoever asks for its dispatcher first decides which thread that is, so nobody
    /// here does before the client has: until Open, what is to run there waits.</summary>
    internal sealed class Ui : SynchronizationContext
    {
        public static readonly Ui Context = new Ui();
        private static readonly object s_lock = new object();
        private static List<Action> s_waiting = new List<Action>();

        /// <summary>On the client's main thread, once its windows can be made.</summary>
        public static void Open()
        {
            lock (s_lock)
            {
                List<Action> all = s_waiting;
                s_waiting = null;
                if (all != null)
                    foreach (Action a in all)
                        Post(a);
            }
        }

        public override void Post(SendOrPostCallback d, object state) => Post(() => d(state));
        public override void Send(SendOrPostCallback d, object state) => Run(() => d(state));

        public static void Post(Action a)
        {
            lock (s_lock)
            {
                if (s_waiting != null)
                {
                    s_waiting.Add(a);
                    return;
                }
            }
            Dispatcher.UIThread.Post(() => Adapter.Try(a));
        }

        /// <summary>At once when this is the main thread, else as soon as it has time.</summary>
        public static void Run(Action a)
        {
            if (s_waiting == null && Dispatcher.UIThread.CheckAccess())
                Adapter.Try(a);
            else
                Post(a);
        }
    }

    internal static class Adapter
    {
        private const int StepMs = 16;

        private static readonly Stopwatch s_time = Stopwatch.StartNew();
        // The event bus holds on to nobody who listens: these do.
        private static readonly List<IDisposable> s_listeners = new List<IDisposable>();
        private static int s_ticks;
        private static Log s_log;

        public static OaSession Session { get; private set; }

        /// <summary>Seconds since the start.</summary>
        public static double Now => s_time.Elapsed.TotalSeconds;

        public static string Network => Host.Network.Length > 0 ? Host.Network : "openfsd";

        public static void Say(string line) => s_log?.Write(line);

        /// <summary>Nothing of ours may end the client: what goes wrong is in the log.</summary>
        public static void Try(Action a)
        {
            try
            {
                a();
            }
            catch (Exception x)
            {
                Say(Text.LogFailed(x.ToString()));
            }
        }

        public static void Listen<T>(Action<T> to) where T : class =>
            s_listeners.Add(EventBus.Instance.Subscribe(typeof(T), o => Try(() => to((T)o))));

        public static void Publish(object message) => EventBus.Instance.Publish(message);

        /// <summary>A line in the client's window, and in the simulator.</summary>
        public static void Note(MessageType kind, string text) => EventBus.Instance.Notify(text, kind, publishToXplane: true);

        /// <summary>Before the client's first line runs. An exception ends the client.</summary>
        public static void Start()
        {
            UseLanguage(Host.Language);
            s_log = new Log(Path.Combine(Host.StateDir, "adapter.log"));
            Say(Openfsd.Adapters.Text.LaunchLogStarted("xPilot", Host.Version));
            Voice.Check();
            Settings.Prepare();
            Session = new OaSession(new OaSettings
            {
                JoinLink = Host.Join,
                StateDir = Host.StateDir,
                ClientName = "xPilot " + Host.Version + " (openfsd)",
                P2PGroup = Host.P2pGroup.Length > 0 ? Host.P2pGroup : null,
                P2P = Host.P2p,
                HoldSeconds = Host.HoldSeconds,
                Language = Host.Language,
                LanguageChosen = Host.LanguageChosen,
            }, s_log.Library);
            Voice.Begin();
            AppDomain.CurrentDomain.ProcessExit += (sender, e) => End();
            new Thread(Clock) { Name = "openfsd clock", IsBackground = true }.Start();
#if OPENFSD_DRIVER
            Driver.Begin(); // tests
#endif
        }

        public static void UseLanguage(string tag)
        {
            Openfsd.Adapters.Text.Use(tag);
            Parts.xp_language(Openfsd.Adapters.Text.Tags[Openfsd.Adapters.Text.Now]);
        }

        /// <summary>The client's own objects are there, and its main thread runs.</summary>
        public static void Attach(Net net)
        {
            Ui.Open();
            Session.Handler = net.On;
            Session.Pump(Ui.Context);
        }

        private static void Clock()
        {
            double status = 0;
            bool half = false;
            while (true)
            {
                Thread.Sleep(StepMs);
                double now = Now;
                Try(() => Own.Step(now));
                Try(() => Voice.Step(now));
                half = !half;
                if (half && Interlocked.Exchange(ref s_ticks, 1) == 0)
                    Ui.Post(Tick);
                if (now >= status)
                {
                    status = now + 1;
                    Try(Status);
                }
            }
        }

        private static void Tick()
        {
            Interlocked.Exchange(ref s_ticks, 0);
            Net.Current?.Tick(Now);
        }

        private static unsafe void Status()
        {
            var s = new OaNative.oa_status { size = (uint)sizeof(OaNative.oa_status) };
            var v = new OaNative.oa_voice_status { size = (uint)sizeof(OaNative.oa_voice_status) };
            OaNative.oa_get_status(Session.Handle, &s);
            OaNative.oa_get_voice_status(Session.Handle, &v);
            Host.Status(&s, &v, s.state != (int)OaState.Offline);
        }

        private static void End()
        {
            Try(Voice.End);
            Try(() => Session?.Dispose()); // logs off
            s_log?.Flush(500);
        }
    }
}
