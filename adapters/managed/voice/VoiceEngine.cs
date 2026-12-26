// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The hooks in the voice engine that vPilot and vatSys share. Its ways to a voice server are gates
// that lead to the bridge; what it asks of that server besides is answered here, and everything that is not
// answered is refused where it would log in for it. Received sound is samples and not Opus, and is
// played as it is.
//
// The members are written as one string each: type, two colons, the field's name or the method's with its
// parameter types, as in the metadata. voice/check looks the same strings up in the clients' real
// files; here a missing one stops the start (HookException).
using System;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using System.Reflection.Emit;
using System.Runtime.CompilerServices;
using System.Threading.Tasks;
using GeoVR.Client;
using GeoVR.Connection;
using GeoVR.Shared;
using HarmonyLib;

namespace Openfsd.Adapters.VoiceClients
{
    public static class VoiceEngine
    {
        private const int MostBuffered = 48000; // bytes: half a second

        private static readonly Type Changed = typeof(TransceiverReceivingCallsignsChangedEventArgs);
        private static readonly Task Refused = Failed<object>();

        private static AdapterHost host;
        private static VoiceBridge bridge;
        private static UserClient engine;
        private static Func<object, int> buffered;
        private static Action<object> drop;
        private static Func<object, RadioTxDto> spoken;
        private static readonly ConditionalWeakTable<object, Shown> shown = new ConditionalWeakTable<object, Shown>();

        private sealed class Shown
        {
            public string[] Names;
        }

        // microphone: the client leaves that to the engine, too (Microphone.cs).
        public static VoiceBridge Install(AdapterHost h, bool microphone = false)
        {
            host = h;
            // The engine brings libraries inside its own file, and finds them once its module has started.
            RuntimeHelpers.RunModuleConstructor(typeof(UserClient).Module.ModuleHandle);
            if (microphone)
                Microphone.Install(h);

            Gate("GeoVR.Connection.ClientConnection::Connect(System.String,System.String,System.String,System.String)", "Connect", Refused);
            Gate("GeoVR.Connection.ClientConnection::Disconnect(System.String)", "Disconnect");
            Gate("GeoVR.Connection.ClientConnection::GetVoiceCredentials(System.String)", "NoTask", Refused);
            Gate("GeoVR.Connection.ClientConnection::ConnectToVoiceServer()", "Nothing");
            Gate("GeoVR.Connection.ClientConnection::Reconnect()", "Nothing");
            // Whatever it asks its server for asks this first.
            Gate("GeoVR.Connection.ApiServerConnection::CheckExpiry()", "NoTask", Refused);
            Gate("GeoVR.Connection.ApiServerConnection::Connect(System.String,System.String,System.String)", "NoTask", Refused);
            Gate("GeoVR.Connection.ApiServerConnection::UpdateTransceivers(System.String,System.Collections.Generic.List`1<GeoVR.Shared.TransceiverDto>)", "Tune");
            Gate("GeoVR.Connection.ApiServerConnection::UpdateCrossCoupleGroups(System.String,System.Collections.Generic.List`1<GeoVR.Shared.CrossCoupleGroupDto>)", "Couple");
            Gate("GeoVR.Connection.ApiServerConnection::GetAllAliasedStations()", "NoStations");
            Gate("GeoVR.Connection.ApiServerConnection::AddOrUpdateBot(System.String,GeoVR.Shared.PutBotRequestDto)", "Record", Refused);
            Gate("GeoVR.Connection.ApiServerConnection::RemoveBot(System.String)", "RecordNoLonger");

            var decode = Method("GeoVR.Client.CallsignSampleProvider::DecodeOpus(System.Byte[])");
            Field("GeoVR.Client.CallsignSampleProvider::decoderByteBuffer");
            var waiting = Field("GeoVR.Client.CallsignSampleProvider::audioInput").FieldType;
            buffered = Fast.Get<int>(waiting.GetProperty("BufferedBytes") ?? throw new HookException(Text.ManagedVoiceFitNoMember("BufferedBytes")));
            drop = Fast.Call<Action<object>>(waiting.GetMethod("ClearBuffer", Type.EmptyTypes) ?? throw new HookException(Text.ManagedVoiceFitNoMember("ClearBuffer")));
            h.Pass(decode, typeof(VoiceEngine), prefix: "Decode");
            Field("GeoVR.Client.ReceiverSampleProvider::lastNumberOfInUseInputs");
            h.Pass(Method("GeoVR.Client.ReceiverSampleProvider::Read(System.Single[],System.Int32,System.Int32)"), typeof(VoiceEngine), prefix: "Reading", transpiler: "WhoIsHeard");
            h.Pass(Method("GeoVR.Client.UserClient::Start()"), typeof(VoiceEngine), prefix: "Starting");
            if (microphone)
                Microphone.InstallStart(h);
            h.Pass(Method("GeoVR.Client.UserClient::set_BypassEffects(System.Boolean)"), typeof(VoiceEngine), prefix: "Bypass");
            h.Pass(Method("GeoVR.Client.Soundcard::UpdateTransmittingTransceivers(System.Collections.Generic.List`1<System.UInt16>)"), typeof(VoiceEngine), postfix: "Transmitters");
            h.Pass(Method("GeoVR.Client.Soundcard::UpdateTransmittingTransceivers(System.UInt16)"), typeof(VoiceEngine), postfix: "Transmitters");

            h.Pass(Method("GeoVR.Client.UserClient::PTT(GeoVR.Client.Soundcard,System.Boolean)"), typeof(VoiceEngine), prefix: "Key");
            FindSpoken();
            h.Pass(Method("GeoVR.Client.UserClient::Soundcard_RadioTxAvailable(System.Object,GeoVR.Client.SoundcardRadioTxAvailableEventArgs)"), typeof(VoiceEngine), prefix: "Spoken");

            return Use(new VoiceBridge(new SessionVoice(h.Session, h.Options.VoiceFile), h.Log.Write) { LetGo = LetGo });
        }

        internal static VoiceBridge Bridge { get { return bridge; } }
        internal static UserClient Engine { get { return engine; } } // once it has started

        internal static VoiceBridge Use(VoiceBridge b)
        {
            return bridge = b;
        }

        private static void Gate(string target, string hook, Task refused = null)
        {
            host.Gate(Method(target), typeof(VoiceEngine), hook, false, refused);
        }

        // ---- its connection ----

        private static bool Connect(ClientConnection __instance, ref Task __result)
        {
            __result = Try(() => bridge.Connect(__instance));
            return false;
        }

        private static bool Disconnect(ClientConnection __instance, string __0, ref Task __result)
        {
            __result = Try(() => bridge.Disconnect(__instance, __0));
            return false;
        }

        // What goes wrong is the client's to show, as when its own connection did not work.
        private static Task Try(Action a)
        {
            try
            {
                a();
                return Task.CompletedTask;
            }
            catch (Exception e)
            {
                if (host != null)
                    host.Log.Write(Text.ManagedVoiceLogFault(e.ToString()));
                return Failed<object>(e.Message);
            }
        }

        private static Task<T> Failed<T>(string why = null)
        {
            return Task.FromException<T>(new InvalidOperationException(why ?? Text.ManagedVoiceNotHere));
        }

        private static bool Nothing()
        {
            return false;
        }

        private static bool NoTask(ref Task __result)
        {
            __result = Refused;
            return false;
        }

        // ---- what it tells and asks its server ----

        private static bool Tune(List<TransceiverDto> __1, ref Task __result)
        {
            __result = Try(() => bridge.Tune(__1));
            return false;
        }

        private static bool Couple(List<CrossCoupleGroupDto> __1, ref Task __result)
        {
            __result = Try(() => bridge.Couple(__1));
            return false;
        }

        private static bool NoStations(ref Task<IEnumerable<StationDto>> __result)
        {
            __result = Task.FromResult(Enumerable.Empty<StationDto>());
            return false;
        }

        private static bool Record(string __0, PutBotRequestDto __1, ref Task __result)
        {
            __result = Try(() =>
            {
                if (bridge.Recording == null || !bridge.Recording(__0, __1))
                    throw new InvalidOperationException(Text.ManagedVoiceRecordingRefused);
            });
            return false;
        }

        private static bool RecordNoLonger(string __0, ref Task __result)
        {
            __result = Try(() => bridge.Recording?.Invoke(__0, null));
            return false;
        }

        // ---- the push-to-talk key ----

        // For each sound card of the engine.
        internal static void LetGo()
        {
            var e = engine;
            if (e == null || !e.Started)
                return;
            foreach (var s in e.Soundcards)
                e.PTT(s, false);
        }

        internal static void FindSpoken()
        {
            spoken = Fast.Get<RadioTxDto>(Field("GeoVR.Client.SoundcardRadioTxAvailableEventArgs::<RadioTx>k__BackingField"));
        }

        private static void Key(bool __1)
        {
            bridge.Key(__1);
        }

        // What the microphone has for the network, before the engine queues it. Tones (SELCAL) come another way.
        private static bool Spoken(object __1)
        {
            return bridge.Spoken(spoken(__1).LastPacket);
        }

        // ---- sound ----

        // Before a sound card plays anything: its own effects are off, whatever the user has chosen. The
        // choice goes to the library, which makes them.
        private static void Starting(UserClient __instance)
        {
            engine = __instance;
            foreach (var s in __instance.Soundcards)
                s.BypassEffects = true;
        }

        private static void Bypass(ref bool __0)
        {
            bool wanted = !__0;
            Try(() => bridge.Effects(wanted));
            __0 = true;
        }

        private static void Transmitters(Soundcard __instance)
        {
            var e = engine;
            var cards = e == null ? new[] { __instance } : e.Soundcards;
            bridge.Transmitters(cards.SelectMany(s => s.TransmittingTransceivers).Select(t => t.ID));
        }

        // The samples of 20 ms go where the decoder would write its own. When they are not played for a
        // while (a device that hangs), the oldest go: speech must not come seconds late.
        private static bool Decode(byte[] __0, byte[] ___decoderByteBuffer, object ___audioInput)
        {
            if (__0 == null || __0.Length != VoiceBridge.FrameBytes)
                return true;
            Buffer.BlockCopy(__0, 0, ___decoderByteBuffer, 0, VoiceBridge.FrameBytes);
            if (buffered(___audioInput) > MostBuffered)
                drop(___audioInput);
            return false;
        }

        // It tells the client who is heard when the number of voices changes. With ours there is one or none, so
        // it is made to tell also when somebody else speaks.
        private static void Reading(ReceiverSampleProvider __instance, ref int ___lastNumberOfInUseInputs)
        {
            var now = bridge.Names(__instance.ID);
            var s = shown.GetOrCreateValue(__instance);
            if (ReferenceEquals(s.Names, now))
                return;
            s.Names = now;
            if (___lastNumberOfInUseInputs > 0)
                ___lastNumberOfInUseInputs = -1;
        }

        private static IEnumerable<CodeInstruction> WhoIsHeard(IEnumerable<CodeInstruction> code)
        {
            int n = 0;
            foreach (var i in code)
            {
                var c = i.operand as ConstructorInfo;
                if (i.opcode == OpCodes.Newobj && c != null && c.DeclaringType == Changed)
                {
                    n++;
                    i.opcode = OpCodes.Call;
                    i.operand = typeof(VoiceEngine).GetMethod("Heard", BindingFlags.Static | BindingFlags.NonPublic);
                }
                yield return i;
            }
            if (n != 1)
                throw new HookException(Text.ManagedVoiceFitHeard(n));
        }

        [MethodImpl(MethodImplOptions.NoInlining)]
        private static TransceiverReceivingCallsignsChangedEventArgs Heard(ushort id, List<string> playing)
        {
            return new TransceiverReceivingCallsignsChangedEventArgs(id, bridge.Names(id, playing));
        }

        // ---- finding members ----

        internal static FieldInfo Field(string spec)
        {
            int cut = spec.IndexOf("::", StringComparison.Ordinal);
            return TypeOf(spec.Substring(0, cut)).GetField(spec.Substring(cut + 2), Il.All) ?? throw new HookException(Text.ManagedFitNoField(spec));
        }

        internal static MethodInfo Method(string spec)
        {
            int cut = spec.IndexOf("::", StringComparison.Ordinal);
            string member = spec.Substring(cut + 2);
            return Il.One(TypeOf(spec.Substring(0, cut)).GetMethods(Il.All)
                .Where(m => m.Name + "(" + string.Join(",", m.GetParameters().Select(p => Name(p.ParameterType))) + ")" == member), spec);
        }

        private static Type TypeOf(string name)
        {
            var of = name.StartsWith("GeoVR.Connection.", StringComparison.Ordinal) ? typeof(ClientConnection) : typeof(UserClient);
            return of.Assembly.GetType(name, false) ?? throw new HookException(Text.ManagedFitNoType(name));
        }

        private static string Name(Type t)
        {
            if (t.IsArray)
                return Name(t.GetElementType()) + "[]";
            return !t.IsGenericType ? t.FullName
                : t.GetGenericTypeDefinition().FullName + "<" + string.Join(",", t.GetGenericArguments().Select(Name)) + ">";
        }
    }
}
