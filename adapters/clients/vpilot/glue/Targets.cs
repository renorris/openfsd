// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// vPilot 3.12.1's members that are not public, in one table. Everything public is
// used directly (the compiler checks it against ../standin); tools/refgen "check" checks this table against
// the program, and Bind checks it again at every start.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using Openfsd.Adapters;
using RossCarlson.Vatsim.Vpilot.Aircrafts;
using RossCarlson.Vatsim.Vpilot.Events.Arguments;
using RossCarlson.Vatsim.Vpilot.Networking;
using RossCarlson.Vatsim.Vpilot.Simulator;

namespace Openfsd.Adapter.Vpilot
{
    internal static class T
    {
        // The network manager: its events' backing fields and its state.
        public static readonly MemberInfo
            Initiated = P("dq", "m", "EventHandler<VpilotEventArgs>"),
            Failed = P("dq", "n", "EventHandler<VpilotEventArgs>"),
            Connected = P("dq", "o", "EventHandler<NetworkConnectedEventArgs>"),
            Disconnecting = P("dq", "p", "EventHandler<VpilotEventArgs>"),
            Disconnected = P("dq", "q", "EventHandler<NetworkDisconnectedEventArgs>"),
            Notification = P("dq", "r", "EventHandler<NotificationPostedEventArgs>"),
            Debug = P("dq", "s", "EventHandler<f7>"),
            Radio = P("dq", "u", "EventHandler<RadioMessageReceivedEventArgs>"),
            Broadcast = P("dq", "v", "EventHandler<NetworkDataReceivedEventArgs>"),
            Private = P("dq", "w", "EventHandler<NetworkDataReceivedEventArgs>"),
            Server = P("dq", "x", "EventHandler<NetworkDataReceivedEventArgs>"),
            ControllerGone = P("dq", "y", "EventHandler<NetworkDataReceivedEventArgs>"),
            PilotGone = P("dq", "z", "EventHandler<NetworkDataReceivedEventArgs>"),
            AircraftUpdate = P("dq", "aa", "EventHandler<f1>"),
            FastPosition = P("dq", "ab", "EventHandler<f0>"),
            ControllerUpdate = P("dq", "ac", "EventHandler<ControllerUpdateReceivedEventArgs>"),
            CapsRequest = P("dq", "ad", "EventHandler<NetworkDataReceivedEventArgs>"),
            AircraftConfig = P("dq", "ae", "EventHandler<NetworkDataReceivedEventArgs>"),
            RealName = P("dq", "af", "EventHandler<NetworkDataReceivedEventArgs>"),
            ValidAtc = P("dq", "ag", "EventHandler<IsValidAtcReceivedEventArgs>"),
            VoiceUrl = P("dq", "ah", "EventHandler<NetworkDataReceivedEventArgs>"),
            AtisLine = P("dq", "ai", "EventHandler<NetworkDataReceivedEventArgs>"),
            AtisEnd = P("dq", "aj", "EventHandler<NetworkDataReceivedEventArgs>"),
            CapsReply = P("dq", "ak", "EventHandler<NetworkDataReceivedEventArgs>"),
            AircraftInfo = P("dq", "al", "EventHandler<NetworkDataReceivedEventArgs>"),
            Metar = P("dq", "am", "EventHandler<NetworkDataReceivedEventArgs>"),
            Selcal = P("dq", "an", "EventHandler<SelcalAlertReceivedEventArgs>"),
            Info = P("dq", "ay", "ConnectInfo"),
            RadioStack = P("dq", "az", "RadioStackState"),
            OwnData = P("dq", "a0", "UserAircraftData"),
            SimulatorKind = P("dq", "a3", "SimulatorType"),
            ShowsSelcal = P("dq", "a5", "Boolean"),
            Comeback = P("dq", "a6", "Boolean"),
            Address = P("dq", "a7", "String"),
            LoginToken = P("dq", "i", "Task()"),
            Settings = P("dq", "bb", "dz"),
            WindowShown = P("dq", "a", "Void(Object,f6)"),
            Quitting = P("dq", "c", "Void(Object,VpilotEventArgs)"),
            SimulatorGone = P("dq", "b", "Void(Object,VpilotEventArgs)"),
            Moved = P("dq", "a", "Void(Object,VpilotEventArgs)"),
            OwnUpdated = P("dq", "a", "Void(Object,UserAircraftDataUpdatedEventArgs)");

        // What the rest of vPilot asks of the network manager.
        public static readonly MemberInfo
            IsConnected = P("dq", "ac", "Boolean()"),
            RefreshServers = P("dq", "ag", "Void()"),
            ServerAddress = P("dq", "ah", "Task<String>()"),
            Connect = P("dq", "ai", "Task(ConnectInfo,String)"),
            Disconnect = P("dq", "aj", "Void()"),
            AskRealName = P("dq", "ak", "Void(String)"),
            AskValidAtc = P("dq", "al", "Void(String)"),
            AskAtis = P("dq", "am", "Void(String)"),
            AskCaps = P("dq", "an", "Void(String)"),
            AskMetar = P("dq", "ao", "Void(String)"),
            SendPrivate = P("dq", "ap", "Void(String,String)"),
            SendRadio = P("dq", "aq", "Void(List<UInt32>,String)"),
            SendWallop = P("dq", "ar", "Void(String)"),
            AskInf = P("dq", "as", "Void(String)"),
            AskVersion = P("dq", "at", "Void(String)"),
            AskAircraft = P("dq", "au", "Void(String)"),
            TellCaps = P("dq", "av", "Void(String)"),
            TellConfig = P("dq", "aw", "Void(String,AircraftConfiguration)"),
            TellAllConfig = P("dq", "ax", "Void(AircraftConfiguration)"),
            AskConfig = P("dq", "ay", "Void(String)"),
            StatusPage = P("ac", "b", "String[](String)"),
            ServerPage = P("ac", "a", "List<v>(String)"),
            PacketSocket = P("aa", "a", "Void(String,Int32,Boolean)"),
            PacketSend = P("aa", "a", "Void(bl)");

        // The simulator link.
        public static readonly MemberInfo
            Sim = P("em", "as", "SimConnect"),
            Shown = P("em", "a2", "Dictionary<hm,ej>"),
            SimPaused = P("em", "a8", "Boolean"),
            SimKind = P("em", "a6", "SimulatorType"),
            Clock = P("em", "bi", "bx"),
            SimSettings = P("em", "bd", "dz"),
            Define = P("em", "n", "Void()"),
            Poll = P("em", "f", "Void()"),
            Frame = P("em", "a", "Void(SimConnect,SIMCONNECT_RECV_EVENT_FRAME)"),
            Answer = P("em", "a", "Void(SimConnect,SIMCONNECT_RECV_SIMOBJECT_DATA_BYTYPE)"),
            OwnConfig = P("em", "a", "Void(UserAircraftConfigData)"),
            Predict = P("hg", "f8", "hf(hf,Vector3,Vector3,Double)"),
            SimLeft = P("em", "f", "Void(Boolean)"),
            SimLost = P("em", "t", "Void()"),
            SimFrozen = P("em", "ar", "Boolean"),
            GroundHistory = P("em", "b", "Void(ej,Int64)");

        // Settings, the airport lookup, the model data, the first window.
        public static readonly MemberInfo
            Decrypt = P("RossCarlson.Vatsim.Vpilot.Config.VpilotConfig", "a", "Void()"),
            ConfigComplete = P("RossCarlson.Vatsim.Vpilot.Config.VpilotConfig", "ee", "Boolean()"),
            ConfigUpdateCheck = P("RossCarlson.Vatsim.Vpilot.Config.VpilotConfig", "cs", "Boolean()"),
            ConfigServer = P("RossCarlson.Vatsim.Vpilot.Config.VpilotConfig", "be", "String()"),
            ConfigCommandLine = P("RossCarlson.Vatsim.Vpilot.Config.VpilotConfig", "dc", "String()"),
            Ctaf = P("gl", "f2", "Void(Command)"),
            CtafNote = P("gl", "a", "EventHandler<NotificationPostedEventArgs>"),
            ModelData = P("fh", ".ctor", "Void(dz,IEventBroker)"),
            ModelDataFile = P("fh", "f", "String"),
            NetworkPageCheck = P("dd", "aa", "de()"),
            NetworkPageSave = P("dd", "y", "Void()"),
            SettingsTree = P("ca", "h", "TreeView"),
            FlightPlanPage = P("cf", "h", "Void(Object,EventArgs)"),
            ConnectButton = P("cf", "n", "Void(Object,EventArgs)"),
            MainSettings = P("cf", "c", "Void()"),
            SmallSettings = P("cb", "c", "Void()"),
            FirstSettings = P("dv", "a", "Void()"),
            ScanStore = P("fg", ".ctor", "Void(dz,IEventBroker,cc,ez,e4,e2)");

        // Voice is VATSIM's service, and off by the command line. This is the library that would call it.
        public static MethodBase VoiceConnect()
        {
            var t = Assembly.Load("GeoVR.Client").GetType("GeoVR.Client.BaseClient", true);
            return t.GetMethod("Connect", new[] { typeof(string), typeof(string), typeof(string), typeof(string) }) ??
                throw new HookException("the voice library's connect was not found");
        }

        private static MemberInfo P(string type, string name, string signature)
        {
            var t = typeof(global::dq).Assembly.GetType(type, true);
            var l = signature.EndsWith(")")
                ? t.GetMethods(Declared).Cast<MethodBase>().Concat(t.GetConstructors(Declared)).Where(m => m.Name == name && Sig(m) == signature)
                    .Cast<MemberInfo>().ToList()
                : t.GetFields(Declared).Where(f => f.Name == name && Name(f.FieldType) == signature).Cast<MemberInfo>().ToList();
            if (l.Count != 1)
                throw new HookException(type + "." + name + " " + signature + ": found " + l.Count);
            return l[0];
        }

        private const BindingFlags Declared = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic |
            BindingFlags.DeclaredOnly;

        private static string Sig(MethodBase m)
        {
            return Name((m as MethodInfo)?.ReturnType ?? typeof(void)) + "(" + string.Join(",", m.GetParameters().Select(p => Name(p.ParameterType))) + ")";
        }

        private static string Name(Type t)
        {
            if (t.IsByRef)
                return "ref " + Name(t.GetElementType());
            if (t.IsArray)
                return Name(t.GetElementType()) + "[]";
            if (!t.IsGenericType)
                return t.Name;
            int cut = t.Name.IndexOf('`');
            return (cut < 0 ? t.Name : t.Name.Substring(0, cut)) + "<" + string.Join(",", t.GetGenericArguments().Select(Name)) + ">";
        }

        public static MethodBase M(MemberInfo m)
        {
            return (MethodBase)m;
        }

        public static FieldInfo F(MemberInfo m)
        {
            return (FieldInfo)m;
        }

        // The table is filled when this class is first used: a member that is not there surfaces as a
        // TypeInitializationException; its cause is what the user's message needs.
        public static void Bind()
        {
            try
            {
                System.Runtime.CompilerServices.RuntimeHelpers.RunClassConstructor(typeof(T).TypeHandle);
            }
            catch (TypeInitializationException e)
            {
                throw e.InnerException is HookException ? e.InnerException : new HookException(e.GetBaseException().Message);
            }
        }
    }

    // Raises one of an object's own events, as the object would.
    internal sealed class Raiser<TArgs> where TArgs : EventArgs
    {
        private readonly Func<object, EventHandler<TArgs>> field;

        public Raiser(MemberInfo backing)
        {
            field = Fast.Get<EventHandler<TArgs>>(T.F(backing));
        }

        public void Raise(object sender, TArgs e)
        {
            field(sender)?.Invoke(sender, e);
        }
    }
}
