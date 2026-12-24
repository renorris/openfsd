// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Writes the adapters' own copy of Harmony: OwnHarmony 0Harmony.dll Openfsd.Harmony.dll
//
// A plug-in of the client may bring a Harmony too, and .NET knows a library without a strong name by its
// name alone. If ours were called 0Harmony, a plug-in would get ours, or we the plug-in's, whatever the
// version. So ours has the name of the file it is written to.
//
// Harmony's copies in one process share a list of what is patched. Harmony 2.4 cannot read an entry
// that lacks two fields which came with it, so a plug-in with 2.4 would fail where it hooks a method that
// we hook too. Ours writes them, empty, and keeps what it finds in them.
using System.IO;
using System.Linq;
using Mono.Cecil;
using Mono.Cecil.Cil;

namespace Openfsd.OwnHarmony
{
    internal static class Program
    {
        private static void Main(string[] args)
        {
            using (var a = AssemblyDefinition.ReadAssembly(args[0], new ReaderParameters { InMemory = true }))
            {
                a.Name.Name = Path.GetFileNameWithoutExtension(args[1]);
                a.MainModule.Name = Path.GetFileName(args[1]);
                var entry = a.MainModule.GetType("HarmonyLib.PatchInfo");
                AddList(entry, "innerprefixes");
                AddList(entry, "innerpostfixes");
                a.Write(args[1]);
            }
        }

        // public Patch[] NAME = new Patch[0];
        private static void AddList(TypeDefinition entry, string name)
        {
            var like = entry.Fields.Single(f => f.Name == "prefixes");
            var added = new FieldDefinition(name, like.Attributes, like.FieldType);
            entry.Fields.Add(added);
            var code = entry.Methods.Single(m => m.IsConstructor && !m.IsStatic).Body.GetILProcessor();
            var first = code.Body.Instructions[0];
            code.InsertBefore(first, code.Create(OpCodes.Ldarg_0));
            code.InsertBefore(first, code.Create(OpCodes.Ldc_I4_0));
            code.InsertBefore(first, code.Create(OpCodes.Newarr, like.FieldType.GetElementType()));
            code.InsertBefore(first, code.Create(OpCodes.Stfld, added));
        }
    }
}
