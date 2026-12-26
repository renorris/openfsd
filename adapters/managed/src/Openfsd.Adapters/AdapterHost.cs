// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// What the glue works with inside the client's AppDomain.
using System;
using System.Reflection;
using System.Threading;
using HarmonyLib;

namespace Openfsd.Adapters
{
    public sealed partial class AdapterHost
    {
        public LaunchOptions Options { get; internal set; }
        public Log Log { get; internal set; }
        public OaSession Session { get; internal set; }
        internal Harmony Harmony { get; set; }
        public Assembly Client { get; internal set; }   // the client's program, loaded, not yet run

        public string ClientName { get; internal set; } // what users call it: "vatSys"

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
            Log.Write(Text.ManagedLogConnect(l.Callsign, l.Cid));
            bool ok = Session.Connect(l);
            if (!ok)
                Log.Write(Text.ManagedLogConnectRefused);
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

        // ---- hooks: the glue's own static methods, by name (any visibility) ----
        //
        // Every hook says what it is; there is no third kind. A Gate shuts one of the client's own ways to
        // a network: connecting by a button, menu, key, command line, plug-in or by itself, logging in,
        // sessions, the saved account, anything that asks that network's servers (Gates.cs). Everything
        // else is a Pass. When in doubt, it is a gate.

        // `instead` runs in the target's place, for as long as this process lives. It is written as a Harmony
        // prefix that returns a bool; what it returns does not matter. byUser: a click or key of the user
        // leads here, so a refusal is shown. `refused` is what the target returns then: by default no, nothing,
        // or a task that is done. A gate that cannot be placed ends the start, even if the glue catches
        // the exception.
        public void Gate(MethodBase target, Type hooks, string instead, bool byUser, object refused = null)
        {
            Placing(target, () => Gates.Place(this, target, Method(hooks, instead), byUser, refused));
        }

        // The same for a way that lies inside a method which has to go on running: the transpiler takes the
        // client's own call out for good.
        public void GateInside(MethodBase target, Type hooks, string transpiler)
        {
            Placing(target, () => Gates.PlaceInside(this, target, Method(hooks, transpiler)));
        }

        // Harmony's own rules: a prefix that returns true lets the client's code run, and an exception
        // reaches the client.
        public void Pass(MethodBase target, Type hooks, string prefix = null, string postfix = null, string transpiler = null)
        {
            Harmony.Patch(target, Hook(hooks, prefix), Hook(hooks, postfix), Hook(hooks, transpiler));
        }

        internal string OpenGate; // a gate that could not be placed

        private void Placing(MethodBase target, Action place)
        {
            try
            {
                place();
            }
            catch (Exception e)
            {
                string why = e.GetBaseException().Message;
                OpenGate = OpenGate ?? (target == null ? Text.ManagedFitGateUnknown(why) : Text.ManagedFitGate(target.DeclaringType + "." + target.Name, why));
                throw;
            }
        }

        private static MethodInfo Method(Type t, string name)
        {
            var m = t.GetMethod(name, BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic);
            if (m == null)
                throw new HookException(Text.ManagedFitNoMethod(t.Name + "." + name));
            return m;
        }

        private static HarmonyMethod Hook(Type t, string name)
        {
            return name == null ? null : new HarmonyMethod(Method(t, name));
        }

        // ---- when the adapter fails ----

        private int failed;

        public bool HasFailed { get { return Volatile.Read(ref failed) != 0; } }

        internal volatile bool Ending; // the client ends, and the session with it

        internal bool Closed { get { return HasFailed || Ending; } }

        // Shows the user one sentence, the client's way. Without it, and when it throws, a message box.
        public Action<string> Say;

        // The adapter cannot go on: from now on every gate refuses, and the network sees the user leave. For
        // the rest of the process; there is no way back. From any thread, more than once.
        public void Fail(string why)
        {
            if (Interlocked.Exchange(ref failed, 1) != 0)
                return;
            Log.Write(Text.ManagedLogTurnedOff(why));
            var s = Session;
            if (s != null) // logging off takes a moment, and this may be the client's window
                new Thread(s.Dispose) { Name = "log off", IsBackground = true }.Start();
            CloseAccountWindows();
            EndSweatbox(false);
            try
            {
                Failing?.Invoke();
            }
            catch (Exception e)
            {
                Log.Write(Text.ManagedLogGlueTold(e.ToString()));
            }
        }

        partial void CloseAccountWindows(); // AccountWindows.cs
        partial void EndSweatbox(bool wait); // Sweatbox.cs

        internal void CloseWindows() // of ours, at the client's end
        {
            EndSweatbox(true);
        }

        internal Action Failing;

        internal void SayStopped()
        {
            string s = NetText.Stopped(ClientName);
            try
            {
                if (Say != null)
                {
                    Say(s);
                    return;
                }
            }
            catch (Exception e)
            {
                Log.Write(Text.ManagedLogMessage(e.ToString()));
            }
            MessageBoxW(IntPtr.Zero, s, ClientName, 0x10030); // a warning, in front
        }

        [System.Runtime.InteropServices.DllImport("user32.dll", CharSet = System.Runtime.InteropServices.CharSet.Unicode)]
        private static extern int MessageBoxW(IntPtr owner, string text, string title, uint type);
    }
}
