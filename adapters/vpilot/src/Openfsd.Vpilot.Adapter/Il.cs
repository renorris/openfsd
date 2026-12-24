// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Small helpers for finding hook targets in an obfuscated assembly by shape: signatures, the
// framework methods a body calls, the string literals it loads. Nothing here depends on the
// obfuscated names, which change from build to build.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using System.Reflection.Emit;
using System.Runtime.CompilerServices;
using HarmonyLib;

namespace Openfsd.Vpilot.Adapter
{
    internal struct Ins
    {
        public OpCode Op;
        public object Arg;
    }

    internal static class Il
    {
        public const BindingFlags All = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance |
                                        BindingFlags.Static | BindingFlags.DeclaredOnly;
        public const BindingFlags Inst = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance |
                                         BindingFlags.DeclaredOnly;

        private static readonly Dictionary<MethodBase, List<Ins>> Cache = new Dictionary<MethodBase, List<Ins>>();

        public static List<Ins> Body(MethodBase m)
        {
            List<Ins> body;
            if (Cache.TryGetValue(m, out body))
                return body;
            body = new List<Ins>();
            try
            {
                if (m.GetMethodBody() != null)
                    foreach (var kv in PatchProcessor.ReadMethodBody(m))
                        body.Add(new Ins { Op = kv.Key, Arg = kv.Value });
            }
            catch (Exception)
            {
                // Bodies the reader cannot resolve are simply not candidates.
                body.Clear();
            }
            Cache[m] = body;
            return body;
        }

        // The assembly's types, skipping any that cannot be loaded.
        public static IEnumerable<Type> Types(Assembly a)
        {
            try
            {
                return a.GetTypes();
            }
            catch (ReflectionTypeLoadException e)
            {
                return e.Types.Where(t => t != null);
            }
        }

        // Members of t, or none when listing them needs an assembly that is not there (vPilot's
        // simulator class refers to the SimConnect wrapper, for instance).
        public static FieldInfo[] Fields(Type t)
        {
            try
            {
                return t.GetFields(Inst);
            }
            catch (Exception)
            {
                return new FieldInfo[0];
            }
        }

        public static MethodInfo[] Methods(Type t)
        {
            try
            {
                return t.GetMethods(Inst);
            }
            catch (Exception)
            {
                return new MethodInfo[0];
            }
        }

        public static bool IsCall(Ins i)
        {
            return i.Op == OpCodes.Call || i.Op == OpCodes.Callvirt || i.Op == OpCodes.Newobj;
        }

        // The body calls declaring.name (any overload).
        public static bool Calls(MethodBase m, Type declaring, string name)
        {
            return Body(m).Any(i => IsCall(i) && i.Arg is MethodBase c && c.DeclaringType == declaring && c.Name == name);
        }

        public static bool LoadsString(MethodBase m, string s)
        {
            return Body(m).Any(i => i.Op == OpCodes.Ldstr && (i.Arg as string) == s);
        }

        // The methods of the async state machine behind m (the body proper is in one of them).
        public static IEnumerable<MethodInfo> StateMachine(MethodInfo m)
        {
            var a = m.GetCustomAttribute<AsyncStateMachineAttribute>();
            if (a == null)
                return Enumerable.Empty<MethodInfo>();
            return a.StateMachineType.GetMethods(All);
        }

        public static bool Is(MethodInfo m, Type ret, params Type[] args)
        {
            if (m.ReturnType != ret)
                return false;
            var p = m.GetParameters();
            if (p.Length != args.Length)
                return false;
            for (int i = 0; i < p.Length; i++)
                if (p[i].ParameterType != args[i])
                    return false;
            return true;
        }

        // Instance methods of t called from m's body, in order.
        public static List<MethodInfo> CallsTo(MethodBase m, Type t)
        {
            var r = new List<MethodInfo>();
            foreach (var i in Body(m))
                if (IsCall(i) && i.Arg is MethodInfo c && c.DeclaringType == t && !c.IsStatic)
                    r.Add(c);
            return r;
        }

        public static T One<T>(IEnumerable<T> xs, string what) where T : class
        {
            var l = xs.Distinct().ToList();
            if (l.Count != 1)
                throw new HookException(string.Format("{0}: found {1} candidates, expected 1", what, l.Count));
            return l[0];
        }

        // The topic of a bbv EventBroker [EventPublication("topic")] or [EventSubscription("topic", ...)] attribute.
        public static string Topic(MemberInfo m, string attributeName)
        {
            foreach (var a in m.GetCustomAttributesData())
                if (a.AttributeType.Name == attributeName && a.ConstructorArguments.Count > 0)
                    return a.ConstructorArguments[0].Value as string;
            return null;
        }

        // The field behind a field-like event: its add accessor loads it first.
        public static FieldInfo EventField(EventInfo e)
        {
            foreach (var i in Body(e.GetAddMethod(true)))
                if (i.Op == OpCodes.Ldfld && i.Arg is FieldInfo f)
                    return f;
            throw new HookException("no backing field for event " + e.Name);
        }
    }

    public sealed class HookException : Exception
    {
        public HookException(string message) : base(message)
        {
        }
    }
}
