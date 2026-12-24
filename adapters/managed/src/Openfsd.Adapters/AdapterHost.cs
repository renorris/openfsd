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

        // The network's account was given to the launcher (--cid): the client's own account settings do
        // not matter then.
        public bool HasAccount { get { return Options.Cid != 0; } }

        // Log in with the launcher's account when it has one, else with what the client's own settings
        // say. False: a session is up already, or a field is not valid.
        public bool Connect(OaLogin l)
        {
            if (HasAccount)
            {
                l.Cid = Options.Cid;
                l.Password = Options.Password ?? "";
                if (!string.IsNullOrEmpty(Options.RealName))
                    l.RealName = Options.RealName;
            }
            Log.Write("connect as " + l.Callsign + ", CID " + l.Cid);
            bool ok = Session.Connect(l);
            if (!ok)
                Log.Write("connect refused: a session is up already, or the callsign or CID is not valid");
            return ok;
        }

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
