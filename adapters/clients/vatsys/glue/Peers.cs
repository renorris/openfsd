// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Who the client has been told of, and when it last got each aircraft's place.
//
// vatSys's radar takes a new place once the last one is 5.0 s old, and shows a track as coasting when
// nothing came for 5.2 s: so neither faster nor slower than that. The library gives a place every 5 s;
// one that comes early is left out, and one that is late is asked for.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Linq;
using Openfsd.Adapters;
using RossCarlson.Vatsim.Network.PDU;

namespace Openfsd.Vatsys
{
    internal sealed class Peers
    {
        private const int EarlyMs = 4500, LateMs = 5100;

        private sealed class Told
        {
            public OaPeer Peer;
            public OaMessage Config;   // a controller's facility, frequencies and range
            public double Lat, Lon;
            public long Fed;
        }

        private readonly Dictionary<ulong, Told> peers = new Dictionary<ulong, Told>(); // under itself
        private readonly Dictionary<string, OaPeer> names = new Dictionary<string, OaPeer>(StringComparer.OrdinalIgnoreCase);
        private readonly Stopwatch clock = Stopwatch.StartNew();
        private readonly OaSession session;
        private readonly Action<PDUBase> raise;
        private readonly Action<string> askValid;

        public Peers(OaSession session, Action<PDUBase> raise, Action<string> askValid)
        {
            this.session = session;
            this.raise = raise;
            this.askValid = askValid;
        }

        // By the callsign the client knows; any thread.
        public OaPeer Find(string callsign)
        {
            OaPeer p;
            lock (peers)
                return callsign != null && names.TryGetValue(callsign, out p) ? p : null;
        }

        public HashSet<string> Names()
        {
            lock (peers)
                return new HashSet<string>(names.Keys, StringComparer.OrdinalIgnoreCase);
        }

        public void Clear()
        {
            lock (peers)
            {
                peers.Clear();
                names.Clear();
            }
        }

        public void On(OaEvent e, string me)
        {
            Told t;
            lock (peers)
                peers.TryGetValue(e.Peer.Session, out t);
            switch (e.Type)
            {
                case OaEventType.PeerAppear:
                    Appear(new Told { Peer = e.Peer }, e.Pose);
                    break;
                case OaEventType.PeerRenamed:
                    if (t == null)
                        return;
                    raise(Incoming.Leave(t.Peer));
                    Drop(t);
                    var again = new Told { Peer = e.Peer, Config = t.Config, Lat = t.Lat, Lon = t.Lon };
                    OaPose pose = default(OaPose);
                    if (e.Peer.IsAircraft && !session.PoseNow(e.Peer.Session, out pose))
                    {
                        Keep(again); // its next position shows it
                        return;
                    }
                    Appear(again, pose);
                    break;
                case OaEventType.PeerChanged:
                    if (t == null)
                        return;
                    bool rating = t.Peer.Rating != e.Peer.Rating || t.Peer.Verified != e.Peer.Verified;
                    t.Peer = e.Peer;
                    Keep(t);
                    if (e.Peer.IsAircraft)
                        raise(Incoming.Plane(e.Peer, me));
                    else if (rating)
                    {
                        Controller(t);
                        askValid(t.Peer.Callsign);
                    }
                    raise(Incoming.RealName(e.Peer, me));
                    break;
                case OaEventType.PeerLeave:
                    if (t == null)
                        return;
                    raise(Incoming.Leave(t.Peer));
                    Drop(t);
                    break;
                case OaEventType.Position:
                    if (t == null)
                        return;
                    if (t.Peer.IsAircraft)
                    {
                        if (clock.ElapsedMilliseconds - t.Fed >= EarlyMs)
                            Feed(t, e.Pose);
                        return;
                    }
                    t.Lat = e.Pose.lat;
                    t.Lon = e.Pose.lon;
                    Controller(t);
                    break;
            }
        }

        // What a controller says of itself.
        public void Config(OaMessage m)
        {
            Told t;
            lock (peers)
                peers.TryGetValue(m.From, out t);
            if (t == null || t.Peer.IsAircraft)
                return;
            bool moved = t.Config == null || t.Config.Facility != m.Facility;
            t.Config = m;
            Controller(t);
            if (moved)
                askValid(t.Peer.Callsign); // the network's answer depends on the facility
        }

        // Every 50 ms.
        public void Tick()
        {
            long now = clock.ElapsedMilliseconds;
            List<Told> late;
            lock (peers)
                late = peers.Values.Where(t => t.Peer.IsAircraft && now - t.Fed >= LateMs).ToList();
            foreach (var t in late)
            {
                OaPose o;
                if (session.PoseNow(t.Peer.Session, out o))
                    Feed(t, o);
            }
        }

        private void Appear(Told t, OaPose pose)
        {
            Keep(t);
            if (t.Peer.IsAircraft)
                Feed(t, pose);
            else
                Controller(t);
        }

        private void Feed(Told t, OaPose pose)
        {
            t.Fed = clock.ElapsedMilliseconds;
            raise(Incoming.Pilot(t.Peer, pose));
        }

        private void Controller(Told t)
        {
            raise(Incoming.Controller(t.Peer, t.Config, t.Lat, t.Lon));
        }

        private void Keep(Told t)
        {
            lock (peers)
            {
                peers[t.Peer.Session] = t;
                names[t.Peer.Callsign] = t.Peer;
            }
        }

        private void Drop(Told t)
        {
            lock (peers)
            {
                peers.Remove(t.Peer.Session);
                OaPeer named;
                if (names.TryGetValue(t.Peer.Callsign, out named) && named.Session == t.Peer.Session)
                    names.Remove(t.Peer.Callsign);
            }
        }
    }
}
