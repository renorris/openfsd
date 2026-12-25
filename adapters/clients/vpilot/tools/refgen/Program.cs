// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using Mono.Cecil;
using Mono.Cecil.Cil;

static class P
{
    static IEnumerable<TypeDefinition> All(IEnumerable<TypeDefinition> ts) => ts.SelectMany(t => new[] { t }.Concat(All(t.NestedTypes)));

    static string Name(TypeReference t)
    {
        if (t is GenericInstanceType g)
            return Regex.Replace(g.ElementType.Name, "`.*", "") + "<" + string.Join(",", g.GenericArguments.Select(Name)) + ">";
        if (t is IModifierType mod) return Name(mod.ElementType);
        if (t is ByReferenceType b) return "ref " + Name(b.ElementType);
        if (t is ArrayType a) return Name(a.ElementType) + "[]";
        return t.Name;
    }

    static string Sig(MethodDefinition m) => Name(m.ReturnType) + "(" + string.Join(",", m.Parameters.Select(p => Name(p.ParameterType))) + ")";

    static int Main(string[] a)
    {
        if (a[0] == "declare") return Declare.Run(a[1], a[2], a[3]);
        var res = new DefaultAssemblyResolver();
        res.AddSearchDirectory(Path.GetDirectoryName(Path.GetFullPath(a[1])));
        var asm = AssemblyDefinition.ReadAssembly(a[1], new ReaderParameters { AssemblyResolver = res, InMemory = true });
        if (a[0] == "stubs") // refgen stubs SimConnect.dll testsim.dll Sim.cs: every stub has one method to stand for
        {
            var lib = asm.MainModule.Types.Single(t => t.Name == "SimConnect");
            var sim = AssemblyDefinition.ReadAssembly(a[2], new ReaderParameters { AssemblyResolver = res, InMemory = true });
            int wrong = 0, count = 0;
            Action<bool, string> want = (good, what) => { count++; if (!good) { wrong++; Console.WriteLine("BAD " + what); } };
            want(lib.Methods.Count(m => m.Name == ".ctor" && m.Parameters.Count == 5) == 1, "constructor");
            foreach (var m in All(sim.MainModule.Types).Single(t => t.Name == "Stubs").Methods.Where(m => m.IsStatic && !m.HasGenericParameters && m.Parameters.Count > 0 && m.Parameters[0].ParameterType.Name == "SimConnect" && m.Name != "Construct"))
            {
                string sig = string.Join(",", m.Parameters.Skip(1).Select(p => Name(p.ParameterType)));
                want(lib.Methods.Count(x => x.Name == m.Name && !x.HasGenericParameters && x.HasThis && string.Join(",", x.Parameters.Select(p => Name(p.ParameterType))) == sig) == 1, m.Name + "(" + sig + "): " + string.Join(" | ", lib.Methods.Where(x => x.Name == m.Name).Select(Sig)));
            }
            want(lib.Methods.Count(m => m.Name == "RegisterDataDefineStruct" && m.HasGenericParameters) == 1, "RegisterDataDefineStruct");
            foreach (Match m in Regex.Matches(File.ReadAllText(a[3]), @"On<SimConnect\.(\w+)>\(""(\w+)""\)"))
                want(lib.Fields.Count(f => f.Name == "<backing_store>" + m.Groups[2].Value && f.FieldType.Name == m.Groups[1].Value) == 1, "event " + m.Value + ": " + string.Join(" | ", lib.Fields.Where(f => f.Name.Contains(m.Groups[2].Value)).Select(f => f.FieldType.Name + " " + f.Name)));
            Console.WriteLine(count + " stubs and events checked, " + wrong + " bad");
            return wrong == 0 ? 0 : 1;
        }
        if (a[0] == "calls") // refgen calls PROGRAM TYPE: who calls the members of TYPE
        {
            foreach (var m in All(asm.MainModule.Types).SelectMany(t => t.Methods).Where(m => m.HasBody))
            {
                var l = m.Body.Instructions.Where(i => i.Operand is MethodReference r && r.DeclaringType.Name == a[2]).Select(i => i.OpCode.Name + " " + ((MethodReference)i.Operand).Name).Distinct().ToList();
                if (l.Count > 0) Console.WriteLine(m.DeclaringType.FullName + "." + m.Name + " " + Sig(m) + (m.HasGenericParameters ? " GENERIC" : "") + ": " + string.Join(", ", l));
            }
            return 0;
        }
        if (a[0] == "voice") // refgen voice GeoVR.Client.dll: the one way to a voice server
        {
            var u = asm.MainModule.Types.Where(t => t.Name.Contains("Client")).ToList();
            foreach (var t in u)
                Console.WriteLine(t.FullName + " : " + t.BaseType?.FullName + "  " + string.Join("; ", t.Methods.Where(m => m.Name.Contains("onnect") || m.Name.Contains("Auth")).Select(m => m.Name + " " + Sig(m))));
            return 0;
        }
        if (a[0] == "strip")
        {
            var mod = asm.MainModule;
            mod.Resources.Clear();
            var global = mod.Types.First(t => t.Name == "<Module>");
            foreach (var m in global.Methods.ToList()) global.Methods.Remove(m);
            foreach (var f in global.Fields.ToList()) global.Fields.Remove(f);
            foreach (var t in All(mod.Types))
            {
                t.CustomAttributes.Clear(); t.SecurityDeclarations.Clear();
                foreach (var f in t.Fields) { f.CustomAttributes.Clear(); if (f.InitialValue != null && f.InitialValue.Length > 0) f.InitialValue = new byte[0]; f.Attributes &= ~FieldAttributes.HasFieldRVA; }
                foreach (var m in t.Methods)
                {
                    m.CustomAttributes.Clear();
                    if (m.IsAbstract || !m.HasBody && !m.IsNative) continue;
                    m.ImplAttributes &= ~(MethodImplAttributes.Native | MethodImplAttributes.Unmanaged);
                    m.Body = new MethodBody(m);
                    m.Body.Instructions.Add(Instruction.Create(OpCodes.Ldnull));
                    m.Body.Instructions.Add(Instruction.Create(OpCodes.Throw));
                }
            }
            asm.EntryPoint = null;
            mod.Kind = ModuleKind.Dll;
            mod.Attributes = (mod.Attributes | ModuleAttributes.ILOnly) & ~ModuleAttributes.StrongNameSigned;
            asm.Write(a[2]);
            Console.WriteLine(Path.GetFileName(a[2]) + ": " + asm.Name.FullName);
            return 0;
        }
        if (a[0] == "names")
        {
            foreach (var t in All(asm.MainModule.Types).Where(t => a.Skip(2).Contains(t.FullName)))
            {
                Console.WriteLine("== " + t.FullName + " " + (t.IsPublic || t.IsNestedPublic ? "public" : "NOT public"));
                foreach (var f in t.Fields) Console.WriteLine("  F " + (f.IsPublic ? "+" : "-") + f.Name + " " + Name(f.FieldType));
                foreach (var e in t.Events) Console.WriteLine("  E " + e.Name + " " + Name(e.EventType) + " <- " + ((e.AddMethod.Body.Instructions.First(i => i.OpCode == OpCodes.Ldfld).Operand as FieldReference).Name));
                foreach (var m in t.Methods.Where(m => !m.IsAddOn && !m.IsRemoveOn)) Console.WriteLine("  M " + (m.IsPublic ? "+" : "-") + m.Name + " " + Sig(m));
            }
            return 0;
        }
        // check: lines like  P("em", "a2", "Dictionary<hm,ej>")  and  P("em", "n", "Void()")
        int bad = 0, n = 0;
        var types = All(asm.MainModule.Types).ToDictionary(t => t.FullName);
        foreach (Match m in Regex.Matches(File.ReadAllText(a[2]), "P\\(\"([^\"]+)\", \"([^\"]+)\", \"([^\"]+)\"\\)"))
        {
            n++;
            string t = m.Groups[1].Value, name = m.Groups[2].Value, sig = m.Groups[3].Value;
            bool ok = types.TryGetValue(t, out var d) && (sig.Contains("(") ? d.Methods.Count(x => x.Name == name && Sig(x) == sig) == 1 : d.Fields.Count(x => x.Name == name && Name(x.FieldType) == sig) == 1);
            if (!ok) { bad++; Console.WriteLine("MISSING " + t + "." + name + " : " + sig); }
        }
        Console.WriteLine(n + " private members checked, " + bad + " missing");
        return bad == 0 && n > 0 ? 0 : 1;
    }
}
