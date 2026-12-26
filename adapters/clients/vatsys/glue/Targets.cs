// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The members of vatSys the glue uses, each written as one string: type, two colons, and the field's
// name or the method's with its parameter types, with type names as in the metadata. All are found at Install, before
// any of the client's code runs, and a missing one stops the start (HookException). ../tools/check
// reads the same strings out of this directory's files and looks them up in the real program.
using System;
using System.Linq;
using System.Reflection;
using HarmonyLib;
using Openfsd.Adapters;

namespace Openfsd.Vatsys
{
    internal static class Targets
    {
        private static Assembly client;

        public static void Use(Assembly program)
        {
            client = program;
        }

        public static Type Type(string name)
        {
            string clr = name.Replace('/', '+');
            if (clr.StartsWith("RossCarlson.", StringComparison.Ordinal))
                return typeof(RossCarlson.Vatsim.Network.FSDSession).Assembly.GetType(clr, false) ?? throw new HookException(Openfsd.Adapters.Text.ManagedFitNoType(name));
            if (clr == "GeoVR.Connection.BotHelper2") // a library of its own
                return Assembly.Load(clr).GetType(clr, false) ?? throw new HookException(Openfsd.Adapters.Text.ManagedFitNoType(name));
            if (clr.StartsWith("GeoVR.Connection.", StringComparison.Ordinal))
                return typeof(GeoVR.Connection.ClientConnection).Assembly.GetType(clr, false) ?? throw new HookException(Openfsd.Adapters.Text.ManagedFitNoType(name));
            return client.GetType(clr, false) ?? throw new HookException(Openfsd.Adapters.Text.ManagedFitNoType(name));
        }

        public static FieldInfo Field(string spec)
        {
            string type, member;
            Split(spec, out type, out member);
            return Type(type).GetField(member, Il.All) ?? throw new HookException(Openfsd.Adapters.Text.ManagedFitNoField(spec));
        }

        public static MethodInfo Method(string spec)
        {
            return (MethodInfo)Find(spec);
        }

        public static ConstructorInfo Constructor(string spec)
        {
            return (ConstructorInfo)Find(spec);
        }

        private static MethodBase Find(string spec)
        {
            string type, member;
            Split(spec, out type, out member);
            string name = member.Substring(0, member.IndexOf('('));
            var all = name == ".ctor"
                ? Type(type).GetConstructors(Il.Inst).Cast<MethodBase>()
                : Type(type).GetMethods(Il.All).Where(m => m.Name == name);
            return Il.One(all.Where(m => name + "(" + string.Join(",", m.GetParameters().Select(p => Name(p.ParameterType)).ToArray()) + ")" == member),
                spec);
        }

        // The body of an async method: the compiler moved it into a class of its own.
        public static MethodInfo Body(string spec)
        {
            return Il.One(Il.StateMachine(Method(spec)).Where(m => m.Name == "MoveNext"), Text.FitBody(spec));
        }

        // As in the metadata: List`1<vatsys.Sector>, Outer/Inner, T[], T&.
        private static string Name(Type t)
        {
            if (t.IsByRef)
                return Name(t.GetElementType()) + "&";
            if (t.IsArray)
                return Name(t.GetElementType()) + "[]";
            if (t.IsGenericType)
                return t.GetGenericTypeDefinition().FullName.Replace('+', '/') + "<" + string.Join(",", t.GetGenericArguments().Select(Name).ToArray()) + ">";
            return (t.FullName ?? t.Name).Replace('+', '/');
        }

        private static void Split(string spec, out string type, out string member)
        {
            int i = spec.IndexOf("::", StringComparison.Ordinal);
            type = spec.Substring(0, i);
            member = spec.Substring(i + 2);
        }
    }

    // Calls and texts exchanged inside a method. Each must be there: a build without it is another build.
    internal static class Swap
    {
        private sealed class Change
        {
            public MethodBase In;
            public Func<CodeInstruction, bool> Is;
            public Func<CodeInstruction> New;
            public int Done;
        }

        private static readonly System.Collections.Generic.List<Change> Changes = new System.Collections.Generic.List<Change>();

        // In method `where`, every call of declaring.name becomes a call of our own static method `with`,
        // which takes and returns the same.
        public static void Call(AdapterHost host, MethodBase where, string declaring, string name, Type hooks, string with)
        {
            Call(host, where, declaring, name, hooks, with, false);
        }

        // The same for a call that would leave this network, or the adapter.
        public static void Gate(AdapterHost host, MethodBase where, string declaring, string name, Type hooks, string with)
        {
            Call(host, where, declaring, name, hooks, with, true);
        }

        private static void Call(AdapterHost host, MethodBase where, string declaring, string name, Type hooks, string with, bool gate)
        {
            var to = hooks.GetMethod(with, BindingFlags.Static | BindingFlags.NonPublic | BindingFlags.Public) ?? throw new HookException(Openfsd.Adapters.Text.ManagedFitNoMethod(with));
            Add(host, gate, where, declaring + "." + name,
                i => i.operand is MethodInfo m && m.Name == name && m.DeclaringType != null && m.DeclaringType.FullName == declaring,
                () => new CodeInstruction(System.Reflection.Emit.OpCodes.Call, to));
        }

        public static void Text(AdapterHost host, MethodBase where, string from, string to)
        {
            Add(host, false, where, "\"" + from + "\"", i => i.opcode == System.Reflection.Emit.OpCodes.Ldstr && (string)i.operand == from,
                () => new CodeInstruction(System.Reflection.Emit.OpCodes.Ldstr, to));
        }

        private static void Add(AdapterHost host, bool gate, MethodBase where, string what, Func<CodeInstruction, bool> matches, Func<CodeInstruction> with)
        {
            var c = new Change { In = where, Is = matches, New = with };
            Changes.Add(c);
            if (gate)
                host.GateInside(where, typeof(Swap), "Exchange");
            else
                host.Pass(where, typeof(Swap), transpiler: "Exchange");
            if (c.Done == 0)
                throw new HookException(Openfsd.Text.FitUnused(where.Name, what));
        }

        private static System.Collections.Generic.IEnumerable<CodeInstruction> Exchange(System.Collections.Generic.IEnumerable<CodeInstruction> code, MethodBase original)
        {
            var mine = Changes.Where(c => c.In == original).ToList();
            foreach (var i in code)
            {
                var c = mine.FirstOrDefault(x => x.Is(i));
                if (c == null)
                {
                    yield return i;
                    continue;
                }
                c.Done++;
                var n = c.New();
                n.labels.AddRange(i.labels);
                n.blocks.AddRange(i.blocks);
                yield return n;
            }
        }
    }
}
