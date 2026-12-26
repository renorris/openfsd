// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The controller's own connection, on the adapter's session.
//
// The client's object and the session have lives of their own: the client makes a new object for every
// connect and is done with it at once when it disconnects, the session says goodbye first and ends with
// Offline. So a connect that comes in between waits for that Offline.
using System;
using System.Diagnostics;
using System.Linq;
using System.Text.RegularExpressions;
using Openfsd.Adapters;
using RossCarlson.Vatsim.Network;
using RossCarlson.Vatsim.Network.PDU;

namespace Openfsd.Vatsys
{
    internal sealed class MainLink : Link
    {
        private static AdapterHost host;
        private static EventThread events;
        private static Peers peers;

        // Used on the event thread only, but for `wanted`.
        private static MainLink active, next;
        private static readonly Stopwatch waiting = new Stopwatch(); // how long `next` does
        private const int GoodbyeMs = 10000; // the library ends a session in much less
        private static volatile MainLink wanted;

        private volatile bool closed;

        public static void Install(AdapterHost h, EventThread thread)
        {
            host = h;
            events = thread;
            peers = new Peers(h.Session, p => active.Raise(p), c => active.AskValid(c));
            h.Session.Handler = OnEvent;
            h.Session.Pump(thread);

            // The client starts its timers after it has asked for the connection: so the session starts
            // when that method is done, not from within.
            var connect = Targets.Method("vatsys.Network::Connect(System.String,System.String,System.String,System.String,System.Int32,System.Int32,System.Int32,System.String,System.Boolean)");
            h.GateWindow(connect); // not a window, but the same: its own code runs until the adapter has failed
            h.Pass(connect, typeof(MainLink), prefix: "BeforeConnect", postfix: "AfterConnect");
            h.Pass(Targets.Method("vatsys.Network::EightSecondTimer_Elapsed(System.Object,System.Timers.ElapsedEventArgs)"), typeof(MainLink), prefix: "BeforeTimeouts");
            h.Pass(Targets.Method("vatsys.Network::CheckForATCDeletion()"), typeof(MainLink), prefix: "BeforeTimeouts");
            h.Pass(Targets.Method("vatsys.MainForm::SetPosition(vatsys.LogicalPositions/Position)"), typeof(MainLink), postfix: "PositionOpened");
        }

        public MainLink(FSDSession fsd) : base(fsd)
        {
        }

        public static bool Online
        {
            get
            {
                var a = active;
                return a != null && a.Connected;
            }
        }

        // ---- what the client does ----

        // The account is the launcher's, whatever the client's fields hold; the server is not a choice.
        private static bool BeforeConnect(ref string __0, ref string __1, ref string __2, ref string __3, ref string __7, ref bool __8)
        {
            __0 = (__0 ?? "").Trim().ToUpperInvariant();
            __1 = host.Options.RealName ?? "";
            __2 = host.Options.Cid.ToString();
            __3 = "";
            __7 = host.Options.NetworkName;
            __8 = false;
            try
            {
                Client.OpenPositionFor(__0, host.Log);
            }
            catch (Exception e)
            {
                host.Log.Write("the position's map was not opened: " + e); // then the user is asked to
            }
            return true;
        }

        private static void AfterConnect()
        {
            var l = wanted;
            wanted = null;
            if (l == null)
                return;
            Ui.State(NetText.Connecting(host.Options.NetworkName, l.Callsign));
            events.Post(() => Start(l));
        }

        private static void PositionOpened()
        {
            var a = active;
            if (a != null && a.Connected && a.Unplaced)
                Client.GoToOpenPosition();
        }

        protected override void Placed()
        {
            Ui.State(NetText.Online(host.Options.NetworkName, Callsign));
            AskValid(Callsign); // the first answer came without a position
        }

        private static void BeforeTimeouts()
        {
            if (Online)
                Client.Seen(peers.Names());
        }

        public override void Open()
        {
            wanted = this;
        }

        public override void Close()
        {
            bool was = Connected;
            Connected = false;
            closed = true;
            events.Post(() =>
            {
                if (next == this)
                    next = null;
                if (active == this)
                    host.Session.Disconnect();
            });
            if (!was)
                return;
            if (active == this) // else Ended has said why
                Ui.State(NetText.Offline(new OaEvent { Code = OaOffline.Requested }, host.Options.NetworkName));
            RaiseDisconnected();
        }

        // ---- the session, on the event thread ----

        private static void Start(MainLink l)
        {
            if (l.closed)
                return;
            if (active != null)
            {
                next = l;
                waiting.Restart();
                return;
            }
            string cs = l.Callsign;
            if (!Regex.IsMatch(cs, "^[A-Z0-9_-]{2,10}$"))
            {
                l.Fail("The callsign must be 2 to 10 letters, digits, - or _. Change it, then connect again.");
                return;
            }
            l.Forget();
            peers.Clear();
            active = l;
            try
            {
                if (host.Connect(new OaLogin
                {
                    Role = Client.Facility == 0 ? OaRole.Observer : OaRole.Atc,
                    Callsign = cs,
                    Rating = l.Rating,
                }))
                    return;
            }
            catch (Exception e)
            {
                host.Fail("connect: " + e); // Failed tells the client
                return;
            }
            host.Fail("the library refused to connect");
        }

        // The adapter has failed, on any thread: what the client believes of its connection ends too.
        public static void Failed()
        {
            Voice.Stop();
            events.Post(() =>
            {
                foreach (var l in new[] { active, next })
                {
                    if (l == null || l.closed)
                        continue;
                    if (l.Connected)
                    {
                        l.Lost(Fsd.Stopped);
                        host.Say(Fsd.Stopped);
                    }
                    else
                        l.Fail(Fsd.Stopped);
                }
                active = next = null;
                Voice.Over();
                peers.Clear();
            });
        }

        private void Fail(string why)
        {
            Connected = false;
            closed = true;
            host.Log.Write("connect failed: " + why);
            Ui.State(why);
            RaiseError(why);
        }

        private static void OnEvent(OaEvent e)
        {
            var l = active;
            string network = host.Options.NetworkName;
            if (e.Type == OaEventType.Offline)
            {
                active = null;
                peers.Clear();
                if (l != null)
                    l.Ended(e, network);
                Voice.Over();
                var n = next;
                next = null;
                if (n != null)
                    Start(n);
                return;
            }
            if (e.Type == OaEventType.Voice)
            {
                Voice.On(e);
                return;
            }
            if (l == null || l.closed)
                return;
            switch (e.Type)
            {
                case OaEventType.Connecting:
                    Ui.State(NetText.Connecting(network, l.Callsign));
                    break;
                case OaEventType.Online:
                    if (e.Again)
                    {
                        Ui.State(NetText.Online(network, l.Callsign));
                        l.Say(NetText.Back(network));
                        l.AskValid(l.Callsign);
                    }
                    else
                        l.Begin(network);
                    break;
                case OaEventType.Reconnecting:
                    Ui.State(NetText.Reconnecting(network));
                    l.Say(NetText.Reconnecting(network));
                    break;
                case OaEventType.PeerAppear:
                case OaEventType.PeerRenamed:
                case OaEventType.PeerChanged:
                case OaEventType.PeerLeave:
                case OaEventType.Position:
                    peers.On(e, l.Callsign);
                    if (e.Type == OaEventType.PeerAppear)
                        l.Twin(e.Peer);
                    break;
                case OaEventType.Message:
                    l.Receive(e.Message);
                    break;
                case OaEventType.Sweatbox:
                    string news = host.Sweatbox.News();
                    if (news != null)
                        l.Say(news);
                    break;
            }
        }

        // Nobody is refused a callsign that is taken; each user's side tells the two apart by a number, so
        // which of them gets it is not the same for everybody.
        private void Twin(OaPeer p)
        {
            if (twinSaid || !string.Equals(p.Label, Callsign, StringComparison.OrdinalIgnoreCase))
                return;
            twinSaid = true;
            Say("Somebody else is online as " + Callsign + " too. Others may see you as " + Callsign + "_2.");
        }

        private bool twinSaid;

        public static void Tick()
        {
            if (Online)
            {
                peers.Tick();
                Watch();
            }
            AtisLink.Watch();
            var n = next;
            if (n == null || waiting.ElapsedMilliseconds < GoodbyeMs)
                return;
            // The session before never ended: the library does not work any more.
            host.Fail("the session before does not end");
        }

        // The session's end comes as an event. Should it be gone without one, the controller must not go on
        // believing to be online: two looks, so that an event on its way is not overtaken.
        private static void Watch()
        {
            if (looked.ElapsedMilliseconds < LookMs)
                return;
            looked.Restart();
            gone = host.Session.Status().State == OaState.Offline ? gone + 1 : 0;
            if (gone == 2)
                host.Fail("the session is gone without a word");
        }

        private static readonly Stopwatch looked = Stopwatch.StartNew();
        public const int LookMs = 400;
        private static int gone;

        private void Lost(string why)
        {
            Ui.State(why);
            Client.ExpectDisconnect();
            Client.Error(why);
            Connected = false;
            closed = true;
            RaiseDisconnected();
        }

        private const string OpenOne = "Open your position from the Position menu in Settings, so that others can see you.";

        // The order matters: the network says who may control by the facility, so the position goes first;
        // the identification makes the client ask its first questions.
        private void Begin(string network)
        {
            Connected = true;
            Ui.State(NetText.Online(network, Callsign));
            Client.SendPosition();
            RaiseConnected();
            if (!Connected)
                return;
            Raise(new PDUServerIdentification(Outgoing.Server, Callsign, "openfsd", ""));
            Voice.Connected(Callsign);
            if (!Unplaced)
                return;
            Ui.State("You are online, but not visible yet. " + OpenOne);
            Client.Error(OpenOne);
        }

        private void Ended(OaEvent e, string network)
        {
            string why = NetText.Offline(e, network);
            host.Log.Write("offline: " + why);
            if (closed)
            {
                if (next == null)
                    Ui.State(NetText.Offline(new OaEvent { Code = OaOffline.Requested }, network));
                return;
            }
            Ui.State(why);
            if (!Connected)
            {
                closed = true;
                RaiseError(why);
                return;
            }
            if (e.Code == OaOffline.Killed)
            {
                // The client disconnects itself and shows a window that stays until the user closes it.
                string reason = NetText.Clean(e.Text, NetText.SentenceLength);
                System.Threading.ThreadPool.QueueUserWorkItem(_ => Raise(new PDUKillRequest(Outgoing.Server, Callsign, reason)));
                return;
            }
            Lost(why);
        }

        private void Receive(OaMessage m)
        {
            Fsd.Trace("in", m);
            if (m.Type == OaMessageType.AtcConfig)
            {
                peers.Config(m);
                return;
            }
            var r = Incoming.Map(m, this);
            foreach (var p in r.Objects)
                Raise(p);
            if (r.OfferWithdrawn != null && !Client.WithdrawOffer(r.OfferWithdrawn, r.OfferFrom))
                Fsd.Count("in handoff taken back: not on offer here");
            if (r.Dropped != null || r.Unknown)
                Fsd.Count("in " + m.Type + ": " + (r.Dropped ?? "UNKNOWN, op " + m.Op));
        }

        // For the parts that have no connection of their own.
        public static void Note(string text)
        {
            var a = active;
            if (a != null && a.Connected)
                a.Say(text);
        }

        // A line in the client's system messages.
        private void Say(string text)
        {
            Raise(new PDUTextMessage(Outgoing.Server, Callsign, text));
        }

        private void AskValid(string callsign)
        {
            Send(new PDUClientQuery(Callsign, Outgoing.Server, ClientQueryType.IsValidATC, new[] { callsign }.ToList()));
        }

        // ---- the view ----

        protected override OaSession Session { get { return host.Session; } }
        public override string Callsign { get { return Client.Callsign; } }
        public override int Rating { get { return Client.Rating; } }

        protected override void Later(Action a)
        {
            events.Post(a);
        }

        public override OaPeer Peer(string callsign)
        {
            return peers.Find(callsign);
        }

        public override bool TrackedByMe(string acid)
        {
            return Client.TrackedByMe(acid);
        }

        public override void Centres(out double[] lat, out double[] lon)
        {
            Client.Centres(out lat, out lon);
        }
    }
}
