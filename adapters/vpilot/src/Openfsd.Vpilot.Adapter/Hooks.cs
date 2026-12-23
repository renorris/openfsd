// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The Harmony prefixes. Each replaces one method of vPilot's FSD session or network manager
// while the adapter is active (it always is in this process); vPilot's own code does everything
// else: it builds and parses every FSD packet exactly as it would on a socket.
//
//   session Connect      → attach to liblink (no socket), then raise vPilot's "connected" event
//   session IsConnected  → attached to liblink
//   session RawSend      → olink_client_write, then vPilot's raw-traffic event
//   session Disconnect   → olink_client_close, then vPilot's "disconnected" event
//   liblink to_client    → vPilot's own receive path (Feed), on the adapter's dispatcher thread
//   manager Auth         → no VATSIM token request: the password goes in the login packet, as on FSD
//   manager AutoServer   → no VATSIM server lookup
//   manager RefreshServers → one server entry, the openfsd network, instead of VATSIM's list
using System;
using System.Collections;
using System.Reflection;
using System.Threading.Tasks;
using HarmonyLib;

namespace Openfsd.Vpilot.Adapter
{
    internal static class Hooks
    {
        public const string ServerName = "openfsd";

        private static SessionTargets S;
        private static ManagerTargets M;
        private static LinkHost Link;
        private static Log L;

        public static void Install(Harmony h, SessionTargets s, ManagerTargets m, LinkHost link, Log log)
        {
            S = s;
            M = m;
            Link = link;
            L = log;
            link.Deliver = (session, text) => S.Feed.Invoke(session, new object[] { text });
            link.Closed = (session, why) => Ended(session);
            Patch(h, s.Connect, "Connect");
            Patch(h, s.IsConnected, "IsConnected");
            Patch(h, s.RawSend, "RawSend");
            Patch(h, s.Disconnect, "Disconnect");
            Patch(h, m.Auth, "Auth");
            Patch(h, m.AutoServer, "AutoServer");
            Patch(h, m.RefreshServers, "RefreshServers");
        }

        private static void Patch(Harmony h, MethodInfo target, string prefix)
        {
            h.Patch(target, prefix: new HarmonyMethod(typeof(Hooks).GetMethod(prefix, BindingFlags.Static | BindingFlags.NonPublic)));
        }

        // (host, port, challenge): the host and port are ignored; the network is the join link's.
        private static bool Connect(object __instance, bool __2)
        {
            S.ChallengeFlag.SetValue(__instance, __2);
            S.Remainder.SetValue(__instance, string.Empty);
            if (!Link.Open(__instance))
            {
                L.Write("adapter: liblink refused the client connection");
                S.RaiseError.Invoke(__instance, new object[] { "Connection failed: the openfsd link is not running" });
                S.RaiseConnectFailed.Invoke(__instance, null);
                return false;
            }
            L.Write("adapter: vPilot connected in-process");
            S.RaiseConnected.Invoke(__instance, null);
            return false;
        }

        private static bool IsConnected(ref bool __result)
        {
            __result = Link.Attached;
            return false;
        }

        private static bool RawSend(object __instance, string __0)
        {
            if (!Link.Attached)
                return false;
            Link.Write(__0);
            S.RaiseRawSent.Invoke(__instance, new object[] { __0 });
            return false;
        }

        private static bool Disconnect(object __instance)
        {
            S.ResetChallenge.Invoke(__instance, null);
            if (Link.Attached)
            {
                Link.Close();
                L.Write("adapter: vPilot disconnected");
                S.RaiseDisconnected.Invoke(__instance, null);
            }
            return false;
        }

        // liblink closed the client connection (logoff, kill, refused login): what vPilot sees
        // when the server closes the socket.
        private static void Ended(object session)
        {
            S.ResetChallenge.Invoke(session, null);
            S.RaiseDisconnected.Invoke(session, null);
        }

        private static bool Auth(object __instance, ref Task __result)
        {
            // vPilot would POST the CID and password to VATSIM and log in with the token it gets
            // back. On an openfsd network the password itself goes in the login packet (as with
            // any FSD client); liblink uses it once, inside the encrypted v2 session.
            M.Token.SetValue(__instance, M.Password(__instance));
            __result = Task.FromResult(true);
            return false;
        }

        private static bool AutoServer(ref Task<string> __result)
        {
            __result = Task.FromResult(ServerName);
            return false;
        }

        private static bool RefreshServers(object __instance)
        {
            IList list = M.Servers(__instance);
            list.Clear();
            object entry = Activator.CreateInstance(M.ServerEntry);
            M.ServerEntry.GetProperty("Name").SetValue(entry, ServerName);
            M.ServerEntry.GetProperty("Address").SetValue(entry, ServerName);
            list.Add(entry);
            object cfg = M.Config(__instance);
            if (cfg != null)
                cfg.GetType().GetProperty("ServerName").SetValue(cfg, ServerName);
            var ev = M.ServerListUpdated.GetValue(__instance) as Delegate;
            if (ev != null)
                ev.DynamicInvoke(__instance, EmptyArgs(ev));
            return false;
        }

        private static object EmptyArgs(Delegate ev)
        {
            Type t = ev.GetType().GetMethod("Invoke").GetParameters()[1].ParameterType;
            var f = t.GetField("Empty", BindingFlags.Public | BindingFlags.Static);
            return f != null ? f.GetValue(null) : Activator.CreateInstance(t);
        }
    }
}
