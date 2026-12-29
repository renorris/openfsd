// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// One openfsd session for the client: typed calls out, typed events in. The library runs it on a
// thread of its own; events are handed to Handler on the client's UI thread, one at a time and in
// order. Nothing here blocks on the network, and every method may be called from any thread.
using System;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

namespace Openfsd.Adapters
{
    public sealed class OaSettings
    {
        public string JoinLink;
        public string StateDir;
        public string ClientName;
        public string P2PGroup;
        public int P2P = OaNative.OA_P2P_UNSET;
        public int HoldSeconds = 60;
        public uint PositionMs;  // 0: no Position events; the glue asks PoseNow for what it draws
        public int LogLevel = OaNative.OA_LOG_INFO;
        public string Language;     // the user's, a tag; null: not known
        public bool LanguageChosen; // in openfsd's client; false: it is Windows', and that of the account goes first
    }

    public sealed unsafe partial class OaSession : IDisposable
    {
        // Events wait in the library until this many milliseconds of the UI thread are used up, then
        // the rest is posted again: a burst (a login in a busy area) must not freeze the client.
        private const int SliceMs = 8;

        private readonly OaNative.Handle k;
        private readonly OaNative.WakeFn wake; // kept alive as long as the library may call them
        private readonly OaNative.LogFn log;
        private readonly Action<int, string> logTo;
        private readonly SendOrPostCallback drain;
        private readonly object draining = new object();
        private SynchronizationContext ui;
        private int posted;
        private volatile bool disposed;

        // Called on the UI thread for every event. Set it before Pump. An exception it throws is
        // logged and the next event is delivered.
        public Action<OaEvent> Handler;

        // Throws InvalidOperationException, with the reason, when the library cannot start.
        public OaSession(OaSettings s, Action<int, string> log)
        {
            logTo = log ?? ((l, t) => { });
            wake = OnWake;
            this.log = OnLog;
            drain = Drain;
            using (var str = new OaNative.Strings())
            {
                var cfg = OaNative.Defaults();
                cfg.join_link = str.Add(s.JoinLink);
                cfg.state_dir = str.Add(s.StateDir);
                cfg.client_name = str.Add(s.ClientName);
                cfg.p2p_group = str.Add(s.P2PGroup);
                cfg.p2p = s.P2P;
                cfg.hold_s = s.HoldSeconds;
                cfg.position_ms = s.PositionMs;
                cfg.log_level = s.LogLevel;
                cfg.language = str.Add(s.Language);
                cfg.language_chosen = s.LanguageChosen ? 1 : 0;
                cfg.wake = Marshal.GetFunctionPointerForDelegate(wake);
                cfg.log = Marshal.GetFunctionPointerForDelegate(this.log);
                byte* err = stackalloc byte[512];
                err[0] = 0;
                k = OaNative.oa_new(&cfg, err, (UIntPtr)512);
                if (k.IsInvalid)
                    throw new InvalidOperationException(OaNative.Str(err, 512));
            }
            Voice = new OaVoice(k, logTo);
        }

        // For code in C that works with the session itself. Not after Dispose.
        internal OaNative.Handle Handle { get { return k; } }

        // Radios, push-to-talk and sound. Nothing happens there until its Start.
        public OaVoice Voice { get; private set; }

        public static string LibraryVersion
        {
            get { return OaNative.Str(OaNative.oa_version()); }
        }

        // From now on, deliver events through this context: the client's UI thread's. Until then they
        // wait in the library. Call it again if the client changes its UI thread.
        internal SynchronizationContext Ui { get { return ui; } }

        public void Pump(SynchronizationContext context)
        {
            if (context == null)
                throw new ArgumentNullException("context");
            Volatile.Write(ref ui, context);
            Interlocked.Exchange(ref posted, 0);
            Post();
        }

        // The library's thread.
        private void OnWake(IntPtr ud)
        {
            try
            {
                Post();
            }
            catch (Exception)
            {
                // The UI thread is gone (the client is ending): there is no one to tell.
            }
        }

        private void Post()
        {
            var c = Volatile.Read(ref ui);
            if (c != null && !disposed && Interlocked.Exchange(ref posted, 1) == 0)
                c.Post(drain, null);
        }

        private void Drain(object state)
        {
            lock (draining)
            {
                Interlocked.Exchange(ref posted, 0); // a wake from here on posts anew
                if (inHandler)
                {
                    // A handler runs a message loop (a dialog), which got here: events must not
                    // overtake each other, so the outer drain goes on when that handler returns.
                    again = true;
                    return;
                }
                var clock = Stopwatch.StartNew();
                OaEvent e;
                while (!disposed && (e = Next()) != null)
                {
                    var h = Handler;
                    if (e.Type == OaEventType.Language)
                        Openfsd.Adapters.Text.Use(e.Text); // from now on
                    if (h != null)
                    {
                        inHandler = true;
                        try
                        {
                            h(e);
                        }
                        catch (Exception x)
                        {
                            logTo(OaNative.OA_LOG_ERROR, Text.ManagedLogEvent(e.Type.ToString(), x.ToString()));
                        }
                        finally
                        {
                            inHandler = false;
                        }
                    }
                    if (clock.ElapsedMilliseconds >= SliceMs)
                    {
                        again = true;
                        break;
                    }
                }
                if (again)
                {
                    again = false;
                    Post();
                }
            }
        }

        private bool inHandler, again; // under `draining`

        private OaEvent Next()
        {
            var e = new OaNative.oa_event { size = (uint)sizeof(OaNative.oa_event) };
            if (disposed || OaNative.oa_next(k, &e) != 1)
                return null;
            var r = new OaEvent
            {
                Type = (OaEventType)e.type,
                Code = e.code,
                Error = e.error,
                Flags = e.flags,
                Again = e.type == (int)OaEventType.Online && (e.flags & 1) != 0,
                Session = e.session,
                Text = Clean(e.text),
            };
            switch (r.Type)
            {
                case OaEventType.PeerAppear:
                case OaEventType.PeerRenamed:
                case OaEventType.PeerChanged:
                case OaEventType.PeerLeave:
                case OaEventType.Position:
                    r.Peer = Peer(&e.peer);
                    r.Pose = e.pose;
                    break;
                case OaEventType.Message:
                    r.Message = Message(&e.msg);
                    break;
                case OaEventType.Voice:
                case OaEventType.Talk:
                case OaEventType.Transmit:
                case OaEventType.VoiceKey:
                case OaEventType.VoiceDevices:
                    if (r.Type == OaEventType.Talk)
                        r.Peer = Peer(&e.peer);
                    r.Voice = OaVoice.Event(&e);
                    break;
            }
            return r;
        }

        // ---- calls ----

        // False when a session is up already or a field is not valid: then no events come.
        public bool Connect(OaLogin l)
        {
            using (var str = new OaNative.Strings())
            {
                var n = new OaNative.oa_login
                {
                    size = (uint)sizeof(OaNative.oa_login),
                    role = (int)l.Role,
                    callsign = str.Add(l.Callsign ?? ""),
                    password = str.Add(l.Password ?? ""),
                    real_name = str.Add(l.RealName ?? ""),
                    cid = l.Cid,
                    rating = l.Rating,
                    sim_type = l.SimType,
                };
                var a = &n;
                return Call(() => OaNative.oa_connect(k, a)) == 0;
            }
        }

        // The user disconnected. Offline follows.
        public void Disconnect()
        {
            Call(() => { OaNative.oa_disconnect(k); return 0; });
        }

        // The client goes away without the user asking: the network keeps the session for the hold time.
        public void Abandon()
        {
            Call(() => { OaNative.oa_abandon(k); return 0; });
        }

        public bool SetOwn(ref OaOwn own)
        {
            if (disposed)
                return false;
            own.size = (uint)sizeof(OaOwn);
            fixed (OaOwn* p = &own)
            {
                try
                {
                    return OaNative.oa_set_own(k, p) == 0;
                }
                catch (ObjectDisposedException)
                {
                    return false;
                }
            }
        }

        public bool SetController(OaController c)
        {
            var n = new OaNative.oa_controller
            {
                size = (uint)sizeof(OaNative.oa_controller),
                facility = c.Facility,
                range_nm = c.RangeNm,
                nfreq = (uint)Math.Min(8, c.FreqKhz.Length),
                ncentres = (uint)Math.Min(4, Math.Min(c.Lat.Length, c.Lon.Length)),
            };
            for (int i = 0; i < n.nfreq; i++)
                n.freq_khz[i] = c.FreqKhz[i];
            for (int i = 0; i < n.ncentres; i++)
            {
                n.lat[i] = c.Lat[i];
                n.lon[i] = c.Lon[i];
            }
            var a = &n;
            return Call(() => OaNative.oa_set_controller(k, a)) == 0;
        }

        public bool Send(OaMessage m)
        {
            using (var str = new OaNative.Strings())
            {
                var plan = new OaNative.oa_plan();
                var n = new OaNative.oa_msg
                {
                    size = (uint)sizeof(OaNative.oa_msg),
                    type = (int)m.Type,
                    to = m.To,
                    target = m.Target,
                    op = m.Op,
                    dest = (int)m.Dest,
                    code = m.Code,
                    flags = m.Flags,
                    facility = m.Facility,
                    range_nm = m.RangeNm,
                    revision = m.Revision,
                    to_name = str.Add(m.ToName),
                    target_name = str.Add(m.TargetName),
                    name = str.Add(m.Name),
                    text = str.Add(m.Text),
                };
                if (m.FreqKhz != null)
                {
                    n.nfreq = (uint)Math.Min(8, m.FreqKhz.Length);
                    for (int i = 0; i < n.nfreq; i++)
                        n.freq_khz[i] = m.FreqKhz[i];
                }
                if (m.Args != null)
                {
                    if (m.Args.Length > OaNative.MaxArgs)
                        return false;
                    n.argc = (uint)m.Args.Length;
                    IntPtr* argv = (IntPtr*)&n.argv;
                    for (int i = 0; i < m.Args.Length; i++)
                        argv[i] = str.Add(m.Args[i] ?? "");
                }
                if (m.Plan != null)
                {
                    var p = m.Plan;
                    plan.rules = str.Add(p.Rules ?? "");
                    plan.aircraft = str.Add(p.Aircraft ?? "");
                    plan.tas = str.Add(p.Tas ?? "");
                    plan.dep = str.Add(p.Dep ?? "");
                    plan.dep_time = str.Add(p.DepTime ?? "");
                    plan.act_dep_time = str.Add(p.ActDepTime ?? "");
                    plan.alt = str.Add(p.Alt ?? "");
                    plan.dest = str.Add(p.Dest ?? "");
                    plan.hrs_enroute = str.Add(p.HrsEnroute ?? "");
                    plan.min_enroute = str.Add(p.MinEnroute ?? "");
                    plan.hrs_fuel = str.Add(p.HrsFuel ?? "");
                    plan.min_fuel = str.Add(p.MinFuel ?? "");
                    plan.alternate = str.Add(p.Alternate ?? "");
                    plan.remarks = str.Add(p.Remarks ?? "");
                    plan.route = str.Add(p.Route ?? "");
                    n.plan = (IntPtr)(&plan);
                }
                var a = &n;
                return Call(() => OaNative.oa_send(k, a)) == 0;
            }
        }

        // Where a peer is now; false when it is not there, or not an aircraft. Cheap: ask as often as
        // the client draws.
        public bool PoseNow(ulong session, out OaPose pose)
        {
            pose = new OaPose();
            if (disposed)
                return false;
            fixed (OaPose* p = &pose)
            {
                try
                {
                    return OaNative.oa_pose_now(k, session, p) == 0;
                }
                catch (ObjectDisposedException)
                {
                    return false;
                }
            }
        }

        public OaPeer Find(string callsign)
        {
            using (var str = new OaNative.Strings())
            {
                OaNative.oa_peer p;
                byte* cs = (byte*)str.Add(callsign ?? "");
                var a = &p;
                return Call(() => OaNative.oa_find(k, cs, a)) == 0 ? Peer(a) : null;
            }
        }

        public OaPeer[] Peers()
        {
            for (int cap = 256; ; cap *= 2)
            {
                var a = new OaNative.oa_peer[cap];
                int n;
                fixed (OaNative.oa_peer* p = a)
                {
                    var q = p;
                    n = Call(() => (int)OaNative.oa_peers(k, q, (UIntPtr)cap));
                    if (n < 0)
                        return new OaPeer[0];
                    if (n > cap)
                        continue;
                    var r = new OaPeer[n];
                    for (int i = 0; i < n; i++)
                        r[i] = Peer(p + i);
                    return r;
                }
            }
        }

        public OaStatus Status()
        {
            var s = new OaNative.oa_status { size = (uint)sizeof(OaNative.oa_status) };
            var a = &s;
            Call(() => { OaNative.oa_get_status(k, a); return 0; });
            return new OaStatus
            {
                State = (OaState)s.state,
                Holding = s.holding != 0,
                DeviceLogin = s.device_login != 0,
                Peers = s.peers,
                PeersDirect = s.peers_direct,
                RttMs = s.rtt_ms,
                DemandHz = s.demand_hz,
                Events = s.events,
                MessagesIn = s.messages_in,
                MessagesOut = s.messages_out,
                StatesIn = s.states_in,
                StatesOut = s.states_out,
                Reconnects = s.reconnects,
                Resumes = s.resumes,
                Callsign = OaNative.Str(s.callsign, 16),
            };
        }

        // Logs off and stops the library. No events are delivered after it.
        public void Dispose()
        {
            disposed = true;
            Voice.Dispose(); // its thread is in the library, which holds the session
            k.Dispose();
            k.Freed.WaitOne(5000); // the caller may end the process next
        }

        // ---- conversions ----

        private int Call(Func<int> f)
        {
            if (disposed)
                return -1;
            try
            {
                return f();
            }
            catch (ObjectDisposedException)
            {
                return -1;
            }
        }

        // Text from the network is safe to show before any glue sees it.
        private static string Clean(IntPtr s)
        {
            return NetText.Clean(OaNative.Str(s), NetText.MessageLength);
        }

        private static OaPeer Peer(OaNative.oa_peer* p)
        {
            return new OaPeer
            {
                Session = p->session,
                Cid = p->cid,
                SimType = p->sim_type,
                Kind = (OaRole)p->kind,
                Rating = p->rating,
                Verified = p->verified != 0,
                Callsign = NetText.Clean(OaNative.Str(p->callsign, 16), 16),
                Label = NetText.Clean(OaNative.Str(p->label, 16), 16),
                Aircraft = NetText.Clean(OaNative.Str(p->aircraft, 24), 24),
                RealName = NetText.Clean(OaNative.Str(p->real_name, 128), 128),
            };
        }

        private static OaMessage Message(OaNative.oa_msg* m)
        {
            var r = new OaMessage
            {
                Type = (OaMessageType)m->type,
                From = m->from,
                To = m->to,
                Target = m->target,
                Op = m->op,
                Dest = (OaDest)m->dest,
                Code = m->code,
                Flags = m->flags,
                Facility = m->facility,
                RangeNm = m->range_nm,
                Revision = m->revision,
                FromName = Clean(m->from_name),
                ToName = Clean(m->to_name),
                TargetName = Clean(m->target_name),
                Name = Clean(m->name),
                Text = Clean(m->text),
                FreqKhz = new uint[Math.Min(8u, m->nfreq)],
                Args = new string[Math.Min((uint)OaNative.MaxArgs, m->argc)],
            };
            for (int i = 0; i < r.FreqKhz.Length; i++)
                r.FreqKhz[i] = m->freq_khz[i];
            IntPtr* argv = (IntPtr*)&m->argv;
            for (int i = 0; i < r.Args.Length; i++)
                r.Args[i] = NetText.Clean(OaNative.Str(argv[i]), NetText.DataLength);
            if (m->plan != IntPtr.Zero)
            {
                var p = (OaNative.oa_plan*)m->plan;
                r.Plan = new OaPlan
                {
                    Rules = Clean(p->rules),
                    Aircraft = Clean(p->aircraft),
                    Tas = Clean(p->tas),
                    Dep = Clean(p->dep),
                    DepTime = Clean(p->dep_time),
                    ActDepTime = Clean(p->act_dep_time),
                    Alt = Clean(p->alt),
                    Dest = Clean(p->dest),
                    HrsEnroute = Clean(p->hrs_enroute),
                    MinEnroute = Clean(p->min_enroute),
                    HrsFuel = Clean(p->hrs_fuel),
                    MinFuel = Clean(p->min_fuel),
                    Alternate = Clean(p->alternate),
                    Remarks = Clean(p->remarks),
                    Route = Clean(p->route),
                };
            }
            return r;
        }

        private void OnLog(IntPtr ud, int level, IntPtr line)
        {
            try
            {
                logTo(level, OaNative.Str(line));
            }
            catch (Exception)
            {
                // never let an exception cross into the library
            }
        }
    }
}
