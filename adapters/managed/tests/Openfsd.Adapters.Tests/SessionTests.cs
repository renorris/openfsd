// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// OaSession against the stand-in library (tests/fake/fake_oa.c), which gives back what it is given.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading;

namespace Openfsd.Adapters.Tests
{
    // A UI thread's queue, run by hand.
    internal sealed class Queue : SynchronizationContext
    {
        private readonly Queue<KeyValuePair<SendOrPostCallback, object>> q = new Queue<KeyValuePair<SendOrPostCallback, object>>();
        public int Posts;

        public override void Post(SendOrPostCallback d, object state)
        {
            lock (q)
            {
                q.Enqueue(new KeyValuePair<SendOrPostCallback, object>(d, state));
                Posts++;
            }
        }

        public int Run()
        {
            int n = 0;
            for (; ; n++)
            {
                KeyValuePair<SendOrPostCallback, object> w;
                lock (q)
                {
                    if (q.Count == 0)
                        return n;
                    w = q.Dequeue();
                }
                w.Key(w.Value);
            }
        }
    }

    public static class SessionTests
    {
        [DllImport(OaNative.Dll, CallingConvention = CallingConvention.Cdecl)]
        private static extern int fake_live();

        [DllImport(OaNative.Dll, CallingConvention = CallingConvention.Cdecl)]
        private static extern void fake_burst(IntPtr k, int n);

        [DllImport(OaNative.Dll, CallingConvention = CallingConvention.Cdecl)]
        private static extern IntPtr fake_seen(IntPtr k);

        internal static IntPtr Raw(OaSession s)
        {
            var h = (SafeHandle)typeof(OaSession).GetField("k", System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.NonPublic).GetValue(s);
            return h.DangerousGetHandle();
        }

        private static Action<string> logged = t => { };

        private static OaSession New(List<OaEvent> got, Queue q, List<string> log = null)
        {
            var s = new OaSession(new OaSettings
            {
                JoinLink = "openfsd://127.0.0.1:6810#key", StateDir = "/tmp/é", ClientName = "Test 1.0", P2PGroup = "GRP",
                P2P = OaNative.OA_P2P_GROUP, HoldSeconds = 61, PositionMs = 5000, LogLevel = OaNative.OA_LOG_DEBUG,
                Language = "pt-BR", LanguageChosen = true,
            }, (l, t) =>
            {
                log?.Add(l + " " + t);
                logged(t);
            });
            s.Handler = got.Add;
            if (q != null)
                s.Pump(q);
            return s;
        }

        private static OaSession Online(List<OaEvent> got, Queue q)
        {
            var s = New(got, q);
            Assert.True(s.Connect(new OaLogin { Callsign = "VPT123", Cid = 5 }), "connect");
            q.Run();
            got.Clear();
            return s;
        }

        public static void ConfigArrives()
        {
            var log = new List<string>();
            using (var s = New(new List<OaEvent>(), null, log))
                Assert.Equal("openfsd://127.0.0.1:6810#key|/tmp/é|Test 1.0|GRP|1|61|5000|0|pt-BR|1", OaNative.Str(fake_seen(Raw(s))));
            Assert.Equal("2 a line from the library: é", log[0]);
            Assert.Equal("openfsd-adapter fake", OaSession.LibraryVersion);
        }

        public static void RefusalHasTheReason()
        {
            var e = Assert.Throws<InvalidOperationException>(() => new OaSession(new OaSettings { JoinLink = "http://x" }, null));
            Assert.Equal("bad join link: http://x", e.Message);
        }

        public static void ConnectAndLeave()
        {
            var got = new List<OaEvent>();
            var q = new Queue();
            using (var s = New(got, q))
            {
                Assert.True(!s.Connect(new OaLogin { Callsign = "" }), "an empty callsign is refused");
                Assert.True(s.Connect(new OaLogin { Callsign = "VPT123", Password = "pä", RealName = "Ann Ø", Role = OaRole.Atc, Cid = 5, Rating = 4, SimType = 25 }), "connect");
                Assert.Equal("VPT123|pä|Ann Ø|2|5|4|25", OaNative.Str(fake_seen(Raw(s))));
                Assert.Equal(0, got.Count, "nothing before the UI thread runs");
                q.Run();
                Assert.Equal("Connecting Online PeerAppear", string.Join(" ", got.Select(e => e.Type)));
                Assert.Equal(0x1122334455667788ul, got[1].Session);
                Assert.True(!got[1].Again, "first time online");
                var p = got[2].Peer;
                Assert.Equal("7 1007 25 Pilot 3 False PEER7 LABEL7 A320", string.Join(" ", p.Session, p.Cid, p.SimType, p.Kind, p.Rating, p.Verified, p.Callsign, p.Label, p.Aircraft));
                Assert.Equal(new string('n', 128), p.RealName);
                Assert.True(p.IsAircraft, "an aircraft");
                Assert.Equal(53.42, got[2].Pose.lat);
                Assert.Equal(77u, got[2].Pose.age_ms);
                got.Clear();
                s.Disconnect();
                q.Run();
                Assert.Equal("PeerLeave Offline", string.Join(" ", got.Select(e => e.Type)));
                Assert.Equal(OaLeave.LoggedOff, got[0].Code);
                Assert.Equal("0 6 bye", got[1].Code + " " + got[1].Error + " " + got[1].Text);
            }
        }

        public static void MessagesComeBackWhole()
        {
            var got = new List<OaEvent>();
            var q = new Queue();
            using (var s = Online(got, q))
            {
                var m = new OaMessage
                {
                    Type = OaMessageType.FlightPlan, To = 0x8000000000000001, Target = 3, Op = 4, Dest = OaDest.Frequency, Code = -5, Flags = 6,
                    Facility = 7, RangeNm = 8, Revision = 9, FreqKhz = new uint[] { 122800, 118600, 1, 2, 3, 4, 5, 6 }, ToName = "TO", TargetName = "TGT",
                    Name = "NAME", Text = "text é", Args = Enumerable.Range(0, 32).Select(i => "a" + i).ToArray(),
                    Plan = new OaPlan
                    {
                        Rules = "I", Aircraft = "A320", Tas = "450", Dep = "EIDW", DepTime = "1200", ActDepTime = "1201", Alt = "FL350", Dest = "EGLL",
                        HrsEnroute = "1", MinEnroute = "10", HrsFuel = "3", MinFuel = "30", Alternate = "EGKK", Remarks = "/v/", Route = "LIFFY UL975 WAL",
                    },
                };
                Assert.True(s.Send(m), "send");
                q.Run();
                var r = got.Single().Message;
                Assert.Equal(99ul, r.From);
                Assert.Equal("ECHO", r.FromName);
                foreach (var f in typeof(OaMessage).GetFields().Where(f => f.Name != "From" && f.Name != "FromName" && f.Name != "Plan"))
                    Assert.Equal(Show(f.GetValue(m)), Show(f.GetValue(r)), f.Name);
                foreach (var f in typeof(OaPlan).GetFields())
                    Assert.Equal(f.GetValue(m.Plan), f.GetValue(r.Plan), f.Name);
                got.Clear();
                Assert.True(s.Send(new OaMessage { Type = OaMessageType.Text }), "an empty message");
                q.Run();
                Assert.Equal("", got.Single().Message.Text, "never null");
                Assert.Equal(0, got.Single().Message.Args.Length);
                Assert.True(!s.Send(new OaMessage { Args = new string[33] }), "too many arguments");
            }
        }

        // What the network sends is safe to show before the glue sees it.
        public static void TextIsCleaned()
        {
            var got = new List<OaEvent>();
            var q = new Queue();
            using (var s = Online(got, q))
            {
                Assert.True(s.Send(new OaMessage
                {
                    Type = OaMessageType.Text, Text = "a\r\nb\u202e" + new string('x', 5000), Name = "n\u0007", Args = new[] { "{\"k\":\"v\u200f\"}" },
                    Plan = new OaPlan { Remarks = "r\n" },
                }), "send");
                q.Run();
                var m = got.Single().Message;
                Assert.True(m.Text.StartsWith("a bxxx") && m.Text.Length == NetText.MessageLength, "text");
                Assert.Equal("n  {\"k\":\"v\"} r ", m.Name + " " + m.Args[0] + " " + m.Plan.Remarks);
            }
        }

        // The library decides who belongs to it, by the number this binding was built with.
        public static unsafe void LibraryOfAnotherBuild()
        {
            var cfg = OaNative.Defaults();
            Assert.Equal(OaNative.OA_ABI, cfg.abi);
            Assert.Equal((uint)sizeof(OaNative.oa_config), cfg.size);
            Assert.Equal(60, cfg.hold_s);
            cfg.abi++;
            byte* err = stackalloc byte[64];
            using (var k = OaNative.oa_new(&cfg, err, (UIntPtr)64))
                Assert.True(k.IsInvalid, "refused");
            Assert.Equal("ABI " + cfg.abi + ", not " + OaNative.OA_ABI, OaNative.Str(err, 64));
        }

        private static string Show(object o)
        {
            var a = o as Array;
            return a == null ? Convert.ToString(o) : string.Join(",", a.Cast<object>());
        }

        public static void OwnAircraftAndPose()
        {
            var got = new List<OaEvent>();
            var q = new Queue();
            using (var s = Online(got, q))
            {
                object own = new OaOwn();
                int n = 1;
                foreach (var f in typeof(OaOwn).GetFields())
                    f.SetValue(own, f.FieldType == typeof(double) ? n++ + 0.5 : (object)n++);
                var o = (OaOwn)own;
                Assert.True(s.SetOwn(ref o), "set own");
                OaPose p;
                Assert.True(s.PoseNow(7, out p), "pose");
                foreach (var f in typeof(OaOwn).GetFields().Where(f => f.Name != "have_velocity" && f.Name != "have_pressure_alt"))
                    Assert.Equal(f.GetValue(o), typeof(OaPose).GetField(f.Name).GetValue(p), f.Name);
                Assert.Equal(250.5, p.gs_kt);
                Assert.Equal(90.25, p.track);
                Assert.True(!s.PoseNow(8, out p), "nobody there");
            }
        }

        public static void ControllerPeersStatus()
        {
            var got = new List<OaEvent>();
            var q = new Queue();
            using (var s = Online(got, q))
            {
                Assert.True(s.SetController(new OaController
                {
                    Facility = 5, RangeNm = 150, FreqKhz = new uint[] { 119550, 121500 }, Lat = new[] { 53.42, 52.7 }, Lon = new[] { -6.27, -8.92 },
                }), "controller");
                q.Run();
                Assert.Equal("5|150|119550|121500|53.42,-6.27|52.70,-8.92", got.Single().Text);
                var all = s.Peers();
                Assert.Equal(700, all.Length);
                Assert.Equal("PEER700", all[699].Callsign);
                Assert.Equal("PEER7", s.Find("PEER7").Callsign);
                Assert.True(s.Find("NOBODY") == null, "not found");
                var st = s.Status();
                Assert.Equal("Online False True 11 12 13 14.5 15 16 17 18 19 20 21 VPT123", string.Join(" ", st.State, st.Holding, st.DeviceLogin, st.Peers,
                    st.PeersDirect, st.RttMs, st.DemandHz.ToString(System.Globalization.CultureInfo.InvariantCulture), st.Events, st.MessagesIn, st.MessagesOut,
                    st.StatesIn, st.StatesOut, st.Reconnects, st.Resumes, st.Callsign));
                s.Abandon();
                Assert.True(s.Status().Holding && s.Status().State == OaState.Offline, "held");
            }
        }

        // A burst reaches the handler whole and in order, in several turns of the UI thread.
        public static void BurstKeepsOrderAndYields()
        {
            var got = new List<OaEvent>();
            var q = new Queue();
            using (var s = Online(got, q))
            {
                int before = q.Posts;
                s.Handler = e =>
                {
                    got.Add(e);
                    if (got.Count % 10 == 0)
                        Thread.Sleep(1);
                };
                fake_burst(Raw(s), 400);
                Assert.Equal(1, q.Posts - before, "one post for many wakes");
                Assert.True(q.Run() > 1, "the UI thread gets a turn in between");
                Assert.Equal(string.Join(",", Enumerable.Range(0, 400)), string.Join(",", got.Select(e => e.Message.Text)));
            }
        }

        // Wakes from another thread while the UI thread drains: none is lost.
        public static void NoWakeIsLost()
        {
            var got = new List<OaEvent>();
            var q = new Queue();
            using (var s = Online(got, q))
            {
                var k = Raw(s);
                for (int round = 0; round < 200; round++)
                {
                    fake_burst(k, 3);
                    var t = new Thread(() => q.Run());
                    t.Start();
                    t.Join();
                }
                Assert.Equal(600, got.Count);
            }
        }

        // A handler that opens a dialog runs the queue again: no event overtakes another.
        public static void NestedLoop()
        {
            var got = new List<string>();
            var q = new Queue();
            using (var s = Online(new List<OaEvent>(), q))
            {
                s.Handler = e =>
                {
                    got.Add("in" + e.Message.Text);
                    if (e.Message.Text == "0")
                    {
                        fake_burst(Raw(s), 1);
                        q.Run();
                    }
                    got.Add("out");
                    if (got.Count > 20)
                        throw new Exception("endless");
                    if (e.Message.Text == "0")
                        s.Handler = x => got.Add("then" + x.Message.Text);
                };
                fake_burst(Raw(s), 2);
                q.Run();
                Assert.Equal("in0 out then1 then0", string.Join(" ", got));
            }
        }

        public static void HandlerErrorsAreLogged()
        {
            var log = new List<string>();
            var q = new Queue();
            var got = new List<OaEvent>();
            using (var s = New(got, q, log))
            {
                s.Handler = e =>
                {
                    got.Add(e);
                    throw new Exception("boom");
                };
                s.Connect(new OaLogin { Callsign = "VPT123" });
                q.Run();
                Assert.Equal(3, got.Count, "the next event still comes");
                Assert.True(log.Count(l => l.Contains("boom")) == 3, "logged");
            }
        }

        // The process may end right after Dispose, so it returns when the session has logged off, also when
        // another thread began it.
        public static void DisposeWaitsForTheLogoff()
        {
            int before = fake_live();
            var s = New(new List<OaEvent>(), null);
            using (var begun = new System.Threading.ManualResetEvent(false))
            {
                logged = t =>
                {
                    if (t != "logging off")
                        return;
                    begun.Set();
                    System.Threading.Thread.Sleep(300);
                };
                try
                {
                    var other = new System.Threading.Thread(s.Dispose);
                    other.Start();
                    Assert.True(begun.WaitOne(5000), "the other thread logs off");
                    s.Dispose();
                    Assert.Equal(before, fake_live(), "logged off");
                    other.Join();
                }
                finally
                {
                    logged = t => { };
                }
            }
        }

        public static void DisposedIsQuiet()
        {
            int before = fake_live();
            var q = new Queue();
            var got = new List<OaEvent>();
            var s = Online(got, q);
            Assert.Equal(before + 1, fake_live());
            fake_burst(Raw(s), 1);
            s.Dispose();
            s.Dispose();
            Assert.Equal(before, fake_live(), "freed once");
            q.Run();
            Assert.Equal(0, got.Count, "no events after it");
            OaPose p;
            var o = new OaOwn();
            Assert.True(!s.PoseNow(7, out p) && !s.SetOwn(ref o) && !s.Send(new OaMessage()) && !s.Connect(new OaLogin { Callsign = "X" }), "calls do nothing");
            Assert.Equal(0, s.Peers().Length);
            Assert.True(s.Find("PEER7") == null, "find");
            Assert.Equal(OaState.Offline, s.Status().State);
            s.Disconnect();
        }
    }
}
