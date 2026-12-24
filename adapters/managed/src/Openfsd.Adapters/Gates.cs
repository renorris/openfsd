// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The client's own ways to a network stay shut. A client keeps the server and account its user has for
// another network; if the adapter ever got out of the way, a press on Connect would use them. So every
// method of the client that connects, logs in, opens or keeps a session, uses the saved account or asks
// one of that network's servers is a gate: its own code never runs again in this process, whatever
// state the adapter is in and whatever the glue's method does.
//
// The glue's method runs in its place. If that throws, the adapter has failed: it logs off, for good,
// and from then on every gate refuses without running anything. A gate that a user's click leads to
// says so in one sentence (AdapterHost.Say). Once the client ends, they refuse in silence.
using System;
using System.Collections.Generic;
using System.Reflection;
using System.Threading;
using System.Threading.Tasks;
using HarmonyLib;

namespace Openfsd.Adapters
{
    internal static class Gates
    {
        private const BindingFlags Own = BindingFlags.Static | BindingFlags.NonPublic;

        private sealed class Gate
        {
            public bool ByUser;
            public object Refused; // what a refused call returns; null: Nothing()
            public int Logged;
        }

        private static readonly Dictionary<MethodBase, Gate> gates = new Dictionary<MethodBase, Gate>();
        private static AdapterHost host;

        internal static void Place(AdapterHost h, MethodBase target, MethodInfo instead, bool byUser, object refused)
        {
            // Only a method that returns a bool is skipped by Harmony when one before it says stop.
            if (instead.ReturnType != typeof(bool))
                throw new HookException("gate " + instead.DeclaringType.Name + "." + instead.Name + " has to return a bool");
            var returns = target is MethodInfo ? ((MethodInfo)target).ReturnType : typeof(void);
            bool result = returns != typeof(void);
            if (refused != null && !returns.IsInstanceOfType(refused))
                throw new HookException("gate " + instead.DeclaringType.Name + "." + instead.Name + ": a refused call cannot return a " + refused.GetType().Name);
            host = h;
            lock (gates)
                gates[target] = new Gate { ByUser = byUser, Refused = refused };
            h.Harmony.Patch(target, finalizer: new HarmonyMethod(typeof(Gates).GetMethod(result ? "AfterResult" : "After", Own)));
            h.Harmony.Patch(target, new HarmonyMethod(typeof(Gates).GetMethod("Shut", Own)) { priority = int.MinValue });
            h.Harmony.Patch(target, new HarmonyMethod(typeof(Gates).GetMethod("Door", Own)) { priority = int.MaxValue });
            h.Harmony.Patch(target, new HarmonyMethod(instead) { priority = Priority.Normal });
        }

        // A method that opens a window: the client's own runs, until the adapter has failed.
        internal static void PlaceWindow(AdapterHost h, MethodBase opens, bool byUser)
        {
            host = h;
            lock (gates)
                gates[opens] = new Gate { ByUser = byUser };
            h.Harmony.Patch(opens, new HarmonyMethod(typeof(Gates).GetMethod("Door", Own)) { priority = int.MaxValue });
        }

        // First: nothing of the glue runs once the adapter has failed.
        private static bool Door(MethodBase __originalMethod)
        {
            if (!host.Closed)
                return true;
            Refuse(__originalMethod);
            return false;
        }

        // Last: whatever the glue's method returned, the client's own does not run.
        private static bool Shut()
        {
            return false;
        }

        // Always, also after an exception, which can only be the glue's: the client's code did not run.
        private static Exception After(Exception __exception, MethodBase __originalMethod)
        {
            return Settle(__exception, __originalMethod);
        }

        private static Exception AfterResult(Exception __exception, MethodBase __originalMethod, ref object __result)
        {
            var e = Settle(__exception, __originalMethod);
            if (host.Closed)
                __result = Find(__originalMethod).Refused ?? Nothing(((MethodInfo)__originalMethod).ReturnType);
            return e;
        }

        private static Exception Settle(Exception e, MethodBase target)
        {
            if (e == null || e is ThreadAbortException) // the client's domain ends
                return e;
            host.Fail("a gate: " + e);
            Refuse(target);
            return null;
        }

        private static void Refuse(MethodBase target)
        {
            // Some are asked many times a second whether the client is connected.
            if (Find(target).ByUser || Interlocked.Exchange(ref Find(target).Logged, 1) == 0)
                host.Log.Write((host.Ending ? "refused, the client is ending: " : "refused, the adapter has stopped working: ") + target.DeclaringType + "." + target.Name);
            if (Find(target).ByUser && !host.Ending) // nobody is there to read it, and a message box would keep the client from ending
                host.SayStopped();
        }

        private static Gate Find(MethodBase target)
        {
            lock (gates)
                return gates[target];
        }

        // What a refused method returns: no, nothing, an empty list, and a task that is done.
        internal static object Nothing(Type t)
        {
            if (t == typeof(string))
                return "";
            if (t == typeof(Task))
                return Task.FromResult(false);
            if (t.IsGenericType && t.GetGenericTypeDefinition() == typeof(Task<>))
            {
                var of = t.GetGenericArguments()[0];
                return typeof(Task).GetMethod("FromResult").MakeGenericMethod(of).Invoke(null, new[] { Nothing(of) });
            }
            if (t.IsArray)
                return Array.CreateInstance(t.GetElementType(), new int[t.GetArrayRank()]);
            if (t.IsValueType || (t.IsGenericType && t.GetGenericTypeDefinition() == typeof(List<>)))
                return Activator.CreateInstance(t);
            return null;
        }
    }
}
