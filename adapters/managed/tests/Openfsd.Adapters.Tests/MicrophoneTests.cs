// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The engine's microphone (voice/Microphone.cs) on its stand-in: none, one that does not open, and a network
// without voice. The hooks are called as Harmony calls them, as in BridgeTests.cs; VoiceHookTests.cs has them in
// their places.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Reflection.Emit;
using GeoVR.Client;
using GeoVR.Shared;
using HarmonyLib;
using Openfsd.Adapters.VoiceClients;
using Openfsd.Adapters.VoiceClients.Test;

namespace Openfsd.Adapters.Tests
{
    public static class MicrophoneTests
    {
        // No hook is installed here, so the microphone's part does not know the client's name.
        private static string None { get { return Text.ManagedVoiceNoMicrophone("the program"); } }
        private static string Bad { get { return Text.ManagedVoiceMicrophoneNotOpened; } }

        private static readonly List<ushort> Ids = new List<ushort> { 1, 2 };

        internal static object Hook(string name, params object[] args)
        {
            return typeof(Microphone).GetMethod(name, BindingFlags.Static | BindingFlags.NonPublic).Invoke(null, args);
        }

        // A computer with these devices, and nothing known yet.
        internal static Bench Fresh(string inputs, string outputs = "speaker")
        {
            ClientAudioUtilities.Inputs = inputs.Split(new[] { ' ' }, StringSplitOptions.RemoveEmptyEntries);
            ClientAudioUtilities.Outputs = outputs.Split(new[] { ' ' }, StringSplitOptions.RemoveEmptyEntries);
            Input.Capture.Open = 0;
            foreach (var f in new Dictionary<string, object> { { "closed", false }, { "told", false }, { "wrong", null } })
                typeof(Microphone).GetField(f.Key, BindingFlags.Static | BindingFlags.NonPublic).SetValue(null, f.Value);
            var b = new Bench();
            VoiceEngine.Use(b.Bridge);
            return b;
        }

        internal static void Now(Bench b, OaVoiceState s)
        {
            b.Event(s);
            Microphone.On(s);
        }

        // What was said since the last time, with a short word for the two sentences above.
        internal static string Said(Bench b)
        {
            string s = string.Join("|", b.Said.Select(x => x == None ? "none" : x == Bad ? "bad" : x));
            b.Said.Clear();
            return s;
        }

        public static void WithoutOneTheUserListens()
        {
            var b = Fresh("");
            var present = new object[] { false };
            Hook("Present", present);
            Assert.Equal(true, (bool)present[0], "enough to start with");
            var c = new UserClient("nowhere", null);
            Assert.Equal(false, (bool)Hook("StartWithout", c, "speaker", Ids), "in place of the engine's");
            Assert.True(c.Started && c.Soundcards.Length == 1 && c.Soundcards[0].InputDeviceName == "SampleInput", "sound out only");
            Assert.Equal(false, (bool)Hook("Any"), "nothing to change to");
            Assert.Equal("", Said(b), "not before there is voice");
            b.Bridge.Connect(b.Line);
            Now(b, OaVoiceState.Ready);
            Assert.Equal("none", Said(b));
            Now(b, OaVoiceState.Offline);
            Now(b, OaVoiceState.Ready);
            Assert.Equal("", Said(b), "once is enough");
        }

        public static void WithNothingToListenOn()
        {
            foreach (string inputs in new[] { "", "mic" })
            {
                Fresh(inputs, "");
                var present = new object[] { inputs != "" };
                Hook("Present", present);
                Assert.Equal(false, (bool)present[0], "the engine would not start: " + inputs);
            }
            Fresh("mic");
            Assert.Equal(true, (bool)Hook("StartWithout", new UserClient("nowhere", null), "speaker", Ids), "with a microphone the engine's own start");
        }

        public static void OneThatDoesNotOpen()
        {
            var b = Fresh("bad mic");
            var i = new Input(ClientAudioUtilities.Find("bad"));
            Hook("Open", i);
            Assert.True(i.Started && Input.Capture.Open == 0, "the engine goes on, and nothing is left open");
            Assert.Equal(false, (bool)Hook("Stopping", i), "nothing to stop");
            Assert.True(!i.Started, "stopped for the engine");
            Hook("Open", i);
            b.Bridge.Connect(b.Line);
            Now(b, OaVoiceState.Ready);
            Assert.Equal("bad", Said(b));
            Now(b, OaVoiceState.Offline);
            Now(b, OaVoiceState.Muted);
            Assert.Equal("", Said(b), "once is enough");
            Hook("Stopping", i);
            Hook("Open", i);
            Assert.Equal("bad", Said(b), "the user has tried again");
            Hook("Stopping", i);
            var good = new Input(ClientAudioUtilities.Find("mic"));
            Hook("Open", good);
            Assert.True(good.Started && Input.Capture.Open == 1, "another one opens");
            Assert.Equal(true, (bool)Hook("Stopping", good), "and is the engine's to stop");
            Now(b, OaVoiceState.Offline);
            Now(b, OaVoiceState.Ready);
            Assert.Equal("", Said(b));
        }

        public static void ClosedOnANetworkWithoutVoice()
        {
            var b = Fresh("mic other");
            var c = new UserClient("nowhere", null);
            c.Start("mic", "speaker", Ids);
            BridgeTests.Hook("Starting", c);
            Assert.Equal(1, Input.Capture.Open);
            b.Bridge.Connect(b.Line);
            Now(b, OaVoiceState.Offline);
            Assert.Equal(1, Input.Capture.Open, "not known yet");
            Now(b, OaVoiceState.None);
            Assert.True(Input.Capture.Open == 0 && c.Soundcards[0].InputDeviceName == "mic", "closed, and still the user's choice");
            Now(b, OaVoiceState.Offline);
            Assert.Equal(0, Input.Capture.Open, "it had none when it was last there");
            var another = new Input(ClientAudioUtilities.Find("other"));
            Hook("Open", another);
            Assert.True(another.Started && Input.Capture.Open == 0, "one that is chosen meanwhile stays closed");
            Now(b, OaVoiceState.Elsewhere);
            Assert.Equal(1, Input.Capture.Open, "a network with voice");
            Assert.Equal("", Said(b));
        }

        public static void WhereItIsOpened()
        {
            var opens = new CodeInstruction(OpCodes.Callvirt, typeof(Input).GetMethod("Start", Type.EmptyTypes));
            var other = new CodeInstruction(OpCodes.Callvirt, typeof(Input).GetMethod("Stop"));
            Func<CodeInstruction[], List<CodeInstruction>> run = c => ((IEnumerable<CodeInstruction>)Hook("Opens", new object[] { c })).ToList();
            var got = run(new[] { other, opens, new CodeInstruction(OpCodes.Ret) });
            Assert.True(got.Count == 3 && got[0].operand is MethodInfo s && s.Name == "Stop" && got[1].opcode == OpCodes.Call && ((MethodInfo)got[1].operand).Name == "Open", "one call goes here");
            Assert.Throws<HookException>(() => run(new[] { other }));
        }

        // ---- the test modules' WAV file in its place ----

        private static byte[] Wav(int rate, int channels, int bits, short[] samples, bool extra = false)
        {
            var to = new MemoryStream();
            var w = new BinaryWriter(to);
            Action<string> tag = t => w.Write(System.Text.Encoding.ASCII.GetBytes(t));
            tag("RIFF"); w.Write(0); tag("WAVE");
            if (extra)
            {
                tag("LIST"); w.Write(3); w.Write(new byte[4]); // of an odd length
            }
            tag("fmt "); w.Write(16); w.Write((short)1); w.Write((short)channels); w.Write(rate);
            w.Write(rate * channels * bits / 8); w.Write((short)(channels * bits / 8)); w.Write((short)bits);
            tag("data"); w.Write(samples.Length * 2);
            foreach (short s in samples)
                w.Write(s);
            return to.ToArray();
        }

        private static short[] Samples(byte[] b)
        {
            var s = new short[b.Length / 2];
            Buffer.BlockCopy(b, 0, s, 0, b.Length);
            return s;
        }

        public static void WavFiles()
        {
            var ramp = Enumerable.Range(0, 1000).Select(i => (short)(i * 30 - 15000)).ToArray();
            var got = Samples(WavMicrophone.Read(Wav(48000, 1, 16, ramp, true)));
            Assert.True(got.Length == 1920 && got.Take(1000).SequenceEqual(ramp) && got.Skip(1000).All(s => s == 0), "as it is, in whole blocks");
            got = Samples(WavMicrophone.Read(Wav(8000, 2, 16, ramp.SelectMany(s => new[] { s, (short)-s }).ToArray())));
            Assert.True(got.Length == 6720 && got.All(s => s == 0), "both channels, " + got.Length);
            got = Samples(WavMicrophone.Read(Wav(24000, 1, 16, ramp)));
            Assert.True(got.Length == 2880 && got[10] == ramp[5] && got[11] == (ramp[5] + ramp[6]) / 2, "another rate, " + got.Length);
            Assert.Throws<InvalidDataException>(() => WavMicrophone.Read(Wav(48000, 1, 8, ramp)));
            Assert.Throws<InvalidDataException>(() => WavMicrophone.Read(Wav(48000, 1, 16, new short[0])));
            Assert.Throws<InvalidDataException>(() => WavMicrophone.Read(new byte[100]));
        }

        public static void WavInPlaceOfTheMicrophone()
        {
            Fresh("bad");
            string file = Path.GetTempFileName();
            var ramp = Enumerable.Range(0, 1920).Select(i => (short)(i * 7)).ToArray();
            File.WriteAllBytes(file, Wav(48000, 1, 16, ramp));
            object now = null;
            try
            {
                WavMicrophone.Install(null, typeof(Input).GetMethod("WasapiCapture_DataAvailable", BindingFlags.Instance | BindingFlags.NonPublic), () => now);
                WavMicrophone.Play(file);
                System.Threading.Thread.Sleep(50);
                var i = new Input(ClientAudioUtilities.Find("bad"));
                Hook("Open", i);
                foreach (var to in new object[] { i, new SampleInput() })
                {
                    var heard = to is Input ? ((Input)to).Heard : ((SampleInput)to).Heard;
                    now = to;
                    for (int n = 0; n < 500 && heard.Length < 3840 * 3; n++)
                        System.Threading.Thread.Sleep(10);
                    now = null;
                    System.Threading.Thread.Sleep(50);
                    short[] all;
                    lock (heard)
                        all = Samples(heard.ToArray());
                    int start = all[0] / 7; // where the last one was left
                    Assert.True(all.Length >= 1920 * 3 && start % 960 == 0 && all.Select((s, k) => s == ramp[(start + k) % 1920]).All(x => x), "over and over: " + to.GetType().Name);
                }
                Assert.True((bool)typeof(WavMicrophone).GetMethod("Ours", BindingFlags.Static | BindingFlags.NonPublic).Invoke(null, new object[] { null }), "the file's");
                Assert.True(!(bool)typeof(WavMicrophone).GetMethod("Ours", BindingFlags.Static | BindingFlags.NonPublic).Invoke(null, new object[] { "a device" }), "and only the file's");
                WavMicrophone.Stop();
                Assert.True((bool)typeof(WavMicrophone).GetMethod("Ours", BindingFlags.Static | BindingFlags.NonPublic).Invoke(null, new object[] { "a device" }), "the device's again");
            }
            finally
            {
                File.Delete(file);
            }
        }
    }
}
