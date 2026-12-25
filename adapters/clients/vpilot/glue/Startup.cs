// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// vPilot's settings and files, and the addresses it would ask outside.
//
// - The settings are a file of openfsd's own (Info.cs). In it there is no VATSIM account, no server list
//   and no status address, and vPilot must not ask the user for them.
// - vPilot writes its log, the result of its model scan and updates of its model data beside its program.
//   Here they go to the state directory; the installation stays as it is.
// - Nothing asks VATSIM: no server list, no login token, no airport frequencies, no flight plan page.
//   vPilot's own site (updates, model data) is asked if the user's settings say so, as always.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Reflection.Emit;
using HarmonyLib;
using Openfsd.Adapters;
using RossCarlson.Vatsim.Vpilot.Config;
using RossCarlson.Vatsim.Vpilot.Events.Arguments;
using RossCarlson.Vatsim.Vpilot.ModelMatching;

namespace Openfsd.Adapter.Vpilot
{
    internal static class Startup
    {
        public const string ServerName = "openfsd";
        private const string ModelData = "ModelMatchingData.bin", ScanResult = "ModelScanResult-{0}.xml";

        private static AdapterHost host;
        private static VpilotConfig config;
        private static readonly Raiser<NotificationPostedEventArgs> ctafNote = new Raiser<NotificationPostedEventArgs>(T.CtafNote);
        private static readonly Func<object, string> modelDataFile = Fast.Get<string>(T.F(T.ModelDataFile));

        // How far the user wants to see other aircraft, nautical miles.
        public static uint VisualRange
        {
            get { return config == null ? 40u : (uint)Math.Max(10, Math.Min(400, config.AircraftVisualRange)); }
        }

        public static void Install(AdapterHost h)
        {
            host = h;
            // The settings are a copy without an account; unscrambling its other fields leads nowhere outside.
            h.Pass(T.M(T.Decrypt), typeof(Startup), prefix: "Decrypt");
            h.Gate(T.M(T.ConfigComplete), typeof(Startup), "Complete", byUser: false, refused: true);
            h.Gate(T.M(T.ConfigServer), typeof(Startup), "Server", byUser: false, refused: ServerName);
            h.Gate(T.M(T.ConfigUpdateCheck), typeof(Startup), "NoUpdateCheck", byUser: false);
            h.Gate(T.M(T.Ctaf), typeof(Startup), "Ctaf", byUser: true);
            h.Pass(T.M(T.ConfigCommandLine), typeof(Startup), prefix: "CommandLine");
            h.Pass(T.M(T.ModelData), typeof(Startup), postfix: "ModelDataPlace");
            h.Pass(T.M(T.ScanStore), typeof(Startup), postfix: "ScanStore");

            var scan = typeof(global::fg).GetMethods(BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly)
                .Where(m => Il.LoadsString(m, ScanResult)).ToList();
            if (scan.Count != 2)
                throw new HookException("model scan result: found in " + scan.Count + " places, expected 2");
            foreach (var m in scan)
                h.Pass(m, typeof(Startup), transpiler: "ScanPlace");

            var file = Assembly.Load("Serilog.Sinks.File").GetType("Serilog.FileLoggerConfigurationExtensions", true)
                .GetMethods(BindingFlags.Public | BindingFlags.Static)
                .Where(m => m.Name == "File" && m.GetParameters().Any(p => p.Name == "path" && p.ParameterType == typeof(string)));
            foreach (var m in file)
                h.Pass(m, typeof(Startup), prefix: "LogPlace");
        }

        // "Look for a new version at every start?" vPilot would offer one that has no adapter yet, and then
        // could not be started from the openfsd app. With "no" it takes its own way past the question; a
        // normal start of vPilot looks as the user has set it.
        private static bool NoUpdateCheck(ref bool __result)
        {
            __result = false;
            return false;
        }

        // ---- the installed aircraft ----

        private static global::fg scans;

        private static void ScanStore(global::fg __instance)
        {
            scans = __instance;
        }

        // The type code of an installed aircraft, by the name the simulator gives it; null if vPilot's scan
        // of the installed models does not know it.
        public static string TypeOf(string title, SimulatorType simulator)
        {
            var all = scans?.fk(simulator);
            string type = all?.Folders.SelectMany(f => f.Subfolders).SelectMany(s => s.Models)
                .FirstOrDefault(m => string.Equals(m.Title, title, StringComparison.OrdinalIgnoreCase))?.IcaoTypeDesignator?.Trim().ToUpperInvariant();
            return type != null && System.Text.RegularExpressions.Regex.IsMatch(type, "^[A-Z][A-Z0-9]{1,3}$") ? type : null;
        }

        // ---- settings ----

        // What vPilot keeps scrambled in its file is what the copy does not have: nothing to unscramble
        // on the first start.
        private static bool Decrypt(VpilotConfig __instance)
        {
            config = __instance;
            return !string.IsNullOrEmpty(__instance.NetworkStatusURL);
        }

        // Are the account and the server filled in? They come from the openfsd app.
        private static bool Complete(ref bool __result)
        {
            __result = true;
            return false;
        }

        private static bool Server(ref string __result)
        {
            __result = ServerName;
            return false;
        }

        // vPilot's updater starts vPilot again with the arguments it had. Those here belong to this start;
        // after an update it must start as the user's own.
        private static bool CommandLine(ref string __result)
        {
            __result = "";
            return false;
        }

        // ---- files ----

        private static void LogPlace(ref string path)
        {
            if (path != null && Beside(path))
                path = Path.Combine(host.StateDir, "vpilot-" + Path.GetFileName(path));
        }

        private static bool Beside(string path)
        {
            return string.Equals(Path.GetDirectoryName(Path.GetFullPath(path)), Path.GetFullPath(host.ClientDir).TrimEnd('\\'), StringComparison.OrdinalIgnoreCase);
        }

        // The model data vPilot installed, copied once; updates go to the copy.
        private static void ModelDataPlace(global::fh __instance)
        {
            string theirs = modelDataFile(__instance), ours = Path.Combine(host.StateDir, ModelData);
            if (!File.Exists(ours) && File.Exists(theirs))
                File.Copy(theirs, ours);
            T.F(T.ModelDataFile).SetValue(__instance, ours);
        }

        // The directory in front of the scan result's name comes from the settings: replaced by ours.
        private static IEnumerable<CodeInstruction> ScanPlace(IEnumerable<CodeInstruction> code)
        {
            var list = code.ToList();
            int n = 0;
            for (int i = 1; i < list.Count; i++)
                if (list[i].opcode == OpCodes.Ldstr && (list[i].operand as string) == ScanResult && list[i - 1].opcode == OpCodes.Callvirt)
                {
                    list[i - 1] = new CodeInstruction(OpCodes.Call, typeof(Startup).GetMethod("ScanDir", BindingFlags.Static | BindingFlags.NonPublic))
                        .MoveLabelsFrom(list[i - 1]);
                    n++;
                }
            if (n != 1)
                throw new HookException("model scan result: unexpected code around its name");
            return list;
        }

        private static string ScanDir(object settings)
        {
            return host.StateDir;
        }

        // ---- outside ----

        // The .ctaf command asks a VATSIM service.
        private static bool Ctaf(global::gl __instance)
        {
            ctafNote.Raise(__instance, new NotificationPostedEventArgs(NotificationType.Info, "{0}",
                "Airport frequencies are not available on " + NetText.Clean(host.Options.NetworkName, NetText.NameLength) + "."));
            return false;
        }
    }
}
