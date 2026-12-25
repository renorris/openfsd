// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Motion, on vPilot's own simulator connection.
//
// Out: the own aircraft up to 30 times a second, asked for right after a simulator frame with a data
// definition of ours (position, attitude, velocities and rates of one frame, unrounded), and handed to
// the session as it comes. What vPilot asks for itself (5 times a second, for its radios, its windows and
// its checks) is unchanged.
//
// In: vPilot writes the other aircraft in its handler of the simulator's frame event. Right before that
// handler runs, every aircraft gets the pose the session computes for this moment, and vPilot's own
// extrapolation returns what it was given. Creation, removal, model matching, the adjustment to the local
// ground, gear and lights stay vPilot's.
//
// Altitude, as vPilot does it. On MSFS 2020 and 2024 what a pilot flies by and what the simulator calls
// the aircraft's altitude differ with the weather. vPilot sends the calibrated indicated altitude there,
// and shows others so that they are level with the own aircraft when they fly the same altitude: it takes
// the own difference off, fully up to 3,000 ft from the own altitude, less and less to 6,000 ft, and not
// at all beyond. On all other simulators both directions are the plain altitude.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Runtime.InteropServices;
using Abacus.DoublePrecision;
using Microsoft.FlightSimulator.SimConnect;
using Openfsd.Adapters;
using RossCarlson.Vatsim.Common;
using RossCarlson.Vatsim.Vpilot.Aircrafts;
using RossCarlson.Vatsim.Vpilot.ModelMatching;
using RossCarlson.Vatsim.Vpilot.Simulator;

namespace Openfsd.Adapter.Vpilot
{
    // One frame of the own aircraft, in the order of the definition below.
    [StructLayout(LayoutKind.Sequential, Pack = 1)]
    public struct OwnFrame
    {
        public double Longitude, Latitude;           // degrees
        public double Altitude, Pressure, Calibrated, Ground; // feet; Ground: the terrain below
        public double Pitch, Heading, Bank;          // degrees: nose down, true, left wing down
        public double East, Up, North;               // m/s
        public double RateX, RateY, RateZ;           // rad/s: nose down, nose right, rolling left
        public int OnGround, Slew, PlaceFrozen, AltitudeFrozen, AttitudeFrozen;
    }

    // vPilot's own numbers for requests and definitions end below these.
    public enum OwnRequest : uint { Frame = 0x600001, Last = 0x600010 } // the requests take turns

    public static class Sim
    {
        private const double Deg = 180.0 / Math.PI, Rad = Math.PI / 180.0;
        private const double SmoothSeconds = 1.0;

        private static AdapterHost host;
        private static readonly Pace pace = new Pace(Pace.OwnAircraftHz);
        private static readonly Stopwatch clock = Stopwatch.StartNew();
        private static long framedAt = -10000;
        private static readonly long[] askedAt = new long[OwnRequest.Last - OwnRequest.Frame + 1];
        private static int asks;
        private static double frameMs = 17;          // from frame to frame, on average
        private static double answerMs = 20;         // from asking to the answer, on average

        private static bool teleported = true;       // the next own frame did not follow from the last one
        private static bool haveOwn;
        private static double calibrated;            // the own altitude the pilot flies by, feet
        private static double difference;            // that less the simulator's, feet, smoothed
        private static long ownAt;
        private static bool corrects;                // this simulator needs it
        private static UserAircraftConfigData state; // lights, gear, flaps, engines, at vPilot's rate

        private static readonly Func<object, SimConnect> sim = Fast.Get<SimConnect>(T.F(T.Sim));
        private static readonly Func<object, Dictionary<global::hm, global::ej>> shown = Fast.Get<Dictionary<global::hm, global::ej>>(T.F(T.Shown));
        private static readonly Func<object, bool> paused = Fast.Get<bool>(T.F(T.SimPaused));
        private static readonly Func<object, SimulatorType> kind = Fast.Get<SimulatorType>(T.F(T.SimKind));
        private static readonly Func<object, global::bx> ticks = Fast.Get<global::bx>(T.F(T.Clock));
        private static readonly Func<object, global::dz> settings = Fast.Get<global::dz>(T.F(T.SimSettings));

        private static readonly Action<global::ej, long> groundHistory = Fast.Call<Action<global::ej, long>>((System.Reflection.MethodInfo)T.M(T.GroundHistory));

        // For the synthetic simulator: which request came, before it goes to the simulator.
        public static uint Definition { get { return (uint)OwnRequest.Frame; } }

        internal static void Install(AdapterHost h)
        {
            host = h;
            h.Pass(T.M(T.Define), typeof(Sim), postfix: "Define");
            h.Pass(T.M(T.Frame), typeof(Sim), prefix: "BeforeFrame", postfix: "AfterFrame");
            h.Pass(T.M(T.Poll), typeof(Sim), postfix: "Polled");
            h.Pass(T.M(T.Answer), typeof(Sim), prefix: "Answer");
            h.Pass(T.M(T.OwnConfig), typeof(Sim), postfix: "OwnConfig");
            h.Pass(T.M(T.SimLeft), typeof(Sim), postfix: "SimLeft");
            h.Pass(T.M(T.SimLost), typeof(Sim), prefix: "SimLost");
            h.Pass(T.M(T.Predict), typeof(Sim), prefix: "Predict");
        }

        // ---- the own aircraft ----

        internal static void OwnTeleported()
        {
            teleported = true;
        }

        private static global::em link;
        private static bool lost;
        private static readonly Func<object, bool> frozen = Fast.Get<bool>(T.F(T.SimFrozen));

        // The simulator crashed, its connection broke, or it stopped answering. False when it said that it
        // quits, or that the flight ended: vPilot reports all of them alike to its network manager.
        internal static bool Lost
        {
            get { return lost || (link != null && frozen(link)); }
        }

        private static void SimLost()
        {
            lost = true;
        }

        // The simulator is there, but no flight: its main menu.
        internal static bool InMenu { get { return link != null && link.eu() && !link.ev(); } }

        internal static bool Flying { get { return link != null && link.eu() && link.ev(); } }

        // Where a simulator puts the user while no flight is loaded: 0 N 0 E, or a few metres from it.
        internal static bool Nowhere(double lat, double lon)
        {
            return Math.Abs(lat) < 0.05 && Math.Abs(lon) < 0.05;
        }

        // ---- standing still ----

        private const int GapMs = 2000, StillMs = 250;
        private static bool held;                    // no flight: what the simulator says of the own aircraft is its menu's
        private static bool standing = true;         // the others have been told that it stands
        private static OaOwn last;                   // the last sample sent
        private static double height;                // the simulator's, of the last frame
        private static long movedAt;

        internal static void Hold(bool on)
        {
            if (on)
                Stand();
            else if (held)
                teleported = true;
            held = on;
        }

        // While a flight loads, no sample comes and the others would fly the aircraft on by its last speed.
        private static void Stand()
        {
            if (standing || !Network.Connected)
                return;
            standing = true;
            last.ve = last.vn = last.vu = last.pitch_rate = last.yaw_rate = last.bank_rate = 0;
            last.have_velocity = 1;
            last.paused = 1;
            last.teleported = 0;
            host.Session.SetOwn(ref last);
        }

        private static void SimLeft()
        {
            teleported = true;
            haveOwn = false;
        }

        private static void Define(global::em __instance)
        {
            var s = sim(__instance);
            if (s == null)
                return;
            link = __instance;
            lost = false;
            Action<string, string, SIMCONNECT_DATATYPE> add = (name, unit, type) =>
                s.AddToDataDefinition(OwnRequest.Frame, name, unit, type, 0f, SimConnect.SIMCONNECT_UNUSED);
            add("PLANE LONGITUDE", "Degrees", SIMCONNECT_DATATYPE.FLOAT64);
            add("PLANE LATITUDE", "Degrees", SIMCONNECT_DATATYPE.FLOAT64);
            add("PLANE ALTITUDE", "Feet", SIMCONNECT_DATATYPE.FLOAT64);
            add("PRESSURE ALTITUDE", "Feet", SIMCONNECT_DATATYPE.FLOAT64);
            add("INDICATED ALTITUDE CALIBRATED", "Feet", SIMCONNECT_DATATYPE.FLOAT64);
            add("GROUND ALTITUDE", "Feet", SIMCONNECT_DATATYPE.FLOAT64);
            add("PLANE PITCH DEGREES", "Degrees", SIMCONNECT_DATATYPE.FLOAT64);
            add("PLANE HEADING DEGREES TRUE", "Degrees", SIMCONNECT_DATATYPE.FLOAT64);
            add("PLANE BANK DEGREES", "Degrees", SIMCONNECT_DATATYPE.FLOAT64);
            add("VELOCITY WORLD X", "Meters per second", SIMCONNECT_DATATYPE.FLOAT64);
            add("VELOCITY WORLD Y", "Meters per second", SIMCONNECT_DATATYPE.FLOAT64);
            add("VELOCITY WORLD Z", "Meters per second", SIMCONNECT_DATATYPE.FLOAT64);
            add("ROTATION VELOCITY BODY X", "Radians per second", SIMCONNECT_DATATYPE.FLOAT64);
            add("ROTATION VELOCITY BODY Y", "Radians per second", SIMCONNECT_DATATYPE.FLOAT64);
            add("ROTATION VELOCITY BODY Z", "Radians per second", SIMCONNECT_DATATYPE.FLOAT64);
            add("SIM ON GROUND", "Bool", SIMCONNECT_DATATYPE.INT32);
            add("IS SLEW ACTIVE", "Bool", SIMCONNECT_DATATYPE.INT32);
            add("IS LATITUDE LONGITUDE FREEZE ON", "Bool", SIMCONNECT_DATATYPE.INT32);
            add("IS ALTITUDE FREEZE ON", "Bool", SIMCONNECT_DATATYPE.INT32);
            add("IS ATTITUDE FREEZE ON", "Bool", SIMCONNECT_DATATYPE.INT32);
            s.RegisterDataDefineStruct<OwnFrame>(OwnRequest.Frame);
            host.Log.Write("simulator: connected, own aircraft at up to " + Pace.OwnAircraftHz + " Hz");
        }

        private static void Ask(global::em em)
        {
            var s = sim(em);
            if (s == null || !pace.Due())
                return;
            int n = asks++ % askedAt.Length;
            askedAt[n] = clock.ElapsedMilliseconds;
            try
            {
                s.RequestDataOnSimObjectType((OwnRequest)((uint)OwnRequest.Frame + n), OwnRequest.Frame, 0u, SIMCONNECT_SIMOBJECT_TYPE.USER);
            }
            catch (COMException)
            {
                // The simulator is gone: vPilot finds out by its own requests.
            }
        }

        private static void AfterFrame(global::em __instance)
        {
            long now = clock.ElapsedMilliseconds;
            frameMs += (Math.Min(now - framedAt, 250) - frameMs) * 0.1;
            framedAt = now;
            Ask(__instance);
        }

        // vPilot's own request, five times a second. While the simulator draws no frames (a loading
        // screen, a menu) this keeps ours alive.
        private static void Polled(global::em __instance)
        {
            if (clock.ElapsedMilliseconds - framedAt > 200)
                Ask(__instance);
            if (haveOwn && clock.ElapsedMilliseconds - ownAt > GapMs)
                Stand();
        }

        private static void OwnConfig(UserAircraftConfigData __0)
        {
            state = __0;
        }

        private static bool Answer(global::em __instance, SIMCONNECT_RECV_SIMOBJECT_DATA_BYTYPE __1)
        {
            if (__1.dwRequestID < (uint)OwnRequest.Frame || __1.dwRequestID > (uint)OwnRequest.Last)
                return true;
            // An answer comes with the next frame. When it took longer, vPilot was busy meanwhile and the answer lay
            // there: a place where the aircraft is no more, and the others would see it jump back. The next one
            // is on its way.
            long now = clock.ElapsedMilliseconds, took = now - askedAt[__1.dwRequestID - (uint)OwnRequest.Frame];
            bool late = took > Math.Max(80, 3 * Math.Max(frameMs, answerMs));
            answerMs += (Math.Min(took, 500) - answerMs) * 0.05; // some simulators always take long
            if (late && now - ownAt < 1000)
                return false;
            Own((OwnFrame)__1.dwData[0], kind(__instance), paused(__instance), settings(__instance));
            return false;
        }

        private static double Zeroed(double v, double? tolerance)
        {
            return tolerance.HasValue && Math.Abs(v) < tolerance.Value ? 0.0 : v;
        }

        private static void Own(OwnFrame f, SimulatorType type, bool pause, global::dz cfg)
        {
            if (held)
                return;
            if (InMenu || Nowhere(f.Latitude, f.Longitude))
            {
                teleported = true; // what comes next is a place
                return;
            }
            long now = clock.ElapsedMilliseconds;
            // Some ways to pause a simulator are not announced: the speeds stay, the aircraft does not move.
            if (f.Latitude != last.lat || f.Longitude != last.lon || f.Altitude != height || teleported)
                movedAt = now;
            else if (now - movedAt >= StillMs && Math.Abs(f.East) + Math.Abs(f.North) + Math.Abs(f.Up) > 0.5)
                pause = true;
            height = f.Altitude;
            corrects = type == SimulatorType.Msfs || type == SimulatorType.Msfs2024;
            calibrated = f.Calibrated;
            double d = f.Calibrated - f.Altitude;
            difference = !haveOwn || teleported ? d : difference + (d - difference) * (1.0 - Math.Exp(-(now - ownAt) / 1000.0 / SmoothSeconds));
            ownAt = now;
            haveOwn = true;

            var radios = Network.Radios;
            var o = new OaOwn
            {
                lat = f.Latitude,
                lon = f.Longitude,
                alt_ft = corrects ? f.Calibrated : f.Altitude,
                have_pressure_alt = 1,
                pressure_alt_ft = f.Pressure,
                // Others take the one from the other: what must be right is the height above the ground, so
                // the terrain is moved with the altitude.
                have_ground = 1,
                ground_alt_ft = f.Ground + (corrects ? f.Calibrated - f.Altitude : 0.0),
                pitch = -f.Pitch,
                bank = -f.Bank,
                heading = f.Heading,
                // Slewing has no velocities worth the name: they are taken from the frames then.
                have_velocity = f.Slew != 0 ? 0 : 1,
                on_ground = f.OnGround != 0 ? 1 : 0,
                paused = pause ? 1 : 0,
                teleported = teleported ? 1 : 0,
                squawk = radios.TransponderCode,
                xpdr = radios.SquawkingIdent ? OaXpdr.Ident : cfg.cc() ? OaXpdr.ModeC : OaXpdr.Standby,
                lights = Lights(),
                config = (state.GearPosition != 0 ? (int)OaAircraftConfig.GearDown : 0) | (state.SpoilersPercent != 0 ? (int)OaAircraftConfig.Spoilers : 0) |
                    (state.Engine1ReversePercent > 0 || state.Engine2ReversePercent > 0 || state.Engine3ReversePercent > 0 || state.Engine4ReversePercent > 0
                        ? (int)OaAircraftConfig.Reversers : 0),
                flaps = Math.Max(0, Math.Min(100, state.FlapsPercent)),
                engines = (state.Engine1Running ? 1 : 0) | (state.Engine2Running ? 2 : 0) | (state.Engine3Running ? 4 : 0) | (state.Engine4Running ? 8 : 0),
            };
            if (!pause)
            {
                if (f.PlaceFrozen == 0)
                {
                    o.ve = Zeroed(f.East, cfg.dx());
                    o.vn = Zeroed(f.North, cfg.d1());
                }
                if (f.AltitudeFrozen == 0)
                    o.vu = Zeroed(f.Up, cfg.dz());
                if (f.AttitudeFrozen == 0)
                {
                    o.pitch_rate = -Zeroed(f.RateX, cfg.d3()) * Deg;
                    o.yaw_rate = Zeroed(f.RateY, cfg.d5()) * Deg;
                    o.bank_rate = -Zeroed(f.RateZ, cfg.d7()) * Deg;
                }
            }
            teleported = false;
            standing = false;
            last = o;
            host.Session.SetOwn(ref o);
        }

        private static int Lights()
        {
            return (int)((state.NavLightsOn ? OaLights.Nav : 0) | (state.BeaconOn ? OaLights.Beacon : 0) | (state.StrobesOn ? OaLights.Strobe : 0) |
                (state.LandingLightsOn ? OaLights.Landing : 0) | (state.TaxiLightsOn ? OaLights.Taxi : 0) | (state.LogoLightsOn ? OaLights.Logo : 0));
        }

        // ---- the others ----

        // Where an altitude flown on the network is in this simulator (vPilot's formula; the difference is
        // smoothed over a second, or its noise would shake everyone else 30 times a second).
        internal static double ShownAltitude(double alt)
        {
            if (!corrects || !haveOwn)
                return alt;
            double away = Math.Abs(calibrated - alt);
            if (away > 6000.0)
                return alt;
            double k = away > 3000.0 ? 1.0 - (away - 3000.0) / 3000.0 : 1.0;
            return alt - difference * k;
        }

        // Height above the ground where the other pilot flies, or null when the network does not say (they are
        // above 500 ft, or their client is an old one). With it Ground.cs brings an aircraft to the same height
        // above the ground here, from 450 ft down to 100, and vPilot itself does the rest until it touches down;
        // without it, vPilot does it from the touchdown on: over two seconds. Never below the local ground.
        private static double? Above(OaPose p)
        {
            return p.have_ground != 0 ? p.alt_ft - p.ground_alt_ft : (double?)null;
        }

        private static readonly System.Runtime.CompilerServices.ConditionalWeakTable<global::ej, Ground> grounds =
            new System.Runtime.CompilerServices.ConditionalWeakTable<global::ej, Ground>();

        internal static global::hf Shown(OaPose p, double add = 0)
        {
            return new global::hf(new WorldPoint(p.lon, p.lat), ShownAltitude(p.alt_ft) + add, Above(p), -p.pitch * Rad, p.heading * Rad, -p.bank * Rad);
        }

        internal static Vector3 WorldVelocity(OaPose p)
        {
            return new Vector3(p.ve, p.vu, p.vn);
        }

        internal static Vector3 BodyRates(OaPose p)
        {
            return new Vector3(-p.pitch_rate * Rad, p.yaw_rate * Rad, -p.bank_rate * Rad);
        }

        private static void BeforeFrame(global::em __instance)
        {
            var all = shown(__instance);
            var traffic = Network.Traffic;
            if (all.Count == 0 || traffic == null)
                return;
            long now = ticks(__instance).v();
            foreach (var e in all.Values)
            {
                var a = e.Aircraft;
                OaPose p;
                if (traffic.Pose(a.Callsign, out p))
                {
                    var at = Shown(p, grounds.GetOrCreateValue(e).Offset(ShownAltitude(p.alt_ft), Above(p), e.LocalTerrainElevation, p.ground_alt_ft,
                        e.IsFirstRenderPending || p.teleported != 0, now));
                    a.VisualState = at;
                    a.PositionalVelocities = WorldVelocity(p);
                    a.RotationalVelocities = BodyRates(p);
                    a.HaveVelocities = true;
                    a.LastUpdated = DateTime.Now;
                    e.PredictedVisualState = at.a();
                    // vPilot compares both grounds over two seconds of samples, at the rate it is used to.
                    var ground = e.TerrainElevationHistory;
                    if (at.f().HasValue && e.LocalTerrainElevation.HasValue && (ground.Count == 0 || now - ground[ground.Count - 1].TimeStamp >= 200))
                        groundHistory(e, now);
                }
                else
                {
                    // On its way out: it stands until vPilot removes it.
                    a.PositionalVelocities = Vector3.Zero;
                    a.RotationalVelocities = Vector3.Zero;
                }
                e.PositionalErrorVelocities = Vector3.Zero;
                e.RotationalErrorVelocities = Vector3.Zero;
                e.ApplyErrorVelocitiesUntil = 0;
                e.LastVelocityUpdate = now;
            }
        }

        // vPilot's extrapolation from frame to frame: the pose is that of this frame already.
        private static bool Predict(global::hf __0, ref global::hf __result)
        {
            __result = __0;
            return false;
        }
    }
}
