// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Is everything that a glue uses in the client? A client that is one file has only the parts of .NET that it uses
// itself, and the rest is missing when the glue calls it: a MissingMethodException in the middle of a flight.
//
//   members GLUE.dll DIRECTORY...     the client's assemblies, unpacked (../bundle.py), one directory for each kind of processor
//   members --list GLUE.dll           what it would look up. Another compiler may use other parts of .NET for the same
//                                     code: a build compares this with the list from when the client was there
//
// It looks up every type and member that the glue refers to, by name and signature, in each directory. Ends with 1
// and a list when something is not there. Reads the files' metadata and runs nothing of them.
using System;
using System.Collections.Generic;
using System.Collections.Immutable;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Reflection.Metadata;
using System.Reflection.PortableExecutable;

internal sealed class Names : ISignatureTypeProvider<string, object>
{
    public string GetArrayType(string t, ArrayShape s) => t + "[" + new string(',', s.Rank - 1) + "]";
    public string GetByReferenceType(string t) => t + "&";
    public string GetFunctionPointerType(MethodSignature<string> s) => "fn(" + string.Join(",", s.ParameterTypes) + ")" + s.ReturnType;
    public string GetGenericInstantiation(string t, ImmutableArray<string> a) => t + "<" + string.Join(",", a) + ">";
    public string GetGenericMethodParameter(object c, int i) => "!!" + i;
    public string GetGenericTypeParameter(object c, int i) => "!" + i;
    public string GetModifiedType(string m, string t, bool r) => t;
    public string GetPinnedType(string t) => t;
    public string GetPointerType(string t) => t + "*";
    public string GetPrimitiveType(PrimitiveTypeCode t) => "System." + t;
    public string GetSZArrayType(string t) => t + "[]";
    public string GetTypeFromDefinition(MetadataReader r, TypeDefinitionHandle h, byte k) => Of(r, h);
    public string GetTypeFromReference(MetadataReader r, TypeReferenceHandle h, byte k) => Of(r, h);
    public string GetTypeFromSpecification(MetadataReader r, object c, TypeSpecificationHandle h, byte k) =>
        r.GetTypeSpecification(h).DecodeSignature(this, c);

    public static string Of(MetadataReader r, TypeDefinitionHandle h)
    {
        var t = r.GetTypeDefinition(h);
        string n = r.GetString(t.Name), ns = r.GetString(t.Namespace);
        return t.GetDeclaringType().IsNil ? (ns.Length > 0 ? ns + "." + n : n) : Of(r, t.GetDeclaringType()) + "/" + n;
    }

    public static string Of(MetadataReader r, TypeReferenceHandle h)
    {
        var t = r.GetTypeReference(h);
        string n = r.GetString(t.Name), ns = r.GetString(t.Namespace);
        return t.ResolutionScope.Kind == HandleKind.TypeReference ? Of(r, (TypeReferenceHandle)t.ResolutionScope) + "/" + n : ns.Length > 0 ? ns + "." + n : n;
    }
}

internal sealed class Client
{
    private readonly string _dir;
    private readonly Dictionary<string, MetadataReader> _files = new();
    private readonly Dictionary<string, (MetadataReader, TypeDefinitionHandle)?> _types = new();
    public Client(string dir) { _dir = dir; }

    private MetadataReader File_(string name)
    {
        if (_files.TryGetValue(name, out var r)) return r;
        string p = Path.Combine(_dir, name + ".dll");
        return _files[name] = File.Exists(p) ? new PEReader(new MemoryStream(File.ReadAllBytes(p))).GetMetadataReader() : null;
    }

    public (MetadataReader r, TypeDefinitionHandle h)? Type(string file, string name, int depth = 0)
    {
        string key = file + "|" + name;
        if (_types.TryGetValue(key, out var known)) return known;
        (MetadataReader, TypeDefinitionHandle)? found = null;
        var r = File_(file);
        if (r != null && depth < 8)
        {
            foreach (var h in r.TypeDefinitions)
                if (Names.Of(r, h) == name) { found = (r, h); break; }
            if (found == null)
                foreach (var h in r.ExportedTypes)
                {
                    var e = r.GetExportedType(h);
                    string top = name.Split('/')[0];
                    if (e.Implementation.Kind != HandleKind.AssemblyReference || r.GetString(e.Namespace) + "." + r.GetString(e.Name) != top) continue;
                    found = Type(r.GetString(r.GetAssemblyReference((AssemblyReferenceHandle)e.Implementation).Name), name, depth + 1);
                    break;
                }
        }
        return _types[key] = found;
    }

    /// <summary>What a type reference of another file means here: its file, and its name.</summary>
    public (MetadataReader r, TypeDefinitionHandle h)? Resolve(MetadataReader from, EntityHandle h)
    {
        switch (h.Kind)
        {
            case HandleKind.TypeDefinition: return (from, (TypeDefinitionHandle)h);
            case HandleKind.TypeReference:
                var t = from.GetTypeReference((TypeReferenceHandle)h);
                while (t.ResolutionScope.Kind == HandleKind.TypeReference) t = from.GetTypeReference((TypeReferenceHandle)t.ResolutionScope);
                if (t.ResolutionScope.Kind != HandleKind.AssemblyReference) return null;
                return Type(from.GetString(from.GetAssemblyReference((AssemblyReferenceHandle)t.ResolutionScope).Name), Names.Of(from, (TypeReferenceHandle)h));
            case HandleKind.TypeSpecification: // List<int>: the type it is made from
                var b = from.GetBlobReader(from.GetTypeSpecification((TypeSpecificationHandle)h).Signature);
                if (b.ReadByte() != (byte)SignatureTypeCode.GenericTypeInstance) return null;
                b.ReadByte();
                return Resolve(from, b.ReadTypeHandle());
            default: return null;
        }
    }

    /// <summary>In the type or what it inherits from.</summary>
    public bool Has(MetadataReader r, TypeDefinitionHandle h, string member, bool field, int generic, string signature)
    {
        var names = new Names();
        for (int depth = 0; depth < 20; depth++)
        {
            var t = r.GetTypeDefinition(h);
            if (field)
            {
                foreach (var f in t.GetFields().Select(r.GetFieldDefinition))
                    if (r.GetString(f.Name) == member && f.DecodeSignature(names, null) == signature) return true;
            }
            else
            {
                foreach (var m in t.GetMethods().Select(r.GetMethodDefinition))
                    if (r.GetString(m.Name) == member && m.GetGenericParameters().Count == generic && Text(m.DecodeSignature(names, null)) == signature) return true;
            }
            if (t.BaseType.IsNil || member == ".ctor" || Resolve(r, t.BaseType) is not { } up) return false;
            (r, h) = up;
        }
        return false;
    }

    public static string Text(MethodSignature<string> s) => (s.Header.IsInstance ? "instance " : "static ") + s.ReturnType + " (" + string.Join(", ", s.ParameterTypes) + ")";
}

internal static class Program
{
    // The compiler's marks for unsafe code, which this runtime never looks up.
    private static readonly string[] Unused = { "System.Security.Permissions.SecurityAction", "System.Security.Permissions.SecurityPermissionAttribute",
        "System.Security.UnverifiableCodeAttribute" };

    private static void List(string file)
    {
        var glue = new PEReader(new MemoryStream(File.ReadAllBytes(file))).GetMetadataReader();
        var names = new Names();
        var all = new SortedSet<string>(StringComparer.Ordinal);
        foreach (var h in glue.TypeReferences)
        {
            var t = glue.GetTypeReference(h);
            if (t.ResolutionScope.Kind == HandleKind.AssemblyReference && !Unused.Contains(Names.Of(glue, h)))
                all.Add("[" + glue.GetString(glue.GetAssemblyReference((AssemblyReferenceHandle)t.ResolutionScope).Name) + "] " + Names.Of(glue, h));
        }
        foreach (var m in glue.MemberReferences.Select(glue.GetMemberReference))
        {
            if (m.Parent.Kind is not (HandleKind.TypeReference or HandleKind.TypeSpecification)) continue;
            string of = m.Parent.Kind == HandleKind.TypeReference ? Names.Of(glue, (TypeReferenceHandle)m.Parent)
                                                                 : names.GetTypeFromSpecification(glue, null, (TypeSpecificationHandle)m.Parent, 0);
            all.Add(of + "::" + glue.GetString(m.Name) + " " + (m.GetKind() == MemberReferenceKind.Field ? m.DecodeFieldSignature(names, null)
                                                                                                         : Client.Text(m.DecodeMethodSignature(names, null))));
        }
        foreach (string s in all) Console.Out.Write(s + "\n");
    }

    private static int Main(string[] args)
    {
        if (args.Length < 2) { Console.Error.WriteLine("usage: members GLUE.dll DIRECTORY... | members --list GLUE.dll"); return 2; }
        if (args[0] == "--list") { List(args[1]); return 0; }
        var glue = new PEReader(new MemoryStream(File.ReadAllBytes(args[0]))).GetMetadataReader();
        int missing = 0, looked = 0;
        foreach (string dir in args.Skip(1))
        {
            var client = new Client(dir);
            void Say(string what) { missing++; Console.WriteLine(Path.GetFileName(dir.TrimEnd('/')) + ": not there: " + what); }
            foreach (var h in glue.TypeReferences)
            {
                if (Unused.Contains(Names.Of(glue, h))) continue;
                looked++;
                if (client.Resolve(glue, h) == null) Say(Names.Of(glue, h));
            }
            foreach (var m in glue.MemberReferences.Select(glue.GetMemberReference))
            {
                if (m.Parent.Kind is not (HandleKind.TypeReference or HandleKind.TypeSpecification)) continue;
                looked++;
                var to = client.Resolve(glue, m.Parent);
                if (to == null) continue; // said above, or an array's, which the runtime makes itself
                bool field = m.GetKind() == MemberReferenceKind.Field;
                int generic = 0;
                string sig;
                if (field) sig = m.DecodeFieldSignature(new Names(), null);
                else { var s = m.DecodeMethodSignature(new Names(), null); generic = s.GenericParameterCount; sig = Client.Text(s); }
                string name = glue.GetString(m.Name);
                if (to.Value.r != glue && !client.Has(to.Value.r, to.Value.h, name, field, generic, sig))
                    Say(Names.Of(to.Value.r, to.Value.h) + "::" + name + " " + sig);
            }
        }
        Console.WriteLine(missing == 0 ? "members: " + looked + " looked up, all of them are there" : "members: " + missing + " are not there");
        return missing == 0 ? 0 : 1;
    }
}
