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
            return new[] { o.StateDir }.Concat(given).ToArray();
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
            h.Patch(named("Connect"), typeof(SampleClientGlue), prefix: "Connect");
            h.Patch(named("SendText"), typeof(SampleClientGlue), prefix: "SendText");
            h.Patch(Il.One(Il.Types(h.Client).SelectMany(t => t.GetMethods(Il.All)).Where(m => m.Name == "StartAgain"), "restart"),
                typeof(SampleClientGlue), prefix: "Restart");
        }

        private static bool Restart()
        {
            host.RestartClient();
            return false;
        }

        // The client's logic asks to go online: on its UI thread, whose loop runs now.
        private static bool Connect(object __instance, string __0)
        {
            net = __instance;
            host.Session.Pump(SynchronizationContext.Current);
            host.Connect(new OaLogin { Callsign = __0, Cid = 1 });
            return false;
        }

        private static bool SendText(string __0, string __1)
        {
            host.Session.Send(new OaMessage { Type = OaMessageType.Text, Dest = OaDest.Peer, ToName = __0, Text = __1 });
            return false;
        }

        private static void OnEvent(OaEvent e)
        {
            switch (e.Type)
            {
                case OaEventType.Online:
                    if (!e.Again)
                        connected(net);
                    break;
                case OaEventType.Offline:
                    disconnected(net, e.Text);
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
