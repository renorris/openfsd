// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// vPilot writes some files next to vPilot.exe while it runs: its log (redirected in
// Bootstrap.RedirectLog), the result of its aircraft model scan ("ModelScanResult-<sim>.xml")
// and updates of its model-matching data ("ModelMatchingData.bin"). Under the adapter those
// go to the state directory instead, so vPilot's install directory stays exactly as installed.
//
// - Model scan result: the methods that build its path (found by the literal
//   "ModelScanResult-{0}.xml") take the directory from vPilot's config service; that one call
//   is replaced with the state directory.
// - Model-matching data: the type whose constructor sets its path (found by the literal
//   "ModelMatchingData.bin") gets the state directory's copy after construction. The copy
//   starts as the one vPilot installed.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Reflection.Emit;
using HarmonyLib;

namespace Openfsd.Vpilot.Adapter
{
    internal static class Files
    {
        public const string ScanResultFormat = "ModelScanResult-{0}.xml";
        public const string MatchingData = "ModelMatchingData.bin";

        private static string vpilotDir, stateDir;

        public static void Install(Harmony h, Assembly vp, string vpDir, string state)
        {
            vpilotDir = Path.GetFullPath(vpDir).TrimEnd('\\');
            stateDir = state;

            var all = Il.Types(vp).SelectMany(t => Il.Methods(t).Cast<MethodBase>()
                .Concat(SafeCtors(t))).ToList();

            var scan = all.Where(m => Il.LoadsString(m, ScanResultFormat)).ToList();
            if (scan.Count == 0)
                throw new HookException("model scan result: no method builds its path");
            foreach (var m in scan)
            {
                // The literal must follow a parameterless string getter (the directory).
                var body = Il.Body(m);
                int i = body.FindIndex(x => x.Op == OpCodes.Ldstr && (x.Arg as string) == ScanResultFormat);
                var dir = i > 0 ? body[i - 1].Arg as MethodInfo : null;
                if (dir == null || !Il.IsCall(body[i - 1]) || dir.ReturnType != typeof(string) || dir.GetParameters().Length != 0 || dir.IsStatic)
                    throw new HookException("model scan result: unexpected code before the file name in " + m.Name);
                h.Patch(m, transpiler: new HarmonyMethod(typeof(Files).GetMethod("ScanTranspiler", BindingFlags.Static | BindingFlags.NonPublic)));
            }

            var data = Il.One(all.Where(m => m.IsConstructor && Il.LoadsString(m, MatchingData)), "model-matching data (its constructor)");
            h.Patch(data, postfix: new HarmonyMethod(typeof(Files).GetMethod("DataPostfix", BindingFlags.Static | BindingFlags.NonPublic)));
        }

        private static IEnumerable<MethodBase> SafeCtors(Type t)
        {
            try
            {
                return t.GetConstructors(Il.Inst);
            }
            catch (Exception)
            {
                return new MethodBase[0];
            }
        }

        // Where vPilot asks its config for the directory of the scan result, it gets ours.
        private static IEnumerable<CodeInstruction> ScanTranspiler(IEnumerable<CodeInstruction> code)
        {
            var list = code.ToList();
            var dir = typeof(Files).GetMethod("ScanDir", BindingFlags.Static | BindingFlags.NonPublic);
            for (int i = 1; i < list.Count; i++)
            {
                if (list[i].opcode == OpCodes.Ldstr && (list[i].operand as string) == ScanResultFormat &&
                    (list[i - 1].opcode == OpCodes.Callvirt || list[i - 1].opcode == OpCodes.Call))
                {
                    // Same stack effect: the config object in, a directory out.
                    list[i - 1] = new CodeInstruction(OpCodes.Call, dir).MoveLabelsFrom(list[i - 1]);
                }
            }
            return list;
        }

        private static string ScanDir(object config)
        {
            return stateDir;
        }

        private static void DataPostfix(object __instance)
        {
            string installed = Path.Combine(vpilotDir, MatchingData);
            string ours = Path.Combine(stateDir, MatchingData);
            foreach (var f in __instance.GetType().GetFields(BindingFlags.Instance | BindingFlags.NonPublic | BindingFlags.Public)
                         .Where(x => x.FieldType == typeof(string)))
            {
                var v = f.GetValue(__instance) as string;
                if (v == null || !string.Equals(Path.GetFullPath(v), installed, StringComparison.OrdinalIgnoreCase))
                    continue;
                if (!File.Exists(ours) && File.Exists(installed))
                    File.Copy(installed, ours);
                f.SetValue(__instance, ours);
            }
        }
    }
}
