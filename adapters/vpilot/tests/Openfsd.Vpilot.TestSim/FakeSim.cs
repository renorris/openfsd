// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: a synthetic simulator in place of vPilot's SimConnect layer, so vPilot can go
// online in a test VM that has no flight simulator. It patches vPilot's simulator class (found by
// shape: a NativeWindow subclass with a public UserAircraftDataUpdated event) so that, instead of
// opening SimConnect, it reports "connected" and raises vPilot's own simulator events from a
// scripted flight at 5 Hz, as SimConnect data would. Network aircraft that vPilot asks the
// simulator to create are logged instead (testsim.log).
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Reflection.Emit;
using System.Windows.Forms;
using HarmonyLib;

namespace Openfsd.Vpilot.TestSim
{
    public static class FakeSim
    {
        private const BindingFlags Inst = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance | BindingFlags.DeclaredOnly;

        private static Type simType, aircraftData, radioState, configData, connectedArgs, simTypeEnum;
        private static FieldInfo evAircraft, evRadio, evConnected, evConfig, fRadio, fSimType, fConnState;
        private static ConstructorInfo argsAircraft, argsRadio, argsConfig;
        private static object instance;
        private static Timer timer;
        private static Flight flight;
        private static string logPath, trackPath;
        private static DateTime started;
        private static readonly Dictionary<string, DateTime> seen = new Dictionary<string, DateTime>();

        public static void Install(Assembly vp, Harmony h, string script, string logDir)
        {
            if (Environment.GetEnvironmentVariable("OPENFSD_VPILOT_TEST") != "1")
                throw new InvalidOperationException("test mode only");
            logPath = Path.Combine(logDir, "testsim.log");
            trackPath = Path.Combine(logDir, "testsim-track.csv");
            flight = Flight.Load(script);

            simType = vp.GetTypes().Single(t => typeof(NativeWindow).IsAssignableFrom(t) && t.GetEvent("UserAircraftDataUpdated") != null);
            aircraftData = vp.GetType("RossCarlson.Vatsim.Vpilot.Simulator.UserAircraftData", true);
            radioState = vp.GetType("RossCarlson.Vatsim.Vpilot.Aircrafts.RadioStackState", true);
            configData = vp.GetType("RossCarlson.Vatsim.Vpilot.Simulator.UserAircraftConfigData", true);
            connectedArgs = vp.GetType("RossCarlson.Vatsim.Vpilot.Events.Arguments.SimulatorConnectedEventArgs", true);
            simTypeEnum = vp.GetType("RossCarlson.Vatsim.Vpilot.ModelMatching.SimulatorType", true);
            var connState = vp.GetType("RossCarlson.Vatsim.Vpilot.Simulator.ConnectionState", true);

            evAircraft = EventField(simType.GetEvent("UserAircraftDataUpdated"));
            evRadio = EventField(simType.GetEvent("RadioStackStateChanged"));
            evConnected = EventField(simType.GetEvent("SimulatorConnected"));
            evConfig = EventField(simType.GetEvent("UserAircraftConfigDataUpdated"));
            argsAircraft = ArgsCtor(evAircraft, aircraftData);
            argsRadio = ArgsCtor(evRadio, radioState);
            argsConfig = ArgsCtor(evConfig, configData);
            fRadio = simType.GetFields(Inst).Single(f => f.FieldType == radioState);
            fSimType = simType.GetFields(Inst).Single(f => f.FieldType == simTypeEnum);
            fConnState = simType.GetFields(Inst).Single(f => f.FieldType == connState);

            var iface = simType.GetInterfaces().Single(i => i.Assembly == vp);
            var map = simType.GetInterfaceMap(iface);
            Func<Func<MethodInfo, bool>, IEnumerable<MethodInfo>> impl = pred =>
                Enumerable.Range(0, map.InterfaceMethods.Length).Where(i => pred(map.InterfaceMethods[i])).Select(i => map.TargetMethods[i]);

            // The three "simulator ready" flags (connected, user aircraft data seen, radios seen).
            var ready = impl(m => m.IsSpecialName && m.ReturnType == typeof(bool) && m.GetParameters().Length == 0).ToList();
            if (ready.Count != 3)
                throw new InvalidOperationException("simulator ready flags: found " + ready.Count);
            foreach (var m in ready)
                h.Patch(m, prefix: P("Ready"));
            h.Patch(impl(m => Sig(m, typeof(void), typeof(ushort))).Single(), prefix: P("SetTransponder"));
            h.Patch(impl(m => Sig(m, typeof(void), typeof(byte))).Single(), prefix: P("SelectCom"));
            var hm = impl(m => m.ReturnType == typeof(bool) && m.GetParameters().Length == 1 &&
                               m.GetParameters()[0].ParameterType.GetProperty("Callsign") != null).Single();
            h.Patch(hm, prefix: P("AddAircraft"));

            h.Patch(Subscriber("SessionStarted"), prefix: P("SessionStarted"));
            h.Patch(Subscriber("SessionEnded"), prefix: P("SessionEnded"));
            Log("installed; simulator class " + simType.Name + ", script " + script);
        }

        private static bool Sig(MethodInfo m, Type ret, params Type[] args)
        {
            var p = m.GetParameters();
            return m.ReturnType == ret && p.Length == args.Length && p.Select(x => x.ParameterType).SequenceEqual(args);
        }

        private static HarmonyMethod P(string name)
        {
            return new HarmonyMethod(typeof(FakeSim).GetMethod(name, BindingFlags.Static | BindingFlags.NonPublic));
        }

        private static MethodInfo Subscriber(string topic)
        {
            return simType.GetMethods(Inst).Single(m => m.GetCustomAttributesData().Any(a =>
                a.AttributeType.Name == "EventSubscriptionAttribute" && (a.ConstructorArguments[0].Value as string) == topic));
        }

        private static FieldInfo EventField(EventInfo e)
        {
            foreach (var kv in PatchProcessor.ReadMethodBody(e.GetAddMethod(true)))
                if (kv.Key == OpCodes.Ldfld && kv.Value is FieldInfo f)
                    return f;
            throw new InvalidOperationException("no field for " + e.Name);
        }

        private static ConstructorInfo ArgsCtor(FieldInfo ev, Type data)
        {
            Type args = ev.FieldType.GetGenericArguments()[0];
            return args.GetConstructor(new[] { data });
        }

        private static void Raise(FieldInfo ev, object args)
        {
            (ev.GetValue(instance) as Delegate)?.DynamicInvoke(instance, args);
        }

        // ---- patches ----

        private static bool SessionStarted(object __instance)
        {
            instance = __instance;
            started = DateTime.UtcNow;
            fSimType.SetValue(instance, Enum.Parse(simTypeEnum, "Msfs"));
            fConnState.SetValue(instance, Enum.Parse(fConnState.FieldType, "Connected"));
            object radio = fRadio.GetValue(instance);
            Set(radio, "Com1ActiveFrequency", 22800u);
            Set(radio, "Com1TransmitEnabled", true);
            Set(radio, "Com1ReceiveEnabled", true);
            Set(radio, "Com2ActiveFrequency", 21800u);
            Set(radio, "Com2ReceiveEnabled", true);
            Set(radio, "TransponderCode", (ushort)1200);
            fRadio.SetValue(instance, radio);
            Raise(evConnected, Activator.CreateInstance(connectedArgs, Enum.Parse(simTypeEnum, "Msfs"), "11.0.282174.999 (openfsd test sim)"));
            Raise(evRadio, argsRadio.Invoke(new[] { fRadio.GetValue(instance) }));
            object cfg = Activator.CreateInstance(configData);
            Set(cfg, "EngineCount", 2);
            Set(cfg, "Engine1Running", true);
            Set(cfg, "Engine2Running", true);
            Set(cfg, "NavLightsOn", true);
            Set(cfg, "BeaconOn", true);
            Set(cfg, "StrobesOn", true);
            Set(cfg, "GearPosition", 0);
            Raise(evConfig, argsConfig.Invoke(new[] { cfg }));
            timer = new Timer { Interval = 200 };
            timer.Tick += (o, e) => Tick();
            timer.Start();
            Log("simulator session started: synthetic flight running");
            return false;
        }

        private static bool SessionEnded()
        {
            timer?.Stop();
            Log("simulator session ended");
            return true;
        }

        private static bool Ready(ref bool __result)
        {
            __result = timer != null && timer.Enabled;
            return false;
        }

        private static bool SetTransponder(object __instance, ushort __0)
        {
            object radio = fRadio.GetValue(__instance);
            Set(radio, "TransponderCode", __0);
            fRadio.SetValue(__instance, radio);
            Raise(evRadio, argsRadio.Invoke(new[] { radio }));
            Log("transponder " + __0);
            return false;
        }

        private static bool SelectCom(object __instance, byte __0)
        {
            object radio = fRadio.GetValue(__instance);
            Set(radio, "Com1TransmitEnabled", __0 == 1);
            Set(radio, "Com2TransmitEnabled", __0 == 2);
            fRadio.SetValue(__instance, radio);
            Raise(evRadio, argsRadio.Invoke(new[] { radio }));
            return false;
        }

        // vPilot asks the simulator to create a network aircraft: log it (no simulator to put it in).
        private static bool AddAircraft(object __0, ref bool __result)
        {
            string cs = __0.GetType().GetProperty("Callsign").GetValue(__0) as string;
            object dist = __0.GetType().GetProperty("Distance")?.GetValue(__0);
            object type = __0.GetType().GetProperty("TypeCode")?.GetValue(__0);
            DateTime last;
            if (!seen.TryGetValue(cs, out last) || (DateTime.UtcNow - last).TotalSeconds > 10)
            {
                seen[cs] = DateTime.UtcNow;
                Log(string.Format(CultureInfo.InvariantCulture, "aircraft {0} type {1} at {2:0.0} nm: vPilot asked the simulator to create it", cs, type, dist));
            }
            __result = false;
            return false;
        }

        // ---- the flight ----

        private static void Tick()
        {
            double t = (DateTime.UtcNow - started).TotalSeconds;
            var s = flight.At(t);
            object d = Activator.CreateInstance(aircraftData);
            double gsMps = s.Gs * 0.514444, hdg = s.Hdg * Math.PI / 180;
            Set(d, "Latitude", s.Lat);
            Set(d, "Longitude", s.Lon);
            Set(d, "TrueAltitude", s.Alt);
            Set(d, "PressureAltitude", s.Alt);
            Set(d, "CalibratedIndicatedAltitude", s.Alt);
            Set(d, "AltitudeAgl", s.Alt);
            Set(d, "GroundSpeed", s.Gs);
            Set(d, "Heading", s.Hdg);
            Set(d, "Pitch", -s.Vs * 0.00508 / Math.Max(gsMps, 1) * 180 / Math.PI); // SimConnect: nose up is negative
            Set(d, "Bank", -Math.Atan(gsMps * s.TurnRate * Math.PI / 180 / 9.81) * 180 / Math.PI);
            Set(d, "LongitudeVelocity", gsMps * Math.Sin(hdg));
            Set(d, "LatitudeVelocity", gsMps * Math.Cos(hdg));
            Set(d, "AltitudeVelocity", s.Vs * 0.00508);
            Set(d, "HeadingVelocity", s.TurnRate * Math.PI / 180);
            Set(d, "Title", "Airbus A320 Neo Asobo");
            Raise(evAircraft, argsAircraft.Invoke(new[] { d }));
            if ((int)(t * 5) % 5 == 0)
                Track(t, s);
        }

        private static void Set(object boxed, string field, object value)
        {
            boxed.GetType().GetField(field).SetValue(boxed, value);
        }

        private static void Track(double t, Flight.State s)
        {
            try
            {
                if (!File.Exists(trackPath))
                    File.WriteAllText(trackPath, "unix_ms,lat,lon,alt_ft,hdg,gs_kt" + Environment.NewLine);
                long ms = (long)(DateTime.UtcNow - new DateTime(1970, 1, 1)).TotalMilliseconds;
                File.AppendAllText(trackPath, string.Format(CultureInfo.InvariantCulture, "{0},{1:0.000000},{2:0.000000},{3:0},{4:0.0},{5:0}{6}",
                    ms, s.Lat, s.Lon, s.Alt, s.Hdg, s.Gs, Environment.NewLine));
            }
            catch (IOException)
            {
            }
        }

        private static void Log(string line)
        {
            try
            {
                File.AppendAllText(logPath, DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss.fff ") + line + Environment.NewLine);
            }
            catch (IOException)
            {
            }
        }
    }

    // start LAT LON ALT HDG GS, then seg SECONDS TURN_DEG_S CLIMB_FPM lines, flown in order.
    internal sealed class Flight
    {
        public struct State
        {
            public double Lat, Lon, Alt, Hdg, Gs, TurnRate, Vs;
        }

        private State start;
        private readonly List<double[]> segs = new List<double[]>();

        public static Flight Load(string path)
        {
            var f = new Flight();
            foreach (var raw in File.ReadAllLines(path))
            {
                var w = raw.Split(new[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
                if (w.Length == 0 || w[0].StartsWith("#"))
                    continue;
                var n = w.Skip(1).Select(x => double.Parse(x, CultureInfo.InvariantCulture)).ToArray();
                if (w[0] == "start")
                    f.start = new State { Lat = n[0], Lon = n[1], Alt = n[2], Hdg = n[3], Gs = n[4] };
                else if (w[0] == "seg")
                    f.segs.Add(n);
            }
            return f;
        }

        // Integrated in 0.1 s steps from the start (deterministic for a given t).
        public State At(double t)
        {
            var s = start;
            double done = 0;
            const double dt = 0.1;
            foreach (var seg in segs)
            {
                double end = done + seg[0];
                for (double u = done; u < Math.Min(end, t); u += dt)
                {
                    double step = Math.Min(dt, Math.Min(end, t) - u);
                    s.TurnRate = seg[1];
                    s.Vs = seg[2];
                    s.Hdg = (s.Hdg + seg[1] * step + 360) % 360;
                    s.Alt += seg[2] / 60 * step;
                    double m = s.Gs * 0.514444 * step, h = s.Hdg * Math.PI / 180;
                    s.Lat += m * Math.Cos(h) / 111320.0;
                    s.Lon += m * Math.Sin(h) / (111320.0 * Math.Cos(s.Lat * Math.PI / 180));
                }
                if (t < end)
                {
                    s.TurnRate = seg[1];
                    s.Vs = seg[2];
                    return s;
                }
                done = end;
            }
            s.TurnRate = 0;
            s.Vs = 0;
            return s;
        }
    }
}
