// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The client's manager for the network, ours instead of its own, which is never made. By the client's rules: it believes
// it is connected from our first Online to the end, and never hears of a reconnect. Main thread, except where it says so.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Threading.Tasks;
using Openfsd.Adapters;
using Vatsim.Xpilot.Config;
using Vatsim.Xpilot.Events;
using Vatsim.Xpilot.Networking;
using Vatsim.Xpilot.Networking.Aircraft;
using Vatsim.Xpilot.Networking.Aircraft.Configuration;
using Vatsim.Xpilot.Sounds;
using Vatsim.Xpilot.Ui.MessagesArea;

namespace Openfsd.Adapter.XPilot
{
    internal enum Phase { Offline, Connecting, Online, Reconnecting }

    internal sealed class Net : INetworkManager
    {
        private const string Server = "SERVER"; // the name by which the client knows it

        private readonly IXpilotConfig _config;
        private readonly ISoundManager _sounds;
        private readonly IChatSessionRegistry _chats;
        private readonly Traffic _traffic;
        private readonly Dictionary<string, List<string>> _atis = new Dictionary<string, List<string>>(StringComparer.OrdinalIgnoreCase);
        private readonly Dictionary<string, double> _atisDue = new Dictionary<string, double>(StringComparer.OrdinalIgnoreCase);
        private readonly List<Report> _weather = new List<Report>();
        private volatile ConnectInfo _info;
        private volatile RadioStackState _radios = new RadioStackState();
        private volatile Phase _phase;
        private bool _current; // events since the newest login's Connecting belong to it
        private bool _leaving; // logging off: the library takes no new login until Offline
        private bool _again;   // and one is waiting for that

        public static Net Current { get; private set; }

        public Net(IXpilotConfig config, ISoundManager sounds, IChatSessionRegistry chats)
        {
            _config = config;
            _sounds = sounds;
            _chats = chats;
            _traffic = new Traffic(this);
            Current = this;
            Adapter.Listen<SimDataChanged>(e => // the simulator's thread
            {
                Own.Take(e.Data);
                Voice.Simulator(Adapter.Now);
            });
            Adapter.Listen<SimConnectionStateChanged>(e =>
            {
                if (e.Connected)
                    return;
                Own.Lost();
                Voice.KeyLost();
                Ui.Post(SimulatorLost);
            });
            Adapter.Listen<RadioStackStateChanged>(e => _radios = e.RadioStack);
            Adapter.Listen<RadioMessageSent>(e => Ui.Run(() => SendRadio(e.Message)));
            Adapter.Listen<PrivateMessageSent>(e => Ui.Run(() => SendPrivate(e.To, e.Message)));
            Adapter.Listen<RequestRealName>(e => RequestRealName(e.Callsign));
            Adapter.Listen<ForceDisconnect>(e => Ui.Run(() => Force(e.Reason)));
            Adapter.Attach(this);
        }

        // ---- what the client asks for ----

        public string Callsign => _info?.Callsign ?? "";
        public bool IsConnected => _phase == Phase.Online || _phase == Phase.Reconnecting;
        public bool IsTowerViewMode => _info?.TowerViewMode ?? false;
        private bool Watches => _info != null && (_info.ObserverMode || _info.TowerViewMode);

        public Task Connect(string callsign, string typeCode, string selcal, bool observer = false)
        {
            if (!string.IsNullOrEmpty(callsign) && (observer || !string.IsNullOrEmpty(typeCode)))
                Ui.Run(() => Begin(new ConnectInfo
                {
                    Callsign = callsign.ToUpperInvariant(),
                    TypeCode = typeCode ?? "",
                    SelCalCode = selcal ?? "",
                    ObserverMode = observer,
                }));
            return Task.CompletedTask;
        }

        public Task ConnectTowerView()
        {
            Ui.Run(() => Begin(new ConnectInfo
            {
                Callsign = Host.Cid.ToString(CultureInfo.InvariantCulture) + "_TV", TypeCode = "", SelCalCode = "", TowerViewMode = true,
            }));
            return Task.CompletedTask;
        }

        public void Disconnect() => Ui.Run(() => Leave(false));

        public void RequestClientCapabilities(string callsign) => Ui.Run(() => _traffic.AskedAbilities(callsign));
        public void SendOurCapabilities(string callsign) { } // the library tells the network
        public void SendAircraftInfoRequest(string callsign) => Ui.Run(() => _traffic.AskedType(callsign));

        public void SendAircraftConfigRequest(string callsign) => Ui.Run(() =>
        {
            _traffic.AskedConfiguration(callsign);
            SendConfiguration(callsign, new AircraftConfigurationInfo { Request = "full" });
        });

        public void SendAcconfigUpdate(AircraftConfiguration config) => SendConfiguration(null, new AircraftConfigurationInfo { Config = config });
        public void SendAcconfigUpdate(string to, AircraftConfiguration config) => Ui.Run(() =>
            SendConfiguration(to, new AircraftConfigurationInfo { Config = config }));

        // to: null for everybody near; that comes from any thread
        private void SendConfiguration(string to, AircraftConfigurationInfo what)
        {
            if (!IsConnected || Watches)
                return;
            var m = new OaMessage { Type = OaMessageType.Query, Op = (int)OaQuery.Acc, Dest = OaDest.Nearby, Args = new[] { what.ToJson() } };
            if (to != null)
                To(m, to);
            Send(m, Text.LogConfigurationNotSent);
        }

        public void RequestRealName(string callsign) => Ui.Post(() => // the client may still be busy with what made it ask
        {
            if (!IsConnected || string.IsNullOrEmpty(callsign))
                return;
            Other o = _traffic.Find(callsign);
            if (o != null && o.RealName.Length > 0)
                Adapter.Publish(new RealNameReceived(callsign, o.RealName));
            else
                Send(To(new OaMessage { Type = OaMessageType.Query, Op = (int)OaQuery.RealName }, callsign), Text.LogNameQueryNotSent);
        });

        public void RequestAtis(string callsign) => Ui.Run(() =>
        {
            if (!IsConnected || string.IsNullOrEmpty(callsign) || _atis.ContainsKey(callsign))
                return;
            _atis[callsign] = new List<string>();
            _atisDue[callsign] = Adapter.Now + 10; // the end may never come
            Send(To(new OaMessage { Type = OaMessageType.Query, Op = (int)OaQuery.Atis }, callsign), Text.LogAtisQueryNotSent);
        });

        public void SendWallop(string message) => Ui.Run(() =>
        {
            if (!MayWrite())
                return;
            Send(new OaMessage { Type = OaMessageType.Text, Dest = OaDest.Supervisors, Text = message }, Text.LogSupervisorsNotSent);
            EventBusNote(MessageType.Wallop, Text.MessageToSupervisors(message));
        });

        /// <summary>A weather report, or a sentence that says why there is none.</summary>
        public Task<string> RequestMetar(string station)
        {
            var answer = new TaskCompletionSource<string>();
            string name = (station ?? "").Trim().ToUpperInvariant();
            Ui.Run(() =>
            {
                if (!IsConnected)
                    answer.TrySetResult(Text.MessageOffline);
                else if (Send(new OaMessage { Type = OaMessageType.MetarRequest, Name = name }, Text.LogMetarNotSent))
                    _weather.Add(new Report { Station = name, Due = Adapter.Now + 20, Answer = answer });
                else
                    answer.TrySetResult(Text.MessageNoMetar(name));
            });
            return answer.Task;
        }

        private sealed class Report
        {
            public string Station;
            public double Due;
            public TaskCompletionSource<string> Answer;
        }

        // station: null for all that waited too long
        private void Reported(string station, string text)
        {
            double now = Adapter.Now;
            for (int i = 0; i < _weather.Count; i++)
            {
                Report r = _weather[i];
                if (station == null ? now < r.Due : !string.Equals(r.Station, station, StringComparison.OrdinalIgnoreCase))
                    continue;
                _weather.RemoveAt(i--);
                r.Answer.TrySetResult(text ?? Text.MessageNoMetar(r.Station));
            }
        }

        /// <summary>Is this the aircraft that the user looks out of? An observer EIN123A flies along with EIN123.</summary>
        public bool SitsIn(string aircraft)
        {
            string own = Callsign;
            return _info != null && _info.ObserverMode && own.Length == aircraft.Length + 1 && own[own.Length - 1] >= 'A' &&
                   own[own.Length - 1] <= 'Z' && own.StartsWith(aircraft, StringComparison.OrdinalIgnoreCase);
        }

        // ---- the connection ----

        private void SetPhase(Phase p, string text)
        {
            _phase = p;
            Adapter.Say(Text.LogState(text));
            MainView.State(p, text);
        }

        private void Begin(ConnectInfo info)
        {
            if (_phase != Phase.Offline)
                return;
            _info = info;
            Adapter.Note(MessageType.Info, NetText.Connecting(Adapter.Network, info.Callsign));
            Adapter.Publish(new NetworkConnectionStateChanged(NetworkConnectionStatus.Connecting));
            Login();
        }

        private void Login()
        {
            _current = false;
            Own.BeforeLogin(Watches);
            bool sent = Adapter.Session.Connect(new OaLogin
            {
                Role = Watches ? OaRole.Observer : OaRole.Pilot,
                Callsign = Callsign,
                Password = Host.Password,
                RealName = Host.Name,
                Cid = Host.Cid,
                SimType = Own.IsXplane12 ? 16u : 15u,
            });
            if (sent)
            {
                SetPhase(Phase.Connecting, Text.StateConnecting);
                return;
            }
            if (_leaving) // the last session is still logging off
            {
                _again = true;
                SetPhase(Phase.Connecting, Text.StateConnecting);
                return;
            }
            NotConnected(Text.MessageCallsignInvalid(Callsign), Text.StateOffline);
        }

        // An attempt that came to nothing.
        private void NotConnected(string why, string state)
        {
            SetPhase(Phase.Offline, state);
            Adapter.Publish(new NetworkConnectionStateChanged(NetworkConnectionStatus.Disconnected));
            if (why.Length > 0)
                Refuse(why);
        }

        /// <summary>The user stops an attempt to connect.</summary>
        public void Cancel()
        {
            if (_phase != Phase.Connecting)
                return;
            LogOff();
            SetPhase(Phase.Offline, Text.StateOffline);
            Adapter.Publish(new NetworkConnectionStateChanged(NetworkConnectionStatus.Disconnected));
            Adapter.Note(MessageType.Info, Text.MessageCancelled);
        }

        private void LogOff()
        {
            if (!_again)
            {
                Adapter.Session.Disconnect();
                _leaving = true;
            }
            _again = false;
        }

        // hold: the same flight goes on when the simulator is back
        private void Leave(bool hold)
        {
            if (_phase == Phase.Connecting)
            {
                Cancel();
                return;
            }
            if (_phase == Phase.Offline)
                return;
            if (hold)
                Adapter.Session.Abandon();
            else
                LogOff();
            Gone(hold ? Text.StateOfflineSimulator : Text.StateOffline);
            Adapter.Note(MessageType.Info, Openfsd.Adapters.Text.ManagedSessionEndedDisconnected(Adapter.Network));
        }

        private void SimulatorLost() => Leave(true);

        private void Force(string why)
        {
            if (!IsConnected)
                return;
            LogOff();
            Removed(NetText.Clean(why, NetText.SentenceLength).Trim());
        }

        private void Removed(string why)
        {
            Gone(why.Length > 0 ? Text.StateOfflineRemoved(why) : Text.StateOfflineRemovedNoReason);
            Adapter.Note(MessageType.Error, why.Length > 0
                ? Openfsd.Adapters.Text.ManagedSessionEndedRemovedBecause(Adapter.Network, why)
                : Openfsd.Adapters.Text.ManagedSessionEndedRemoved(Adapter.Network));
            Play(_config.AlertDisconnected, SoundEvent.Error);
        }

        // The client hears that it is not connected any more, and forgets everybody.
        private void Gone(string state)
        {
            SetPhase(Phase.Offline, state);
            Own.End();
            Voice.Offline();
            _traffic.Clear();
            _atis.Clear();
            _atisDue.Clear();
            Adapter.Publish(new NetworkDisconnected());
        }

        private void Online()
        {
            ConnectInfo i = _info;
            SetPhase(Phase.Online, Text.StateOnline);
            Adapter.Note(MessageType.Info, i.ObserverMode ? Text.MessageOnlineObserver(Adapter.Network, i.Callsign)
                                         : i.TowerViewMode ? Text.MessageOnlineTowerView(Adapter.Network)
                                         : NetText.Online(Adapter.Network, i.Callsign));
            Adapter.Publish(new NetworkConnected(i.Callsign, i.ObserverMode, i.TowerViewMode, i.SelCalCode));
            Own.Begin(Watches);
            Voice.Online(!i.TowerViewMode);
        }

        private void Offline(OaEvent e)
        {
            if (!_current) // the end of a session from before
            {
                _leaving = false;
                if (_again)
                {
                    _again = false;
                    Login();
                }
                return;
            }
            _leaving = _current = false;
            Phase was = _phase;
            if (was == Phase.Offline)
                return;
            string why = NetText.Clean(e.Text, 200).Trim(), text, state;
            bool named = Host.Network.Length > 0;
            switch (e.Code)
            {
                case OaOffline.Refused:
                    why = why.TrimEnd('.');
                    text = named ? why.Length > 0 ? Text.MessageRefused(Host.Network, why) : Text.MessageRefusedNoReason(Host.Network)
                                 : why.Length > 0 ? Text.MessageRefusedUnnamed(why) : Text.MessageRefusedUnnamedNoReason;
                    state = Text.StateOfflineRefused;
                    break;
                case OaOffline.Unreachable:
                    text = named ? Text.MessageUnreachable(Host.Network) : Text.MessageUnreachableUnnamed;
                    state = Text.StateOfflineUnreachable;
                    break;
                case OaOffline.Killed:
                    if (was != Phase.Connecting)
                    {
                        Removed(why);
                        return;
                    }
                    text = why;
                    state = why.Length > 0 ? Text.StateOfflineRemoved(why) : Text.StateOfflineRemovedNoReason;
                    break;
                case OaOffline.Requested:
                    text = "";
                    state = Text.StateOffline;
                    break;
                default:
                    text = why.Length > 0 ? Text.MessageEnded(why) : Text.MessageEndedNoReason;
                    state = Text.StateOfflineEnded;
                    break;
            }
            if (was == Phase.Connecting)
            {
                NotConnected(text, state);
                return;
            }
            Gone(state);
            if (text.Length > 0)
                Adapter.Note(MessageType.Error, text);
            Play(_config.AlertDisconnected, SoundEvent.Error);
        }

        public void On(OaEvent e)
        {
            switch (e.Type)
            {
                case OaEventType.Connecting:
                    _current = true;
                    return;
                case OaEventType.Online:
                    if (_phase == Phase.Offline)
                        return; // cancelled just now
                    _current = true;
                    if (_phase == Phase.Connecting)
                        Online();
                    else
                        SetPhase(Phase.Online, Text.StateOnline);
                    return;
                case OaEventType.Reconnecting:
                    Voice.ConnectionLost();
                    if (_phase == Phase.Online)
                        SetPhase(Phase.Reconnecting, Text.StateReconnecting);
                    return;
                case OaEventType.Offline:
                    Offline(e);
                    return;
                case OaEventType.Language:
                    Adapter.UseLanguage(e.Text);
                    return;
                case OaEventType.Voice:
                case OaEventType.Talk:
                case OaEventType.Transmit:
                case OaEventType.VoiceKey:
                case OaEventType.VoiceDevices:
                    Voice.On(e);
                    return;
                case OaEventType.Message:
                    if (IsConnected)
                        Received(e.Message);
                    return;
                case OaEventType.Sweatbox:
                    return;
                default:
                    if (IsConnected)
                        _traffic.On(e);
                    return;
            }
        }

        public void Tick(double now)
        {
            if (!IsConnected)
                return;
            string late = null;
            foreach (KeyValuePair<string, double> a in _atisDue)
                if (now >= a.Value)
                    late = a.Key;
            if (late != null)
                AtisDone(late, true);
            Reported(null, null);
            _traffic.Tick(now);
        }

        // ---- messages to the network ----

        // To somebody by the name the client uses. Names it does not know go out as they are: the network finds them.
        private OaMessage To(OaMessage m, string name)
        {
            Other o = _traffic.Find(name);
            m.Dest = OaDest.Peer;
            if (o != null)
                m.To = o.Id;
            else
                m.ToName = name.Trim().ToUpperInvariant();
            return m;
        }

        private static bool Send(OaMessage m, string lost) // lost: for the log, when it is not sent
        {
            bool sent = Adapter.Session.Send(m);
            if (!sent)
                Adapter.Say(lost);
            return sent;
        }

        private void Refuse(string why)
        {
            Adapter.Note(MessageType.Error, why);
            _sounds.Play(SoundEvent.Error);
        }

        private bool MayWrite()
        {
            if (IsConnected && !IsTowerViewMode)
                return true;
            Refuse(IsConnected ? Text.MessageTowerViewReads : Text.MessageOffline);
            return false;
        }

        // A line in the client's window only.
        private static void EventBusNote(MessageType kind, string text) => Adapter.Publish(new MessagePosted(text, kind));

        private static uint Khz(int hz) => (uint)(hz / 1000);
        private static uint Exact(uint khz) => khz % 100 == 20 || khz % 100 == 70 ? khz + 5 : khz; // 118.02 is written for 118.025
        private static uint Short(uint khz) => khz % 100 == 25 || khz % 100 == 75 ? khz - 5 : khz;
        private static bool Powered(RadioStackState r) => r.AvionicsPowerOn || r.OverrideRadioPower;
        private static string Mhz(uint khz) => (khz / 1000.0).ToString("F3", CultureInfo.InvariantCulture);

        private void SendRadio(string text)
        {
            if (!MayWrite())
                return;
            RadioStackState r = _radios;
            uint khz = !Powered(r) ? 0 : r.Com1TxEnabled ? Exact(Khz(r.Com1Frequency)) : r.Com2TxEnabled ? Exact(Khz(r.Com2Frequency)) : 0;
            if (khz == 0)
            {
                Refuse(Text.MessageRadioOff);
                return;
            }
            uint other = Short(khz);
            Send(new OaMessage
            {
                Type = OaMessageType.Text, Dest = OaDest.Frequency, FreqKhz = other == khz ? new[] { khz } : new[] { khz, other }, Text = text,
            }, Text.LogRadioNotSent);
            Adapter.Publish(new MessagePosted(text, MessageType.OutgoingRadio, true));
        }

        private void SendPrivate(string to, string text)
        {
            if (string.IsNullOrEmpty(text) || string.IsNullOrEmpty(to) || !MayWrite())
                return;
            Send(To(new OaMessage { Type = OaMessageType.Text, Text = text }, to), Text.LogPrivateNotSent);
        }

        // ---- messages from the network ----

        private void Play(bool wanted, SoundEvent sound)
        {
            if (wanted)
                _sounds.Play(sound);
        }

        // Whatever another user or the server wrote, fit to show.
        private static string Shown(string text) => NetText.Clean(text, 1000);

        private void Received(OaMessage m)
        {
            Other o = m.From != 0 ? _traffic.Find(m.From) : null;
            string from = o != null ? o.Name : !string.IsNullOrEmpty(m.FromName) ? m.FromName : Server;
            switch (m.Type)
            {
                case OaMessageType.Text: Written(m, from); return;
                case OaMessageType.Notice: FromServer(m.Text); return;
                case OaMessageType.Error: NotDone(m); return;
                case OaMessageType.Query: Asked(m, from); return;
                case OaMessageType.Reply:
                    if (m.Op == (int)OaQuery.RealName && m.Args.Length > 0)
                        Adapter.Publish(new RealNameReceived(from, Shown(m.Args[0])));
                    else if (m.Op == (int)OaQuery.Acc && m.Args.Length > 0)
                        Adapter.Publish(new AircraftConfigurationInfoReceived(from, m.Args[0]));
                    return;
                case OaMessageType.PlaneRequest: TellType(from); return;
                case OaMessageType.PlaneInfo:
                    string type = "", airline = "";
                    for (int i = 0; i + 1 < m.Args.Length; i += 2)
                    {
                        if (m.Args[i] == "EQUIPMENT")
                            type = m.Args[i + 1];
                        if (m.Args[i] == "AIRLINE")
                            airline = m.Args[i + 1];
                    }
                    _traffic.PlaneInfo(m.From, type, airline);
                    return;
                case OaMessageType.Atis: AtisPart(m, from); return;
                case OaMessageType.AtcConfig: _traffic.AtcConfig(m); return;
                case OaMessageType.Metar:
                    string report = m.Text.StartsWith(m.Name, StringComparison.OrdinalIgnoreCase) ? m.Text : m.Name + " " + m.Text;
                    Reported(m.Name, report); // whoever asked shows it
                    Adapter.Publish(new MetarReceived(report));
                    return;
                case OaMessageType.Squawk:
                    Adapter.Note(MessageType.Info, Text.MessageSquawk(from, m.Code));
                    return;
            }
        }

        private static void FromServer(string text)
        {
            string line = NetText.Clean(text, NetText.MessageLength).Trim();
            if (line.Length == 0)
                return;
            Adapter.Note(MessageType.Server, line);
            Adapter.Publish(new ServerMessageReceived(line));
        }

        private void Written(OaMessage m, string from)
        {
            string text = Shown(m.Text);
            switch (m.Dest)
            {
                case OaDest.Peer:
                case OaDest.Server:
                    if (from == Server)
                        FromServer(m.Text);
                    else
                        Private(m.From, from, text);
                    return;
                case OaDest.Frequency:
                    OnRadio(m.FreqKhz, from, text);
                    return;
                case OaDest.All:
                case OaDest.AllPilots:
                case OaDest.Supervisors:
                    if (IsTowerViewMode)
                        return;
                    Adapter.Note(MessageType.Broadcast, Text.MessageBroadcast(from, text));
                    Adapter.Publish(new BroadcastMessageReceived(from, text));
                    Play(_config.AlertNetworkBroadcast, SoundEvent.Broadcast);
                    return;
            }
        }

        private void Private(ulong id, string from, string text)
        {
            if (IsTowerViewMode)
            {
                Send(new OaMessage { Type = OaMessageType.Text, Dest = OaDest.Peer, To = id, Text = Text.LogTowerViewAnswer }, Text.LogPrivateNotSent);
                return;
            }
            bool known = _chats.Contains(from);
            if (!known)
                Adapter.Publish(new StartChatSession(from));
            Adapter.Publish(new PrivateMessageReceived(from, text));
            Play(_config.AlertPrivateMessage, known ? SoundEvent.PrivateMessage : SoundEvent.NewMessage);
        }

        private void OnRadio(uint[] khz, string from, string text)
        {
            RadioStackState r = _radios;
            if (IsTowerViewMode || !Powered(r))
                return;
            uint com1 = r.Com1RxEnabled ? Exact(Khz(r.Com1Frequency)) : 0, com2 = r.Com2RxEnabled ? Exact(Khz(r.Com2Frequency)) : 0;
            var heard = new List<uint>();
            var told = new List<int>(); // as the client has them: without the first digit
            foreach (uint f in khz)
            {
                uint x = Exact(f);
                if (f <= 100000 || x != com1 && x != com2)
                    continue;
                told.Add((int)f - 100000);
                if (!heard.Contains(x))
                    heard.Add(x);
            }
            if (heard.Count == 0)
                return;
            if (SelcalCode.TryParseMessage(text, out string code))
            {
                string own = _info?.SelCalCode;
                if (!string.IsNullOrEmpty(own) && code == SelcalCode.Normalize(own))
                {
                    Adapter.Publish(new SelcalAlertReceived(from, told));
                    Play(_config.AlertSelcalNotification && !r.SelcalMuteOverride, SoundEvent.Selcal);
                }
                return;
            }
            bool direct = ForUs(text);
            string line = !r.Com1RxEnabled || !r.Com2RxEnabled ? Text.MessageRadio(from, text)
                        : heard.Count > 1 ? Text.MessageRadioBoth(from, Mhz(heard[0]), Mhz(heard[1]), text)
                        : Text.MessageRadioOn(from, Mhz(heard[0]), text);
            Adapter.Note(direct ? MessageType.IncomingRadioPrimary : MessageType.IncomingRadioSecondary, line);
            Adapter.Publish(new IncomingRadioMessageReceived(told.ToArray(), from, text));
            if (direct)
                Play(_config.AlertDirectRadioMessage, SoundEvent.DirectRadioMessage);
            else
                Play(_config.AlertRadioMessage, SoundEvent.RadioMessage);
        }

        // It begins with the own callsign, and that is the whole word.
        private bool ForUs(string text)
        {
            string own = Callsign;
            return own.Length > 0 && text.StartsWith(own, StringComparison.OrdinalIgnoreCase) &&
                   (text.Length == own.Length || !char.IsAsciiLetterOrDigit(text[own.Length]));
        }

        private void TellType(string to)
        {
            ConnectInfo i = _info;
            if (i == null || Watches)
                return;
            string airline = Traffic.Airline(i.Callsign);
            Send(To(new OaMessage
            {
                Type = OaMessageType.PlaneInfo,
                Args = airline.Length > 0 ? new[] { "EQUIPMENT", i.TypeCode, "AIRLINE", airline } : new[] { "EQUIPMENT", i.TypeCode },
            }, to), Text.LogTypeNotSent);
        }

        private void Asked(OaMessage m, string from)
        {
            switch ((OaQuery)m.Op)
            {
                case OaQuery.Com1:
                    Send(To(new OaMessage { Type = OaMessageType.Reply, Op = m.Op, Args = new[] { Mhz(Exact(Khz(_radios.Com1Frequency))) } }, from),
                         Text.LogReplyNotSent);
                    return;
                case OaQuery.RealName:
                    Send(To(new OaMessage { Type = OaMessageType.Reply, Op = m.Op, Args = new[] { Host.Name, "", "1" } }, from), Text.LogReplyNotSent);
                    return;
                case OaQuery.Acc:
                    if (m.Args.Length > 0)
                        Adapter.Publish(new AircraftConfigurationInfoReceived(from, m.Args[0]));
                    return;
                case OaQuery.Info: // the client would answer with the computer's id and address: we do not
                    Send(new OaMessage
                    {
                        Type = OaMessageType.Text, Dest = OaDest.Peer, To = m.From, Text = Text.LogIdentity(Host.Version, Host.Name, Host.Cid),
                    }, Text.LogReplyNotSent);
                    return;
            }
        }

        private void AtisPart(OaMessage m, string from)
        {
            if (!_atis.TryGetValue(from, out List<string> lines))
                return;
            string text = Shown(m.Text).Trim();
            if (m.Op == OaAtisOp.Line)
                lines.Add(text);
            else if (m.Op == OaAtisOp.Logoff && text.Length > 0 && !string.Equals(text, "z", StringComparison.OrdinalIgnoreCase))
                lines.Add(Text.MessageLogoffTime(text));
            else if (m.Op == OaAtisOp.End)
                AtisDone(from, false);
        }

        private void AtisDone(string from, bool late)
        {
            List<string> lines = _atis[from];
            _atis.Remove(from);
            _atisDue.Remove(from);
            if (late && lines.Count == 0)
                lines.Add(Text.MessageNoAtis);
            Adapter.Publish(new ControllerAtisReceived(from, lines));
        }

        // Something that was sent did not get there, or the server would not do it.
        private void NotDone(OaMessage m)
        {
            string who = !string.IsNullOrEmpty(m.TargetName) ? m.TargetName : m.Name;
            Adapter.Say(Text.LogRefused(m.Code, m.Op, who, m.Text));
            switch ((OaMessageType)m.Op)
            {
                case OaMessageType.Text:
                    Refuse(m.Code == 7 && who.Length > 0 ? Text.MessageNotOnline(who) : Text.MessageNotDelivered(Shown(m.Text)));
                    return;
                case OaMessageType.MetarRequest:
                    Reported(who, null);
                    return;
                case OaMessageType.Query: // the only one the user makes
                    if (_atis.ContainsKey(who))
                        AtisDone(who, true);
                    return;
            }
        }
    }
}
