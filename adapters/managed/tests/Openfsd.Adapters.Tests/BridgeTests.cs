// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The clients' voice engine on the library's voice (voice/), with stand-ins for both: what goes into which
// queue, what the client is told and when, and what happens when things end. The hooks are called as Harmony
// calls them; that Harmony puts them where they belong is in VoiceHookTests.cs.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using System.Reflection.Emit;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;
using GeoVR.Client;
using GeoVR.Connection;
using GeoVR.Shared;
using HarmonyLib;
using Openfsd.Adapters.VoiceClients;

namespace Openfsd.Adapters.Tests
{
    internal sealed class FakeVoice : IVoice
    {
        public readonly List<string> Did = new List<string>();
        public Action<OaVoiceFrame> Sound;
        public string Refuse;         // why it does not start
        public bool Started, RefusePackets;
        public volatile bool Radio;   // what the library has: effects on

        private void Do(string s)
        {
            lock (Did)
                Did.Add(s);
        }

        public string Take()
        {
            lock (Did)
            {
                string s = string.Join(" ", Did);
                Did.Clear();
                return s;
            }
        }

        public bool Start(Action<OaVoiceFrame> sound, out string why)
        {
            why = Refuse ?? (Started ? "started already" : "");
            if (why != "")
                return false;
            Do("start");
            Started = true;
            Sound = sound;
            return true;
        }

        public void Stop()
        {
            Do("stop");
            Started = false;
        }

        public bool SetRadios(IList<OaRadio> radios)
        {
            Do("radios(" + string.Join(" ", radios.Select(r => r.Index + ":" + r.FreqKhz + (r.Rx ? "r" : "") + (r.Tx ? "t" : "") + (r.Group > 0 ? "g" + r.Group : ""))) + ")");
            return true;
        }

        public bool Send(uint radios, byte[] opus, bool last)
        {
            Do("send(" + radios + "," + (opus == null ? "-" : opus.Length.ToString()) + (last ? ",last" : "") + ")");
            return !RefusePackets || opus == null;
        }

        public void Effects(bool on)
        {
            Do("effects(" + on + ")");
            Radio = on;
        }

        public OaVoiceState State { get; set; }
        public string Text { get; set; } = "";
        public bool SessionOver { get; set; }
    }

    // A client with the engine's stand-in, its bridge and the library's stand-in.
    internal sealed class Bench
    {
        public readonly FakeVoice Voice = new FakeVoice { State = OaVoiceState.Offline };
        public readonly VoiceBridge Bridge;
        public readonly ClientConnection Line;
        public readonly List<string> Told = new List<string>();
        public readonly List<string> Said = new List<string>();
        public readonly List<Action> Later = new List<Action>();

        public Bench(ClientConnection line = null)
        {
            Line = line ?? new ClientConnection("nowhere");
            Bridge = new VoiceBridge(Voice, s => { }) { Say = Said.Add, Later = Later.Add };
            Line.ReceiveAudio = true;
            Line.Connected += (o, e) => Told.Add("connected" + (Line.IsConnected ? "" : "?"));
            Line.Disconnected += (o, e) => Told.Add("disconnected(" + e.Reason + (e.AutoReconnect ? ",again" : "") + ")" + (Line.IsConnected ? "?" : ""));
        }

        public void Event(OaVoiceState s, string text = "")
        {
            Voice.State = s;
            Voice.Text = text;
            Bridge.On(new OaEvent { Type = OaEventType.Voice, Text = text, Voice = new OaVoiceEvent { State = s } });
        }

        public string Heard()
        {
            string s = string.Join(" ", Told);
            Told.Clear();
            return s;
        }

        // Connected, with these radios: "1=118600000 2=121500000", and those that transmit.
        public Bench On(string radios, params ushort[] tx)
        {
            Bridge.Connect(Line);
            Event(OaVoiceState.Ready);
            Tune(radios);
            Bridge.Transmitters(tx);
            Heard();
            Voice.Take();
            return this;
        }

        public void Tune(string radios)
        {
            Bridge.Tune(radios.Split(new[] { ' ' }, StringSplitOptions.RemoveEmptyEntries).Select(r => r.Split('='))
                .Select(r => new TransceiverDto { ID = ushort.Parse(r[0]), Frequency = uint.Parse(r[1]) }).ToList());
        }

        public void Hear(int radio, uint khz, OaFrameFlags flags, params OaTalker[] talkers)
        {
            Voice.Sound(new OaVoiceFrame
            {
                Flags = flags,
                Short = Enumerable.Range(0, 960).Select(i => (short)(i - 400)).ToArray(),
                Heard = new[] { new OaHeard { Index = radio, FreqKhz = khz, Ratio = 0.5f, Quality = 140 } },
                Talkers = talkers,
            });
        }

        public static OaTalker By(string callsign, OaTalkerFlags flags = 0)
        {
            return new OaTalker { Callsign = callsign, Flags = flags };
        }

        public RadioRxDto Next()
        {
            IMsgPackTypeName i;
            return Line.VoiceServerReceiveQueue.TryTake(out i) ? (RadioRxDto)i : null;
        }

        public void Speak(int bytes, bool last, params ushort[] on)
        {
            Line.VoiceServerTransmitQueue.Add(new RadioTxDto
            {
                Audio = new byte[bytes],
                LastPacket = last,
                Transceivers = on.Select(id => new TxTransceiverDto { ID = id }).ToArray(),
            });
        }

        // What has gone out once everything before it is taken.
        public string Sent()
        {
            for (int i = 0; i < 5000 && Line.VoiceServerTransmitQueue.Count > 0; i++)
                Thread.Sleep(1);
            Assert.Equal(0, Line.VoiceServerTransmitQueue.Count, "nobody empties the queue");
            Thread.Sleep(30); // the one that was taken last
            return Voice.Take();
        }
    }

    public static class BridgeTests
    {
        private static string On(RadioRxDto d)
        {
            return string.Join(" ", d.Transceivers.Select(t => t.ID + "=" + t.Frequency + "@" + t.DistanceRatio));
        }

        // ---- the connection ----

        public static void ConnectedWhenVoiceIsThere()
        {
            var b = new Bench();
            b.Bridge.Connect(b.Line);
            Assert.Equal("start", b.Voice.Take());
            Assert.True(!b.Line.IsConnected && b.Heard() == "", "not before the library has voice");
            b.Event(OaVoiceState.ListenOnly, "No place yet.");
            Assert.Equal("connected", b.Heard());
            b.Event(OaVoiceState.Ready);
            b.Bridge.Connect(b.Line);
            Assert.True(b.Line.IsConnected && b.Heard() == "" && b.Voice.Take() == "", "once");
            Assert.Equal("", string.Join("|", b.Said), "nothing to say");

            var at = new Bench();
            at.Voice.State = OaVoiceState.Ready;
            at.Bridge.Connect(at.Line);
            Assert.Equal("connected", at.Heard(), "it was there already");
        }

        public static void LostAndBack()
        {
            var b = new Bench().On("1=118600000", 1);
            b.Event(OaVoiceState.Offline);
            Assert.Equal("disconnected(Lost server connection,again)", b.Heard());
            b.Hear(0, 118600, OaFrameFlags.Begin, Bench.By("EIN1"));
            Assert.True(b.Next() == null, "no sound without a connection");
            b.Speak(40, false, 1);
            Assert.Equal("", b.Sent());
            b.Event(OaVoiceState.Ready);
            Assert.Equal("connected", b.Heard());
            b.Speak(40, false, 1);
            Assert.Equal("send(1,40)", b.Sent(), "the radios are still set");
        }

        // The user disconnects: the client says so itself, and only then is it told.
        public static void SessionOver()
        {
            var b = new Bench().On("1=118600000", 1);
            b.Voice.SessionOver = true;
            b.Event(OaVoiceState.Offline);
            Assert.Equal("", b.Heard(), "the client has not left yet");
            b.Bridge.Disconnect(b.Line, "Bye");
            Assert.Equal("disconnected(Bye)", b.Heard());
            Assert.Equal("", b.Voice.Take(), "stopping takes a moment, and not the client's");
            b.Later.Single()();
            Assert.Equal("stop", b.Voice.Take());
            b.Bridge.Over("The session is over");
            b.Bridge.Disconnect(b.Line, "Bye");
            Assert.True(b.Heard() == "" && b.Later.Count == 1, "once");

            var gone = new Bench().On("1=118600000", 1);
            gone.Bridge.Over("The session is over"); // the client did not leave by itself
            Assert.Equal("disconnected(The session is over)", gone.Heard());
        }

        public static void AgainBeforeItHasStopped()
        {
            var b = new Bench().On("1=118600000", 1);
            b.Bridge.Disconnect(b.Line, "Bye");
            b.Bridge.Connect(b.Line);
            Assert.Equal("stop start", b.Voice.Take());
            b.Later.Single()();
            Assert.Equal("", b.Voice.Take(), "the old end does not end the new start");
            Assert.Equal("disconnected(Bye) connected", b.Heard());
            b.Speak(40, true, 1);
            Assert.Equal("send(1,40,last)", b.Sent());
        }

        public static void AnotherConnection()
        {
            var b = new Bench().On("1=118600000", 1);
            var other = new ClientConnection("nowhere");
            b.Bridge.Disconnect(other, "not ours");
            Assert.Equal("", b.Heard());
            b.Bridge.Connect(other);
            Assert.True(other.IsConnected && !b.Line.IsConnected, "the new one counts");
            Assert.Equal("disconnected(" + Text.ManagedVoiceOtherConnection + ")", b.Heard());
        }

        public static void NetworkWithoutVoice()
        {
            var b = new Bench();
            b.Voice.State = OaVoiceState.None;
            b.Voice.Text = "This network has no voice.";
            b.Bridge.Connect(b.Line);
            b.Event(OaVoiceState.None, "This network has no voice.");
            Assert.True(!b.Line.IsConnected && b.Heard() == "", "as without voice");
            Assert.Equal("This network has no voice.", string.Join("|", b.Said), "said once");
            b.Speak(40, false, 1);
            Assert.Equal("start", b.Sent());
            b.Event(OaVoiceState.Ready);
            Assert.Equal("connected", b.Heard(), "voice was switched on");
            b.Said.Clear();
            b.Event(OaVoiceState.Elsewhere, "Another program has your voice.");
            Assert.Equal("disconnected(Another program has your voice.,again)", b.Heard());
            Assert.Equal("", string.Join("|", b.Said), "the reason has said it");
        }

        // Voice works with the defaults, and the user hears why once it does.
        public static void SettingsThatCannotBeRead()
        {
            const string why = "Your voice settings cannot be read: voice uses the default settings";
            var b = new Bench();
            b.Bridge.Connect(b.Line);
            b.Event(OaVoiceState.ListenOnly, why);
            Assert.Equal("", string.Join("|", b.Said));
            b.Event(OaVoiceState.Ready, why);
            b.Event(OaVoiceState.Ready, why);
            Assert.Equal(why, string.Join("|", b.Said), "said once");
            Assert.Equal("connected", b.Heard());
            var s = new OaVoiceStatus { State = OaVoiceState.Ready, Text = why, Problems = (OaVoiceProblems)16 };
            Assert.Equal("NoSettings", s.Problems.ToString());
            Assert.Equal(why, AdapterStatus.From(new OaStatus(), s).VoiceError, "and the openfsd client shows it");
        }

        public static void MutedIsStillConnected()
        {
            var b = new Bench().On("1=118600000", 1);
            b.Event(OaVoiceState.Muted, "You were muted.");
            b.Event(OaVoiceState.Muted, "You were muted.");
            b.Event(OaVoiceState.Ready);
            b.Event(OaVoiceState.Muted, "You were muted.");
            Assert.Equal("You were muted.|You were muted.", string.Join("|", b.Said), "each time it happens");
            Assert.True(b.Line.IsConnected && b.Heard() == "", "still heard");
        }

        public static void DoesNotStart()
        {
            var b = new Bench();
            b.Voice.Refuse = "no memory";
            Assert.Equal("no memory", Assert.Throws<InvalidOperationException>(() => b.Bridge.Connect(b.Line)).Message);
            b.Event(OaVoiceState.Ready);
            Assert.True(!b.Line.IsConnected && b.Heard() == "", "nothing is left of it");
            b.Voice.Refuse = null;
            b.Bridge.Connect(b.Line);
            Assert.Equal("connected", b.Heard());
        }

        public static void FailureCloses()
        {
            var b = new Bench().On("1=118600000", 1);
            b.Bridge.Stop();
            Assert.True(!b.Line.IsConnected, "at once");
            b.Hear(0, 118600, OaFrameFlags.Begin, Bench.By("EIN1"));
            Assert.True(b.Next() == null, "no sound in");
            b.Speak(40, false, 1);
            Thread.Sleep(250);
            Assert.Equal("", b.Voice.Take(), "no sound out");
            b.Event(OaVoiceState.Offline);
            b.Event(OaVoiceState.Ready);
            Assert.Equal("", b.Heard(), "nothing brings it back");
            Assert.Throws<InvalidOperationException>(() => b.Bridge.Connect(b.Line));
            b.Bridge.Over("Stopped");
            b.Bridge.Over("Stopped");
            Assert.Equal("disconnected(Stopped)", b.Heard(), "the client is told once");
        }

        // ---- sound in ----

        public static void SoundIn()
        {
            var b = new Bench().On("1=118600000 2=121500000", 1);
            b.Hear(1, 121500, OaFrameFlags.Begin, Bench.By("EIN1", OaTalkerFlags.Begin));
            b.Hear(1, 121500, OaFrameFlags.End, Bench.By("EIN1", OaTalkerFlags.End));
            b.Hear(0, 118600, OaFrameFlags.Begin, Bench.By("EIN2"));
            RadioRxDto x = b.Next(), y = b.Next(), z = b.Next();
            Assert.Equal("2=121500000@1", On(x));
            Assert.Equal("1=118600000@1", On(z));
            Assert.Equal("False True False", string.Join(" ", x.LastPacket, y.LastPacket, z.LastPacket));
            Assert.Equal("1 2 3", string.Join(" ", x.SequenceCounter, y.SequenceCounter, z.SequenceCounter), "always rising");
            Assert.True(x.Callsign == VoiceBridge.Marker && z.Callsign == VoiceBridge.Marker, "one voice on a radio");
            Assert.Equal(1920, x.Audio.Length);
            Assert.True(Enumerable.Range(0, 960).All(i => BitConverter.ToInt16(x.Audio, i * 2) == i - 400), "the samples as they were");
            b.Hear(5, 121500, 0, Bench.By("EIN1"));
            b.Hear(1, 122800, 0, Bench.By("EIN1"));
            b.Voice.Sound(new OaVoiceFrame { Heard = new OaHeard[0], Talkers = new OaTalker[0], Short = new short[960] });
            b.Line.ReceiveAudio = false;
            b.Hear(1, 121500, 0, Bench.By("EIN1"));
            Assert.True(b.Next() == null, "no radio, another frequency, no radio at all, not wanted");
        }

        public static void NobodyTakesTheSound()
        {
            var b = new Bench().On("1=118600000", 1);
            for (int i = 0; i < 1000; i++)
                b.Hear(0, 118600, 0, Bench.By("EIN1"));
            Assert.Equal(200, b.Line.VoiceServerReceiveQueue.Count);
        }

        public static void OneChannelTwice()
        {
            var b = new Bench();
            b.Bridge.Connect(b.Line);
            b.Event(OaVoiceState.Ready);
            b.Voice.Take();
            b.Tune("1=118020000 2=118025000");
            b.Bridge.Transmitters(new ushort[] { 2 });
            Assert.Equal("radios(0:118020r) radios(0:118020rt)", b.Voice.Take(), "one radio");
            b.Hear(0, 118020, 0, Bench.By("EIN1"));
            Assert.Equal("1=118020000@1 2=118025000@1", On(b.Next()), "one frame, for both");
            Assert.Equal("EIN1 EIN1", b.Bridge.Names(1)[0] + " " + b.Bridge.Names(2)[0]);
            b.Speak(40, false, 2);
            Assert.Equal("send(1,40)", b.Sent());
        }

        public static void WhoIsHeard()
        {
            var b = new Bench().On("1=118600000 2=121500000", 1);
            var playing = new List<string> { VoiceBridge.Marker };
            Func<string> names = () => string.Join(",", b.Bridge.Names(1, playing));
            b.Hear(0, 118600, 0, Bench.By("EIN1"));
            var first = b.Bridge.Names(1);
            b.Hear(0, 118600, 0, Bench.By("EIN1"));
            Assert.True(ReferenceEquals(first, b.Bridge.Names(1)), "nothing new");
            Assert.Equal("EIN1", names());
            b.Hear(0, 118600, 0, Bench.By("EIN1"), Bench.By("RYR2"));
            Assert.Equal("EIN1,RYR2", names(), "over each other");
            b.Hear(0, 118600, 0, Bench.By("EIN1", OaTalkerFlags.End), Bench.By("RYR2"));
            Assert.Equal("RYR2", names());
            b.Hear(0, 118600, 0, Bench.By("RYR2", OaTalkerFlags.End));
            Assert.Equal("RYR2", names(), "until the squelch has closed");
            b.Hear(0, 118600, 0, Bench.By(""));
            Assert.Equal("?", names(), "not known yet, but heard");
            Assert.Equal("", string.Join(",", b.Bridge.Names(1, new List<string>())), "it plays nothing");
            Assert.Equal("?", string.Join(",", b.Bridge.Names(7, playing)), "no such radio, but it plays");
        }

        // ---- sound out ----

        public static void SoundOut()
        {
            var b = new Bench().On("1=118600000 2=121500000", 1, 2);
            b.Speak(40, false, 1, 2);
            b.Line.VoiceServerTransmitQueue.Add(new RadioRxDto());
            b.Speak(41, false, 2);
            b.Speak(42, true, 2);
            b.Speak(43, false);
            b.Speak(44, false, 9);
            Assert.Equal("send(3,40) send(2,41) send(2,42,last)", b.Sent());
            b.Voice.RefusePackets = true;
            b.Speak(500, true, 1);
            Assert.Equal("send(1,500,last) send(1,-,last)", b.Sent(), "it ends all the same");
        }

        // ---- tuning ----

        public static void Retune()
        {
            var b = new Bench().On("1=118600000 2=121500000", 1);
            b.Tune("1=118600000 2=121500000");
            b.Bridge.Transmitters(new ushort[] { 1 });
            b.Bridge.Couple(new[] { new CrossCoupleGroupDto { ID = 0, TransceiverIDs = new List<ushort>() } });
            Assert.Equal("", b.Voice.Take(), "told again, nothing new");
            b.Tune("1=124025000 2=121500000");
            Assert.Equal("radios(0:124025rt 1:121500r)", b.Voice.Take(), "COM1 still transmits, COM2 is left alone");
            b.Hear(0, 118600, 0, Bench.By("EIN1"));
            Assert.True(b.Next() == null, "from before");
            b.Hear(0, 124025, 0, Bench.By("EIN1"));
            Assert.Equal("1=124025000@1", On(b.Next()));
            b.Tune("1=121500000 2=124025000");
            Assert.Equal("radios(0:124025r 1:121500rt)", b.Voice.Take(), "swapped: the channels keep their radios");
            b.Tune("2=124025000");
            Assert.Equal("radios(0:124025r)", b.Voice.Take());
            b.Speak(40, true, 1);
            Assert.Equal("", b.Sent(), "a radio that is off");
        }

        // vatSys numbers anew whenever a frequency is added or switched.
        public static void NewNumbers()
        {
            var b = new Bench();
            b.Bridge.Renumbers = true;
            b.On("0=118600000 1=121500000", 0, 1);
            Action<ushort[]> couple = ids => b.Bridge.Couple(new[] { new CrossCoupleGroupDto { ID = 0, TransceiverIDs = ids.ToList() } });
            couple(new ushort[] { 0, 1 });
            Assert.Equal("radios(0:118600rtg1 1:121500rtg1)", b.Voice.Take());
            b.Tune("0=119100000 1=118600000 2=121500000");
            Assert.Equal("radios(0:118600rtg1 1:121500rtg1 2:119100r)", b.Voice.Take(), "what was on the air stays there");
            b.Speak(40, false, 0); // 118.600 when it was made, 119.100 now
            Assert.Equal("", b.Sent());
            b.Bridge.Transmitters(new ushort[] { 1, 2 });
            couple(new ushort[] { 1, 2 });
            Assert.Equal("", b.Voice.Take(), "the same as before, by other numbers");
            b.Speak(40, false, 1);
            Assert.Equal("send(1,40)", b.Sent());
            couple(new ushort[] { 1 });
            Assert.Equal("radios(0:118600rt 1:121500rt 2:119100r)", b.Voice.Take(), "one alone is not coupled");
        }

        public static void MoreThanThereAreRadios()
        {
            var b = new Bench().On("", new ushort[0]);
            b.Bridge.Transmitters(new ushort[] { 39 });
            b.Tune(string.Join(" ", Enumerable.Range(0, 40).Select(i => i + "=" + (119000000 + i * 25000))));
            string radios = b.Voice.Take();
            Assert.Equal(32, radios.Split(':').Length - 1);
            Assert.True(radios.Contains("119975rt"), "those that transmit come first: " + radios);
        }

        public static void ChannelNames()
        {
            Func<uint, uint> of = Channels.Of;
            Assert.Equal("118025 118025 118000 118025 118050 118075 118075 118010", string.Join(" ",
                of(118020), of(118025), of(118005), of(118030), of(118055), of(118070), of(118080), of(118010)));
            Assert.Equal("8820 5505 137005", string.Join(" ", of(8820), of(5505), of(137005)), "only where the names are folded");
            Assert.Equal(118025u, Channels.Khz(118024999), "rounded by the client");
        }

        public static void EffectsAreTheLibrarys()
        {
            var b = new Bench();
            b.Bridge.KeepMs = -1; // never
            b.Bridge.Effects(true);
            Assert.Equal("", b.Voice.Take(), "no choice made: the openfsd client's settings count");
            b.Bridge.Connect(b.Line);
            b.Event(OaVoiceState.Ready);
            Assert.Equal("start", b.Voice.Take());
            b.Bridge.Effects(false);
            b.Bridge.Effects(false);
            b.Bridge.Effects(true);
            Assert.Equal("effects(False) effects(True)", b.Voice.Take());
        }

        // The user's choice in the client, made before voice starts. The library reads the openfsd client's settings
        // all the same, some time after the start, and they say otherwise.
        public static void EffectsChosenBefore()
        {
            var b = new Bench();
            b.Bridge.KeepMs = 10;
            b.Bridge.SettleMs = 300;
            b.Bridge.Effects(false);
            bool there = false;
            b.Line.Connected += (o, e) => there = !b.Voice.Radio;
            for (int i = 0; i < 2; i++)
            {
                b.Bridge.Connect(b.Line);
                b.Tune("1=118600000");
                b.Voice.Radio = true; // the file
                there = false;
                b.Bridge.KeepMs = 100000; // told at once, not in a while
                b.Event(OaVoiceState.Ready);
                Assert.True(there, "told before the client has voice");
                b.Hear(0, 118600, 0, new OaTalker { Callsign = "A" });
                Assert.Equal(0, b.Line.VoiceServerReceiveQueue.Count, "made before the library knew");
                Thread.Sleep(400);
                b.Hear(0, 118600, 0, new OaTalker { Callsign = "A" });
                Assert.Equal(1, b.Line.VoiceServerReceiveQueue.Count, "and heard from then on");
                b.Line.VoiceServerReceiveQueue.Take();
                b.Bridge.KeepMs = 10;
                b.Voice.Radio = true; // it could not be read until now
                Thread.Sleep(500);
                Assert.True(!b.Voice.Radio, "the choice wins");
                b.Bridge.Disconnect(b.Line, "Bye");
                b.Later.Last()();
                b.Voice.State = OaVoiceState.Offline;
            }
        }

        // The counter of milliseconds is negative from the 25th day on.
        public static void EffectsAfterManyDays()
        {
            var b = new Bench().On("1=118600000", 1);
            var kept = typeof(VoiceBridge).GetField("kept", BindingFlags.Instance | BindingFlags.NonPublic);
            foreach (int ago in new[] { 2000000000, int.MinValue, -2000000000 })
            {
                // The bridge's thread tells the choice too, and notes when. It must not do that between two lines of this
                // test: never, and what it has begun is over after a few of its rounds.
                b.Bridge.KeepMs = -1;
                Thread.Sleep(300);
                int then = unchecked(Environment.TickCount - ago);
                Assert.True(VoiceBridge.Passed(then, 1000), "long ago: " + ago);
                kept.SetValue(b.Bridge, then);
                b.Bridge.Effects(false);
                b.Voice.Radio = true;
                Thread.Sleep(300);
                Assert.True(b.Voice.Radio && (int)kept.GetValue(b.Bridge) == then, "it leaves that alone: " + ago);
                b.Bridge.KeepMs = 1000; // now it is up to the bridge, which has to see that this was long ago
                for (int i = 0; i < 500 && (b.Voice.Radio || (int)kept.GetValue(b.Bridge) == then); i++)
                    Thread.Sleep(10);
                Assert.True(!b.Voice.Radio && (int)kept.GetValue(b.Bridge) != then, "told again: " + ago);
            }
            Assert.True(!VoiceBridge.Passed(Environment.TickCount, 1000), "just now");
        }

        // Made while voice runs: a later change of the file does not undo it for long.
        public static void EffectsChosenLater()
        {
            var b = new Bench().On("1=118600000", 1);
            b.Bridge.KeepMs = 10;
            Thread.Sleep(300);
            Assert.Equal("", b.Voice.Take(), "no choice, nothing to tell");
            b.Bridge.Effects(false);
            Thread.Sleep(500);
            var told = b.Voice.Take().Split(' ');
            Assert.True(told.Length >= 3 && told.All(t => t == "effects(False)"), "told again: " + told.Length);
            b.Bridge.Effects(true);
            b.Voice.Take();
            Thread.Sleep(300);
            Assert.True(b.Voice.Take().Contains("effects(True)"), "the last choice counts, also when it is what the client begins with");
            b.Bridge.Disconnect(b.Line, "Bye");
            Thread.Sleep(200);
            b.Voice.Take();
            Thread.Sleep(200);
            Assert.Equal("", b.Voice.Take(), "over");
        }

        // ---- the push-to-talk key ----

        // The engine's stand-in with its microphone, and a key that the client passes on. `ptt` is how its engine is
        // told, `always`: also without voice (vatSys; vPilot does not).
        internal static void PushToTalk(Bench b, UserClient c, Action<bool> ptt, bool always)
        {
            Action<bool> key = down =>
            {
                if (always || b.Line.IsConnected)
                    ptt(down);
            };
            Func<string> speak = () =>
            {
                for (int i = 0; i < 3; i++)
                    c.Soundcards[0].Input_OpusDataAvailable(null, EventArgs.Empty);
                return b.Sent();
            };
            const string three = "send(1,40) send(1,40) send(1,40)", last = "send(1,40,last)";
            string who = always ? "a client that always passes the key on: " : "a client that passes the key on with voice: ";
            c.Soundcards[0].UpdateTransmittingTransceivers(1);
            b.Voice.Take();

            Assert.Equal("", speak(), who + "no key");
            key(true);
            Assert.Equal(three, speak(), who + "the key is down");
            key(false);
            Assert.Equal(last, speak(), who + "the key is up");
            Assert.Equal("", speak(), who + "over");

            // each: how voice goes away
            foreach (var away in new[]
            {
                new[] { OaVoiceState.Offline },
                new[] { OaVoiceState.None },                         // switched off on the server
                new[] { OaVoiceState.Offline, OaVoiceState.None },   // over to a server without voice
                new[] { OaVoiceState.Elsewhere },
                new[] { OaVoiceState.Muted },                        // still connected
                new[] { OaVoiceState.Muted, OaVoiceState.Offline },
                new[] { OaVoiceState.Offline, OaVoiceState.Muted },
            })
                foreach (bool closed in new[] { false, true })       // the microphone, meanwhile
                    foreach (string when in new[] { "during", "after", "pressed during" })
                    {
                        string what = who + string.Join("+", away) + ", released " + when + (closed ? ", closed microphone: " : ": ");
                        if (when != "pressed during")
                        {
                            key(true);
                            Assert.Equal(three, speak(), what + "before");
                        }
                        foreach (var s in away)
                            b.Event(s);
                        Assert.True(!c.Soundcards[0].Keyed, what + "the engine's key is up at once");
                        if (!closed)
                            Assert.Equal("", speak(), what + "without voice");
                        if (when == "during")
                            key(false);
                        if (when == "pressed during")
                            key(true);
                        b.Event(OaVoiceState.Ready);
                        Assert.True(b.Line.IsConnected && !c.Soundcards[0].Keyed, what + "the engine's key is still up");
                        Assert.Equal("", speak(), what + "voice is back, and nothing goes out");
                        key(false);
                        Assert.Equal("", speak(), what + "nor when the key is released");
                        key(true);
                        Assert.Equal(three, speak(), what + "pressed anew");
                        key(false);
                        Assert.Equal(last, speak(), what + "and released");
                    }

            // The last line of defence alone: the engine stays keyed, whoever is to blame.
            var letGo = b.Bridge.LetGo;
            b.Bridge.LetGo = () => { throw new InvalidOperationException("a test"); };
            key(true);
            b.Event(OaVoiceState.Offline);
            b.Event(OaVoiceState.Ready);
            Assert.True(c.Soundcards[0].Keyed && b.Line.IsConnected, "the engine is keyed");
            Assert.Equal("", speak(), who + "keyed, and nothing goes out");
            b.Bridge.LetGo = letGo;
            key(false);
            Assert.Equal("", speak(), who + "nor its end");

            // Voice was gone and is back before the client's thread hears of either.
            foreach (var gone in new[] { OaVoiceState.Offline, OaVoiceState.None, OaVoiceState.Elsewhere, OaVoiceState.Muted })
            {
                key(true);
                Assert.Equal(three, speak(), who + "before " + gone);
                b.Voice.State = OaVoiceState.Ready;
                foreach (var s in new[] { gone, OaVoiceState.Ready })
                    b.Bridge.On(new OaEvent { Type = OaEventType.Voice, Text = "", Voice = new OaVoiceEvent { State = s } });
                Assert.True(!c.Soundcards[0].Keyed, who + "let go, heard late: " + gone);
                Assert.Equal("", speak(), who + "held through it, heard late: " + gone);
                key(false);
                key(true);
                Assert.Equal(three, speak(), who + "pressed anew, heard late: " + gone);
                key(false);
                speak();
            }

            // A client that keeps a mute itself, and presses the key by itself at its end (vPilot). It handles
            // everything in turn on its thread, the mute and the key.
            bool isDown = false, mutedThere = false, shown = false;
            var turn = new Queue<Action>();
            Action settle = () =>
            {
                while (turn.Count > 0)
                    turn.Dequeue()();
            };
            Action passOn = () => key(shown = isDown && !mutedThere);
            Action mute = () => turn.Enqueue(() => { mutedThere = true; passOn(); });
            Action unmute = () => turn.Enqueue(() => { mutedThere = false; passOn(); });
            Action<bool> press = d => { turn.Enqueue(() => { isDown = d; passOn(); }); settle(); };
            Action<bool> muted = on =>
            {
                b.Event(on ? OaVoiceState.Muted : OaVoiceState.Ready);
                b.Bridge.Mute(on, mute, unmute, turn.Enqueue);
            };
            press(true);
            Assert.Equal(three, speak(), who + "before the mute");
            muted(true);
            settle();
            Assert.True(!c.Soundcards[0].Keyed, who + "muted");
            speak(); // the end of it, or nothing
            muted(false);
            settle();
            Assert.True(!c.Soundcards[0].Keyed && !shown, who + "the mute is over with the key down, and it does not show that it transmits");
            Assert.Equal("", speak(), who + "nor does it");
            press(false);
            Assert.True(!mutedThere, who + "released, and no longer muted");
            Assert.Equal("", speak(), who + "released");
            press(true);
            Assert.True(shown, who + "shown");
            Assert.Equal(three, speak(), who + "pressed anew after the mute");
            press(false);
            Assert.Equal(last, speak(), who + "and released after it");
            muted(true);
            settle();
            muted(false);
            settle();
            press(true);
            Assert.Equal(three, speak(), who + "a mute without the key changes nothing");
            press(false);
            speak();
            // One that comes back while the key is still down stays, also when all of it comes at once.
            foreach (bool atOnce in new[] { false, true })
            {
                press(true);
                foreach (bool on in new[] { true, false, true })
                {
                    muted(on);
                    if (!atOnce)
                        settle();
                }
                settle();
                press(false);
                Assert.True(mutedThere && speak().IndexOf("send(1,40)", StringComparison.Ordinal) < 0, who + "muted again");
                muted(false);
                settle();
                Assert.True(!mutedThere && speak() == "", who + "and over");
            }
            press(true);
            Assert.Equal(three, speak(), who + "as before");
            press(false);
            speak();

            // The user leaves with the key down, and comes back.
            key(true);
            b.Bridge.Disconnect(b.Line, "Bye");
            Assert.True(!c.Soundcards[0].Keyed, who + "released when the user leaves");
            b.Bridge.Connect(b.Line);
            b.Event(OaVoiceState.Ready);
            Assert.True(b.Line.IsConnected, who + "connected again");
            b.Voice.Take();
            Assert.Equal("", speak(), who + "connected again, nothing goes out");
            key(false);
            key(true);
            Assert.Equal(three, speak(), who + "pressed anew after that");
            key(false);
            speak();
        }

        public static void PushToTalkWithoutHooks()
        {
            VoiceEngine.FindSpoken();
            foreach (bool always in new[] { false, true })
            {
                var c = new UserClient("nowhere", null);
                c.Start();
                var b = new Bench(c.Line);
                VoiceEngine.Use(b.Bridge);
                Hook("Starting", c);
                b.Bridge.LetGo = VoiceEngine.LetGo;
                c.Hook = e => (bool)Hook("Spoken", e);
                b.On("1=118600000", 1);
                PushToTalk(b, c, down =>
                {
                    Hook("Key", down);
                    c.PTT(down);
                }, always);
            }
        }

        // ---- the hooks ----

        internal static object Hook(string name, params object[] args)
        {
            return typeof(VoiceEngine).GetMethod(name, BindingFlags.Static | BindingFlags.NonPublic).Invoke(null, args);
        }

        public static void Answers()
        {
            var b = new Bench();
            VoiceEngine.Use(b.Bridge);
            var a = new object[] { b.Line, null };
            Assert.Equal(false, (bool)Hook("Connect", a));
            Assert.True(((Task)a[1]).Status == TaskStatus.RanToCompletion && b.Voice.Take() == "start", "connect");
            var end = new object[] { b.Line, "Bye", null };
            Assert.Equal(false, (bool)Hook("Disconnect", end));
            Assert.True(((Task)end[2]).Status == TaskStatus.RanToCompletion && b.Later.Count == 1, "disconnect");
            b.Voice.Refuse = "no memory";
            b.Later.Single()();
            Hook("Connect", a);
            Assert.Equal("no memory", ((Task)a[1]).Exception.InnerException.Message, "the client shows it");
            var none = new object[] { null };
            Hook("NoStations", none);
            Assert.Equal(0, ((Task<IEnumerable<StationDto>>)none[0]).Result.Count());
            Hook("NoTask", none);
            Assert.True(((Task)none[0]).IsFaulted, "its own server is not asked");

            var rec = new object[] { "EIDW_ATIS", new PutBotRequestDto(), null };
            Hook("Record", rec);
            Assert.True(((Task)rec[2]).IsFaulted, "nobody records");
            var got = new List<string>();
            b.Bridge.Recording = (c, r) =>
            {
                got.Add(c + (r == null ? " off" : " on"));
                return true;
            };
            Hook("Record", rec);
            Hook("RecordNoLonger", "EIDW_ATIS", null);
            Assert.True(((Task)rec[2]).Status == TaskStatus.RanToCompletion, "recorded");
            Assert.Equal("EIDW_ATIS on|EIDW_ATIS off", string.Join("|", got));
        }

        public static void SamplesInPlaceOfPackets()
        {
            var into = new byte[1920];
            var waiting = new CallsignSampleProvider.Waiting();
            Set("buffered", new Func<object, int>(o => ((CallsignSampleProvider.Waiting)o).BufferedBytes));
            Set("drop", new Action<object>(o => ((CallsignSampleProvider.Waiting)o).ClearBuffer()));
            var pcm = Enumerable.Range(0, 1920).Select(i => (byte)i).ToArray();
            Assert.Equal(false, (bool)Hook("Decode", pcm, into, waiting), "no decoder");
            Assert.True(into.SequenceEqual(pcm), "as they are");
            Assert.Equal(true, (bool)Hook("Decode", new byte[40], into, waiting), "a packet");
            waiting.Played.SetLength(48000);
            Hook("Decode", pcm, into, waiting);
            Assert.Equal(0, waiting.Dropped, "half a second");
            waiting.Played.SetLength(49920);
            Hook("Decode", pcm, into, waiting);
            Assert.Equal(49920, waiting.Dropped, "more than that");
        }

        private static void Set(string field, object value)
        {
            typeof(VoiceEngine).GetField(field, BindingFlags.Static | BindingFlags.NonPublic).SetValue(null, value);
        }

        // The event is raised with the names in it, by exactly one place.
        public static void NamesInTheEvent()
        {
            var made = new CodeInstruction(OpCodes.Newobj, typeof(TransceiverReceivingCallsignsChangedEventArgs).GetConstructors().Single());
            var other = new CodeInstruction(OpCodes.Newobj, typeof(object).GetConstructors().Single());
            Func<CodeInstruction[], List<CodeInstruction>> run = c => ((IEnumerable<CodeInstruction>)Hook("WhoIsHeard", new object[] { c })).ToList();
            var got = run(new[] { other, made, new CodeInstruction(OpCodes.Ret) });
            Assert.True(got.Count == 3 && got[0].opcode == OpCodes.Newobj && got[1].opcode == OpCodes.Call && ((MethodInfo)got[1].operand).Name == "Heard", "exchanged");
            Assert.Throws<HookException>(() => run(new[] { other }));
        }

        // ---- on the binding ----

        [DllImport(OaNative.Dll, CallingConvention = CallingConvention.Cdecl)]
        private static extern IntPtr fake_heard(IntPtr k);

        [DllImport(OaNative.Dll, CallingConvention = CallingConvention.Cdecl)]
        private static extern void fake_frames(IntPtr k, int n, int format);

        // SessionVoice asks for finished sound as samples, with the openfsd client's settings.
        public static void OnTheSession()
        {
            using (var s = new OaSession(new OaSettings { JoinLink = "openfsd://127.0.0.1:6810#key" }, (l, t) => { }))
            {
                var b = new Bench();
                var bridge = new VoiceBridge(new SessionVoice(s, "/é/voice.conf"), t => { });
                bridge.Connect(b.Line);
                Assert.Equal("1|0|2|0|0|0|/é/voice.conf", OaNative.Str(fake_heard(SessionTests.Raw(s))));
                Assert.Equal("connected", b.Heard());
                int got = 0;
                bridge.Tune(new[] { new TransceiverDto { ID = 1, Frequency = 118000000 } });
                fake_frames(SessionTests.Raw(s), 3, 2);
                for (int i = 0; i < 300 && got < 3; i++, Thread.Sleep(5))
                    while (b.Next() != null)
                        got++;
                Assert.Equal(3, got, "frames");
                Assert.True(bridge.Names(1)[0].StartsWith("TALK"), "who is heard");
                bridge.Over("Bye");
                Assert.Equal("disconnected(Bye)", b.Heard());
                for (int i = 0; i < 1000 && s.Voice.Status().State != OaVoiceState.Stopped; i++)
                    Thread.Sleep(2);
                Assert.Equal(OaVoiceState.Stopped, s.Voice.Status().State);
            }
        }
    }
}
