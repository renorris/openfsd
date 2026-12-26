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
using System.Linq;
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
                throw new HookException(Text.ManagedFitGateBool(instead.DeclaringType.Name + "." + instead.Name));
            var returns = target is MethodInfo ? ((MethodInfo)target).ReturnType : typeof(void);
            bool result = returns != typeof(void);
            if (refused != null && !returns.IsInstanceOfType(refused))
                throw new HookException(Text.ManagedFitGateRefused(instead.DeclaringType.Name + "." + instead.Name, refused.GetType().Name));
            host = h;
            lock (gates)
                gates[target] = new Gate { ByUser = byUser, Refused = refused };
            Put(target, HarmonyPatchType.Finalizer, typeof(Gates).GetMethod(result ? "AfterResult" : "After", Own), -1);
            Put(target, HarmonyPatchType.Prefix, typeof(Gates).GetMethod("Shut", Own), int.MinValue);
            Put(target, HarmonyPatchType.Prefix, typeof(Gates).GetMethod("Door", Own), int.MaxValue);
            Put(target, HarmonyPatchType.Prefix, instead, Priority.Normal);
        }

        // A transpiler that takes the client's own call out of a method which goes on running.
        internal static void PlaceInside(AdapterHost h, MethodBase target, MethodInfo transpiler)
        {
            host = h;
            Put(target, HarmonyPatchType.Transpiler, transpiler, -1);
        }

        // A method that opens a window: the client's own runs, until the adapter has failed.
        internal static void PlaceWindow(AdapterHost h, MethodBase opens, bool byUser)
        {
            host = h;
            lock (gates)
                gates[opens] = new Gate { ByUser = byUser };
            Put(opens, HarmonyPatchType.Prefix, typeof(Gates).GetMethod("Door", Own), int.MaxValue);
        }

        // ---- the hooks themselves ----
        //
        // Other code in the client's process, a plug-in for example, may use Harmony too, and its UnpatchAll
        // without a name takes away everyone's patches. Every gate would be gone, and nothing would have
        // failed. So the bootstrap asks once a second for a gate that has lost a hook, and ends the client
        // when there is one. What this does not cover is the time between two looks: for up to a second
        // the client's own code can run.

        private sealed class Hook
        {
            public MethodBase Target;
            public HarmonyPatchType Kind;
            public HarmonyMethod Method;
        }

        private static readonly List<Hook> hooks = new List<Hook>(); // those of one target follow each other

        private static void Put(MethodBase target, HarmonyPatchType kind, MethodInfo method, int priority)
        {
            var k = new Hook { Target = target, Kind = kind, Method = new HarmonyMethod(method) { priority = priority } };
            Patch(k);
            lock (hooks)
                hooks.Add(k);
        }

        private static void Patch(Hook k)
        {
            host.Harmony.Patch(k.Target, k.Kind == HarmonyPatchType.Prefix ? k.Method : null, null,
                k.Kind == HarmonyPatchType.Transpiler ? k.Method : null, k.Kind == HarmonyPatchType.Finalizer ? k.Method : null);
        }

        private static List<Hook> Missing()
        {
            Hook[] all;
            lock (hooks)
                all = hooks.ToArray();
            var missing = new List<Hook>();
            MethodBase target = null;
            Patches there = null;
            foreach (var k in all)
            {
                if (k.Target != target)
                    there = Read(target = k.Target);
                var kind = there == null ? null : k.Kind == HarmonyPatchType.Prefix ? there.Prefixes :
                    k.Kind == HarmonyPatchType.Transpiler ? there.Transpilers : there.Finalizers;
                if (kind == null || !kind.Any(p => p.owner == host.Harmony.Id && p.PatchMethod == k.Method.method))
                    missing.Add(k);
            }
            return missing;
        }

        private static Patches Read(MethodBase target)
        {
            try
            {
                return Harmony.GetPatchInfo(target);
            }
            catch (Exception)
            {
                return null; // written by a Harmony that ours cannot read: then ours is not in it
            }
        }

        // The first gate that is not whole any more, or null.
        internal static string Lost()
        {
            var k = Missing().FirstOrDefault();
            return k == null ? null : k.Target.DeclaringType + "." + k.Target.Name;
        }

        internal static void PutBack()
        {
            foreach (var k in Missing())
                Patch(k);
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
            host.Fail(Text.ManagedLogGateFault(e.ToString()));
            Refuse(target);
            return null;
        }

        private static void Refuse(MethodBase target)
        {
            // Some are asked many times a second whether the client is connected.
            if (Find(target).ByUser || Interlocked.Exchange(ref Find(target).Logged, 1) == 0)
            {
                string gate = target.DeclaringType + "." + target.Name;
                host.Log.Write(host.Ending ? Text.ManagedLogRefusedEnding(gate) : Text.ManagedLogRefused(gate));
            }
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
