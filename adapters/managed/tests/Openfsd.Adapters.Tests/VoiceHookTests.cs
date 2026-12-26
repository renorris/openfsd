// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// VoiceEngine.Install on the engine's stand-in, with Harmony: Windows only, as GateTests. Its own connection, requests and
// decoder throw, so whatever still gets there fails the test.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Threading.Tasks;
using GeoVR.Client;
using GeoVR.Shared;
using Openfsd.Adapters.VoiceClients;

namespace Openfsd.Adapters.Tests
{
    public static class VoiceHookTests
    {
        public static void TheWholeWay()
        {
            string dir = Path.Combine(Path.GetTempPath(), "openfsd-voice-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(dir);
            var host = new AdapterHost
            {
                Harmony = new HarmonyLib.Harmony("org.openfsd.test.voice"),
                Log = new Log(Path.Combine(dir, "adapter.log")),
                ClientName = "Sample",
                Options = new LaunchOptions(),
            };
            try
            {
                VoiceEngine.Install(host, true);
                Selcal.Install(host);
                Assert.True(host.OpenGate == null, "a gate is open: " + host.OpenGate);
                Devices();
                Tones();
                Keys();
                host.Log.Flush();
                string log = File.ReadAllText(Path.Combine(dir, "adapter.log"));
                Assert.True(!log.Contains("closing"), "the hooks close it without an error: " + log);
                Use(host);
            }
            finally
            {
                host.Log.Flush();
                Directory.Delete(dir, true);
            }
        }

        // The steps of the tones: never two at once, and they go on after a slow one.
        [MethodImpl(MethodImplOptions.NoInlining)]
        private static void Tones()
        {
            var t = new SelcalInput(48000);
            t.Play("ABCD");
            System.Threading.Thread.Sleep(600);
            t.Stop();
            Assert.True(SelcalInput.Most == 1 && SelcalInput.Steps > 5, SelcalInput.Steps + " steps, " + SelcalInput.Most + " at once");
        }

        [MethodImpl(MethodImplOptions.NoInlining)]
        private static void Keys()
        {
            foreach (bool always in new[] { false, true })
            {
                var c = new UserClient("nowhere", null);
                var b = new Bench(c.Line);
                VoiceEngine.Use(b.Bridge);
                b.Bridge.LetGo = VoiceEngine.LetGo;
                c.Start();
                b.On("1=118600000", 1);
                BridgeTests.PushToTalk(b, c, c.PTT, always);
            }
        }

        // The microphone, by the engine's own ways to start, change and stop it.
        [MethodImpl(MethodImplOptions.NoInlining)]
        private static void Devices()
        {
            var ids = new List<ushort> { 1, 2 };
            var b = MicrophoneTests.Fresh("");
            Assert.True(ClientAudioUtilities.IsInputDevicePresent(), "nothing to speak into, and something to listen on");
            var c = new UserClient("nowhere", null);
            c.Start("", "speaker", ids);
            c.ChangeSoundcardInputDevice(c.Soundcards[0], "mic");
            Assert.True(c.Started && c.Soundcards[0].InputDeviceName == "SampleInput", "sound out only");
            b.Bridge.Connect(b.Line);
            MicrophoneTests.Now(b, OaVoiceState.Ready);
            Assert.Equal("none", MicrophoneTests.Said(b));

            b = MicrophoneTests.Fresh("bad mic other");
            c = new UserClient("nowhere", null);
            c.Start("bad", "speaker", ids);
            Assert.True(c.Started && Input.Capture.Open == 0, "it does not open, and the rest starts");
            b.Bridge.Connect(b.Line);
            MicrophoneTests.Now(b, OaVoiceState.Ready);
            Assert.Equal("bad", MicrophoneTests.Said(b));
            c.ChangeSoundcardInputDevice(c.Soundcards[0], "mic");
            Assert.True(Input.Capture.Open == 1 && c.Soundcards[0].InputDeviceName == "mic", "the user chooses another one");
            MicrophoneTests.Now(b, OaVoiceState.None);
            Assert.True(Input.Capture.Open == 0, "closed");
            c.ChangeSoundcardInputDevice(c.Soundcards[0], "other");
            Assert.True(Input.Capture.Open == 0 && c.Soundcards[0].InputDeviceName == "other", "changed, and still closed");
            MicrophoneTests.Now(b, OaVoiceState.Ready);
            Assert.True(Input.Capture.Open == 1 && c.Soundcards[0].InputDeviceName == "other", "open again");
            Assert.True(MicrophoneTests.Said(b).IndexOf("bad", StringComparison.Ordinal) < 0, "nothing is wrong with this one");
        }

        // Compiled after the hooks are in place, as the client's own code is.
        [MethodImpl(MethodImplOptions.NoInlining)]
        private static void Use(AdapterHost host)
        {
            var b = new Bench();
            b.Bridge.KeepMs = -1; // the choice made below is told once, and played at once: BridgeTests has the rest
            b.Bridge.SettleMs = 0;
            VoiceEngine.Use(b.Bridge);
            var told = new List<string>();
            var c = new NAudioUserClient("nowhere", null);
            c.Connected += (o, e) => told.Add("connected");
            c.Disconnected += (o, e) => told.Add("disconnected " + e.Reason);
            c.Start();
            Assert.True(c.Soundcards.All(s => s.BypassEffects), "its own effects are off from the start");
            c.BypassEffects = false;
            Assert.True(c.Soundcards.All(s => s.BypassEffects), "and stay off");
            c.BypassEffects = true;
            Assert.Equal("effects(False)", b.Voice.Take(), "the library is told");

            c.Connect("1", "secret", "EIN123", "Sample").Wait();
            Assert.True(!c.IsConnected && c.Callsign == "EIN123", "waits for the network");
            b.Event(OaVoiceState.Ready);
            Assert.True(c.IsConnected && string.Join("|", told) == "connected", "connected");
            b.Voice.Take();
            c.UpdateTransceivers(new List<TransceiverDto> { new TransceiverDto { ID = 1, Frequency = 118600000 }, new TransceiverDto { ID = 2, Frequency = 121500000 } });
            c.Soundcards[0].UpdateTransmittingTransceivers(2);
            c.Soundcards[0].UpdateTransmittingTransceivers(new List<ushort> { 1, 2 });
            c.UpdateCrossCoupleGroups(new List<CrossCoupleGroupDto> { new CrossCoupleGroupDto { ID = 0, TransceiverIDs = new List<ushort> { 1, 2 } } });
            Assert.Equal("radios(0:118600r 1:121500r) radios(0:118600r 1:121500rt) radios(0:118600rt 1:121500rt) radios(0:118600rtg1 1:121500rtg1)", b.Voice.Take());
            Assert.Equal(0, c.ApiServerConnection.GetAllAliasedStations().Result.Count(), "no frequency has another name");
            Assert.True(c.ApiServerConnection.AddOrUpdateBot("X_ATIS", new PutBotRequestDto()).IsFaulted, "nobody records");
            Assert.True(c.ApiServerConnection.Connect("1", "secret", "Sample").IsFaulted, "its own server is not asked");

            Hear(b);
            c.Disconnect("Bye").Wait();
            Assert.True(!c.IsConnected && string.Join("|", told) == "connected|disconnected Bye", "disconnected");

            // What still waits when the adapter fails is samples, and nothing decodes it or adds to it.
            var waiting = new ReceiverSampleProvider(1);
            var rest = Enumerable.Range(0, 1920).Select(i => (byte)(i * 5)).ToArray();
            host.Fail("a test");
            b.Bridge.Stop();
            waiting.Voice.Add(rest);
            Assert.True(waiting.Voice.Input.Played.ToArray().SequenceEqual(rest), "the rest is played as it is");
            c.BypassEffects = false;
            Assert.True(c.Soundcards.All(s => s.BypassEffects), "its own effects stay off after a failure, too");
            c.Connect("1", "secret", "EIN123", "Sample").ContinueWith(t => { }).Wait();
            Assert.True(!c.IsConnected && c.ApiServerConnection.UpdateTransceivers("EIN123", null).Status == TaskStatus.RanToCompletion,
                "after a failure nothing of it runs");
        }

        [MethodImpl(MethodImplOptions.NoInlining)]
        private static void Hear(Bench b)
        {
            var r = new ReceiverSampleProvider(1);
            var lights = new List<string>();
            r.ReceivingCallsignsChanged += (o, e) => lights.Add(e.TransceiverID + ":" + string.Join(",", e.ReceivingCallsigns));
            var buffer = new float[960];
            b.Hear(0, 118600, OaFrameFlags.Begin, Bench.By("EIN1"));
            var pcm = Enumerable.Range(0, 1920).Select(i => (byte)(i * 7)).ToArray();
            r.Voice.Add(pcm);
            Assert.True(r.Voice.Input.Played.ToArray().SequenceEqual(pcm), "played as it is");
            for (int i = 0; i < 30; i++)
                r.Voice.Add(pcm);
            Assert.True(r.Voice.Input.Dropped > 0, "what is late goes");
            r.Speaking = VoiceBridge.Marker;
            r.Read(buffer, 0, 960);
            r.Read(buffer, 0, 960);
            b.Hear(0, 118600, 0, Bench.By("EIN1"), Bench.By("RYR2"));
            r.Read(buffer, 0, 960);
            r.Read(buffer, 0, 960);
            r.Speaking = "";
            r.Read(buffer, 0, 960);
            r.Read(buffer, 0, 960);
            Assert.Equal("1:EIN1|1:EIN1,RYR2|1:", string.Join("|", lights), "who is heard");
        }
    }
}
