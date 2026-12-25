// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Voice is a service of its own that this network does not have. vatSys connects to it only on servers
// it takes for the live ones, so it stays off by itself; what is left to do is the list of frequencies,
// which came from it, and the messages that call its absence an error.
//
// The frequencies are the sectors' of the user's profile. They drive text and the position report just
// as before; nothing is transmitted or received.
using System;
using System.Collections;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using System.Threading.Tasks;
using Openfsd.Adapters;

namespace Openfsd.Vatsys
{
    internal static class Voice
    {
        private const int Most = 8;           // as many as the client's panel takes
        private const uint None = 199998000;  // Hz: "no frequency"

        private static Func<object, object> audio, sectors, subSectors;
        private static Func<object, string> sectorCallsign;
        private static Func<object, uint> sectorFrequency;
        private static Action<object, object, EventArgs> loadFirst, unload;
        private static Func<string, uint, object> newFrequency;
        private static Action<object, object> setStations;
        private static Type listOfFrequencies, listOfStations, station;
        private static MethodInfo fromResult;

        public static void Install(AdapterHost host)
        {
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

            var get = Targets.Method("vatsys.AFV::GetVSCSFrequencies(System.String,System.Boolean,System.Boolean)");
            listOfFrequencies = get.ReturnType.GetGenericArguments()[0];
            fromResult = typeof(Task).GetMethod("FromResult").MakeGenericMethod(listOfFrequencies);

            host.Gate(get, typeof(Voice), "Frequencies", false);
            host.Gate(Targets.Method("vatsys.AFV::UpdateFrequencies()"), typeof(Voice), "Nothing", false);
            host.Gate(Targets.Method("vatsys.AFV::AddOrUpdateATISBot(System.Byte[],System.Int32,System.String,System.UInt32,vatsys.Coordinate,System.TimeSpan)"),
                typeof(Voice), "Done", false);
            host.Gate(Targets.Method("vatsys.Audio::VATSIM_NetworkConnected(System.Object,System.EventArgs)"), typeof(Voice), "Nothing", false);
            // They would not connect anyway, as this is no live server to them; but that is one condition.
            host.Gate(Targets.Method("vatsys.AFV::VATSIM_Connected(System.Object,System.EventArgs)"), typeof(Voice), "Nothing", false);
            host.Gate(Targets.Method("vatsys.Mumble::Network_Connected(System.Object,System.EventArgs)"), typeof(Voice), "Nothing", false);
            host.Gate(Targets.Method("vatsys.Mumble::Connect()"), typeof(Voice), "Done", false);
            host.Pass(Targets.Method("vatsys.Audio::VATSIM_NetworkDisconnected(System.Object,System.EventArgs)"), typeof(Voice), postfix: "AfterDisconnected");

            // Nobody hears the microphone, so it stays closed: no "recording" sign, and no failed start on
            // a PC whose microphone does not work. The client can do without one.
            host.Pass(Targets.Method("vatsys.Input::Start(NAudio.CoreAudioApi.MMDevice)"), typeof(Voice), prefix: "Nothing");

            // Nor does a missing one matter to anybody.
            WinUi.Try(host.Log, "microphone message", () =>
            {
                Swap.Call(host, Targets.Constructor("vatsys.Audio::.ctor()"), "vatsys.Errors", "Add", typeof(Voice), "NoMicrophone");
                Swap.Call(host, Targets.Method("vatsys.Audio::SetInputDevice(vatsys.AudioDevice)"), "vatsys.Errors", "Add", typeof(Voice), "NoMicrophone");
            });

            // Without voice the push-to-talk keys (Left Shift, if never changed) would only show "transmitting".
            host.Pass(Targets.Method("vatsys.DirectInputCapture::ProcessInput(vatsys.InputMap,System.Boolean)"), typeof(Voice), prefix: "Nothing");

            // Frequencies can be added, and one in use does not look broken. The page of a single
            // frequency still says "No Voice".
            WinUi.Try(host.Log, "frequency panel", () =>
            {
                foreach (var m in new[]
                {
                    Targets.Method("vatsys.VSCSControlDX::GetFreqButtonBrush(vatsys.VSCSFrequency)"),
                    Targets.Method("vatsys.VSCSControlDX::PaintSetupPage(SharpDX.Direct2D1.RenderTarget,vatsys.VSCSControlDX/PageTypes,System.Int32)"),
                    Targets.Method("vatsys.VSCSControlDX::OnMouseUp(System.Windows.Forms.MouseEventArgs)"),
                })
                    Swap.Call(host, m, "vatsys.AFV", "get_IsConnected", typeof(Voice), "HasFrequencies");
            });
        }

        // On the event thread, after the client's own start.
        public static void Connected()
        {
            var a = audio(null);
            if (a != null)
                loadFirst(a, null, EventArgs.Empty);
        }

        // In place of the one error these two methods report.
        private static void NoMicrophone(Exception e, string source)
        {
        }

        private static bool Nothing()
        {
            return false;
        }

        private static bool Done(ref Task __result)
        {
            __result = Task.CompletedTask;
            return false;
        }

        private static bool HasFrequencies()
        {
            return MainLink.Online;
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
    }
}
