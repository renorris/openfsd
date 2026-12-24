// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// What the glue works with inside the client's AppDomain.
using System;
using System.Reflection;
using HarmonyLib;

namespace Openfsd.Adapters
{
    public sealed class AdapterHost
    {
        public LaunchOptions Options { get; internal set; }
        public Log Log { get; internal set; }
        public OaSession Session { get; internal set; }
        public Harmony Harmony { get; internal set; }
        public Assembly Client { get; internal set; }   // the client's program, loaded, not yet run

        public string ClientDir { get { return Options.ClientDir; } }
        public string StateDir { get { return Options.StateDir; } }

        // Log in with the launcher's account: the CID, password and name in `l` are filled in here. What
        // the client's own settings hold is an account of another network, and is never read or sent.
        // False: a session is up already, or a field is not valid.
        public bool Connect(OaLogin l)
        {
            l.Cid = Options.Cid;
            l.Password = Options.Password ?? "";
            l.RealName = Options.RealName ?? "";
            Log.Write("connect as " + l.Callsign + ", CID " + l.Cid);
            bool ok = Session.Connect(l);
            if (!ok)
                Log.Write("connect refused: a session is up already, or the callsign or CID is not valid");
            return ok;
        }

        // For a client that restarts itself: call this instead of what it does. The session logs off, the
        // client ends, and the launcher starts it again with the same command line and account; to the
        // openfsd client it is the same start, still running. From any thread, also from a catch block. It
        // returns at once, and the client's windows go; what the caller does then is cut off soon after.
        public void RestartClient()
        {
            Restart();
        }

        internal Action Restart;

        // Shown by the openfsd client's launcher (status.json "error"); null clears it.
        public string UserError { get; set; }

        // Harmony patches with the glue's own static methods, by name (any visibility).
        public void Patch(MethodBase target, Type hooks, string prefix = null, string postfix = null, string transpiler = null)
        {
            Harmony.Patch(target, Hook(hooks, prefix), Hook(hooks, postfix), Hook(hooks, transpiler));
        }

        private static HarmonyMethod Hook(Type t, string name)
        {
            if (name == null)
                return null;
            var m = t.GetMethod(name, BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic);
            if (m == null)
                throw new HookException("no hook method " + t.Name + "." + name);
            return new HarmonyMethod(m);
        }
    }
}
