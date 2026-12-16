// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The hook targets in vPilot, found by shape. vPilot is obfuscated, so its member names are
// meaningless and change between builds; each target is identified by its signature and by
// what its body does (which framework methods it calls, which literals it loads). The launcher
// only lets a vPilot build through whose file hash is pinned (Pins.cs), and discovery must find
// every target exactly once, or the adapter refuses to start.
using System;
using System.Collections;
using System.ComponentModel;
using System.Linq;
using System.Net.Sockets;
using System.Reflection;
using System.Reflection.Emit;
using System.Threading.Tasks;

namespace Openfsd.Vpilot.Adapter
{
    // The FSD session: owns the TCP socket, frames lines, raises one event per packet type.
    internal sealed class SessionTargets
    {
        public Type Type;
        public MethodInfo Connect;           // (host, port, challenge) → opens the socket
        public MethodInfo IsConnected;       // () → bool: Socket.Connected
        public MethodInfo RawSend;           // (line) → writes the bytes (Socket.BeginSend)
        public MethodInfo Disconnect;        // () → shuts the socket down
        public MethodInfo Feed;              // (text) → splits received text into lines and dispatches them
        public MethodInfo RaiseConnected;    // () → the "connected" event
        public MethodInfo RaiseConnectFailed;
        public MethodInfo RaiseError;        // (message)
        public MethodInfo RaiseDisconnected; // () → the "disconnected" event
        public MethodInfo RaiseRawSent;      // (line) → the raw-traffic event (vPilot's -netlog)
        public MethodInfo ResetChallenge;    // () → stops the client's auth-challenge timer
        public FieldInfo ChallengeFlag;      // bool: the client challenges the server
        public FieldInfo Remainder;          // string: a partial line left from the last read

        public static SessionTargets Find(Assembly vp)
        {
            var t = new SessionTargets();
            t.Type = Il.One(Il.Types(vp).Where(x =>
                    Il.Fields(x).Count(f => f.FieldType == typeof(Socket)) == 1 &&
                    Il.Methods(x).Any(m => m.IsPublic && Il.Is(m, typeof(void), typeof(string), typeof(int), typeof(bool)))),
                "FSD session class (one Socket field, Connect(string,int,bool))");
            var ms = t.Type.GetMethods(Il.Inst);
            var sock = typeof(Socket);
            t.Connect = Il.One(ms.Where(m => m.IsPublic && Il.Is(m, typeof(void), typeof(string), typeof(int), typeof(bool))), "Connect");
            t.IsConnected = Il.One(ms.Where(m => Il.Is(m, typeof(bool)) && Il.Calls(m, sock, "get_Connected")), "IsConnected");
            t.RawSend = Il.One(ms.Where(m => Il.Is(m, typeof(void), typeof(string)) && Il.Calls(m, sock, "BeginSend")), "RawSend");
            t.Disconnect = Il.One(ms.Where(m => m.IsPublic && Il.Is(m, typeof(void)) && Il.Calls(m, sock, "Shutdown")), "Disconnect");

            var onConnect = Il.One(ms.Where(m => Il.Is(m, typeof(void), typeof(IAsyncResult)) && Il.Calls(m, sock, "EndConnect")), "connect callback");
            var calls = Il.CallsTo(onConnect, t.Type);
            t.RaiseConnected = calls.First(m => Il.Is(m, typeof(void)));
            int err = calls.FindIndex(m => Il.Is(m, typeof(void), typeof(string)));
            if (err < 0 || err + 1 >= calls.Count || !Il.Is(calls[err + 1], typeof(void)))
                throw new HookException("connect callback: no error/failed event pair");
            t.RaiseError = calls[err];
            t.RaiseConnectFailed = calls[err + 1];

            var disc = Il.CallsTo(t.Disconnect, t.Type).Where(m => Il.Is(m, typeof(void))).ToList();
            if (disc.Count < 2)
                throw new HookException("Disconnect: expected the challenge reset and the disconnected event");
            t.ResetChallenge = disc.First();
            t.RaiseDisconnected = disc.Last();

            // The (string) calls in the receive callback and in RawSend are the error event and one other.
            var onReceive = Il.One(ms.Where(m => Il.Is(m, typeof(void), typeof(IAsyncResult)) && Il.Calls(m, sock, "EndReceive")), "receive callback");
            t.Feed = Il.One(Il.CallsTo(onReceive, t.Type).Where(m => Il.Is(m, typeof(void), typeof(string)) && m != t.RaiseError), "Feed");
            t.RaiseRawSent = Il.One(Il.CallsTo(t.RawSend, t.Type).Where(m => Il.Is(m, typeof(void), typeof(string)) && m != t.RaiseError), "raw-sent event");

            var stores = Il.Body(t.Connect).Where(i => i.Op == OpCodes.Stfld && i.Arg is FieldInfo f && f.DeclaringType == t.Type)
                .Select(i => (FieldInfo)i.Arg).ToList();
            t.ChallengeFlag = stores.FirstOrDefault(f => f.FieldType == typeof(bool));
            t.Remainder = stores.LastOrDefault(f => f.FieldType == typeof(string));
            if (t.ChallengeFlag == null || t.Remainder == null)
                throw new HookException("Connect: challenge flag or receive remainder not found");
            return t;
        }
    }

    // The network manager: owns the session, logs in (fetching a VATSIM token first), keeps the
    // server list.
    internal sealed class ManagerTargets
    {
        public const string VatsimAuthUrl = "https://auth.vatsim.net/api/fsd-jwt";
        public const string VatsimAutoServerUrl = "http://fsd.vatsim.net/";

        public Type Type;
        public MethodInfo Auth;              // Task (): POSTs CID and password to VATSIM for a token
        public FieldInfo Token;              // string: the token sent in place of the password
        public FieldInfo ConfigField;        // the configuration service
        public MethodInfo PasswordGetter;    // string (): the password from the configuration
        public MethodInfo AutoServer;        // Task<string> (): asks VATSIM for a server address
        public MethodInfo RefreshServers;    // void (): downloads the server list
        public MethodInfo ServerList;        // List<entry> ()
        public Type ServerEntry;             // has Name, Address
        public FieldInfo ServerListUpdated;  // the "NetworkServerListUpdated" event's delegate

        public static ManagerTargets Find(Assembly vp, SessionTargets s)
        {
            var t = new ManagerTargets();
            // (Closure classes nested in the session hold it too; the manager is a top-level type.)
            t.Type = Il.One(Il.Types(vp).Where(x => !x.IsNested && x != s.Type && Il.Fields(x).Any(f => f.FieldType == s.Type)),
                "network manager (holds the session)");
            var ms = t.Type.GetMethods(Il.Inst);

            t.Auth = Il.One(ms.Where(m => Il.Is(m, typeof(Task)) && Il.StateMachine(m).Any(b => Il.LoadsString(b, VatsimAuthUrl))),
                "VATSIM token request");
            foreach (var b in Il.StateMachine(t.Auth))
            {
                var body = Il.Body(b);
                foreach (var i in body)
                    if (i.Op == OpCodes.Stfld && i.Arg is FieldInfo f && f.DeclaringType == t.Type && f.FieldType == typeof(string))
                        t.Token = f;
                int at = body.FindIndex(i => i.Op == OpCodes.Ldstr && (i.Arg as string) == "password");
                if (at < 0)
                    continue;
                for (int j = at + 1; j < Math.Min(body.Count, at + 8); j++)
                {
                    if (body[j].Op == OpCodes.Ldfld && body[j].Arg is FieldInfo cf && cf.DeclaringType == t.Type)
                        t.ConfigField = cf;
                    if (t.ConfigField != null && Il.IsCall(body[j]) && body[j].Arg is MethodInfo pg &&
                        pg.ReturnType == typeof(string) && pg.GetParameters().Length == 0)
                    {
                        t.PasswordGetter = pg;
                        break;
                    }
                }
            }
            if (t.Token == null || t.ConfigField == null || t.PasswordGetter == null)
                throw new HookException("VATSIM token request: token field or password getter not found");

            t.AutoServer = Il.One(ms.Where(m => Il.Is(m, typeof(Task<string>)) && Il.StateMachine(m).Any(b => Il.LoadsString(b, VatsimAutoServerUrl))),
                "VATSIM automatic server lookup");

            t.RefreshServers = Il.One(ms.Where(m => m.IsPublic && Il.Is(m, typeof(void)) &&
                    Il.Body(m).Any(i => i.Op == OpCodes.Newobj && i.Arg is ConstructorInfo c && c.DeclaringType == typeof(BackgroundWorker))),
                "server list refresh");
            t.ServerList = Il.One(Il.CallsTo(t.RefreshServers, t.Type).Where(m => m.GetParameters().Length == 0 &&
                    m.ReturnType.IsGenericType && m.ReturnType.GetGenericTypeDefinition() == typeof(System.Collections.Generic.List<>)),
                "server list getter");
            t.ServerEntry = t.ServerList.ReturnType.GetGenericArguments()[0];
            if (t.ServerEntry.GetProperty("Name") == null || t.ServerEntry.GetProperty("Address") == null)
                throw new HookException("server entry: no Name/Address");

            var ev = Il.One(t.Type.GetEvents(Il.Inst).Where(e => Il.Topic(e, "EventPublicationAttribute") == "NetworkServerListUpdated"),
                "NetworkServerListUpdated event");
            t.ServerListUpdated = Il.EventField(ev);
            return t;
        }

        public string Password(object manager)
        {
            return PasswordGetter.Invoke(ConfigField.GetValue(manager), null) as string;
        }

        // The XML-serialized configuration object (a public type) inside the configuration service.
        public object Config(object manager)
        {
            var svc = ConfigField.GetValue(manager);
            foreach (var f in svc.GetType().GetFields(BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic))
                if (f.FieldType.FullName == "RossCarlson.Vatsim.Vpilot.Config.VpilotConfig")
                    return f.GetValue(svc);
            return null;
        }

        public IList Servers(object manager)
        {
            return (IList)ServerList.Invoke(manager, null);
        }
    }
}
