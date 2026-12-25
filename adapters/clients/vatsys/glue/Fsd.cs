// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The seam: the class vatSys talks to the network through. Its four methods are taken over whole, so
// that no socket is opened and nothing is ever written as a line; what arrives is raised as its own
// typed events.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using Openfsd.Adapters;
using RossCarlson.Vatsim.Network;
using RossCarlson.Vatsim.Network.PDU;

namespace Openfsd.Vatsys
{
    // One connection of the client's: the session behind it.
    internal abstract class Link : IView
    {
        protected readonly FSDSession fsd;
        public volatile bool Connected; // what the client sees

        protected Link(FSDSession fsd)
        {
            this.fsd = fsd;
        }

        public abstract void Open();              // the client wants it; must not call back into the client
        public abstract void Close();             // the client is done with it, on any thread
        protected abstract OaSession Session { get; }
        protected abstract void Later(Action a);  // on the event thread

        public abstract string Callsign { get; }
        public abstract int Rating { get; }
        public abstract OaPeer Peer(string callsign);
        public abstract bool TrackedByMe(string acid);
        public abstract void Centres(out double[] lat, out double[] lon);

        private OaController last;
        private bool unplaced;                    // the client has no place yet: nothing was sent
        public bool Unplaced { get { return unplaced; } }
        protected virtual void Placed()           // it has one now
        {
        }

        // The client sends, on any thread.
        public void Send(PDUBase p)
        {
            var s = Outgoing.Map(p, this);
            if (s.Controller != null && s.Controller.Lat[0] == 0 && s.Controller.Lon[0] == 0)
            {
                // The client's "nowhere yet". Passed on, the controller would sit in the Gulf of Guinea.
                unplaced = true;
                Fsd.Count("out position: the client has no place yet");
            }
            else if (s.Controller != null)
            {
                lock (this)
                {
                    if (Outgoing.Same(last, s.Controller))
                        return;
                    last = s.Controller;
                }
                if (!Session.SetController(s.Controller))
                    Fsd.Log.Write("position not accepted: facility " + s.Controller.Facility + ", range " + s.Controller.RangeNm);
                if (unplaced)
                {
                    unplaced = false;
                    Later(Placed);
                }
            }
            foreach (var m in s.Messages)
            {
                Fsd.Trace("out", m);
                if (Session.Send(m))
                    continue;
                Fsd.Log.Write("not sent: " + m.Type + " to " + m.ToName);
                if (m.Type == OaMessageType.Text)
                    Answer(new PDUTextMessage(Outgoing.Server, Callsign, "Not sent: " + (string.IsNullOrEmpty(m.ToName) ? "the text is not valid." : m.ToName + " is not online.")));
            }
            foreach (var a in s.Answers)
                Answer(a);
            if (s.Dropped != null || s.Unknown)
                Fsd.Count("out " + p.GetType().Name + ": " + (s.Dropped ?? "UNKNOWN"));
        }

        // Never inside Send: the client is not done with what it asks for yet.
        private void Answer(PDUBase p)
        {
            Later(() =>
            {
                if (Connected)
                    Raise(p);
            });
        }

        public void Raise(PDUBase p)
        {
            Fsd.Raise(fsd, p);
        }

        public void RaiseConnected()
        {
            Fsd.Raise(fsd, Fsd.NetworkConnected(fsd), new NetworkEventArgs(null));
        }

        public void RaiseDisconnected()
        {
            Fsd.Raise(fsd, Fsd.NetworkDisconnected(fsd), new NetworkEventArgs(null));
        }

        public void RaiseError(string text)
        {
            Fsd.Raise(fsd, Fsd.NetworkError(fsd), new NetworkErrorEventArgs(text, null));
        }

        protected void Forget()
        {
            lock (this)
                last = null;
        }
    }

    internal static class Fsd
    {
        public static readonly string Stopped = NetText.Stopped("vatSys");

        public static Log Log;
        public static Func<object, EventHandler<NetworkEventArgs>> NetworkConnected, NetworkDisconnected;
        public static Func<object, EventHandler<NetworkErrorEventArgs>> NetworkError;

        private static readonly Dictionary<Type, Action<FSDSession, PDUBase>> Raisers = new Dictionary<Type, Action<FSDSession, PDUBase>>();
        private static readonly ConditionalWeakTable<FSDSession, Link> Links = new ConditionalWeakTable<FSDSession, Link>();
        private static readonly Dictionary<string, int> Counts = new Dictionary<string, int>();
        private static readonly bool Verbose = Environment.GetEnvironmentVariable("OPENFSD_VATSYS_TRACE") == "1";
        private static Func<FSDSession, Link> create;
        private static AdapterHost h;

        public static void Install(AdapterHost host, Func<FSDSession, Link> newLink)
        {
            Log = host.Log;
            create = newLink;
            var raiser = typeof(Fsd).GetMethod("Raiser", BindingFlags.Static | BindingFlags.NonPublic);
            foreach (var f in typeof(FSDSession).GetFields(Il.Inst))
            {
                var t = f.FieldType;
                if (!t.IsGenericType || t.GetGenericTypeDefinition() != typeof(EventHandler<>))
                    continue;
                var a = t.GetGenericArguments()[0];
                if (!a.IsGenericType || a.GetGenericTypeDefinition() != typeof(DataReceivedEventArgs<>))
                    continue;
                var pdu = a.GetGenericArguments()[0];
                Raisers[pdu] = (Action<FSDSession, PDUBase>)raiser.MakeGenericMethod(pdu).Invoke(null, new object[] { f });
            }
            NetworkConnected = Fast.Get<EventHandler<NetworkEventArgs>>(Targets.Field("RossCarlson.Vatsim.Network.FSDSession::NetworkConnected"));
            NetworkDisconnected = Fast.Get<EventHandler<NetworkEventArgs>>(Targets.Field("RossCarlson.Vatsim.Network.FSDSession::NetworkDisconnected"));
            NetworkError = Fast.Get<EventHandler<NetworkErrorEventArgs>>(Targets.Field("RossCarlson.Vatsim.Network.FSDSession::NetworkError"));
            foreach (var t in Incoming.Types)
                if (!Raisers.ContainsKey(t))
                    throw new HookException("no event for " + t.Name);

            h = host;
            host.Gate(Targets.Method("RossCarlson.Vatsim.Network.FSDSession::get_Connected()"), typeof(Fsd), "IsConnected", false);
            host.Gate(Targets.Method("RossCarlson.Vatsim.Network.FSDSession::Connect(System.String,System.Int32,System.Boolean)"), typeof(Fsd), "Connect", true);
            host.Gate(Targets.Method("RossCarlson.Vatsim.Network.FSDSession::Disconnect()"), typeof(Fsd), "Disconnect", false);
            host.Gate(Targets.Method("RossCarlson.Vatsim.Network.FSDSession::SendPDU(RossCarlson.Vatsim.Network.PDU.PDUBase)"), typeof(Fsd), "SendPDU", false);
        }

        private static Action<FSDSession, PDUBase> Raiser<T>(FieldInfo f) where T : PDUBase
        {
            var get = Fast.Get<EventHandler<DataReceivedEventArgs<T>>>(f);
            return (s, p) => Raise(s, get(s), new DataReceivedEventArgs<T>((T)p, null));
        }

        public static void Raise(FSDSession s, PDUBase p)
        {
            Action<FSDSession, PDUBase> r;
            if (Raisers.TryGetValue(p.GetType(), out r))
                r(s, p);
            else
                Count("in " + p.GetType().Name + ": no event");
        }

        // One handler that fails must not keep the event from the next, or end the client: on a socket's
        // thread it would have.
        public static void Raise<A>(FSDSession s, EventHandler<A> handlers, A args) where A : EventArgs
        {
            if (handlers == null)
                return;
            foreach (EventHandler<A> h in handlers.GetInvocationList())
            {
                try
                {
                    h(s, args);
                }
                catch (Exception e)
                {
                    Log.Write("the client's handler " + h.Method.Name + ": " + e);
                }
            }
        }

        // What has no counterpart, once for each reason; the totals at the end.
        public static void Count(string what)
        {
            bool first;
            lock (Counts)
            {
                int n;
                first = !Counts.TryGetValue(what, out n);
                Counts[what] = n + 1;
            }
            if (first)
                Log.Write("nothing for " + what);
        }

        public static void WriteCounts()
        {
            lock (Counts)
                foreach (var kv in Counts.OrderBy(k => k.Key))
                    Log.Write("total " + kv.Value + "  " + kv.Key);
        }

        // For the tests: OPENFSD_VATSYS_TRACE=1.
        public static void Trace(string way, OaMessage m)
        {
            if (Verbose)
                Log.Write(way + " " + m.Type + " op " + m.Op + " dest " + m.Dest + " from " + m.FromName + " to " + m.ToName + " target " + m.TargetName +
                          " code " + m.Code + " name " + m.Name + " args [" + string.Join("|", m.Args ?? new string[0]) + "] " + m.Text);
        }

        // ---- hooks ----

        private static bool IsConnected(FSDSession __instance, ref bool __result)
        {
            Link l;
            __result = Links.TryGetValue(__instance, out l) && l.Connected;
            return false;
        }

        private static bool Connect(FSDSession __instance)
        {
            // The client's own never runs, whatever happens here (the gate). But it waits for an answer.
            try
            {
                Links.Remove(__instance);
                var l = create(__instance);
                Links.Add(__instance, l);
                l.Open();
            }
            catch (Exception e)
            {
                h.Fail("connect: " + e);
                Ui.State(Stopped);
                Raise(__instance, NetworkError(__instance), new NetworkErrorEventArgs(Stopped, null));
            }
            return false;
        }

        private static bool Disconnect(FSDSession __instance)
        {
            Link l;
            if (Links.TryGetValue(__instance, out l))
                l.Close();
            return false;
        }

        private static bool SendPDU(FSDSession __instance, PDUBase __0)
        {
            Link l;
            try
            {
                if (__0 != null && Links.TryGetValue(__instance, out l) && l.Connected)
                    l.Send(__0);
            }
            catch (Exception e)
            {
                Log.Write("not sent: " + __0.GetType().Name + ": " + e);
            }
            return false;
        }
    }
}
