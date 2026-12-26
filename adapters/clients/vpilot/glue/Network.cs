// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// What vPilot asks of its network manager (interface dp) and what it hears from it
// (the manager's own events, which its event broker carries to the rest of the program).
using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using Openfsd.Adapters;
using Openfsd.Adapters.VoiceClients;
using RossCarlson.Vatsim.Vpilot.Aircrafts;
using RossCarlson.Vatsim.Vpilot.Events.Arguments;
using RossCarlson.Vatsim.Vpilot.ModelMatching;
using RossCarlson.Vatsim.Vpilot.Networking;
using RossCarlson.Vatsim.Vpilot.Simulator;

namespace Openfsd.Adapter.Vpilot
{
    internal static class Network
    {
        private const string Server = "SERVER";

        private static AdapterHost host;
        private static string network;
        private static global::dq manager;
        private static ConnectInfo info;
        private static bool leaving;               // told the session to end, its answer is to come
        private static bool connected, connecting; // as vPilot sees it: from the first Online to Offline
        private static uint simType;
        private static VoiceBridge voice; // vPilot's own voice, on this session
        private static bool muted;        // by a supervisor

        public static Traffic Traffic { get; private set; }

        public static bool Connected { get { return connected; } }

        // The state for the main window, whenever it changes: a word, and a sentence for the hint.
        public static event Action<OaState, string> StateChanged;

        // vPilot's own state in the manager.
        private static readonly Func<object, RadioStackState> radios = Fast.Get<RadioStackState>(T.F(T.RadioStack));
        private static readonly Func<object, UserAircraftData> own = Fast.Get<UserAircraftData>(T.F(T.OwnData));
        private static readonly Func<object, SimulatorType> simulator = Fast.Get<SimulatorType>(T.F(T.SimulatorKind));
        private static readonly Func<object, bool> showsSelcal = Fast.Get<bool>(T.F(T.ShowsSelcal));
        private static readonly Action<object, ConnectInfo> setInfo = Fast.Set<ConnectInfo>(T.F(T.Info));
        private static readonly Action<object, bool> setComeback = Fast.Set<bool>(T.F(T.Comeback));
        private static readonly Func<object, object> settings = Fast.Get<object>(T.F(T.Settings));
        private static readonly Func<object, bool> voiceEnabled = Fast.Call<Func<object, bool>>((System.Reflection.MethodInfo)T.M(T.VoiceEnabled));

        // vPilot was started with its voice.
        public static bool WithVoice { get { return manager != null && voiceEnabled(settings(manager)); } }

        private static readonly Raiser<VpilotEventArgs> initiated = new Raiser<VpilotEventArgs>(T.Initiated),
            failed = new Raiser<VpilotEventArgs>(T.Failed), disconnecting = new Raiser<VpilotEventArgs>(T.Disconnecting),
            mute = new Raiser<VpilotEventArgs>(T.Muted), unmute = new Raiser<VpilotEventArgs>(T.Unmuted);
        private static readonly Raiser<NetworkConnectedEventArgs> online = new Raiser<NetworkConnectedEventArgs>(T.Connected);
        private static readonly Raiser<NetworkDisconnectedEventArgs> offline = new Raiser<NetworkDisconnectedEventArgs>(T.Disconnected);
        private static readonly Raiser<NotificationPostedEventArgs> notification = new Raiser<NotificationPostedEventArgs>(T.Notification);
        private static readonly Raiser<RadioMessageReceivedEventArgs> radio = new Raiser<RadioMessageReceivedEventArgs>(T.Radio);
        private static readonly Raiser<SelcalAlertReceivedEventArgs> selcal = new Raiser<SelcalAlertReceivedEventArgs>(T.Selcal);
        private static readonly Raiser<IsValidAtcReceivedEventArgs> validAtc = new Raiser<IsValidAtcReceivedEventArgs>(T.ValidAtc);
        private static readonly Raiser<NetworkDataReceivedEventArgs> broadcast = Data(T.Broadcast), privateText = Data(T.Private),
            serverText = Data(T.Server), capsRequest = Data(T.CapsRequest), capsReply = Data(T.CapsReply), config = Data(T.AircraftConfig),
            realName = Data(T.RealName), voiceUrl = Data(T.VoiceUrl), atisLine = Data(T.AtisLine), atisEnd = Data(T.AtisEnd),
            aircraftInfo = Data(T.AircraftInfo), metar = Data(T.Metar);

        private static Raiser<NetworkDataReceivedEventArgs> Data(System.Reflection.MemberInfo backing)
        {
            return new Raiser<NetworkDataReceivedEventArgs>(backing);
        }

        public static void Install(AdapterHost h)
        {
            host = h;
            network = NetText.Clean(h.Options.NetworkName, NetText.NameLength);
            h.Session.Handler = On;

            h.Say = text =>
            {
                refusedAt = clock.ElapsedMilliseconds;
                Say(NotificationType.Error, text);
            };

            // vPilot's ways to its network: its Connect window, its plug-ins, the reconnect it does by itself
            // and its commands all end in these. Its own code of every one of them never runs.
            Gate(T.Connect, "Connect", true);
            Gate(T.ServerAddress, "ServerAddress", false, Task.FromResult(Startup.ServerName));
            Gate(T.LoginToken, "NoLoginToken", false);
            Gate(T.PacketSocket, "NoSocket", false);
            Gate(T.PacketSend, "NoPacket", false);
            Gate(T.RefreshServers, "RefreshServers", false);
            Gate(T.StatusPage, "NoStatusPage", false);
            Gate(T.ServerPage, "NoServerPage", false);
            Gate(T.Moved, "Moved", false);
            Gate(T.Disconnect, "Disconnect", false);
            Gate(T.IsConnected, "IsConnected", false);
            Gate(T.SendPrivate, "SendPrivate", true);
            Gate(T.SendRadio, "SendRadio", true);
            Gate(T.SendWallop, "SendWallop", true);
            Gate(T.AskAtis, "AskAtis", true);
            Gate(T.AskMetar, "AskMetar", true);
            Gate(T.AskRealName, "AskRealName", false);
            Gate(T.AskValidAtc, "AskValidAtc", false);
            Gate(T.AskCaps, "AskCaps", false);
            Gate(T.AskInf, "AskInf", false);
            Gate(T.AskVersion, "AskVersion", false);
            Gate(T.AskAircraft, "AskAircraft", false);
            Gate(T.AskConfig, "AskConfig", false);
            Gate(T.TellCaps, "TellCaps", false);
            Gate(T.TellConfig, "TellConfig", false);
            Gate(T.TellAllConfig, "TellAllConfig", false);

            voice = VoiceEngine.Install(h, true);
            voice.Say = text => Say(NotificationType.Warning, text);

            // They only listen; what vPilot does there ends in the gates above.
            h.Pass(T.M(T.WindowShown), typeof(Network), postfix: "WindowShown");
            h.Pass(T.M(T.Quitting), typeof(Network), postfix: "Quitting");
            h.Pass(T.M(T.SimulatorGone), typeof(Network), postfix: "SimulatorGone");
            h.Pass(T.M(T.OwnUpdated), typeof(Network), postfix: "OwnUpdated");
        }

        private static void Gate(System.Reflection.MemberInfo target, string hook, bool byUser, object refused = null)
        {
            host.Gate(T.M(target), typeof(Network), hook, byUser, refused);
        }

        private static bool NoStatusPage(ref string[] __result)
        {
            __result = new string[0];
            host.Log.Write("vPilot asked for a network status page: refused");
            return false;
        }

        private static bool NoServerPage(ref List<global::v> __result)
        {
            host.Log.Write("vPilot asked for a server list: refused");
            __result = new List<global::v>();
            return false;
        }

        private static bool NoLoginToken(ref Task __result)
        {
            host.Log.Write("vPilot asked for a login token: refused");
            __result = Task.FromResult(false);
            return false;
        }

        private static bool NoSocket()
        {
            host.Log.Write("vPilot wanted a connection of its own: refused");
            return false;
        }

        private static bool NoPacket()
        {
            host.Log.Write("vPilot wanted to send a packet: dropped");
            return false;
        }

        // ---- the program's life ----

        // vPilot's main window is up and its message loop runs: events may come.
        private static void WindowShown(global::dq __instance)
        {
            manager = __instance;
            Traffic = new Traffic(host, __instance);
            ui = SynchronizationContext.Current;
            host.Session.Pump(ui);
            host.Log.Write("vPilot's window is shown" + (WithVoice ? "" : ", without voice"));
            if (!WithVoice && VpilotInfo.NoSound)
                Say(NotificationType.Warning, "There are no speakers and no headset, so vPilot has no voice. To use it, connect some and start vPilot again.");
        }

        private static void Quitting()
        {
            if (connected || connecting)
                Leave(true);
        }

        // The simulator is gone, or its flight: vPilot disconnects. After a crash the network keeps the
        // callsign and the aircraft's place for a while, so that a restarted simulator goes on where it
        // was. Someone who quits the simulator goes home: they log off, and leave no parked aircraft.
        // A flight that ends may be the first half of loading another one, on some simulators through the
        // menu: the session waits for it a minute.
        private static void SimulatorGone()
        {
            if (!connected && !connecting)
                return;
            if (Sim.Flying)
                return; // the next flight is there already
            if (!Sim.InMenu)
            {
                Leave(!Sim.Lost);
                return;
            }
            Sim.Hold(true);
            if (menu != null)
                return;
            host.Log.Write("the flight ended: waiting for another one");
            Say(NotificationType.Info, "Your flight has ended. You stay on " + network + " for a minute, in case you load another one.");
            menu = new System.Windows.Forms.Timer { Interval = MenuMs };
            menu.Tick += (o, e) =>
            {
                StopWaiting();
                host.Log.Write("no other flight in a minute");
                Leave(true);
            };
            menu.Start();
        }

        private const int MenuMs = 60000;
        private static System.Windows.Forms.Timer menu;

        private static void StopWaiting()
        {
            menu?.Dispose();
            menu = null;
        }

        // The user moved the aircraft or loaded another flight, in either order. vPilot disconnects and
        // connects again here, because its old protocol has no word for it; this one has.
        private static bool Moved()
        {
            setComeback(manager, false);
            Sim.OwnTeleported();
            if (!Sim.InMenu)
            {
                if (menu != null)
                    host.Log.Write("another flight was loaded: the session goes on");
                StopWaiting();
                Sim.Hold(false);
            }
            return false;
        }

        // ---- connection ----

        private static bool IsConnected(ref bool __result)
        {
            __result = connected;
            return false;
        }

        private static bool RefreshServers(global::dq __instance)
        {
            __instance.ab().Clear();
            __instance.ab().Add(new global::v { Name = Startup.ServerName, Address = Startup.ServerName });
            return false;
        }

        private static bool ServerAddress(ref Task<string> __result)
        {
            __result = Task.FromResult(Startup.ServerName);
            return false;
        }

        private static bool Connect(global::dq __instance, ConnectInfo __0, ref Task __result)
        {
            __result = Task.FromResult(true);
            if (connected || connecting)
                return false;
            if (__0.TowerViewMode)
                __0 = new ConnectInfo(host.Options.Cid + "_TV", "", "", true, true); // vPilot's own CID setting is empty
            info = __0;
            setInfo(__instance, info);
            setComeback(__instance, false);
            leaving = false;
            connectedIn = own(__instance).Title ?? "";
            simType = OaSimType(simulator(__instance));
            Traffic.Connecting(info);
            connecting = true;
            initiated.Raise(__instance, VpilotEventArgs.Empty);
            Say(NotificationType.Info, NetText.Connecting(network, info.Callsign));
            bool ok = host.Connect(new OaLogin
            {
                Role = info.ObserverMode ? OaRole.Observer : OaRole.Pilot,
                Callsign = info.Callsign,
                SimType = simType,
            });
            if (!ok)
            {
                connecting = false;
                Say(NotificationType.Error, "The callsign " + info.Callsign + " cannot be used on " + network + ". Choose another one, then connect again.");
                failed.Raise(__instance, VpilotEventArgs.Empty);
                return false;
            }
            placeLat = placeLon = double.NaN;
            if (info.ObserverMode)
                OwnPlace(true);
            if (!Sim.Flying)
                Say(NotificationType.Info, "No flight is loaded in the simulator yet. Others see you, and you see them, once it is.");
            Changed(OaState.Connecting, NetText.Connecting(network, info.Callsign));
            return false;
        }

        // The network's number for a simulator (docs/enumerations.md).
        private static uint OaSimType(SimulatorType s)
        {
            switch (s)
            {
                case SimulatorType.Fsx:
                case SimulatorType.FsxSe: return 9;
                case SimulatorType.Msfs: return 10;
                case SimulatorType.Msfs2024: return 11;
                case SimulatorType.Prepar3d: return 17;
                case SimulatorType.Prepar3dV2: return 18;
                case SimulatorType.Prepar3dV3: return 19;
                case SimulatorType.Prepar3dV4: return 20;
                case SimulatorType.Prepar3dV5:
                case SimulatorType.Prepar3dV6: return 21;
                default: return 0;
            }
        }

        private static bool Disconnect()
        {
            Leave(true);
            return false;
        }

        private static void Leave(bool byUser)
        {
            if ((!connected && !connecting) || leaving)
                return;
            leaving = true;
            StopWaiting();
            disconnecting.Raise(manager, VpilotEventArgs.Empty);
            host.Log.Write(byUser ? "vPilot disconnects" : "the simulator was lost: the network keeps the session for a while");
            if (byUser)
                host.Session.Disconnect();
            else
                host.Session.Abandon();
        }

        // The adapter has failed: no event comes any more. vPilot goes offline, on its own thread.
        internal static void Failed()
        {
            voice?.Stop();
            ui?.Post(_ =>
            {
                if (connected || connecting)
                    Offline(new OaEvent { Type = OaEventType.Offline, Code = OaOffline.Error }, NetText.Stopped(host.ClientName));
            }, null);
        }

        // vPilot ends, and the session with it.
        internal static void Stopping()
        {
            voice?.Stop();
        }

        // vPilot does not transmit while a supervisor has muted it, and does not show that it would.
        private static void Muted(bool now)
        {
            if (now == muted)
                return;
            muted = now;
            voice.Mute(now, () => mute.Raise(manager, VpilotEventArgs.Empty), () => unmute.Raise(manager, VpilotEventArgs.Empty), a => ui.Post(_ => a(), null));
        }

        private static readonly System.Diagnostics.Stopwatch clock = System.Diagnostics.Stopwatch.StartNew();
        private static long refusedAt = -10000; // when the user last read that openfsd has stopped

        private static SynchronizationContext ui;

        private static void Changed(OaState s, string sentence)
        {
            StateChanged?.Invoke(s, sentence);
        }

        internal static void Say(NotificationType t, string text)
        {
            // The text is a format string there.
            notification.Raise(manager, new NotificationPostedEventArgs(t, "{0}", NetText.Clean(text, NetText.MessageLength)));
        }

        // ---- events ----

        private static void On(OaEvent e)
        {
            switch (e.Type)
            {
                case OaEventType.Online:
                    connecting = false;
                    host.UserError = null;
                    if (e.Again)
                    {
                        Traffic.Refresh();
                        Say(NotificationType.Info, NetText.Back(network));
                    }
                    else
                    {
                        connected = true;
                        Say(NotificationType.Info, NetText.Online(network, info.Callsign));
                        online.Raise(manager, new NetworkConnectedEventArgs(info));
                    }
                    Changed(OaState.Online, NetText.Online(network, info.Callsign));
                    break;
                case OaEventType.Reconnecting:
                    // Not a disconnect: vPilot keeps its traffic, windows and buttons.
                    Say(NotificationType.Warning, NetText.Reconnecting(network));
                    Changed(OaState.Reconnecting, NetText.Reconnecting(network));
                    break;
                case OaEventType.Offline:
                    Offline(e);
                    break;
                case OaEventType.PeerAppear:
                    Traffic.Appear(e.Peer, e.Pose);
                    break;
                case OaEventType.PeerRenamed:
                    Traffic.Renamed(e.Peer);
                    break;
                case OaEventType.PeerChanged:
                    Traffic.Changed(e.Peer);
                    break;
                case OaEventType.PeerLeave:
                    Traffic.Leave(e.Peer);
                    break;
                case OaEventType.Position:
                    Traffic.Position(e.Peer, e.Pose);
                    break;
                case OaEventType.Message:
                    Message(e.Message);
                    break;
                case OaEventType.Voice:
                    voice.On(e);
                    Microphone.On(e.Voice.State);
                    Muted(e.Voice.State == OaVoiceState.Muted);
                    break;
            }
        }

        private static void Offline(OaEvent e, string stopped = null)
        {
            string why = stopped ?? NetText.Offline(e, network);
            bool asked = e.Code == OaOffline.Requested, was = connected;
            connected = connecting = leaving = false;
            StopWaiting();
            Sim.Hold(false);
            host.UserError = asked ? null : why;
            if (stopped == null || clock.ElapsedMilliseconds - refusedAt > 2000)
                Say(asked ? NotificationType.Info : NotificationType.Error, why);
            Changed(OaState.Offline, why);
            if (was)
                offline.Raise(manager, new NetworkDisconnectedEventArgs(new DisconnectInfo
                {
                    Type = asked ? DisconnectType.Intentional : e.Code == OaOffline.Killed ? DisconnectType.Forcible : DisconnectType.Other,
                    ForcibleReason = e.Code == OaOffline.Killed ? NetText.Clean(e.Text, NetText.SentenceLength) : "",
                    WillReconnect = false,
                }));
            else
                failed.Raise(manager, VpilotEventArgs.Empty);
            Traffic.Clear();
            Muted(false);
            // vPilot leaves voice by itself when it hears that it is offline, which is posted to this thread.
            ui.Post(_ => voice.Over("You are offline."), null);
        }

        // ---- messages in ----

        private static void Message(OaMessage m)
        {
            string from = m.FromName.ToUpperInvariant();
            string text = NetText.Clean(m.Text, NetText.MessageLength);
            switch (m.Type)
            {
                case OaMessageType.Text:
                    Text(m, from, text);
                    break;
                case OaMessageType.Notice:
                    serverText.Raise(manager, new NetworkDataReceivedEventArgs(Server, text));
                    break;
                case OaMessageType.Error:
                    // vPilot asks everybody it shows for a name, a type and more, by itself: nobody waits for
                    // those answers, and the user's own message to the same station has its own error.
                    if (m.Code == NotOnline && (m.Op == (int)OaMessageType.Query || m.Op == (int)OaMessageType.PlaneRequest) && !AskedByUser(m))
                        host.Log.Write("no answer: " + Error(m, text));
                    else
                        Say(NotificationType.Error, Error(m, text));
                    break;
                case OaMessageType.Query:
                    Asked(m, from);
                    break;
                case OaMessageType.Reply:
                    Answered(m, from);
                    break;
                case OaMessageType.PlaneRequest:
                    var airline = Regex.Match(info.Callsign, "^([A-Z]{3})\\d+", RegexOptions.IgnoreCase);
                    host.Session.Send(new OaMessage
                    {
                        Type = OaMessageType.PlaneInfo,
                        Dest = OaDest.Peer,
                        To = m.From,
                        Args = airline.Success ? new[] { "EQUIPMENT", info.TypeCode ?? "", "AIRLINE", airline.Groups[1].Value }
                            : new[] { "EQUIPMENT", info.TypeCode ?? "" },
                    });
                    break;
                case OaMessageType.PlaneInfo:
                    for (int i = 0; i + 1 < m.Args.Length; i += 2)
                        if (m.Args[i] == "EQUIPMENT")
                            Traffic.TypeKnown(m.From, NetText.Clean(m.Args[i + 1], 16).Trim().ToUpperInvariant());
                    break;
                case OaMessageType.Atis:
                    AtisPart(from, m.Op, text);
                    break;
                case OaMessageType.AtcConfig:
                    Traffic.Frequencies(m.From, m.FreqKhz);
                    break;
                case OaMessageType.Metar:
                    metar.Raise(manager, new NetworkDataReceivedEventArgs(Server, text));
                    break;
            }
        }

        private static void Text(OaMessage m, string from, string text)
        {
            switch (m.Dest)
            {
                case OaDest.Frequency:
                    Radio(from, m.FreqKhz, text);
                    break;
                case OaDest.All:
                case OaDest.AllPilots:
                    broadcast.Raise(manager, new NetworkDataReceivedEventArgs(from, text));
                    break;
                case OaDest.Peer:
                    if (from == Server)
                    {
                        serverText.Raise(manager, new NetworkDataReceivedEventArgs(Server, text));
                        break;
                    }
                    privateText.Raise(manager, new NetworkDataReceivedEventArgs(from, text));
                    if (info.TowerViewMode)
                        SendPrivateText(from, "This is a vPilot tower view connection. The user is unable to respond to this message. " +
                            "Please contact them through their ATC client connection.");
                    break;
            }
        }

        // What the own radios are tuned to and hear, as vPilot sorts it.
        private static void Radio(string from, uint[] khz, string text)
        {
            var r = radios(manager);
            var on = new List<uint>();
            foreach (uint k in khz)
            {
                uint f = k - 100000u, tuned = global::d5.d(f);
                if ((r.Com1ReceiveEnabled && tuned == r.Com1ActiveFrequency) || (r.Com2ReceiveEnabled && tuned == r.Com2ActiveFrequency))
                    if (!on.Contains(f))
                        on.Add(f);
            }
            if (on.Count == 0)
                return;
            if (Regex.IsMatch(text, "^SELCAL [A-Z][A-Z]\\-[A-Z][A-Z]$"))
            {
                if (!string.IsNullOrEmpty(info.SelCalCode) && text == "SELCAL " + info.SelCalCode)
                    selcal.Raise(manager, new SelcalAlertReceivedEventArgs(from, on.ToArray(), showsSelcal(manager)));
                return;
            }
            bool direct = text.ToUpper().StartsWith(info.Callsign.ToUpper());
            radio.Raise(manager, new RadioMessageReceivedEventArgs(from, on.ToArray(), text, direct));
        }

        private const int NotOnline = 7;
        private static string askedOf = ""; // the station of the user's last .atis, .inf or version command
        private static DateTime askedAt;

        private static void UserAsks(string station)
        {
            askedOf = station ?? "";
            askedAt = DateTime.UtcNow;
        }

        private static bool AskedByUser(OaMessage m)
        {
            return (DateTime.UtcNow - askedAt).TotalSeconds < 10 &&
                string.Equals(askedOf, string.IsNullOrEmpty(m.TargetName) ? m.Name : m.TargetName, StringComparison.OrdinalIgnoreCase);
        }

        private static string Error(OaMessage m, string text)
        {
            string about = NetText.Clean(string.IsNullOrEmpty(m.TargetName) ? m.Name : m.TargetName, 24);
            switch (m.Code)
            {
                case NotOnline: return (about.Length > 0 ? about : "That station") + " is not online.";
                case 8: return "There is no flight plan" + (about.Length > 0 ? " for " + about : "") + ".";
                case 9: return "There is no weather report" + (about.Length > 0 ? " for " + about : "") + ".";
                default: return network + " says: " + text + (about.Length > 0 ? " (" + about + ")" : "");
            }
        }

        private static void Asked(OaMessage m, string from)
        {
            switch ((OaQuery)m.Op)
            {
                case OaQuery.RealName:
                    Reply(m.From, OaQuery.RealName, NetText.Clean(host.Options.RealName, NetText.NameLength), "", "1");
                    break;
                case OaQuery.Caps:
                    capsRequest.Raise(manager, new NetworkDataReceivedEventArgs(from));
                    Reply(m.From, OaQuery.Caps, Caps);
                    break;
                case OaQuery.Com1:
                    Reply(m.From, OaQuery.Com1, global::d5.c(radios(manager).Com1ActiveFrequency));
                    break;
                case OaQuery.Acc:
                    Traffic.ConfigText(m.From, from, string.Join(":", m.Args));
                    break;
                case OaQuery.NewInfo:
                    Ask(OaQuery.Atis, m.From, null);
                    break;
                case OaQuery.Other:
                    if (m.Name == "VER")
                        SendPrivateText(from, "vPilot " + host.Options.ClientVersion);
                    break;
                    // INF (the CID, address and machine of the user) is not answered: the network knows
                    // who is logged in, and the rest is nobody's business.
            }
        }

        private static readonly string[] Caps = { "VERSION=1", "ATCINFO=1", "MODELDESC=1", "ACCONFIG=1", "VISUPDATE=1", "ATCMULTI=1" };

        private static void Answered(OaMessage m, string from)
        {
            string first = m.Args.Length > 0 ? NetText.Clean(m.Args[0], NetText.SentenceLength) : "";
            switch ((OaQuery)m.Op)
            {
                case OaQuery.RealName:
                    realName.Raise(manager, new NetworkDataReceivedEventArgs(from, first));
                    break;
                case OaQuery.Atc:
                    string who = !string.IsNullOrEmpty(m.TargetName) ? m.TargetName : m.Args.Length > 1 ? m.Args[1] : "";
                    validAtc.Raise(manager, new IsValidAtcReceivedEventArgs(who.ToUpperInvariant(), first.ToUpperInvariant() == "Y"));
                    break;
                case OaQuery.Caps:
                    capsReply.Raise(manager, new NetworkDataReceivedEventArgs(from, NetText.Clean(string.Join(":", m.Args), NetText.MessageLength)));
                    break;
                case OaQuery.Atis:
                    if (m.Args.Length > 0)
                        AtisPart(from, first == "V" ? OaAtisOp.Voice : first == "E" ? OaAtisOp.End : first == "Z" ? OaAtisOp.Logoff : OaAtisOp.Line,
                            m.Args.Length > 1 ? NetText.Clean(m.Args[1], NetText.SentenceLength) : "");
                    break;
                case OaQuery.Acc:
                    Traffic.ConfigText(m.From, from, string.Join(":", m.Args));
                    break;
            }
        }

        private static void AtisPart(string from, int op, string text)
        {
            switch (op)
            {
                case OaAtisOp.Voice:
                    voiceUrl.Raise(manager, new NetworkDataReceivedEventArgs(from, text));
                    break;
                case OaAtisOp.End:
                    atisEnd.Raise(manager, new NetworkDataReceivedEventArgs(from));
                    break;
                case OaAtisOp.Logoff:
                    atisLine.Raise(manager, new NetworkDataReceivedEventArgs(from, "Estimated Logoff Time: " + text));
                    break;
                default:
                    atisLine.Raise(manager, new NetworkDataReceivedEventArgs(from, text));
                    break;
            }
        }

        // ---- what vPilot asks and tells ----

        private static void Ask(OaQuery q, ulong to, string name, params string[] args)
        {
            host.Session.Send(new OaMessage { Type = OaMessageType.Query, Op = (int)q, Dest = OaDest.Peer, To = to, ToName = name, Args = args });
        }

        private static void Reply(ulong to, OaQuery q, params string[] args)
        {
            host.Session.Send(new OaMessage { Type = OaMessageType.Reply, Op = (int)q, Dest = OaDest.Peer, To = to, Args = args });
        }

        private static bool AskRealName(string __0)
        {
            var p = host.Session.Find(__0);
            string known = p == null ? "" : NetText.Clean(p.RealName, NetText.NameLength).Trim();
            if (known.Length > 0)
                realName.Raise(manager, new NetworkDataReceivedEventArgs(__0.ToUpperInvariant(), known));
            else
                Ask(OaQuery.RealName, 0, __0);
            return false;
        }

        private static bool AskValidAtc(string __0)
        {
            host.Session.Send(new OaMessage { Type = OaMessageType.Query, Op = (int)OaQuery.Atc, Dest = OaDest.Server, TargetName = __0 });
            return false;
        }

        private static bool AskAtis(string __0)
        {
            UserAsks(__0);
            Ask(OaQuery.Atis, 0, __0);
            return false;
        }

        private static bool AskCaps(string __0)
        {
            if (Traffic.IsAircraft(__0))
                capsReply.Raise(manager, new NetworkDataReceivedEventArgs(__0, "ACCONFIG=1")); // the state of its lights and gear is known
            else
                Ask(OaQuery.Caps, 0, __0);
            return false;
        }

        // vPilot tells every new aircraft what it can: nobody needs to hear that here.
        private static bool TellCaps()
        {
            return false;
        }

        private static bool AskMetar(string __0)
        {
            host.Session.Send(new OaMessage { Type = OaMessageType.MetarRequest, Name = __0 });
            return false;
        }

        private static bool SendPrivate(string __0, string __1)
        {
            SendPrivateText(__0, __1);
            return false;
        }

        private static void SendPrivateText(string to, string text)
        {
            bool server = string.Equals(to, Server, StringComparison.OrdinalIgnoreCase);
            host.Session.Send(new OaMessage { Type = OaMessageType.Text, Dest = server ? OaDest.Server : OaDest.Peer, ToName = server ? null : to, Text = text });
        }

        private static bool SendRadio(List<uint> __0, string __1)
        {
            host.Session.Send(new OaMessage
            {
                Type = OaMessageType.Text,
                Dest = OaDest.Frequency,
                FreqKhz = __0.Select(f => f + 100000u).ToArray(),
                Text = __1,
            });
            return false;
        }

        private static bool SendWallop(string __0)
        {
            host.Session.Send(new OaMessage { Type = OaMessageType.Text, Dest = OaDest.Supervisors, Text = __0 });
            return false;
        }

        private static bool AskInf(string __0)
        {
            UserAsks(__0);
            Ask(OaQuery.Info, 0, __0);
            return false;
        }

        private static bool AskVersion(string __0)
        {
            UserAsks(__0);
            host.Session.Send(new OaMessage { Type = OaMessageType.Query, Op = (int)OaQuery.Other, Name = "VER", Dest = OaDest.Peer, ToName = __0 });
            return false;
        }

        private static bool AskAircraft(string __0)
        {
            Traffic.AskType(__0);
            return false;
        }

        private static bool TellConfig(string __0, AircraftConfiguration __1)
        {
            Ask(OaQuery.Acc, 0, __0, new AircraftConfigurationInfo { Config = __1 }.a());
            return false;
        }

        // Every other openfsd program sees the lights, gear and flaps in the aircraft's state (Sim.cs);
        // this is for plain FSD clients on the same network.
        private static bool TellAllConfig(AircraftConfiguration __0)
        {
            host.Session.Send(new OaMessage
            {
                Type = OaMessageType.Query,
                Op = (int)OaQuery.Acc,
                Dest = OaDest.Nearby,
                Args = new[] { new AircraftConfigurationInfo { Config = __0 }.a() },
            });
            return false;
        }

        private static bool AskConfig(string __0)
        {
            Traffic.ConfigNow(__0);
            Ask(OaQuery.Acc, 0, __0, new AircraftConfigurationInfo { Request = AircraftConfigurationInfo.RequestType.Full }.a());
            return false;
        }

        // ---- an observer's place ----

        private static double placeLat = 999, placeLon;

        private static void OwnUpdated()
        {
            if (manager != null && info != null && !info.ObserverMode)
                AircraftPicked(own(manager).Title ?? "");
            if (info != null && info.ObserverMode && (connected || connecting))
                OwnPlace(false);
        }

        private static string aircraft = "";

        // vPilot learns the type from its connect window alone, and its own reconnect after a new flight
        // sent the old one again. The session goes on here, so the user is told what the others see.
        private static void AircraftPicked(string title)
        {
            if (title.Length == 0 || title == aircraft)
                return;
            bool changed = aircraft.Length > 0;
            aircraft = title;
            string type = Startup.TypeOf(title, simulator(manager));
            if (changed && connected && !string.Equals(type, info.TypeCode, StringComparison.OrdinalIgnoreCase))
                Say(NotificationType.Warning, "You changed the aircraft in the simulator. Others still see type " + info.TypeCode + ". " + (type != null
                    ? "Disconnect and connect again: the type " + type + " is filled in for you."
                    : "If that is wrong now, disconnect and connect again with the new type."));
        }

        private static string connectedIn; // the simulator's name of the aircraft at the last connect

        // For the connect window: the type of an aircraft picked since the last connect, if vPilot's own
        // scan of the installed models knows it. Otherwise null, and the last type stays in the field.
        public static string NewType()
        {
            if (manager == null || connectedIn == null)
                return null;
            string title = own(manager).Title ?? "";
            return title.Length == 0 || title == connectedIn ? null : Startup.TypeOf(title, simulator(manager));
        }

        // An observer is no aircraft: it only has a place to look from, sent when it moved half a mile.
        private static void OwnPlace(bool always)
        {
            var o = own(manager);
            if (!Sim.Flying || Sim.Nowhere(o.Latitude, o.Longitude))
                return; // not a place of the user's
            if (!always && Math.Abs(o.Latitude - placeLat) < 0.008 && Math.Abs(o.Longitude - placeLon) < 0.012)
                return;
            placeLat = o.Latitude;
            placeLon = o.Longitude;
            host.Session.SetController(new OaController
            {
                Facility = 0,
                RangeNm = Startup.VisualRange,
                Lat = new[] { placeLat },
                Lon = new[] { placeLon },
            });
        }

        // For Sim.cs: the transponder.
        public static RadioStackState Radios { get { return manager == null ? default(RadioStackState) : radios(manager); } }

        internal static void RaiseConfig(string callsign, string json)
        {
            config.Raise(manager, new NetworkDataReceivedEventArgs(callsign, json));
        }

        internal static void RaiseType(string callsign, string type)
        {
            aircraftInfo.Raise(manager, new NetworkDataReceivedEventArgs(callsign, type));
        }

        internal static void RequestType(ulong session)
        {
            host.Session.Send(new OaMessage { Type = OaMessageType.PlaneRequest, Dest = OaDest.Peer, To = session });
        }
    }
}
