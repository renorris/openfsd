// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// vatSys's own voice on the network's: its engine is on the session (adapters/managed/voice), its panel,
// devices, volumes and keys are its own. Here is what differs from its own service:
//   - it connects only to servers it takes for the live ones, so the connection is made here
//   - the list of frequencies came from that service: it is the sectors' of the user's profile. They
//     have no antennas there, so the server places them by the controller's position
//   - a recording (ATIS) goes to the network by the ATIS's own session
//   - the lines between controllers are another service, which this network does not have
//   - a microphone that does not work never stops the program
//
// On a network without voice the frequencies drive text and the position report just the same; nothing
// is transmitted or received, the microphone is closed, and nothing calls that an error.
using System;
using System.Collections;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using System.Reflection.Emit;
using System.Threading.Tasks;
using GeoVR.Client;
using GeoVR.Shared;
using HarmonyLib;
using Openfsd.Adapters;
using Openfsd.Adapters.VoiceClients;

namespace Openfsd.Vatsys
{
    internal static class Voice
    {
        private const int Most = 8;           // as many as the client's panel takes
        private const uint None = 199998000;  // Hz: "no frequency"
        private const string Silently = "Stop was requested"; // a reason the client says nothing about

        private static AdapterHost host;
        private static VoiceBridge bridge;
        private static volatile bool absent;  // the network has no voice; until it says otherwise
        private static bool wasUp; // the client has told its radios; this and the next one: the event thread's
        private static bool lost;  // there was voice, and there is none now
        private static volatile string microphone; // what is wrong with it

        private static Func<object, object> audio, sectors, subSectors, voiceClass, voiceEngine, inputDevice, additional, pairInput, device;
        private static Func<object, string> sectorCallsign;
        private static Func<object, uint> sectorFrequency;
        private static Action<object, object, EventArgs> loadFirst, unload;
        private static Func<string, uint, object> newFrequency;
        private static Action<object, object> setStations, openInput, setInput, setAdditional;
        private static Action<object> closeInput;
        private static Action<bool> hfSquelch;
        private static Action tuneAll;
        private static Func<int, string> atisCallsign;
        private static Type listOfFrequencies, listOfStations, station;
        private static MethodInfo fromResult;

        public static void Install(AdapterHost h)
        {
            host = h;
            audio = Fast.Get<object>(Targets.Field("vatsys.Audio::Instance"));
            loadFirst = Fast.Call<Action<object, object, EventArgs>>(Targets.Method("vatsys.Audio::AFV_Connected(System.Object,System.EventArgs)"));
            unload = Fast.Call<Action<object, object, EventArgs>>(Targets.Method("vatsys.Audio::AFV_Disconnected(System.Object,System.EventArgs)"));
            sectors = Fast.Get<object>(Targets.Field("vatsys.SectorsVolumes::Sectors"));
            sectorCallsign = Fast.Get<string>(Targets.Field("vatsys.SectorsVolumes/Sector::Callsign"));
            sectorFrequency = Fast.Get<uint>(Targets.Field("vatsys.SectorsVolumes/Sector::Frequency"));
            subSectors = Fast.Get<object>(Targets.Field("vatsys.SectorsVolumes/Sector::SubSectors"));
            newFrequency = Fast.New<Func<string, uint, object>>(Targets.Constructor("vatsys.VSCSFrequency::.ctor(System.String,System.UInt32)"));
            var stations = Targets.Method("vatsys.VSCSFrequency::set_StationTransceivers(System.Collections.Generic.List`1<GeoVR.Shared.StationTransceiverDto>)");
            setStations = Fast.Call<Action<object, object>>(stations);
            listOfStations = stations.GetParameters()[0].ParameterType;
            station = listOfStations.GetGenericArguments()[0];

            // ---- the engine on the session ----
            bridge = VoiceEngine.Install(h);
            Selcal.Install(h);
            bridge.Renumbers = true;
            bridge.Say = text =>
            {
                if (!absent)
                    MainLink.Note(text);
            };
            bridge.Recording = AtisLink.Record;
            var transmitting = Fast.Call<Action<bool>>(Targets.Method("vatsys.Audio::set_Transmitting(System.Boolean)"));
            bridge.LetGo = () =>
            {
                if (audio(null) != null)
                    transmitting(false); // the client's own, which its panel shows
                VoiceEngine.LetGo();
            };
            voiceClass = Fast.Get<object>(Targets.Field("vatsys.AFV::instance"));
            voiceEngine = Fast.Get<object>(Targets.Field("vatsys.AFV::Client"));
            tuneAll = Fast.Call<Action>(Targets.Method("vatsys.AFV::UpdateFrequencies()"));
            hfSquelch = Fast.Call<Action<bool>>(Targets.Method("vatsys.AFV::set_UseHfSquelch(System.Boolean)"));
            h.Gate(Targets.Method("vatsys.AFV::VATSIM_Connected(System.Object,System.EventArgs)"), typeof(Voice), "Nothing", false);
            // The client's own code runs there, which a gate never allows; its ways out are the engine's gates.
            h.Pass(Targets.Method("vatsys.AFV::TryUpdateTransceivers()"), typeof(Voice), prefix: "WhenConnected");
            h.Gate(Targets.Method("vatsys.Audio::VATSIM_NetworkConnected(System.Object,System.EventArgs)"), typeof(Voice), "Nothing", false);
            h.Pass(Targets.Method("vatsys.AFV::StartClient(NAudio.CoreAudioApi.MMDevice,NAudio.CoreAudioApi.MMDevice,System.Collections.Generic.List`1<vatsys.MMDevicePair>)"),
                typeof(Voice), prefix: "Starting", postfix: "Started");
            h.Pass(Targets.Method("vatsys.Audio::VATSIM_NetworkDisconnected(System.Object,System.EventArgs)"), typeof(Voice), postfix: "AfterDisconnected");
            h.Pass(Targets.Method("vatsys.DirectInputCapture::ProcessInput(vatsys.InputMap,System.Boolean)"), typeof(Voice), prefix: "Keys");

            // ---- frequencies ----
            var get = Targets.Method("vatsys.AFV::GetVSCSFrequencies(System.String,System.Boolean,System.Boolean)");
            listOfFrequencies = get.ReturnType.GetGenericArguments()[0];
            fromResult = typeof(Task).GetMethod("FromResult").MakeGenericMethod(listOfFrequencies);
            h.Gate(get, typeof(Voice), "Frequencies", false);
            // They can be added also while there is no voice, and one in use does not look broken where there
            // never is any. The page of a single frequency still says "No Voice".
            WinUi.Try(h.Log, "frequency panel", () =>
            {
                Swap.Call(h, Targets.Method("vatsys.VSCSControlDX::GetFreqButtonBrush(vatsys.VSCSFrequency)"), "vatsys.AFV", "get_IsConnected", typeof(Voice), "Works");
                Swap.Call(h, Targets.Method("vatsys.VSCSControlDX::PaintSetupPage(SharpDX.Direct2D1.RenderTarget,vatsys.VSCSControlDX/PageTypes,System.Int32)"),
                    "vatsys.AFV", "get_IsConnected", typeof(Voice), "HasFrequencies");
                Swap.Call(h, Targets.Method("vatsys.VSCSControlDX::OnMouseUp(System.Windows.Forms.MouseEventArgs)"), "vatsys.AFV", "get_IsConnected", typeof(Voice), "HasFrequencies");
            });

            // ---- recordings ----
            atisCallsign = Fast.Call<Func<int, string>>(Targets.Method("vatsys.Network::GetATISCallsign(System.Int32)"));
            h.Pass(Targets.Method("vatsys.AFV::AddOrUpdateATISBot(System.Byte[],System.Int32,System.String,System.UInt32,vatsys.Coordinate,System.TimeSpan)"),
                typeof(Voice), prefix: "WhereThereIsVoice");
            h.Pass(Targets.Method("vatsys.AFV::RemoveATISBot(System.Int32)"), typeof(Voice), postfix: "AfterRecording");
            h.Gate(Targets.Method("GeoVR.Connection.ApiServerConnection::BotHeartbeat(System.String)"), typeof(Voice), "Done", false);
            var encode = Targets.Method("GeoVR.Connection.BotHelper2::AddBotRequest(System.Byte[],System.UInt32,System.Double,System.Double,System.Double)");
            Targets.Field("GeoVR.Connection.BotHelper2::encodedBuffer");
            h.Pass(encode, typeof(Voice), prefix: "ShortPackets", transpiler: "EncoderRate");

            // ---- the lines between controllers: no connection, and no microphone ----
            h.Gate(Targets.Method("vatsys.Mumble::Network_Connected(System.Object,System.EventArgs)"), typeof(Voice), "Nothing", false);
            h.Gate(Targets.Method("vatsys.Mumble::Connect()"), typeof(Voice), "Done", false);
            h.Pass(Targets.Method("vatsys.Mumble::StartAudioIn(NAudio.CoreAudioApi.MMDevice,System.Collections.Generic.List`1<vatsys.MMDevicePair>)"), typeof(Voice), prefix: "Nothing");
            h.Pass(Targets.Method("vatsys.Mumble::ResetAudioIn(NAudio.CoreAudioApi.MMDevice)"), typeof(Voice), prefix: "Nothing");
            h.Pass(Targets.Method("vatsys.Mumble::ResetAdditionalInputDevice(vatsys.AudioDevicePair,NAudio.CoreAudioApi.MMDevice)"), typeof(Voice), prefix: "Nothing");

            // ---- the microphone ----
            openInput = Fast.Call<Action<object, object>>(Targets.Method("vatsys.Input::Start(NAudio.CoreAudioApi.MMDevice)"));
            closeInput = Fast.Call<Action<object>>(Targets.Method("vatsys.Input::Stop()"));
            inputDevice = Fast.Call<Func<object, object>>(Targets.Method("vatsys.Audio::get_InputDevice()"));
            setInput = Fast.Call<Action<object, object>>(Targets.Method("vatsys.Audio::SetInputDevice(vatsys.AudioDevice)"));
            additional = Fast.Get<object>(Targets.Field("vatsys.Audio::additionalDevices"));
            pairInput = Fast.Call<Func<object, object>>(Targets.Method("vatsys.AudioDevicePair::get_Input()"));
            device = Fast.Call<Func<object, object>>(Targets.Method("vatsys.AudioDevice::get_MMDevice()"));
            setAdditional = Fast.Call<Action<object, object>>(Targets.Method("vatsys.AFV::ResetAdditionalInputDevice(vatsys.AudioDevicePair,NAudio.CoreAudioApi.MMDevice)"));
            Swap.Call(h, Targets.Method("vatsys.InputMix::Start(NAudio.CoreAudioApi.MMDevice,System.Collections.Generic.List`1<vatsys.MMDevicePair>)"), "vatsys.Input", "Start", typeof(Voice), "OpenMicrophone");
            Swap.Call(h, Targets.Method("vatsys.InputMix::StartAdditionalDevices(System.Collections.Generic.List`1<vatsys.MMDevicePair>)"), "vatsys.Input", "Start", typeof(Voice), "OpenMicrophone");
            Swap.Call(h, Targets.Method("vatsys.Input::ChangeDevice(NAudio.CoreAudioApi.MMDevice)"), "vatsys.Input", "Start", typeof(Voice), "OpenMicrophone");
            WinUi.Try(h.Log, "microphone message", () =>
            {
                Swap.Call(h, Targets.Constructor("vatsys.Audio::.ctor()"), "vatsys.Errors", "Add", typeof(Voice), "NoMicrophone");
                Swap.Call(h, Targets.Method("vatsys.Audio::SetInputDevice(vatsys.AudioDevice)"), "vatsys.Errors", "Add", typeof(Voice), "NoMicrophone");
            });
        }

        // The network is known to have no voice.
        public static bool Absent { get { return absent; } }

        // ---- the session's life, on the event thread ----

        // After the client's own start.
        public static void Connected(string callsign)
        {
            var a = audio(null);
            if (a != null)
                loadFirst(a, null, EventArgs.Empty);
            var v = voiceClass(null);
            if (v == null)
                return;
            wasUp = false;
            ((NAudioUserClient)voiceEngine(v)).Connect("", "", callsign, "vatSys").ContinueWith(t =>
            {
                string why = t.Exception.GetBaseException().Message;
                host.Log.Write("voice did not start: " + t.Exception);
                MainLink.Note("Voice did not start: " + NetText.Clean(why, NetText.SentenceLength));
            }, TaskContinuationOptions.OnlyOnFaulted | TaskContinuationOptions.ExecuteSynchronously);
            Look();
        }

        public static void On(OaEvent e)
        {
            var s = e.Voice.State;
            if (s != OaVoiceState.Offline && s != OaVoiceState.Stopped)
                Has(s != OaVoiceState.None);
            bridge.On(e);
            Look();
        }

        // The session is over. The client's own handlers of that have been called.
        public static void Over()
        {
            bridge.Over(Silently);
            wasUp = lost = false;
        }

        // Nothing goes through any more; any thread.
        public static void Stop()
        {
            bridge?.Stop();
        }

        // The client sends its radios only after a connection it had lost.
        private static void Look()
        {
            bool up = bridge.Up;
            if (up == wasUp)
                return;
            wasUp = up;
            lost = !up;
            if (!up)
                return;
            tuneAll();
            if (microphone != null)
                Client.Error(microphone);
        }

        private static void Has(bool voice)
        {
            if (absent == !voice)
                return;
            absent = !voice;
            host.Log.Write(voice ? "the network has voice" : "the network has no voice: the microphone is closed");
            if (!voice && lost) // what the client said last is that it reconnects
                Client.Error("This network has no voice any more.");
            lost = false;
            Client.OnWindow(() => WinUi.Try(host.Log, "microphone", () =>
            {
                var a = audio(null);
                if (a == null)
                    return;
                setInput(a, inputDevice(a)); // by OpenMicrophone, which looks at `absent`
                foreach (var pair in ((IEnumerable)additional(a)).Cast<object>().ToList())
                {
                    var d = pairInput(pair);
                    setAdditional(pair, d == null ? null : device(d));
                }
            }));
        }

        // ---- in place of the client's own ----

        private static bool Nothing()
        {
            return false;
        }

        private static bool Done(ref Task __result)
        {
            __result = Task.CompletedTask;
            return false;
        }

        // Its radios cannot be told to anybody before: it is done again then.
        private static bool WhenConnected()
        {
            return bridge.Up;
        }

        private static bool WhereThereIsVoice(ref Task __result)
        {
            return !absent || Done(ref __result);
        }

        // Without voice the push-to-talk keys (Left Shift, if never changed) would only show "transmitting". A key
        // that is released always counts: it may have been pressed while there was voice.
        private static bool Keys(bool __1)
        {
            return !absent || !__1;
        }

        // It starts its engine anew when the user adds or removes a second device. The new one knows no radios until
        // it is told, and nobody would be heard before a frequency is changed.
        private static void Started()
        {
            tuneAll(); // where there is voice: WhenConnected
        }

        // Its lights for an HF frequency follow this setting; the noise itself is the library's.
        private static void Starting()
        {
            hfSquelch(true);
        }

        private static bool HasFrequencies()
        {
            return MainLink.Online;
        }

        private static bool Works()
        {
            return MainLink.Online && (absent || bridge.Up);
        }

        private static void AfterDisconnected(object __instance)
        {
            unload(__instance, null, EventArgs.Empty);
        }

        private static bool Frequencies(string __0, bool __1, bool __2, ref object __result)
        {
            var found = (IList)Activator.CreateInstance(listOfFrequencies);
            string name = (__0 ?? "").Trim();
            var all = ((IEnumerable)sectors(null)).Cast<object>().ToList();
            var here = all.FirstOrDefault(s => string.Equals(sectorCallsign(s), name, StringComparison.OrdinalIgnoreCase));
            var want = new List<object>();
            if (here != null)
            {
                want.Add(here);
                if (__1)
                    want.AddRange(((IEnumerable)subSectors(here)).Cast<object>());
            }
            foreach (var s in want.Where(s => s != null && sectorFrequency(s) != 0 && sectorFrequency(s) != None && !string.IsNullOrEmpty(sectorCallsign(s))).Distinct().Take(Most))
            {
                var f = newFrequency(sectorCallsign(s), sectorFrequency(s));
                // The panel refuses a frequency without a transmitter. This one is a name and no place.
                var one = (IList)Activator.CreateInstance(listOfStations);
                one.Add(Activator.CreateInstance(station));
                setStations(f, one);
                found.Add(f);
            }
            if (found.Count == 0 && !__2)
                Client.Error("The profile has no frequency for " + SafeText.Line(name, 20) + ".");
            __result = fromResult.Invoke(null, new object[] { found });
            return false;
        }

        // ---- the microphone ----

        // Whatever is wrong with one, vatSys goes on without it.
        private static void OpenMicrophone(object input, object device)
        {
            if (absent)
                return;
            try
            {
                openInput(input, device);
                if (device != null)
                    microphone = null;
            }
            catch (Exception e)
            {
                host.Log.Write("microphone: " + e);
                try
                {
                    closeInput(input);
                }
                catch (Exception again)
                {
                    host.Log.Write("microphone, closing: " + again.Message);
                }
                Microphone("The microphone cannot be opened, so nobody hears you. Choose another one in the audio settings, or allow apps to use the microphone in Windows.");
            }
        }

        // In place of the one error these two methods report.
        private static void NoMicrophone(Exception e, string source)
        {
            Microphone("There is no microphone: you hear the others, but nobody hears you.");
        }

        // Said when it matters: once there is voice.
        private static void Microphone(string wrong)
        {
            bool known = microphone == wrong;
            microphone = wrong;
            if (!known && bridge.Up)
                Client.Error(wrong);
        }

        // ---- recordings ----

        // The client takes it off the air only while it has voice itself.
        private static void AfterRecording(int __0)
        {
            string cs = bridge.Up ? null : atisCallsign(__0);
            if (!string.IsNullOrEmpty(cs))
                AtisLink.Record(cs, null);
        }

        // The encoder never writes more than there is room for.
        private static void ShortPackets(ref byte[] ___encodedBuffer)
        {
            ___encodedBuffer = new byte[Recordings.PacketMax];
        }

        private static IEnumerable<CodeInstruction> EncoderRate(IEnumerable<CodeInstruction> code)
        {
            int n = 0;
            foreach (var i in code)
            {
                if (i.opcode != OpCodes.Ldc_I4 || !(i.operand is int) || (int)i.operand != 8192)
                {
                    yield return i;
                    continue;
                }
                n++;
                yield return new CodeInstruction(OpCodes.Ldarg_0) { labels = i.labels, blocks = i.blocks };
                yield return new CodeInstruction(OpCodes.Call, typeof(Voice).GetMethod("Rate", BindingFlags.Static | BindingFlags.NonPublic));
            }
            if (n != 1)
                throw new HookException("the encoder's rate: found in " + n + " places, expected 1");
        }

        private static int Rate(byte[] audio)
        {
            return Recordings.Rate(audio.Length);
        }
    }
}
