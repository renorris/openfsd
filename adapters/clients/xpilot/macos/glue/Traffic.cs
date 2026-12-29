// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Everyone in view. The client's own logic creates, matches and removes its aircraft and controllers: it is told of a new
// one by a position, asks what it is, and gets its answers here. Its aircraft move by ../../native/follow.c, thirty times
// a second near the user. All of it on the client's main thread. The adapter for Windows does the same (peers.c).
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Text;
using Openfsd.Adapters;
using Vatsim.Xpilot.Events;
using Vatsim.Xpilot.Networking.Aircraft;

namespace Openfsd.Adapter.XPilot
{
    /// <summary>Somebody on the network, as the client knows them.</summary>
    internal sealed class Other
    {
        public ulong Id;
        public OaRole Kind;
        public string Name = "", RealName = "", Type = "", Airline = "";
        public uint[] FreqKhz = new uint[0];
        public int Facility;
        public double Lat, Lon; // a controller's

        public bool Present;                       // the network has it
        public bool Placed, Answered, Configured;  // the client knows of it; has its type, if only an unknown one; its configuration
        public bool Started;                       // the plug-in has it, and is told how it moves
        public bool Remodel;                       // its type came after it was shown as an unknown one
        public bool Posed, Still;
        public double Clear;                       // until then the client may still have an aircraft of this name
        public double SlowDue, FastDue, TypeDue, AtcDue, WatchDue, PosedAt, Began;
        public int TypeTries;
        public OaPose Pose, Told;                  // Told: the lights and the rest that the client was told of
        public bool Down, ToldDown;
        public IntPtr Air;
    }

    internal sealed class Traffic
    {
        private const int Most = 4096;
        private const int TypeAsk = 2, TypeAskMore = 4; // questions for a type: before the aircraft is shown, and in all
        private const double Step = 0.033, Frame = 1 / 40.0;
        private const double MetresPerDegree = 111194.93, Radian = Math.PI / 180;

        private readonly Net _net;
        private readonly List<Other> _all = new List<Other>();
        private int _near, _nearNext; // aircraft at the full rate

        public Traffic(Net net)
        {
            _net = net;
        }

        public Other Find(ulong id)
        {
            foreach (Other r in _all)
                if (r.Id == id && r.Id != 0)
                    return r;
            return null;
        }

        public Other Find(string name)
        {
            foreach (Other r in _all)
                if (r.Present && string.Equals(r.Name, name, StringComparison.OrdinalIgnoreCase))
                    return r;
            return null;
        }

        public void Clear()
        {
            foreach (Other r in _all)
                Free(r);
            _all.Clear();
        }

        private static void Free(Other r)
        {
            if (r.Air != IntPtr.Zero)
                Parts.xp_air_free(r.Air);
            r.Air = IntPtr.Zero;
        }

        // ---- who is there ----

        // The client sorts controllers by how their name ends, so EIDW_TWR_2 has to be EIDW_2_TWR for it.
        private string ClientName(OaPeer o)
        {
            string name = o.Callsign;
            int last = name.LastIndexOf('_');
            if (o.Kind == OaRole.Pilot || last <= 0 || last == name.Length - 1 || name == o.Label)
                return name;
            for (int i = last + 1; i < name.Length; i++)
                if (name[i] < '0' || name[i] > '9')
                    return name;
            int mid = name.LastIndexOf('_', last - 1);
            if (mid < 0)
                return name;
            string other = name.Substring(0, mid) + name.Substring(last) + name.Substring(mid, last - mid);
            return Find(other) == null ? other : name;
        }

        private static void Fill(Other r, OaPeer o)
        {
            r.Id = o.Session;
            r.Kind = o.Kind;
            r.RealName = o.RealName;
            if (o.Aircraft.Length > 0)
                r.Type = o.Aircraft;
            r.Airline = Airline(o.Callsign);
        }

        /// <summary>"EIN" of "EIN123", else "".</summary>
        public static string Airline(string callsign)
        {
            int n = 0;
            while (n < callsign.Length && callsign[n] >= 'A' && callsign[n] <= 'Z')
                n++;
            return n == 3 && callsign.Length > 3 && callsign[3] >= '0' && callsign[3] <= '9' ? callsign.Substring(0, 3) : "";
        }

        private Other Appear(OaPeer o) // observers too: they may write
        {
            if (_all.Count >= Most)
            {
                Adapter.Say(Text.LogTooMany(o.Callsign));
                return null;
            }
            var r = new Other { Name = ClientName(o), Present = true };
            Fill(r, o);
            if (r.Kind == OaRole.Pilot)
                r.Air = Parts.xp_air_new();
            _all.Add(r);
            return r;
        }

        private static void Leave(Other r)
        {
            if (r.Kind == OaRole.Pilot)
            {
                if (r.Placed)
                    Adapter.Publish(new PlaneDeleted(r.Name));
            }
            else if (r.FreqKhz.Length > 0)
                Adapter.Publish(new DeleteAtcReceived(r.Name));
            r.Present = false;
            r.Clear = Adapter.Now + 0.4;
        }

        // A new aircraft in its place: it jumped, and must not glide there; or its type came late, and the plug-in never
        // changes the model of one.
        private static void Anew(Other r, double now)
        {
            Adapter.Publish(new PlaneDeleted(r.Name));
            r.Clear = now + 0.4;
            r.Placed = r.Configured = r.Answered = r.Started = false;
            if (r.TypeTries < TypeAsk) // who did not say its type before is not waited for again
                r.TypeTries = 0;
            r.TypeDue = 0;
            r.Remodel = false;
        }

        public void On(OaEvent e)
        {
            Other r = Find(e.Peer.Session);
            switch (e.Type)
            {
                case OaEventType.PeerAppear:
                    if (r == null)
                        Appear(e.Peer);
                    return;
                case OaEventType.PeerLeave:
                    if (r != null)
                    {
                        Leave(r);
                        r.Id = 0;
                    }
                    return;
                case OaEventType.PeerRenamed: // another name is another aircraft for the client
                    if (r != null)
                    {
                        Leave(r);
                        r.Id = 0;
                        Other to = Appear(e.Peer);
                        if (to != null)
                        {
                            to.Facility = r.Facility;
                            to.FreqKhz = r.FreqKhz;
                            to.Lat = r.Lat;
                            to.Lon = r.Lon;
                        }
                    }
                    return;
                case OaEventType.PeerChanged:
                    if (r != null)
                    {
                        string was = r.Type, name = r.RealName;
                        Fill(r, e.Peer);
                        if (r.Kind == OaRole.Pilot && r.Placed && was != r.Type)
                            r.Remodel = true;
                        if (r.Kind == OaRole.Atc && r.FreqKhz.Length > 0 && name != r.RealName && r.RealName.Length > 0)
                            Adapter.Publish(new RealNameReceived(r.Name, r.RealName));
                    }
                    return;
                case OaEventType.Position: // a controller moved
                    if (r != null && r.Kind != OaRole.Pilot)
                    {
                        r.Lat = e.Pose.lat;
                        r.Lon = e.Pose.lon;
                        r.AtcDue = 0;
                    }
                    return;
            }
        }

        public void AtcConfig(OaMessage m)
        {
            Other r = Find(m.From);
            if (r == null || r.Kind == OaRole.Pilot)
                return;
            if (r.FreqKhz.Length > 0 && m.FreqKhz.Length == 0)
                Adapter.Publish(new DeleteAtcReceived(r.Name));
            r.Facility = m.Facility;
            r.FreqKhz = m.FreqKhz;
            r.AtcDue = 0;
        }

        public void PlaneInfo(ulong id, string type, string airline)
        {
            Other r = Find(id);
            if (r == null || r.Kind != OaRole.Pilot || type.Length == 0)
                return;
            bool late = r.Placed && r.Type != type;
            r.Type = type;
            if (airline.Length > 0)
                r.Airline = airline;
            if (late)
                r.Remodel = true;
        }

        // ---- the client's questions ----

        /// <summary>What it can do: the client's first question about an aircraft that is new to it.</summary>
        public void AskedAbilities(string name)
        {
            Other r = Find(name);
            if (r == null || r.Kind != OaRole.Pilot)
                return;
            r.Started = r.Configured = r.Answered = false;
            Adapter.Publish(new ClientCapabilitiesResponseReceived(r.Name, "ACCONFIG=1"));
        }

        public void AskedConfiguration(string name)
        {
            Other r = Find(name);
            if (r != null && r.Kind == OaRole.Pilot && r.Posed)
                Configure(r);
        }

        public void AskedType(string name)
        {
            Other r = Find(name);
            if (r == null || r.Kind != OaRole.Pilot || !r.Placed)
                return;
            // One that moves is made only when the client was told how it moves.
            Fast(r, r.Pose, Adapter.Now, Step, true);
            Adapter.Publish(new AircraftInfoReceived(r.Name, r.Type.Length > 0 ? r.Type : "ZZZZ", r.Airline));
            r.Answered = true;
            if (r.Configured)
                Begin(r); // with both answers it was made just now
        }

        // ---- to the client ----

        // The client's rule for X-Plane 12, which moves aircraft with the temperature: near the own one all of its error
        // is taken off, so that both are as far apart as they really are.
        private static double Altitude(double ft)
        {
            double error = Own.TemperatureError;
            if (error == 0 || !Own.Place(out OaOwn own))
                return ft;
            double apart = Math.Abs(own.alt_ft - ft);
            return apart > 6000 ? ft : ft - error * (apart > 3000 ? 1 - (apart - 3000) / 3000 : 1);
        }

        private void Slow(Other r)
        {
            OaPose o = r.Pose;
            Adapter.Publish(new SlowPositionUpdateReceived(r.Name, new AircraftVisualState
            {
                Latitude = o.lat,
                Longitude = o.lon,
                Altitude = Altitude(o.alt_ft),
                AltitudeAgl = o.have_ground != 0 ? o.alt_ft - o.ground_alt_ft : 0,
                Pitch = o.pitch,
                Heading = o.heading,
                Bank = o.bank,
            }, o.gs_kt));
        }

        private static unsafe void Fast(Other r, OaPose o, double now, double next, bool first)
        {
            Motion m;
            Parts.xp_air_move(r.Air, now, next, Frame, first ? 1 : 0, &o, &m);
            Adapter.Publish(new FastPositionUpdateReceived(r.Name, new AircraftVisualState
            {
                Latitude = m.Lat,
                Longitude = m.Lon,
                Altitude = Altitude(m.AltFt),
                AltitudeAgl = m.AglFt,
                Pitch = m.Pitch,
                Heading = m.Heading,
                Bank = m.Bank,
            }, new VelocityVector { X = m.East, Y = m.Up, Z = m.North }, new VelocityVector { X = m.TurnPitch, Y = m.TurnHeading, Z = m.TurnBank }));
            r.Still = m.Still != 0;
        }

        private static unsafe void Ground(Other r, double now)
        {
            OaPose o = r.Pose;
            r.Down = Parts.xp_air_ground(r.Air, now, r.Type, &o) != 0;
        }

        private static void Configure(Other r)
        {
            OaPose o = r.Pose;
            Adapter.Publish(new AircraftConfigurationInfoReceived(r.Name, Json(o, r.Down)));
            r.Configured = true;
            r.Told = o;
            r.ToldDown = r.Down;
        }

        // The configuration as FSD's JSON, which is what the client reads.
        private static string Json(OaPose o, bool down)
        {
            var lights = (OaLights)o.lights;
            var config = (OaAircraftConfig)o.config;
            var b = new StringBuilder("{\"config\":{\"is_full_data\":true,\"on_ground\":");
            b.Append(Word(down)).Append(",\"gear_down\":").Append(Word((config & OaAircraftConfig.GearDown) != 0));
            b.Append(",\"flaps_pct\":").Append(o.flaps.ToString(CultureInfo.InvariantCulture));
            b.Append(",\"spoilers_out\":").Append(Word((config & OaAircraftConfig.Spoilers) != 0));
            b.Append(",\"lights\":{\"strobe_on\":").Append(Word((lights & OaLights.Strobe) != 0));
            b.Append(",\"landing_on\":").Append(Word((lights & OaLights.Landing) != 0));
            b.Append(",\"taxi_on\":").Append(Word((lights & OaLights.Taxi) != 0));
            b.Append(",\"beacon_on\":").Append(Word((lights & OaLights.Beacon) != 0));
            b.Append(",\"nav_on\":").Append(Word((lights & OaLights.Nav) != 0)).Append("},\"engines\":{");
            for (int i = 0; i < 4; i++)
            {
                bool on = (o.engines >> i & 1) != 0;
                if (i > 0 && !on)
                    continue; // how many it has is not known: the first one, and those that run
                if (i > 0)
                    b.Append(',');
                b.Append('"').Append((char)('1' + i)).Append("\":{\"on\":").Append(Word(on));
                b.Append(",\"is_reversing\":").Append(Word(on && (config & OaAircraftConfig.Reversers) != 0)).Append('}');
            }
            return b.Append("}}}").ToString();
        }

        private static string Word(bool b) => b ? "true" : "false";

        private static void Controller(Other r, double now)
        {
            Adapter.Publish(new AtcPositionReceived(r.Name, (int)r.FreqKhz[0] - 100000, r.Lat, r.Lon));
            r.AtcDue = now + 30;
        }

        // The client has just told the plug-in to make the aircraft, at the place where it first heard of it. The motion
        // goes out in the same moment, and the newer place is where it starts.
        private void Begin(Other r)
        {
            double now = Adapter.Now;
            if (Adapter.Session.PoseNow(r.Id, out OaPose o))
            {
                r.Pose = o;
                r.PosedAt = now;
            }
            Ground(r, now);
            Fast(r, r.Pose, now, Step, true);
            r.Started = true;
            r.Began = now;
            r.FastDue = 0;
        }

        // ---- the clock ----

        private static double DistanceNm(OaPose o)
        {
            if (!Own.Place(out OaOwn own))
                return 0;
            double dy = o.lat - own.lat, dx = o.lon - own.lon;
            dx = (dx > 180 ? dx - 360 : dx < -180 ? dx + 360 : dx) * Math.Cos(o.lat * Radian);
            return 60 * Math.Sqrt(dx * dx + dy * dy);
        }

        // A pose may not move further than its speed takes it, unless it says so (teleported). Only logged: hiding it here
        // would hide the fault.
        private static void Watch(Other r, OaPose o, double now)
        {
            double dt = now - r.PosedAt;
            r.PosedAt = now;
            if (!r.Posed || o.teleported != 0 || dt <= 0 || dt > 1)
                return;
            OaPose p = r.Pose;
            double n = (o.lat - p.lat) * MetresPerDegree - p.vn * dt;
            double e = o.lon - p.lon;
            e = (e > 180 ? e - 360 : e < -180 ? e + 360 : e) * MetresPerDegree * Math.Cos(o.lat * Radian) - p.ve * dt;
            double u = (o.alt_ft - p.alt_ft) * 0.3048 - p.vu * dt;
            double v = Math.Sqrt(p.vn * p.vn + p.ve * p.ve + p.vu * p.vu), off = Math.Sqrt(n * n + e * e + u * u);
            if (off > 5 + 0.5 * v * dt && now >= r.WatchDue)
            {
                r.WatchDue = now + 0.1; // a jump and its way back are both seen
                Adapter.Say(Text.LogJump(r.Name, off, v, dt * 1000, n, e, u));
            }
        }

        // The plug-in makes an aircraft where the client first heard of it, however long ago that was. So the client hears
        // of it when it can be made at once. Its type comes with the first question, or it is not waited for: after 3 s it
        // is shown as an unknown one, because traffic that is missing is worse. Asked twice more, it may still say it.
        private static void AskType(Other r, double now)
        {
            if (r.Type.Length > 0 || r.TypeTries >= TypeAskMore || now < r.TypeDue)
                return;
            Adapter.Session.Send(new OaMessage { Type = OaMessageType.PlaneRequest, Dest = OaDest.Peer, To = r.Id });
            r.TypeTries++;
            r.TypeDue = now + (r.TypeTries <= TypeAsk ? 1.5 : 5);
        }

        private static bool TypeReady(Other r, double now)
        {
            if (r.Type.Length > 0 || r.TypeTries >= TypeAsk && now >= r.TypeDue)
                return true;
            AskType(r, now);
            return false;
        }

        private bool StillClearing(string name, double now)
        {
            foreach (Other r in _all)
                if (!r.Present && r.Placed && now < r.Clear && string.Equals(r.Name, name, StringComparison.OrdinalIgnoreCase))
                    return true;
            return false;
        }

        private static bool Moves(OaPose o) =>
            Math.Abs(o.vn) + Math.Abs(o.ve) + Math.Abs(o.vu) >= 0.02 || Math.Abs(o.pitch_rate) + Math.Abs(o.bank_rate) + Math.Abs(o.yaw_rate) >= 0.02;

        private void Pilot(Other r, double now)
        {
            if (Adapter.Session.PoseNow(r.Id, out OaPose o))
            {
                if (o.teleported != 0 && r.Placed && r.Posed)
                    Anew(r, now); // it must not glide there
                Watch(r, o, now);
                r.Pose = o;
                r.Posed = true;
            }
            else if (!r.Posed)
                return;
            if (!r.Placed)
            {
                if (_net.SitsIn(r.Name) || !TypeReady(r, now) || now < r.Clear || StillClearing(r.Name, now))
                    return;
                r.Clear = 0;
                Parts.xp_air_reset(r.Air);
                Ground(r, now); // it is on the ground from the first frame on, if it is
                r.Placed = true;
                r.SlowDue = now + 5;
                Slow(r); // it is new to the client, which now asks about it; then it begins to move
                return;
            }
            Ground(r, now);
            if (now >= r.SlowDue) // the client and the plug-in drop what they do not hear of
            {
                Slow(r);
                r.SlowDue = now + 5;
            }
            if (!r.Started)
                return;
            AskType(r, now);
            if (r.Configured && (r.Told.lights != r.Pose.lights || r.Told.config != r.Pose.config || r.Told.flaps != r.Pose.flaps ||
                                 r.Told.engines != r.Pose.engines || r.ToldDown != r.Down))
                Configure(r);
            double d = DistanceNm(r.Pose);
            if (d < 5)
                _nearNext++;
            bool moves = Moves(r.Pose);
            if (r.Remodel && (d > 5 || !moves)) // it is gone for half a second: not while it flies in front of the user
            {
                Anew(r, now);
                return;
            }
            double every = d < 5 ? (_near <= 40 ? 0 : 0.1) : d < 20 ? 0.1 : 0.3;
            if (!moves && r.Still)
                every = 1;
            if (now >= r.FastDue || moves && r.Still)
            {
                Fast(r, r.Pose, now, every > 0 ? every : Step, now < r.Began + Frame);
                r.FastDue = now + every - Step / 2;
            }
        }

        public void Tick(double now)
        {
            _nearNext = 0;
            for (int i = 0; i < _all.Count; i++)
            {
                Other r = _all[i];
                if (!r.Present)
                {
                    if (now >= r.Clear)
                    {
                        Free(r);
                        _all.RemoveAt(i--);
                    }
                }
                else if (r.Kind == OaRole.Pilot)
                    Pilot(r, now);
                else if (r.FreqKhz.Length > 0 && now >= r.AtcDue)
                    Controller(r, now);
                if (!_net.IsConnected)
                    return; // the client disconnected in the middle of it: the list is gone
            }
            _near = _nearNext;
        }
    }
}
