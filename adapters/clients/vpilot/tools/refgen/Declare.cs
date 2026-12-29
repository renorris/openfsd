// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// refgen declare GLUE.dll[,SIM.dll] CLIENT_DIR ASSEMBLY > ../../standin/ASSEMBLY.il
//
// The declarations the glue uses of one of the client's libraries, as IL to compile the glue against: every type
// and member that a built glue (and tests/sim) refers to, every member of an interface that it implements, and the types
// in their signatures. No method has a body but "throw null". IL and not C#, because C# cannot say some of the names and
// signatures. The glue for xPilot on macOS has its declarations from here too (adapters/clients/xpilot/macos/standin/).
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Mono.Cecil;

static class Declare
{
    static AssemblyDefinition lib;
    static Dictionary<string, TypeDefinition> defs;
    static readonly HashSet<string> types = new HashSet<string>(), members = new HashSet<string>();
    static readonly SortedDictionary<string, AssemblyNameReference> outside = new SortedDictionary<string, AssemblyNameReference>(StringComparer.Ordinal);
    static readonly StringWriter body = new StringWriter();

    static IEnumerable<TypeDefinition> All(IEnumerable<TypeDefinition> ts) => ts.SelectMany(t => new[] { t }.Concat(All(t.NestedTypes)));

    static string Scope(TypeReference t)
    {
        while (t.DeclaringType != null) t = t.DeclaringType;
        return t.Scope is AssemblyNameReference a ? a.Name : t.Module.Assembly.Name.Name;
    }

    static string Q(string n) => "'" + n + "'";

    static string Hex(byte[] b) => string.Join(" ", b.Select(x => x.ToString("X2")));

    // A type used by what is declared is declared too, with what it derives from.
    static void Use(TypeReference t)
    {
        if (t == null || t is GenericParameter) return;
        if (t is GenericInstanceType g) foreach (var a in g.GenericArguments) Use(a);
        else if (t is IModifierType m) { Use(m.ElementType); return; }
        else if (t is TypeSpecification s) { Use(s.ElementType); return; }
        t = t.GetElementType();
        if (t.IsPrimitive || Scope(t) != lib.Name.Name || !types.Add(t.FullName)) return;
        Use(defs[t.FullName].DeclaringType);
        Use(defs[t.FullName].BaseType);
        if (defs[t.FullName].IsInterface) foreach (var i in defs[t.FullName].Interfaces) Use(i.InterfaceType);
    }

    // An interface that the glue implements, whole: its compiler has to see that nothing is missing.
    static void Implemented(TypeReference t)
    {
        if (Scope(t) != lib.Name.Name) return;
        Use(t);
        var d = defs[t.GetElementType().FullName];
        foreach (var m in d.Methods) Member(m);
        foreach (var i in d.Interfaces) Implemented(i.InterfaceType);
    }

    static void Member(MethodDefinition m)
    {
        members.Add(m.FullName);
        Use(m.ReturnType);
        foreach (var p in m.Parameters) Use(p.ParameterType);
    }

    static string Name(TypeReference t)
    {
        if (t.DeclaringType != null) return Name(t.DeclaringType) + "/" + Q(t.Name);
        string n = (t.Namespace == "" ? "" : t.Namespace + ".") + Q(t.Name), s = Scope(t);
        if (s == lib.Name.Name) return n;
        outside[s] = (AssemblyNameReference)t.Scope;
        return "[" + s + "]" + n;
    }

    static string Sig(TypeReference t)
    {
        switch (t)
        {
            case GenericParameter p: return (p.Type == GenericParameterType.Method ? "!!" : "!") + p.Position;
            case ArrayType a: return Sig(a.ElementType) + "[]";
            case ByReferenceType b: return Sig(b.ElementType) + "&";
            case OptionalModifierType o: return Sig(o.ElementType) + " modopt(" + Name(o.ModifierType) + ")";
            case RequiredModifierType r: return Sig(r.ElementType) + " modreq(" + Name(r.ModifierType) + ")";
            case GenericInstanceType g: return (g.ElementType.IsValueType ? "valuetype " : "class ") + Name(g.ElementType) + "<" + string.Join(", ", g.GenericArguments.Select(Sig)) + ">";
            case TypeSpecification x: throw new NotSupportedException(x.FullName);
        }
        switch (t.MetadataType)
        {
            case MetadataType.Void: return "void";
            case MetadataType.Boolean: return "bool";
            case MetadataType.Byte: return "uint8";
            case MetadataType.Int16: return "int16";
            case MetadataType.UInt16: return "uint16";
            case MetadataType.Int32: return "int32";
            case MetadataType.UInt32: return "uint32";
            case MetadataType.Int64: return "int64";
            case MetadataType.UInt64: return "uint64";
            case MetadataType.Single: return "float32";
            case MetadataType.Double: return "float64";
            case MetadataType.String: return "string";
            case MetadataType.Object: return "object";
        }
        return (t.IsValueType ? "valuetype " : "class ") + Name(t);
    }

    static string Head(MethodDefinition m, string name) =>
        (m.IsStatic ? "" : "instance ") + Sig(m.ReturnType) + " " + name + "(" + string.Join(", ", m.Parameters.Select(p => Sig(p.ParameterType))) + ")";

    // the same with what a caller's compiler has to see: names, "out", and that an argument may be left out
    static string Declared(MethodDefinition m, string name) =>
        (m.IsStatic ? "" : "instance ") + Sig(m.ReturnType) + " " + name + "(" + string.Join(", ", m.Parameters.Select(p =>
            (p.IsOut ? "[out] " : "") + (p.IsOptional ? "[opt] " : "") + Sig(p.ParameterType) + (p.Name == "" ? "" : " " + Q(p.Name)))) + ")";

    static string Constant(object v)
    {
        switch (v)
        {
            case null: return "nullref";
            case bool b: return "bool(" + (b ? "true" : "false") + ")";
            case string s when !s.Contains('"') && !s.Contains('\\'): return "\"" + s + "\"";
            case int n: return "int32(" + n + ")";
            case byte n: return "uint8(" + n + ")";
        }
        throw new NotSupportedException("a default of " + v.GetType());
    }

    static string Defaults(MethodDefinition m) =>
        string.Concat(m.Parameters.Where(p => p.HasConstant).Select(p => ".param [" + (p.Index + 1) + "] = " + Constant(p.Constant) + " "));

    // "params"
    static string Params(MethodDefinition m) => string.Concat(m.Parameters.Where(p => p.CustomAttributes.Any(a => a.AttributeType.Name == "ParamArrayAttribute"))
        .Select(p => ".param [" + (p.Index + 1) + "] .custom instance void " + Name(p.CustomAttributes.First(a => a.AttributeType.Name == "ParamArrayAttribute").AttributeType) + "::.ctor() = (01 00 00 00) "));

    static string Implements(TypeDefinition d)
    {
        var l = d.Interfaces.Select(x => x.InterfaceType).Where(x => d.IsInterface || types.Contains(x.FullName)).Select(Name).ToList();
        return l.Count == 0 ? "" : " implements " + string.Join(", ", l);
    }

    static void Type(TypeDefinition d, string ind)
    {
        string kind = d.IsInterface ? "interface abstract " : (d.IsAbstract ? "abstract " : "") + (d.IsSealed ? "sealed " : "");
        body.WriteLine(ind + ".class " + (d.IsNested ? "nested " : "") + "public " + kind + (d.IsNested ? Q(d.Name) : Name(d)) +
                       (d.BaseType == null ? "" : " extends " + Name(d.BaseType)) +
                       Implements(d));
        body.WriteLine(ind + "{");
        string i = ind + "    ";
        if (d.IsEnum)
        {
            string u = Sig(d.Fields.First(f => !f.IsStatic).FieldType);
            body.WriteLine(i + ".field public specialname rtspecialname " + u + " value__");
            foreach (var f in d.Fields.Where(f => f.IsStatic))
                body.WriteLine(i + ".field public static literal valuetype " + Name(d) + " " + Q(f.Name) + " = " + u + "(" + f.Constant + ")");
        }
        foreach (var f in d.Fields.Where(f => members.Contains(f.FullName)))
            body.WriteLine(i + ".field public " + (f.IsStatic ? "static " : "") + (f.IsInitOnly ? "initonly " : "") + Sig(f.FieldType) + " " + Q(f.Name));
        var ms = d.Methods.Where(m => members.Contains(m.FullName)).ToList();
        foreach (var m in ms)
        {
            string gen = m.HasGenericParameters ? "<" + string.Join(", ", m.GenericParameters.Select(p => p.Name)) + ">" : "";
            string how = (m.IsStatic ? "static " : "") + (m.IsVirtual ? (m.IsNewSlot ? "newslot " : "") + (m.IsAbstract ? "abstract " : "") + (m.IsFinal ? "final " : "") + "virtual " : "") +
                         (m.IsSpecialName ? "specialname " : "") + (m.IsConstructor ? "rtspecialname " : "");
            body.WriteLine(i + ".method public hidebysig " + how + Declared(m, m.IsConstructor ? m.Name : Q(m.Name) + gen) +
                           (m.IsAbstract ? " { " + Defaults(m) + "}" : " { " + Defaults(m) + Params(m) + "ldnull throw }"));
        }
        foreach (var p in d.Properties)
        {
            var get = ms.Contains(p.GetMethod) ? p.GetMethod : null;
            var set = ms.Contains(p.SetMethod) ? p.SetMethod : null;
            if (get == null && set == null) continue;
            if (p.HasParameters) throw new NotSupportedException(p.FullName);
            string on = Name(d) + "::";
            body.WriteLine(i + ".property " + ((get ?? set).IsStatic ? "" : "instance ") + Sig(p.PropertyType) + " " + Q(p.Name) + "() {" +
                           (get == null ? "" : " .get " + Head(get, on + Q(get.Name))) + (set == null ? "" : " .set " + Head(set, on + Q(set.Name))) + " }");
        }
        foreach (var e in d.Events.Where(e => ms.Contains(e.AddMethod) && ms.Contains(e.RemoveMethod)))
        {
            string on = Name(d) + "::";
            body.WriteLine(i + ".event " + Sig(e.EventType) + " " + Q(e.Name) + " { .addon " + Head(e.AddMethod, on + Q(e.AddMethod.Name)) +
                           " .removeon " + Head(e.RemoveMethod, on + Q(e.RemoveMethod.Name)) + " }");
        }
        foreach (var t in d.NestedTypes.Where(t => types.Contains(t.FullName))) Type(t, i);
        body.WriteLine(ind + "}");
    }

    public static int Run(string users, string clientDir, string name)
    {
        var res = new DefaultAssemblyResolver();
        res.AddSearchDirectory(clientDir);
        string file = new[] { ".dll", ".exe" }.Select(e => Path.Combine(clientDir, name + e)).First(File.Exists);
        lib = AssemblyDefinition.ReadAssembly(file, new ReaderParameters { AssemblyResolver = res });
        defs = All(lib.MainModule.Types).ToDictionary(t => t.FullName);
        foreach (string userFile in users.Split(','))
        {
            var user = AssemblyDefinition.ReadAssembly(userFile).MainModule;
            foreach (var i in All(user.Types).SelectMany(t => t.Interfaces)) Implemented(i.InterfaceType);
            foreach (var t in user.GetTypeReferences().Where(t => Scope(t) == name)) Use(t);
            foreach (var r in user.GetMemberReferences().Where(r => Scope(r.DeclaringType.GetElementType()) == name))
            {
                var d = defs[r.DeclaringType.GetElementType().FullName];
                if (r is MethodReference m)
                {
                    var same = d.Methods.Single(x => x.Name == m.Name && x.ReturnType.FullName == m.ReturnType.FullName &&
                        x.Parameters.Select(p => p.ParameterType.FullName).SequenceEqual(m.Parameters.Select(p => p.ParameterType.FullName)));
                    Member(same);
                }
                else
                {
                    var f = d.Fields.Single(x => x.Name == r.Name);
                    members.Add(f.FullName);
                    Use(f.FieldType);
                }
            }
        }
        foreach (var d in types.Select(n => defs[n]).Where(d => !d.IsNested).OrderBy(d => d.Namespace, StringComparer.Ordinal).ThenBy(d => d.Name.Length).ThenBy(d => d.Name, StringComparer.Ordinal))
        {
            body.WriteLine();
            Type(d, "");
        }
        Console.WriteLine("// SPDX-FileCopyrightText: 2026 Reese Norris");
        Console.WriteLine("// SPDX-License-Identifier: MIT");
        Console.WriteLine();
        Console.WriteLine("// Declarations to compile the glue against, without code: written by tools/refgen (declare). Never shipped.");
        Console.WriteLine();
        foreach (var a in outside.Values)
            Console.WriteLine(".assembly extern " + a.Name + " { " + (a.PublicKeyToken.Length > 0 ? ".publickeytoken = (" + Hex(a.PublicKeyToken) + ") " : "") + ".ver " + a.Version.ToString().Replace('.', ':') + " }");
        // the client's library has this name, so that what is compiled against it asks for that one
        Console.WriteLine(".assembly " + Q(name) + " { " + (lib.Name.HasPublicKey ? ".publickey = (" + Hex(lib.Name.PublicKey) + ") " : "") + ".ver " + lib.Name.Version.ToString().Replace('.', ':') + " }");
        Console.WriteLine(".module " + Q(name + ".dll"));
        Console.Write(body);
        return 0;
    }
}
