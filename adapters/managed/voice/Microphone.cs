// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The microphone, for a client that leaves it to its voice engine (vPilot):
//   - without one, or with one that does not open, the user still hears the others
//   - on a network that has no voice it is closed, until a network has it
//
// For the engine it is open all the same. So it is changed, closed and opened as ever, and the name of the
// device stays the one the user chose. VoiceEngine.Install calls Install when it is asked to; the client calls On for
// each event Voice, after the bridge.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using System.Reflection.Emit;
using GeoVR.Client;
using HarmonyLib;

namespace Openfsd.Adapters.VoiceClients
{
    public static class Microphone
    {
        private static readonly MethodInfo Start = VoiceEngine.Method("GeoVR.Client.Input::Start()");
        private static readonly Func<object, object> input = Fast.Get<object>(VoiceEngine.Field("GeoVR.Client.Soundcard::input"));
        private static readonly Func<object, object> capture = Fast.Get<object>(VoiceEngine.Field("GeoVR.Client.Input::wasapiCapture"));
        private static readonly Action<object, object> setCapture = Fast.Set<object>(VoiceEngine.Field("GeoVR.Client.Input::wasapiCapture"));
        private static readonly Action<object, bool> setStarted = Fast.Set<bool>(typeof(Input).GetProperty("Started"));

        private static string name = "the program";
        private static Action<string> log = s => { };
        private static bool closed;  // the network is known to have no voice
        private static string wrong; // what is wrong with it: a sentence for the user
        private static bool told;

        // Before the hooks of what calls these, and here the inner ones first: a hooked method is compiled at
        // once, and what it calls may become a part of it that no later hook changes.
        internal static void Install(AdapterHost h)
        {
            name = h.ClientName;
            log = h.Log.Write;
            h.Pass(VoiceEngine.Method("GeoVR.Client.Input::Stop()"), typeof(Microphone), prefix: "Stopping");
            h.Pass(VoiceEngine.Method("GeoVR.Client.Input::Start(NAudio.CoreAudioApi.MMDevice)"), typeof(Microphone), transpiler: "Opens");
            h.Pass(VoiceEngine.Method("GeoVR.Client.Soundcard::Start()"), typeof(Microphone), transpiler: "Opens");
            h.Pass(VoiceEngine.Method("GeoVR.Client.ClientAudioUtilities::IsInputDevicePresent()"), typeof(Microphone), postfix: "Present");
            h.Pass(VoiceEngine.Method("GeoVR.Client.UserClient::ChangeSoundcardInputDevice(GeoVR.Client.Soundcard,System.String)"), typeof(Microphone), prefix: "Any");
        }

        // After the hook of the start that this one calls.
        internal static void InstallStart(AdapterHost h)
        {
            h.Pass(VoiceEngine.Method("GeoVR.Client.UserClient::Start(System.String,System.String,System.Collections.Generic.List`1<System.UInt16>)"), typeof(Microphone), prefix: "StartWithout");
        }

        // On the thread on which the client changes its devices.
        public static void On(OaVoiceState s)
        {
            if (s != OaVoiceState.Offline && s != OaVoiceState.Stopped)
                Want(s != OaVoiceState.None);
            Tell();
        }

        private static void Want(bool open)
        {
            if (closed == !open)
                return;
            closed = !open;
            log(open ? "the network has voice: the microphone is opened" : "the network has no voice: the microphone is closed");
            var e = VoiceEngine.Engine;
            if (e == null)
                return;
            foreach (var i in e.Soundcards.Select(s => input(s)).OfType<Input>().Where(i => i.Started).ToList())
            {
                try
                {
                    i.Stop();
                }
                catch (Exception x)
                {
                    log("microphone, closing: " + x);
                }
                Open(i);
            }
        }

        // Said when it matters: once there is voice.
        private static void Tell()
        {
            var b = VoiceEngine.Bridge;
            if (wrong == null || told || b == null || !b.Up)
                return;
            told = true;
            b.Say?.Invoke(wrong);
        }

        private static void Wrong(string text)
        {
            wrong = text;
            told = false;
            Tell();
        }

        // ---- none ----

        private static bool Any()
        {
            return ClientAudioUtilities.GetInputDevices().Any();
        }

        // The client asks this before it starts its voice. What the engine cannot do without is something to
        // listen on.
        private static void Present(ref bool __result)
        {
            __result = ClientAudioUtilities.GetOutputDevices().Any();
        }

        // The engine has a start of its own with sound out only.
        private static bool StartWithout(UserClient __instance, string __1, List<ushort> __2)
        {
            if (Any())
                return true;
            __instance.Start(__1, __2);
            log("there is no microphone");
            Wrong("There is no microphone: you hear the others, but nobody hears you. To talk, connect one and start " + name + " again.");
            return false;
        }

        // ---- one ----

        private static IEnumerable<CodeInstruction> Opens(IEnumerable<CodeInstruction> code)
        {
            int n = 0;
            foreach (var i in code)
            {
                if ((i.opcode == OpCodes.Call || i.opcode == OpCodes.Callvirt) && Equals(i.operand, Start))
                {
                    n++;
                    i.opcode = OpCodes.Call;
                    i.operand = typeof(Microphone).GetMethod("Open", BindingFlags.Static | BindingFlags.NonPublic);
                }
                yield return i;
            }
            if (n != 1)
                throw new HookException("opening the microphone: found in " + n + " places, expected 1");
        }

        private static void Open(Input i)
        {
            if (!closed)
            {
                try
                {
                    i.Start();
                    wrong = null;
                    return;
                }
                catch (Exception e)
                {
                    log("microphone: " + e);
                }
                try
                {
                    (capture(i) as IDisposable)?.Dispose();
                }
                catch (Exception e)
                {
                    log("microphone, closing: " + e.Message);
                }
                setCapture(i, null);
                Wrong("The microphone cannot be opened, so nobody hears you. Choose another one in the audio settings, or allow apps to use the microphone in Windows.");
            }
            setStarted(i, true);
        }

        // One that is open for the engine only has nothing to stop.
        private static bool Stopping(Input __instance)
        {
            if (capture(__instance) != null)
                return true;
            setStarted(__instance, false);
            return false;
        }
    }
}
