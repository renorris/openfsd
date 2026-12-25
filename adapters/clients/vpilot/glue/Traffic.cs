// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The others: what the session knows of them becomes the events from which vPilot's
// aircraft manager and controller manager build, keep and remove theirs. Those managers forget whoever
// they have not heard of for 10 and 45 seconds; the session says when someone leaves, so everyone who is
// there is repeated well within that time, also while it reconnects.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.RegularExpressions;
using System.Windows.Forms;
using Openfsd.Adapters;
using RossCarlson.Vatsim.Common;
using RossCarlson.Vatsim.Vpilot.Aircrafts;
using RossCarlson.Vatsim.Vpilot.Events.Arguments;
using RossCarlson.Vatsim.Vpilot.Networking;

namespace Openfsd.Adapter.Vpilot
{
    internal sealed class Traffic
    {
        private const int AircraftEveryMs = 4000, ControllersEveryMs = 15000;
        private const uint NoFrequency = 99998; // what vPilot's network gives for a controller without one

        private sealed class Aircraft
        {
            public OaPeer Peer;
            public string Type = "";     // as told to vPilot
            public string Said = "";     // as the network, or its own program, last gave it
            public bool OwnWords;        // it sends its configuration as text (a plain FSD client)
            public long Told = -1;       // the configuration last told to vPilot, see Bits
            public DateTime TypeAsked;
            public readonly DateTime Since = DateTime.UtcNow;
        }

        // The designator for an aircraft without one. No rule matches it, so vPilot draws the model the user
        // has set for aircraft it cannot match.
        private const string NoType = "ZZZZ";
        private const int TypeWaitSeconds = 3;

        private sealed class Controller
        {
            public OaPeer Peer;
            public uint[] Freqs = new uint[0]; // as vPilot counts: kHz above 100 MHz
            public double Lat, Lon;
            public bool Shown;
        }

        private readonly AdapterHost host;
        private readonly global::dq manager;
        private readonly Dictionary<string, Aircraft> aircraft = new Dictionary<string, Aircraft>(StringComparer.OrdinalIgnoreCase);
        private readonly Dictionary<string, Controller> controllers = new Dictionary<string, Controller>(StringComparer.OrdinalIgnoreCase);
        private readonly Dictionary<ulong, string> names = new Dictionary<ulong, string>();
        private readonly Timer config = new Timer { Interval = 200 }, repeat = new Timer { Interval = AircraftEveryMs };
        private DateTime controllersAt;
        private Regex ownAircraft; // an observer BAW123A does not see BAW123, which it belongs to

        private readonly Raiser<global::f1> update = new Raiser<global::f1>(T.AircraftUpdate);
        private readonly Raiser<global::f0> motion = new Raiser<global::f0>(T.FastPosition);
        private readonly Raiser<ControllerUpdateReceivedEventArgs> controller = new Raiser<ControllerUpdateReceivedEventArgs>(T.ControllerUpdate);
        private readonly Raiser<NetworkDataReceivedEventArgs> pilotGone = new Raiser<NetworkDataReceivedEventArgs>(T.PilotGone);
        private readonly Raiser<NetworkDataReceivedEventArgs> controllerGone = new Raiser<NetworkDataReceivedEventArgs>(T.ControllerGone);

        public Traffic(AdapterHost h, global::dq m)
        {
            host = h;
            manager = m;
            config.Tick += (o, e) => { Untyped(); TellConfigs(); };
            repeat.Tick += (o, e) => Refresh();
        }

        public void Connecting(ConnectInfo i)
        {
            Clear();
            ownAircraft = i.ObserverMode && !i.TowerViewMode ? new Regex("^" + Regex.Escape(Cut(i.Callsign)) + "$") : null;
            config.Start();
            repeat.Start();
        }

        private static string Cut(string callsign)
        {
            return callsign.Length > 1 && char.IsLetter(callsign[callsign.Length - 1]) ? callsign.Substring(0, callsign.Length - 1) : callsign;
        }

        public void Clear()
        {
            config.Stop();
            repeat.Stop();
            aircraft.Clear();
            controllers.Clear();
            names.Clear();
        }

        public bool IsAircraft(string callsign)
        {
            return aircraft.ContainsKey(callsign);
        }

        // Where the aircraft vPilot calls this is now.
        public bool Pose(string callsign, out OaPose p)
        {
            Aircraft a;
            p = new OaPose();
            return aircraft.TryGetValue(callsign, out a) && host.Session.PoseNow(a.Peer.Session, out p);
        }

        // ---- peers ----

        public void Appear(OaPeer p, OaPose pose)
        {
            if (p.Kind == OaRole.Atc)
            {
                controllers[p.Callsign] = new Controller { Peer = p };
                names[p.Session] = p.Callsign;
                return; // shown when its frequency comes
            }
            if (!p.IsAircraft || (ownAircraft != null && ownAircraft.IsMatch(p.Callsign)))
                return;
            var a = new Aircraft { Peer = p };
            aircraft[p.Callsign] = a;
            names[p.Session] = p.Callsign;
            Tell(a, pose);
        }

        public void Leave(OaPeer p)
        {
            string name;
            if (!names.TryGetValue(p.Session, out name))
                return;
            names.Remove(p.Session);
            if (aircraft.Remove(name))
                pilotGone.Raise(manager, new NetworkDataReceivedEventArgs(name));
            Controller c;
            if (controllers.TryGetValue(name, out c))
            {
                controllers.Remove(name);
                if (c.Shown)
                    controllerGone.Raise(manager, new NetworkDataReceivedEventArgs(name));
            }
        }

        // vPilot knows everyone by callsign: a new one is a new aircraft, or a new controller.
        public void Renamed(OaPeer p)
        {
            string old;
            if (!names.TryGetValue(p.Session, out old))
                return;
            Controller c;
            controllers.TryGetValue(old, out c);
            Leave(p);
            OaPose pose;
            if (c != null)
            {
                Appear(p, new OaPose());
                var n = controllers[p.Callsign];
                n.Freqs = c.Freqs;
                n.Lat = c.Lat;
                n.Lon = c.Lon;
                Tell(n);
            }
            else if (host.Session.PoseNow(p.Session, out pose))
                Appear(p, pose);
        }

        public void Changed(OaPeer p)
        {
            string name;
            Aircraft a;
            if (!names.TryGetValue(p.Session, out name))
                return;
            if (aircraft.TryGetValue(name, out a))
            {
                bool other = p.Aircraft != a.Peer.Aircraft;
                a.Peer = p;
                if (other)
                    TypeKnown(p.Session, p.Aircraft);
            }
            Controller c;
            if (controllers.TryGetValue(name, out c))
                c.Peer = p;
        }

        // ---- aircraft ----

        // Its program does not answer: better some aircraft than one that nobody sees coming. If the answer
        // comes later, TypeKnown puts the right one in its place.
        private void Untyped()
        {
            foreach (var a in aircraft.Values.ToList())
                if (a.Type.Length == 0 && a.Said.Length == 0 && a.Peer.Aircraft.Length == 0 && (DateTime.UtcNow - a.Since).TotalSeconds >= TypeWaitSeconds)
                {
                    host.Log.Write(a.Peer.Callsign + " does not say what type it is: shown as the model for unknown types");
                    TypeKnown(a.Peer.Session, NoType);
                }
        }

        public void Refresh()
        {
            OaPose p;
            foreach (var a in aircraft.Values.ToList())
                if (host.Session.PoseNow(a.Peer.Session, out p))
                    Tell(a, p);
            if ((DateTime.UtcNow - controllersAt).TotalMilliseconds >= ControllersEveryMs)
            {
                controllersAt = DateTime.UtcNow;
                foreach (var c in controllers.Values.Where(c => c.Shown).ToList())
                    Tell(c);
            }
        }

        // Discovered, or still there. Where it is drawn is not decided by this but in Sim.cs.
        private void Tell(Aircraft a, OaPose p)
        {
            string cs = a.Peer.Callsign;
            update.Raise(manager, new global::f1(cs, Sim.Shown(p), p.gs_kt, p.pressure_alt_ft));
            motion.Raise(manager, new global::f0(cs, Sim.Shown(p), Sim.WorldVelocity(p), Sim.BodyRates(p)));
        }

        // vPilot has discovered an aircraft, for the first time or anew, and wants to know what it is; without
        // an answer it draws nothing.
        public void AskType(string callsign)
        {
            Aircraft a;
            if (!aircraft.TryGetValue(callsign, out a))
                return;
            if (a.Said.Length == 0)
                a.Said = Designator(a.Peer.Aircraft);
            string known = a.Said.Length > 0 ? a.Said : a.Type;
            if (known.Length > 0)
            {
                a.Type = known;
                Network.RaiseType(callsign, known);
            }
            if ((DateTime.UtcNow - a.TypeAsked).TotalSeconds < 5)
                return;
            a.TypeAsked = DateTime.UtcNow;
            Network.RequestType(a.Peer.Session);
        }

        private static string Designator(string type)
        {
            type = NetText.Clean(type, 16).Trim().ToUpperInvariant();
            // a flight plan's "H/B744/L", or "B744/L"
            return type.IndexOf('/') < 0 ? type : type.Split('/').OrderByDescending(s => s.Length).First();
        }

        public void TypeKnown(ulong session, string type)
        {
            string name;
            Aircraft a;
            if (!names.TryGetValue(session, out name) || !aircraft.TryGetValue(name, out a))
                return;
            type = Designator(type);
            if (type.Length == 0)
                return;
            if (type != NoType)
                a.Said = type;
            if (type == a.Type)
                return;
            bool again = a.Type.Length > 0;
            a.Type = type;
            Network.RaiseType(name, type);
            if (!again)
                return;
            // Another type: vPilot removes the aircraft, and discovers it anew when it is told of it again.
            a.Told = -1;
            a.Type = "";
            OaPose p;
            if (host.Session.PoseNow(session, out p))
                Tell(a, p);
        }

        // ---- lights, gear, flaps, engines ----

        private const int Engines = 0xF;

        // Everything vPilot's configuration has, in one number.
        private static long Bits(OaPose p)
        {
            return (p.lights & 0xFFL) | (p.config & 0xFFL) << 8 | (p.flaps & 0xFFL) << 16 | (long)(p.engines & Engines) << 24 | (p.on_ground != 0 ? 1L << 32 : 0);
        }

        private void TellConfigs()
        {
            OaPose p;
            foreach (var a in aircraft.Values.ToList())
                if (!a.OwnWords && a.Told >= 0 && host.Session.PoseNow(a.Peer.Session, out p) && Bits(p) != a.Told)
                    TellConfig(a, p);
        }

        // vPilot asked for everything.
        public void ConfigNow(string callsign)
        {
            Aircraft a;
            OaPose p;
            if (aircraft.TryGetValue(callsign, out a) && host.Session.PoseNow(a.Peer.Session, out p))
                TellConfig(a, p);
        }

        private static void TellConfig(Aircraft a, OaPose p)
        {
            a.Told = Bits(p);
            var on = (OaLights)p.lights;
            var cfg = (OaAircraftConfig)p.config;
            bool reverse = (cfg & OaAircraftConfig.Reversers) != 0;
            Func<int, AircraftConfigurationEngine> engine = i =>
            {
                bool running = (p.engines & 1 << i) != 0;
                return new AircraftConfigurationEngine { Running = running, IsReversing = running && reverse, RpmPercent = running ? 50 : 0 };
            };
            var c = new AircraftConfiguration
            {
                IsFullData = true,
                Lights = new AircraftConfigurationLights
                {
                    StrobesOn = (on & OaLights.Strobe) != 0,
                    LandingOn = (on & OaLights.Landing) != 0,
                    TaxiOn = (on & OaLights.Taxi) != 0,
                    BeaconOn = (on & OaLights.Beacon) != 0,
                    NavOn = (on & OaLights.Nav) != 0,
                    LogoOn = (on & OaLights.Logo) != 0,
                },
                Engines = new AircraftConfigurationEngines { Engine1 = engine(0), Engine2 = engine(1), Engine3 = engine(2), Engine4 = engine(3) },
                GearDown = (cfg & OaAircraftConfig.GearDown) != 0,
                FlapsPercent = p.flaps,
                SpoilersDeployed = (cfg & OaAircraftConfig.Spoilers) != 0,
                OnGround = p.on_ground != 0,
            };
            Network.RaiseConfig(a.Peer.Callsign, new AircraftConfigurationInfo { Config = c }.a());
        }

        // The configuration as text, from a plain FSD client, or a request for ours. It says more than the
        // bits do (thrust, height of the aircraft's centre), so it is what counts for that aircraft.
        public void ConfigText(ulong session, string from, string json)
        {
            string name;
            Aircraft a;
            AircraftConfigurationInfo i;
            if (json.Length > NetText.DataLength)
                return;
            try
            {
                i = AircraftConfigurationInfo.a(json);
            }
            catch (Exception)
            {
                return;
            }
            if (i == null)
                return;
            if (i.HasConfig && names.TryGetValue(session, out name) && aircraft.TryGetValue(name, out a))
                a.OwnWords = true;
            Network.RaiseConfig(from, json);
        }

        // ---- controllers ----

        public void Frequencies(ulong session, uint[] khz)
        {
            string name;
            Controller c;
            if (!names.TryGetValue(session, out name) || !controllers.TryGetValue(name, out c))
                return;
            c.Freqs = khz.Where(k => k >= 100000u).Select(k => k - 100000u).ToArray();
            Tell(c);
        }

        public void Position(OaPeer p, OaPose pose)
        {
            Controller c;
            if (p.Kind != OaRole.Atc || !controllers.TryGetValue(p.Callsign, out c))
                return;
            c.Lat = pose.lat;
            c.Lon = pose.lon;
            if (c.Shown)
                Tell(c);
        }

        private void Tell(Controller c)
        {
            if (c.Freqs.Length == 0 && !c.Shown)
                return;
            c.Shown = true;
            controller.Raise(manager, new ControllerUpdateReceivedEventArgs(c.Peer.Callsign,
                c.Freqs.Length == 0 ? new[] { NoFrequency } : c.Freqs, new WorldPoint(c.Lon, c.Lat)));
        }
    }
}
