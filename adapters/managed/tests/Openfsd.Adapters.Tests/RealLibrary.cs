// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The binding against the real openfsd_adapter.dll and a test server, with adapter-probe as the other
// users: every field that crosses the library's boundary is set to a value of its own on one side and
// compared on the other. By hand, x86 and x64, with the real library in place of the stand-in:
//   Openfsd.Adapters.Tests --real JOIN ADAPTER-PROBE PASSWORD PILOT-CID OTHER-PILOT-CID CONTROLLER-CID
// The controller's account needs a rating of S2 (3) or higher.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;

namespace Openfsd.Adapters.Tests
{
    // One adapter-probe process: commands in, one JSON object per line out.
    internal sealed class Probe : IDisposable
    {
        private readonly Process p;
        private readonly List<string> lines = new List<string>();
        private int seen;

        public Probe(string exe, string join, string state)
        {
            Directory.CreateDirectory(state);
            p = Process.Start(new ProcessStartInfo(exe, "--join " + join + " --state \"" + state + "\" --p2p off --log error")
            {
                UseShellExecute = false,
                RedirectStandardInput = true,
                RedirectStandardOutput = true,
                StandardOutputEncoding = Encoding.UTF8,
            });
            p.OutputDataReceived += (o, e) =>
            {
                lock (lines)
                {
                    if (e.Data != null)
                        lines.Add(e.Data);
                }
            };
            p.BeginOutputReadLine();
        }

        // Bytes, because .NET Framework writes a program's input in the console's code page.
        public void Do(params string[] commands)
        {
            foreach (string c in commands)
            {
                byte[] b = Encoding.UTF8.GetBytes(c + "\n");
                p.StandardInput.BaseStream.Write(b, 0, b.Length);
            }
            p.StandardInput.BaseStream.Flush();
        }

        // The next line that contains all of these; lines before it are not looked at again.
        public string Wait(params string[] parts)
        {
            var clock = Stopwatch.StartNew();
            while (clock.Elapsed.TotalSeconds < 15)
            {
                lock (lines)
                {
                    for (int i = seen; i < lines.Count; i++)
                        if (parts.All(lines[i].Contains))
                        {
                            seen = i + 1;
                            return lines[i];
                        }
                }
                Thread.Sleep(10);
            }
            lock (lines)
                throw new Exception("adapter-probe did not say " + string.Join(" ", parts) + "; its last lines: " +
                    string.Join(" | ", lines.Skip(Math.Max(0, lines.Count - 6))));
        }

        public void Dispose()
        {
            try
            {
                p.StandardInput.Close();
                if (!p.WaitForExit(5000))
                    p.Kill();
            }
            catch (InvalidOperationException)
            {
            }
        }
    }

    internal static class RealLibrary
    {
        private static readonly List<OaEvent> Events = new List<OaEvent>();

        private sealed class Direct : SynchronizationContext
        {
            public override void Post(SendOrPostCallback d, object state)
            {
                ThreadPool.QueueUserWorkItem(_ => d(state));
            }
        }

        // The first event like this, taken out of the list; two users' events may come in either order.
        private static OaEvent Wait(string what, Func<OaEvent, bool> f)
        {
            var clock = Stopwatch.StartNew();
            while (clock.Elapsed.TotalSeconds < 15)
            {
                lock (Events)
                {
                    int i = Events.FindIndex(e => f(e));
                    if (i >= 0)
                    {
                        var e = Events[i];
                        Events.RemoveAt(i);
                        return e;
                    }
                }
                Thread.Sleep(10);
            }
            lock (Events)
                throw new Exception("no event: " + what + "; the last ones: " +
                    string.Join(", ", Events.Skip(Math.Max(0, Events.Count - 8)).Select(e => e.Type + " " + e.Text + e.Message?.Text)));
        }

        private static OaMessage WaitMessage(OaMessageType t, string from)
        {
            return Wait(t + " from " + from, e => e.Type == OaEventType.Message && e.Message.Type == t &&
                (from == null || e.Message.FromName == from)).Message;
        }

        private static void Near(double want, double got, double by, string what)
        {
            if (!(Math.Abs(want - got) <= by))
                throw new Exception(what + ": expected " + want.ToString(CultureInfo.InvariantCulture) + " +- " +
                    by.ToString(CultureInfo.InvariantCulture) + ", got " + got.ToString(CultureInfo.InvariantCulture));
        }

        private static double Num(string json, string key)
        {
            var m = Regex.Match(json, "\"" + key + "\":(-?[0-9.]+)");
            if (!m.Success)
                throw new Exception("no number " + key + " in " + json);
            return double.Parse(m.Groups[1].Value, CultureInfo.InvariantCulture);
        }

        private static OaOwn Own(double t)
        {
            // Flying straight and level enough: north-east at 100 m/s, climbing 5 m/s.
            double v = 100 * Math.Sqrt(0.5);
            return new OaOwn
            {
                have_velocity = 1,
                lat = 53.45 + v * t / 111194.93,
                lon = -6.25 + v * t / (111194.93 * Math.Cos(53.45 * Math.PI / 180)),
                alt_ft = 6000 + 5 * t / 0.3048,
                pitch = 3.5, bank = -11.5, heading = 45,
                vn = v, ve = v, vu = 5,
                squawk = 2345, xpdr = OaXpdr.ModeC,
                lights = 0x25, config = 1, flaps = 37, engines = 5,
                have_pressure_alt = 1, pressure_alt_ft = 5800 + 5 * t / 0.3048,
            };
        }

        public static int Run(string[] a)
        {
            string join = a[0], exe = a[1], password = a[2];
            uint cid = uint.Parse(a[3]), pilot = uint.Parse(a[4]), atc = uint.Parse(a[5]);
            string dir = Path.Combine(Path.GetTempPath(), "openfsd-real-" + Guid.NewGuid().ToString("N"));
            int at = 0;
            Action<string> ok = s => Console.WriteLine("ok " + ++at + "  " + s);
            string name = "Zo\u00eb M\u00fcller"; // UTF-8 both ways
            using (var pi = new Probe(exe, join, Path.Combine(dir, "pilot")))
            using (var tw = new Probe(exe, join, Path.Combine(dir, "tower")))
            using (var s = new OaSession(new OaSettings
            {
                JoinLink = join, StateDir = Directory.CreateDirectory(Path.Combine(dir, "own")).FullName, ClientName = "binding check 1.0",
                P2P = OaNative.OA_P2P_OFF, HoldSeconds = 5, LogLevel = OaNative.OA_LOG_WARN,
            }, (l, t) => Console.WriteLine("library: " + t)))
            {
                pi.Do("connect pilot PRB1 " + pilot + " " + password + " Probe Pilot", "wait online",
                    "xpdr ident 4321", "lights 90", "config 3", "flaps 40", "engines 3", "pressure 359", "pos 53.42 -6.27 5000 90 250 600");
                tw.Do("connect atc:3 EIDW_TWR " + atc + " " + password + " Tower Person", "wait online",
                    "controller 4 50 118600,121805 53.421 -6.27");
                pi.Wait("\"ev\":\"online\"");
                tw.Wait("\"ev\":\"online\"");

                s.Handler = e =>
                {
                    lock (Events)
                        Events.Add(e);
                };
                s.Pump(new Direct());
                Assert.True(s.Connect(new OaLogin { Callsign = "TST1", Cid = cid, Password = password, RealName = name, SimType = 5 }), "oa_connect");
                Assert.Equal(OaEventType.Connecting, Wait("connecting", e => true).Type);
                var on = Wait("online", e => e.Type == OaEventType.Online || e.Type == OaEventType.Offline);
                Assert.True(on.Type == OaEventType.Online && !on.Again && on.Session != 0, "online: " + on.Code + " " + on.Error + " " + on.Text);
                ok("login: oa_config, oa_login, oa_event");

                var fly = Stopwatch.StartNew();
                bool stop = false;
                var frames = new Thread(() =>
                {
                    while (!stop)
                    {
                        var o = Own(fly.Elapsed.TotalSeconds);
                        s.SetOwn(ref o);
                        Thread.Sleep(33);
                    }
                }) { IsBackground = true };
                frames.Start();

                var ap = Wait("PRB1 appears", e => e.Type == OaEventType.PeerAppear && e.Peer.Callsign == "PRB1");
                Assert.True(ap.Peer.Session != 0 && ap.Peer.Session == ap.Session, "session id");
                Assert.Equal(pilot, ap.Peer.Cid);
                Assert.Equal(OaRole.Pilot, ap.Peer.Kind);
                Assert.Equal("PRB1", ap.Peer.Label);
                Assert.Equal("Probe Pilot", ap.Peer.RealName);
                Assert.True(ap.Pose.lat > 53.4 && ap.Pose.lat < 53.44, "pose of the event: " + ap.Pose.lat);
                ok("oa_peer and the event's oa_pose");

                Thread.Sleep(1500);
                OaPose q;
                Assert.True(s.PoseNow(ap.Session, out q), "oa_pose_now");
                pi.Do("status");
                Near(53.42, q.lat, 0.001, "lat");
                Near(90, q.heading, 0.5, "heading");
                Near(90, q.track, 0.5, "track");
                Near(250, q.gs_kt, 1, "gs_kt");
                Near(250 * 0.514444, q.ve, 1, "ve");
                Near(0, q.vn, 1, "vn");
                Near(600 * 0.3048 / 60, q.vu, 0.1, "vu");
                Near(5000, q.alt_ft, 300, "alt_ft");
                Near(q.alt_ft + 359, q.pressure_alt_ft, 1, "pressure_alt_ft");
                Assert.True(q.have_ground == 0 && q.ground_alt_ft == 0, "the ground: not known yet");
                Assert.True(q.lon > -6.27 && q.lon < -6.2, "lon " + q.lon);
                Assert.Equal(4321, q.squawk, "squawk");
                Assert.Equal(OaXpdr.Ident, q.xpdr, "xpdr");
                Assert.Equal(90, q.lights, "lights");
                Assert.Equal(3, q.config, "config");
                Assert.Equal(40, q.flaps, "flaps");
                Assert.Equal(3, q.engines, "engines");
                Assert.True(q.age_ms < 5000, "age_ms " + q.age_ms);
                ok("oa_pose_now, every field");

                pi.Do("pose TST1");
                string j = pi.Wait("\"ev\":\"pose\"", "TST1");
                double t0 = fly.Elapsed.TotalSeconds;
                var me = Own(t0);
                Near(me.lat, Num(j, "lat"), 0.0008, "own lat");
                Near(me.lon, Num(j, "lon"), 0.0012, "own lon");
                Near(me.alt_ft, Num(j, "alt_ft"), 20, "own alt_ft");
                Near(Num(j, "alt_ft") - 200, Num(j, "pressure_alt_ft"), 1, "own pressure_alt_ft");
                Near(3.5, Num(j, "pitch"), 0.1, "own pitch");
                Near(-11.5, Num(j, "bank"), 0.1, "own bank");
                Near(45, Num(j, "heading"), 0.2, "own heading");
                Near(100 / 0.514444, Num(j, "gs_kt"), 1, "own gs");
                Near(5 / 0.3048 * 60, Num(j, "vs_fpm"), 10, "own vu");
                foreach (var kv in new[] { "squawk:2345", "xpdr:1", "lights:37", "config:1", "flaps:37", "engines:5" })
                    Near(double.Parse(kv.Split(':')[1]), Num(j, kv.Split(':')[0]), 0, "own " + kv.Split(':')[0]);
                ok("oa_own, every field");

                var c = Wait("EIDW_TWR's frequencies", e => e.Type == OaEventType.Message && e.Message.Type == OaMessageType.AtcConfig &&
                    e.Message.FromName == "EIDW_TWR" && e.Message.FreqKhz.Length > 0).Message;
                Assert.Equal(4, c.Facility, "facility");
                Assert.Equal(50u, c.RangeNm, "range");
                Assert.Equal("118600,121805", string.Join(",", c.FreqKhz), "frequencies");
                var tower = s.Find("EIDW_TWR");
                Assert.True(tower != null && tower.Kind == OaRole.Atc && tower.Cid == atc && tower.Rating == 3 && tower.RealName == "Tower Person",
                    "oa_find: " + tower?.Kind + " " + tower?.Cid + " " + tower?.Rating + " " + tower?.RealName);
                Assert.True(s.PoseNow(tower.Session, out q), "a controller's place");
                Near(53.421, q.lat, 0.001, "controller lat");
                Near(-6.27, q.lon, 0.001, "controller lon");
                Assert.Equal(c.From, tower.Session, "from");
                Assert.Equal("EIDW_TWR,PRB1", string.Join(",", s.Peers().Select(x => x.Callsign).OrderBy(x => x)), "oa_peers");
                ok("a controller: frequencies, place, oa_find, oa_peers");

                pi.Do("text TST1 gr\u00fc\u00df Gott: \"9\"");
                var m = WaitMessage(OaMessageType.Text, "PRB1");
                Assert.True(m.Dest == OaDest.Peer && m.From == ap.Session && m.Text.StartsWith("gr\u00fc\u00df Gott: "), "text: " + m.Dest + " " + m.Text);
                pi.Do("text @118600,121805 on two");
                m = WaitMessage(OaMessageType.Text, "PRB1");
                Assert.True(m.Dest == OaDest.Frequency && string.Join(",", m.FreqKhz) == "118600,121805" && m.Text == "on two",
                    "frequency text: " + m.Dest + " " + string.Join(",", m.FreqKhz) + " " + m.Text);
                Assert.True(s.Send(new OaMessage { Type = OaMessageType.Text, Dest = OaDest.Peer, ToName = "PRB1", Text = "\u00e0 toi" }), "send");
                j = pi.Wait("\"type\":\"text\"", "TST1");
                Assert.True(j.Contains("\u00e0 toi") || j.Contains("\\u00e0 toi"), j);
                Assert.True(s.Send(new OaMessage { Type = OaMessageType.Text, Dest = OaDest.Frequency, FreqKhz = new[] { 118600u, 121805u }, Text = "all" }), "send");
                j = tw.Wait("\"type\":\"text\"", "TST1");
                Assert.True(j.Contains("[118600,121805]") && j.Contains("\"all\""), j);
                ok("text, both ways, UTF-8");

                Assert.True(s.Send(new OaMessage { Type = OaMessageType.Query, Op = (int)OaQuery.RealName, Dest = OaDest.Peer, ToName = "PRB1" }), "send");
                j = pi.Wait("\"type\":\"query\"", "TST1");
                Near(4, Num(j, "op"), 0, "op");
                pi.Do("reply 4 TST1 \"Probe Pilot\" \"\" 1");
                m = WaitMessage(OaMessageType.Reply, "PRB1");
                Assert.True(m.Op == 4 && string.Join("|", m.Args) == "Probe Pilot||1", "reply: " + m.Op + " " + string.Join("|", m.Args));
                Assert.True(s.Send(new OaMessage
                {
                    Type = OaMessageType.PlaneInfo, To = ap.Session, Args = new[] { "EQUIPMENT", "A320", "AIRLINE", "EIN" },
                }), "send");
                j = pi.Wait("\"type\":\"plane-info\"", "TST1");
                Assert.True(j.Contains("[\"EQUIPMENT\",\"A320\",\"AIRLINE\",\"EIN\"]"), j);
                ok("queries and arguments, addressed by name and by id");

                var plan = new OaPlan
                {
                    Rules = "I", Aircraft = "A320/L", Tas = "447", Dep = "EIDW", DepTime = "1201", ActDepTime = "1302", Alt = "FL350", Dest = "EGLL",
                    HrsEnroute = "1", MinEnroute = "12", HrsFuel = "3", MinFuel = "34", Alternate = "EGKK", Remarks = "/V/ check", Route = "NEVRI L975 WAL",
                };
                Assert.True(s.Send(new OaMessage { Type = OaMessageType.FlightPlan, Op = OaPlanOp.File, Plan = plan }), "send plan");
                Thread.Sleep(500);
                tw.Do("plan-request TST1");
                j = tw.Wait("\"type\":\"plan\"", "TST1", "NEVRI");
                foreach (string f in new[] { "\"rules\":\"I\"", "\"aircraft\":\"A320/L\"", "\"tas\":\"447\"", "\"dep\":\"EIDW\"", "\"dep_time\":\"1201\"",
                    "\"act_dep_time\":\"1302\"", "\"dest\":\"EGLL\"", "\"hrs_enroute\":\"1\"", "\"min_enroute\":\"12\"", "\"hrs_fuel\":\"3\"",
                    "\"min_fuel\":\"34\"", "\"alternate\":\"EGKK\"", "\"remarks\":\"/V/ check\"", "\"route\":\"NEVRI L975 WAL\"" })
                    Assert.True(j.Contains(f), f + " in " + j);
                ok("oa_plan, every field but the altitude: " + Regex.Match(j, "\"alt\":\"[^\"]*\"").Value);

                var st = s.Status();
                Assert.True(st.State == OaState.Online && st.Callsign == "TST1" && st.Peers == 2 && !st.Holding && st.MessagesIn > 3 &&
                    st.MessagesOut > 3 && st.StatesIn > 0 && st.StatesOut > 0 && st.DemandHz > 0 && st.DemandHz <= 60 && st.RttMs < 1000 && st.Reconnects == 0,
                    string.Format("oa_status: {0} {1} peers {2} in {3} out {4} states {5}/{6} demand {7} rtt {8}", st.State, st.Callsign, st.Peers,
                        st.MessagesIn, st.MessagesOut, st.StatesIn, st.StatesOut, st.DemandHz, st.RttMs));
                ok("oa_status, every field");

                pi.Do("disconnect");
                var gone = Wait("PRB1 leaves", e => e.Type == OaEventType.PeerLeave && e.Peer.Callsign == "PRB1");
                Assert.Equal(OaLeave.LoggedOff, gone.Code);
                Assert.Equal(ap.Session, gone.Session);
                stop = true;
                frames.Join();
                s.Disconnect();
                Wait("EIDW_TWR leaves", e => e.Type == OaEventType.PeerLeave && e.Peer.Callsign == "EIDW_TWR");
                Assert.Equal(OaOffline.Requested, Wait("offline", e => e.Type == OaEventType.Offline).Code);
                tw.Wait("\"ev\":\"leave\"", "TST1");
                ok("leaving and logging off, each peer first");
            }
            Directory.Delete(dir, true);
            Console.WriteLine("real library: all {0} steps ok ({1}-bit, {2})", at, IntPtr.Size * 8, LibraryVersion());
            return 0;
        }

        private static string LibraryVersion()
        {
            return OaSession.LibraryVersion;
        }
    }
}
