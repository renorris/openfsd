// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY, and the example to start from: joins SampleClient (tests/SampleClient) to a session.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Threading;
using System.Windows.Forms;
using Openfsd.Adapters;

[assembly: ClientAdapter(typeof(SampleGlue.SampleInfo), typeof(SampleGlue.SampleClientGlue))]

namespace SampleGlue
{
    public sealed class SampleInfo : ClientInfo
    {
        public override string Id { get { return "sample"; } }
        public override string Name { get { return "Sample client"; } }
        public override string Program { get { return "SampleClient.exe"; } }

        // A real client's hashes are constants. This one is built with the tests, which name its hash.
        public override IList<ClientBuild> Builds
        {
            get { return new[] { new ClientBuild("1.0", Environment.GetEnvironmentVariable("SAMPLE_CLIENT_SHA256") ?? "") }; }
        }

        public override string FindInstall()
        {
            return null; // the tests pass --client
        }

        public override string[] Arguments(LaunchOptions o, string[] given)
        {
            if (given.Contains("--server"))
                throw new ArgumentException("the option --server is not supported on openfsd");
            return new[] { o.StateDir }.Concat(given.Contains("--mode") ? SweatboxRun.Arguments(given) : given).ToArray();
        }
    }

    public sealed class SampleClientGlue : ClientGlue
    {
        private static AdapterHost host;
        private static Action<object, string> appeared, left, text, disconnected;
        private static Action<object> connected;
        private static object net;

        public override void Install(AdapterHost h)
        {
            host = h;
            // By shape: the class whose Connect(string) exists beside a SendText(string, string).
            var type = Il.One(Il.Types(h.Client).Where(t => Il.Methods(t).Any(m => Il.Is(m, typeof(void), typeof(string), typeof(string)))),
                "network class");
            var ms = Il.Methods(type);
            Func<string, MethodInfo> named = n => Il.One(ms.Where(m => m.Name == n), n);
            appeared = Fast.Call<Action<object, string>>(named("OnAppeared"));
            left = Fast.Call<Action<object, string>>(named("OnLeft"));
            text = Fast.Call<Action<object, string>>(named("OnText"));
            connected = Fast.Call<Action<object>>(named("OnConnected"));
            disconnected = Fast.Call<Action<object, string>>(named("OnDisconnected"));
            h.Session.Handler = OnEvent;
            h.Sweatbox.Use();
            h.Say = s => text(net, "SAY " + s);
            h.Pass(type.GetConstructors()[0], typeof(SampleClientGlue), postfix: "Made");
            h.Gate(named("Connect"), typeof(SampleClientGlue), "Connect", byUser: true);
            h.Gate(named("Disconnect"), typeof(SampleClientGlue), "Disconnect", byUser: true);
            h.Gate(named("SendText"), typeof(SampleClientGlue), "SendText", byUser: false);
            h.Pass(named("SimulatorCrashed"), typeof(SampleClientGlue), prefix: "Abandon");
            if (Break == "gate")
                try
                {
                    h.Gate(null, typeof(SampleClientGlue), "Connect", byUser: true);
                }
                catch (Exception)
                {
                    // even so, the client must not start
                }
            h.Pass(Il.One(Il.Types(h.Client).SelectMany(t => t.GetMethods(Il.All)).Where(m => m.Name == "StartAgain"), "restart"),
                typeof(SampleClientGlue), prefix: "Restart");
            // Last: it makes the network, and a hook compiles its target at once. A small method without a hook of its
            // own by then, such as the network's constructor, can become part of it, and a later hook never runs.
            h.Pass(Il.One(Il.Types(h.Client).Where(t => typeof(Form).IsAssignableFrom(t)), "window").GetConstructors()[0], typeof(SampleClientGlue),
                postfix: "WindowMade");
            if (Break == "start")
                h.Fail("a fault for the test: start");
        }

        private static void Made(object __instance)
        {
            net = net ?? __instance;
        }

        private static void WindowMade(Form __instance)
        {
            host.Sweatbox.Entry(__instance.Controls.OfType<MenuStrip>().First());
        }

        // For the tests: where this glue throws. "start": it fails before the client runs; "early": at the
        // first connect; "online": at the first text; "after": at the connect that follows a disconnect;
        // "gate": a gate has no target. "unpatch" stands for a plug-in that takes everyone's hooks away.
        private static readonly string Break = Environment.GetEnvironmentVariable("OPENFSD_SAMPLE_BREAK") ?? "";
        private static bool disconnectedOnce;

        private static void BreakAt(string where)
        {
            if (Break == where)
                throw new InvalidOperationException("a fault for the test: " + where);
        }

        private static bool Disconnect()
        {
            disconnectedOnce = true;
            host.Session.Disconnect();
            return false;
        }

        private static bool Abandon()
        {
            host.Session.Abandon();
            return false;
        }

        private static bool Restart()
        {
            host.RestartClient();
            return false;
        }

        // Offline, if the client was told that it is online: that has given it a thread of its own.
        public override void Failed()
        {
            if (!told)
                return;
            told = false;
            if (SynchronizationContext.Current == ui)
                disconnected(net, "the adapter has stopped");
            else
                ui.Post(_ => disconnected(net, "the adapter has stopped"), null);
        }

        private static bool told;
        private static SynchronizationContext ui;

        // The client's logic asks to go online: on its UI thread, whose loop runs now.
        private static bool Connect(object __instance, string __0)
        {
            net = __instance;
            BreakAt(disconnectedOnce ? "after" : "early");
            host.Session.Pump(ui = SynchronizationContext.Current);
            host.Connect(new OaLogin { Callsign = __0, Cid = 1 });
            return false;
        }

        private static bool SendText(string __0, string __1)
        {
            BreakAt("online");
            if (Break == "unpatch")
                new HarmonyLib.Harmony("a plug-in").UnpatchAll();
            host.Session.Send(new OaMessage { Type = OaMessageType.Text, Dest = OaDest.Peer, ToName = __0, Text = __1 });
            return false;
        }

        private static void OnEvent(OaEvent e)
        {
            switch (e.Type)
            {
                case OaEventType.Online:
                    if (!told && SweatboxRun.Mode.Length > 0)
                        SweatboxRun.Start(host);
                    told = true;
                    if (!e.Again)
                        connected(net);
                    break;
                case OaEventType.Offline:
                    told = false;
                    disconnected(net, e.Text);
                    break;
                case OaEventType.Sweatbox:
                    string news = host.Sweatbox.News();
                    if (news != null)
                        host.Log.Write("sample: news: " + news);
                    break;
                case OaEventType.PeerAppear:
                    appeared(net, e.Peer.Callsign);
                    break;
                case OaEventType.PeerLeave:
                    left(net, e.Peer.Callsign);
                    break;
                case OaEventType.Message:
                    if (e.Message.Type == OaMessageType.Text)
                        text(net, e.Message.FromName + ": " + e.Message.Text);
                    break;
            }
        }
    }
}
