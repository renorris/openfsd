// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// An ATIS station: vatSys logs it in as a user of its own, on a connection of its own, up to four at a
// time. Each has a session of its own here, with the launcher's account; the network checks that this
// account may have it, as for any login. Its recording is that session's too, and ends with it.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Linq;
using GeoVR.Shared;
using Openfsd.Adapters;
using Openfsd.Adapters.VoiceClients;
using RossCarlson.Vatsim.Network;
using RossCarlson.Vatsim.Network.PDU;

namespace Openfsd.Vatsys
{
    internal sealed class AtisLink : Link
    {
        private static AdapterHost host;
        private static EventThread events;

        private readonly object atis;
        private readonly string callsign;
        private OaSession session;     // made and ended on the event thread
        private volatile bool closed;
        private int gone;
        private static readonly List<AtisLink> live = new List<AtisLink>(); // changed on the event thread, with a lock on it
        private const double AntennaFt = 330;  // above the ground, as the client has it
        private static readonly Stopwatch looked = Stopwatch.StartNew();

        // As for the controller's own session.
        public static void Watch()
        {
            if (live.Count == 0 || looked.ElapsedMilliseconds < MainLink.LookMs)
                return;
            looked.Restart();
            foreach (var a in live.ToArray())
            {
                a.gone = a.Connected && a.session.Status().State == OaState.Offline ? a.gone + 1 : 0;
                if (a.gone >= 2)
                    a.Over(Fsd.Stopped);
            }
        }

        // The adapter has failed.
        public static void Failed()
        {
            events.Post(() =>
            {
                foreach (var a in live.ToArray())
                    a.Over(Fsd.Stopped);
            });
        }

        public static void Install(AdapterHost h, EventThread thread)
        {
            host = h;
            events = thread;
            // Whoever asks for one: the ATIS window, a plug-in.
            h.GateWindow(Targets.Method("vatsys.Network::ConnectATIS(System.String)"));
            h.GateWindow(Targets.Method("vatsys.Network::ConnectATIS(System.Int32,System.String,System.String,System.Int32,vatsys.Coordinate)"));
        }

        public AtisLink(FSDSession fsd) : base(fsd)
        {
            atis = Client.AtisOf(fsd);
            callsign = Client.AtisCallsign(atis).ToUpperInvariant();
        }

        public override void Open()
        {
            events.Post(Start);
        }

        public override void Close()
        {
            bool was = Connected;
            Connected = false;
            closed = true;
            events.Post(() =>
            {
                if (session != null)
                    session.Disconnect();
            });
            if (was)
                RaiseDisconnected();
        }

        private void Start()
        {
            if (closed || session != null)
                return;
            try
            {
                Begin();
            }
            catch (Exception e)
            {
                host.Log.Write(Text.LogAtis(callsign, e.ToString()));
                Over(Fsd.Stopped);
            }
        }

        private void Begin()
        {
            // Stations named AAAA_D_ATIS are common elsewhere; the network takes ten characters.
            if (callsign.Length > 10)
            {
                Over(Text.AtisCallsignLong);
                return;
            }
            var o = host.Options;
            session = new OaSession(new OaSettings
            {
                JoinLink = o.JoinLink,
                StateDir = o.StateDir,
                ClientName = "vatSys " + o.ClientVersion + " ATIS",
                P2P = o.P2P, // as the controller's own: the library remembers the choice in StateDir
                P2PGroup = o.P2PGroup,
                HoldSeconds = o.HoldSeconds,
                Language = o.Language,
                LanguageChosen = o.LanguageChosen,
            }, (level, line) => host.Log.Library(level, callsign + ": " + line));
            lock (live)
                live.Add(this);
            session.Handler = OnEvent;
            session.Pump(events);
            if (!session.Connect(new OaLogin
            {
                Role = OaRole.Atc,
                Callsign = callsign,
                Password = o.Password ?? "",
                RealName = o.RealName ?? "",
                Cid = o.Cid,
                Rating = Client.Rating,
            }))
                Over(Text.AtisCallsignInvalid(callsign));
        }

        // The recording of a station, to be repeated; null: no longer. Any thread. False: it has no session.
        public static bool Record(string callsign, PutBotRequestDto r)
        {
            AtisLink a;
            lock (live)
                a = live.FirstOrDefault(x => string.Equals(x.callsign, callsign, StringComparison.OrdinalIgnoreCase));
            if (a == null)
                return r == null;
            if (r == null)
                return a.session.Voice.Loop(0, null);
            uint pause;
            string why;
            var at = r.Transceivers.First();
            var packets = Recordings.Of(r.OpusData, r.Interval.TotalMilliseconds, out pause, out why);
            if (packets == null)
                throw new InvalidOperationException(why);
            // Where the client has no place for it, the server takes the session's.
            bool placed = at.LatDeg != 0 || at.LonDeg != 0;
            if (placed)
                placed = a.session.Voice.SetSites(new[] { new OaSite { Id = 0, Lat = at.LatDeg, Lon = at.LonDeg, HeightFt = AntennaFt, AboveGround = true } });
            host.Log.Write(Text.LogRecording(a.callsign, packets.Count, packets.Sum(p => p.Length)));
            return a.session.Voice.Loop(0, new OaRecording
            {
                FreqKhz = Channels.Khz(at.Frequency),
                Packets = packets,
                PauseMs = pause,
                Sites = placed ? new byte[] { 0 } : new byte[0],
            });
        }

        private void OnEvent(OaEvent e)
        {
            switch (e.Type)
            {
                case OaEventType.Online:
                    if (closed || e.Again)
                        return;
                    Connected = true;
                    RaiseConnected();
                    if (Connected && Client.AtisHasPosition(atis))
                        Raise(new PDUServerIdentification(Outgoing.Server, callsign, "openfsd", ""));
                    break;
                case OaEventType.Offline:
                    Over(closed ? null : NetText.Offline(e, host.Options.NetworkName));
                    break;
                case OaEventType.Message:
                    if (closed)
                        return;
                    Fsd.Trace("in " + callsign, e.Message);
                    // The rest is the controller's own connection's business: this one sees it too.
                    if (e.Message.Type != OaMessageType.Query)
                        return;
                    foreach (var p in Incoming.Map(e.Message, this).Objects)
                        Raise(p);
                    break;
            }
        }

        // Also when it never came online: the client's ATIS window waits for an answer.
        private void Over(string why)
        {
            var s = session;
            lock (live)
                live.Remove(this);
            if (s != null)
                events.Post(() => s.Dispose()); // not from within its own event
            if (closed)
                return;
            Connected = false;
            closed = true;
            host.Log.Write(Text.LogAtis(callsign, why));
            Client.Error(Text.AtisError(callsign, why));
            RaiseDisconnected();
        }

        protected override OaSession Session { get { return session; } }
        public override string Callsign { get { return callsign; } }
        public override int Rating { get { return Client.Rating; } }

        protected override void Later(Action a)
        {
            events.Post(a);
        }

        public override OaPeer Peer(string name)
        {
            return session.Find(name);
        }

        public override bool TrackedByMe(string acid)
        {
            return false;
        }

        // Its own place: what the position itself says.
        public override void Centres(out double[] lat, out double[] lon)
        {
            lat = lon = null;
        }
    }
}
