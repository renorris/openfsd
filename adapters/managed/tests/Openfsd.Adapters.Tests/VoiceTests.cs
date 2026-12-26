// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// OaVoice against the stand-in library (tests/fake/fake_oa.c), which says what it was given.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading;

namespace Openfsd.Adapters.Tests
{
    public static class VoiceTests
    {
        [DllImport(OaNative.Dll, CallingConvention = CallingConvention.Cdecl)]
        private static extern IntPtr fake_heard(IntPtr k);

        [DllImport(OaNative.Dll, CallingConvention = CallingConvention.Cdecl)]
        private static extern void fake_frames(IntPtr k, int n, int format);

        [DllImport(OaNative.Dll, CallingConvention = CallingConvention.Cdecl)]
        private static extern void fake_voice_events(IntPtr k);

        private static OaSession New(List<string> log = null)
        {
            return new OaSession(new OaSettings { JoinLink = "openfsd://127.0.0.1:6810#key" }, (l, t) =>
            {
                if (log != null)
                    lock (log)
                        log.Add(t);
            });
        }

        private static string Heard(OaSession s)
        {
            return OaNative.Str(fake_heard(SessionTests.Raw(s)));
        }

        private static void Start(OaSession s, OaVoiceConfig c, Action<OaVoiceFrame> sound)
        {
            string why;
            Assert.True(s.Voice.Start(c, sound, out why), "start: " + why);
        }

        private static void Wait(Func<bool> f, string what)
        {
            for (int i = 0; i < 5000 && !f(); i++)
                Thread.Sleep(1);
            Assert.True(f(), what);
        }

        public static void StartAndStop()
        {
            using (var s = New())
            {
                string why;
                Assert.True(!s.Voice.Start(new OaVoiceConfig(), null, out why) && why != "", "nobody listens");
                Assert.True(!s.Voice.Start(new OaVoiceConfig { Mode = (OaVoiceMode)9 }, null, out why), "no such mode");
                Assert.Equal("no such mode", why);
                Start(s, new OaVoiceConfig { Receive = OaReceive.Raw, Format = OaSound.Short, Bitrate = 96000, StandIns = true, ClientPtt = true, SettingsFile = "/é/voice.conf" }, f => { });
                Assert.Equal("1|1|2|96000|1|1|/é/voice.conf", Heard(s));
                Assert.Equal(OaVoiceState.Ready, s.Voice.Status().State);
                Assert.True(!s.Voice.Start(new OaVoiceConfig(), f => { }, out why), "twice");
                Assert.Equal("voice has started already", why);
                s.Voice.Stop();
                Assert.Equal(OaVoiceState.Stopped, s.Voice.Status().State);
                Start(s, new OaVoiceConfig { Mode = OaVoiceMode.Devices }, null);
                Assert.Equal("2|0|0|0|0|0|-", Heard(s));
            }
        }

        public static void FramesArriveOnTheirThread()
        {
            var got = new List<OaVoiceFrame>();
            var threads = new HashSet<int>();
            using (var s = New())
            {
                var k = SessionTests.Raw(s);
                Start(s, new OaVoiceConfig(), f =>
                {
                    lock (got)
                    {
                        got.Add(f);
                        threads.Add(Thread.CurrentThread.ManagedThreadId);
                    }
                });
                foreach (int format in new[] { OaNative.OA_SOUND_OPUS, OaNative.OA_SOUND_F32, OaNative.OA_SOUND_S16 })
                {
                    int want = got.Count + 3;
                    fake_frames(k, 3, format);
                    Wait(() => { lock (got) return got.Count == want; }, "three frames");
                }
                s.Voice.Stop();
                fake_frames(k, 3, 0);
                Thread.Sleep(20);
            }
            Assert.Equal(9, got.Count, "none after Stop");
            Assert.Equal("1,2,3,4,5,6,7,8,9", string.Join(",", got.Select(f => f.Seq)));
            Assert.True(threads.Count == 1 && !threads.Contains(Thread.CurrentThread.ManagedThreadId), "one thread, of its own");
            Assert.True(got[0].Opus.Length == 1275 && got[0].Opus.All(b => b == 0xab) && got[0].Float == null && got[0].Short == null, "opus");
            Assert.True(got[3].Float.Length == 960 && got[3].Float[959] == 959 / 1024f && got[3].Opus == null, "float");
            Assert.True(got[8].Short.Length == 960 && got[8].Short[959] == -959, "16 bits");
            var a = got[0];
            Assert.Equal(OaFrameFlags.Begin | OaFrameFlags.Coupled, a.Flags);
            Assert.Equal(2u, a.Lost);
            Assert.True(a.Heard.Length == 8 && a.Talkers.Length == 8, "eight of each");
            for (int i = 0; i < 8; i++)
            {
                var h = a.Heard[i];
                var t = a.Talkers[i];
                Assert.True(h.Index == i && h.FreqKhz == 118000 + i && h.Ratio == 0.5f + i / 16f && h.Quality == 100 + i, "heard " + i);
                Assert.True(t.Session == 0x100000000ul + (ulong)i && t.Callsign == "TALK" + i && t.Transmission == 60000 + i &&
                    t.Flags == (OaTalkerFlags)(i % 4) && t.Ratio == 0.25f + i / 16f && t.Quality == 200 + i, "talker " + i);
            }
        }

        // An error in the client's code does not end the sound, and it does not fill the log.
        public static void HandlerErrorsAreLoggedOnce()
        {
            var log = new List<string>();
            int n = 0;
            using (var s = New(log))
            {
                Start(s, new OaVoiceConfig(), f =>
                {
                    n++;
                    throw new Exception("boom");
                });
                fake_frames(SessionTests.Raw(s), 20, 0);
                Wait(() => Volatile.Read(ref n) == 20, "all frames come");
            }
            Assert.Equal(1, log.Count(l => l.Contains("boom")));
        }

        // Disposing the session while sound arrives, and from the handler itself.
        public static void DisposeWhileFramesArrive()
        {
            for (int i = 0; i < 20; i++)
            {
                var s = New();
                int n = 0, own = i % 2;
                Start(s, new OaVoiceConfig(), f =>
                {
                    if (++n == 3 && own == 1)
                        s.Dispose();
                });
                fake_frames(SessionTests.Raw(s), 100000, 0);
                Wait(() => Volatile.Read(ref n) >= 3, "frames");
                s.Dispose();
                int then = Volatile.Read(ref n);
                Thread.Sleep(5);
                Assert.Equal(then, Volatile.Read(ref n), "none after Dispose");
                Assert.True(!s.Voice.Send(1, new byte[3], 0, 3, false) && !s.Voice.SetSites(new OaSite[0]), "calls do nothing");
                Assert.Equal(OaVoiceState.Stopped, s.Voice.Status().State);
            }
        }

        public static void RadiosAndSites()
        {
            using (var s = New())
            {
                Assert.True(s.Voice.SetRadios(new[]
                {
                    new OaRadio { Index = 3, FreqKhz = 118600, Rx = true, Tx = true, Group = 2, Mute = false, Speaker = true, Volume = 0.5f, Sites = new byte[] { 1, 255 } },
                    new OaRadio { Index = 4, FreqKhz = 8891, Mute = true },
                }), "radios");
                Assert.Equal("3|118600|1|1|2|0|1|0.50|2:1,255,;4|8891|0|0|0|1|0|1.00|0:;", Heard(s));
                Assert.True(s.Voice.SetRadios(Enumerable.Range(0, 32).Select(i => new OaRadio { Index = i, FreqKhz = (uint)(118000 + i), Sites = new byte[64] }).ToArray()), "32 radios");
                Assert.True(Heard(s).Split(';')[31].StartsWith("31|118031|"), "the last");
                Assert.True(!s.Voice.SetRadios(new OaRadio[33]), "33 radios");
                Assert.True(!s.Voice.SetRadios(new[] { new OaRadio { Sites = new byte[65] } }), "65 sites of a radio");
                Assert.True(s.Voice.SetSites(new[] { new OaSite { Id = 255, Lat = 53.42, Lon = -6.27, HeightFt = 1200.5, AboveGround = true }, new OaSite { Id = 1 } }), "sites");
                Assert.Equal("255|53.42|-6.27|1200.5|1;1|0.00|0.00|0.0|0;", Heard(s));
                Assert.True(s.Voice.SetSites(Enumerable.Range(0, 64).Select(i => new OaSite { Id = (byte)i }).ToArray()), "64 sites");
                Assert.True(Heard(s).Split(';')[63].StartsWith("63|"), "the last");
                Assert.True(!s.Voice.SetSites(new OaSite[65]), "65 sites");
            }
        }

        public static void Transmitting()
        {
            using (var s = New())
            {
                var v = s.Voice;
                v.Ptt(0x80000000, true);
                Assert.Equal("ptt 80000000 1", Heard(s));
                v.Ptt(0, false);
                Assert.Equal("ptt 0 0", Heard(s));
                var opus = new byte[] { 9, 1, 2, 3 };
                Assert.True(!v.Send(1, opus, 1, 3, false), "not started");
                Start(s, new OaVoiceConfig(), f => { });
                Assert.True(v.Send(5, opus, 1, 2, false), "send");
                Assert.Equal("send 5 2 2 0", Heard(s));
                Assert.True(v.Send(5, null, 0, 0, true), "the end");
                Assert.Equal("send 5 0 -1 1", Heard(s));
                Assert.True(!v.Send(5, opus, 2, 3, false) && !v.Send(5, new byte[161], 0, 161, false), "too long");
            }
        }

        public static void Samples()
        {
            using (var s = New())
            {
                s.Voice.PutPcm(new[] { 0f, 0.5f, 1f }, 2);
                Assert.Equal("put 2 0.50", Heard(s));
                var h = new float[4];
                var o = new float[4];
                s.Voice.GetPcm(h, o, 3);
                Assert.Equal("0.25 0.25 0.25 0 0.5 0.5 0.5 0", string.Join(" ", h.Concat(o).Select(x => x.ToString(CultureInfo.InvariantCulture))));
                s.Voice.GetPcm(h, null, 4);
                Assert.Equal(0.25f, h[3]);
                Assert.Throws<ArgumentException>(() => s.Voice.GetPcm(h, null, 5));
            }
        }

        public static void SettingsAndDevices()
        {
            using (var s = New())
            {
                var v = s.Voice;
                Assert.True(v.Set(new OaVoiceSettings()), "defaults");
                Assert.Equal("0|-|-|-|1.00|1.00|1.00|0.00|1|1|1|0|-", Heard(s));
                Assert.True(v.Set(new OaVoiceSettings
                {
                    Latency = OaLatency.Safe, Input = "é", Headset = "h", Speaker = "s", MicVolume = 2, HeadsetVolume = 0.5f, SpeakerVolume = 0.25f,
                    Sidetone = 0.75f, AutoGain = false, Effects = false, HfSquelch = false, Listen = true, Ptt = "tx key LeftCtrl",
                }), "set");
                Assert.Equal("2|é|h|s|2.00|0.50|0.25|0.75|0|0|0|1|tx key LeftCtrl", Heard(s));
                v.Focus(false);
                Assert.Equal("focus 0", Heard(s));
                v.Learn(true);
                Assert.Equal("learn 1", Heard(s));
            }
            Assert.Equal("{0.0.1}.mic Microphone é True False|{0.0.0}.out Headset False True",
                string.Join("|", OaVoice.Devices().Select(d => string.Join(" ", d.Id, d.Name, d.Input, d.IsDefault))));
        }

        public static void Recording()
        {
            using (var s = New())
            {
                var r = new OaRecording { FreqKhz = 124525, PauseMs = 1500, Packets = new[] { new byte[] { 7, 0 }, new byte[] { 8 } }, Sites = new byte[] { 2 } };
                Assert.True(s.Voice.Loop(3, r), "loop");
                Assert.Equal("loop 3|124525|1500|2=7,1=8,|1:2,", Heard(s));
                Assert.True(!s.Voice.Loop(0, new OaRecording()), "empty");
                Assert.True(s.Voice.Loop(3, null), "off");
                Assert.Equal("loop 3 off", Heard(s));
            }
        }

        public static void StatusComesWhole()
        {
            using (var s = New())
            {
                var v = s.Voice.Status();
                Assert.Equal("Stopped True NoSoundIn 120 2 3 4 0.25 0.5 0.75 60 5 0.01 0.02 True 101 102 103 104 105 106 107 108 109 in head speak a sentence",
                    string.Join(" ", new object[] { v.State, v.Offered, v.Problems, v.Seconds, v.Receiving, v.Transmitting, v.Keyed, v.MicLevel, v.HeadsetLevel,
                        v.SpeakerLevel, v.DelayMs, v.JitterMs, v.LossIn, v.LossOut, v.Copies, v.FramesIn, v.CopiesIn, v.Lost, v.Late, v.Duplicate, v.DroppedIn,
                        v.ConcealedMs, v.FramesOut, v.DroppedOut, v.Input, v.Headset, v.Speaker, v.Text }.Select(x => Convert.ToString(x, CultureInfo.InvariantCulture))));
                for (int i = 0; i < 32; i++)
                {
                    var r = v.Radios[i];
                    Assert.True(r.Session == 500 + (ulong)i && r.Callsign == "R" + i && r.FreqKhz == 118000 + i && r.Receiving == (i % 2 == 1) &&
                        r.Transmitting == (i % 3 == 0) && r.Quality == 200 + i, "radio " + i);
                }
            }
        }

        public static void Events()
        {
            var got = new List<OaEvent>();
            var q = new Queue();
            using (var s = New())
            {
                s.Handler = got.Add;
                s.Pump(q);
                fake_voice_events(SessionTests.Raw(s));
                q.Run();
            }
            Assert.Equal("Voice Talk Transmit VoiceKey VoiceKey VoiceDevices", string.Join(" ", got.Select(e => e.Type)));
            Assert.Equal("Muted NoMicrophone, NoSpeaker 90 A supervisor muted you.", string.Join(" ", got[0].Voice.State, got[0].Voice.Problems, got[0].Voice.Seconds, got[0].Text));
            var t = got[1];
            Assert.Equal("True False False 1 118600 65535 200 EIDW_TWR 5 Atc", string.Join(" ", t.Voice.Begins, t.Voice.Ends, t.Voice.NameOnly, t.Voice.Radio,
                t.Voice.FreqKhz, t.Voice.Transmission, t.Voice.Quality, t.Peer.Callsign, t.Session, t.Peer.Kind));
            Assert.True(!t.Again, "its flags are a radio");
            Assert.Equal("True 80000001 True", string.Join(" ", got[2].Voice.Ends, got[2].Voice.Radios.ToString("x"), got[2].Voice.Cut));
            Assert.Equal("key LeftCtrl/Left Ctrl", got[3].Voice.Key + "/" + got[3].Voice.KeyName);
            Assert.True(got[4].Voice.Key == null, "none was pressed");
        }
    }
}
