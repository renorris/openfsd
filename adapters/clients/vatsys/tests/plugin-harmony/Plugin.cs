// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: a vatSys plug-in that brings a Harmony of its own, another version than the adapter's, as at least
// one real plug-in does. It patches a method the adapter patches too, and one it does not, and writes to
// DIR\harmony-out.txt which Harmony it got and how often its patches ran. With DIR\unpatch.txt it removes
// everybody's patches.
using System;
using System.ComponentModel.Composition;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Threading;
using HarmonyLib;
using vatsys;
using vatsys.Plugin;

namespace OpenfsdTestHarmonyPlugin
{
    [Export(typeof(IPlugin))]
    public sealed class HarmonyPlugin : IPlugin
    {
        private const string Dir = @"C:\openfsd-test\vatsys\t";
        private static int both, own;
        private static string note = "not patched";

        public string Name { get { return "openfsd test with Harmony"; } }

        public HarmonyPlugin()
        {
            try
            {
                Patch();
            }
            catch (Exception e)
            {
                note = e.ToString();
            }
            new Thread(Loop) { IsBackground = true }.Start();
        }

        private static void Patch()
        {
            var h = new Harmony("openfsd.test.plugin");
            var main = typeof(Network).Assembly.GetType("vatsys.MainForm", true);
            h.Patch(main.GetMethods(AccessTools.all).Single(m => m.Name == "SetPosition"), new HarmonyMethod(typeof(HarmonyPlugin).GetMethod("Both", AccessTools.all)));
            h.Patch(typeof(MMI).GetMethods(AccessTools.all).First(m => m.Name == "EstFDR" && m.GetParameters().Length == 1), new HarmonyMethod(typeof(HarmonyPlugin).GetMethod("Own", AccessTools.all)));
            note = "patched";
        }

        private static void Both() { both++; }
        private static void Own() { own++; }

        private static void Loop()
        {
            for (; ; Thread.Sleep(200))
                try
                {
                    var mine = typeof(Harmony).Assembly;
                    File.WriteAllText(Path.Combine(Dir, "harmony-out.txt"), note + "; Harmony " + mine.GetName().Version + " from " + mine.Location + "; ran " + both + " and " + own + "; loaded: " +
                        string.Join(" ", AppDomain.CurrentDomain.GetAssemblies().Where(a => a.GetName().Name == "0Harmony").Select(a => a.GetName().Version.ToString())));
                    if (File.Exists(Path.Combine(Dir, "unpatch.txt")))
                    {
                        File.Delete(Path.Combine(Dir, "unpatch.txt"));
                        new Harmony("openfsd.test.plugin").UnpatchAll(null);
                    }
                }
                catch (IOException)
                {
                }
        }

        public void OnFDRUpdate(FDP2.FDR updated)
        {
        }

        public void OnRadarTrackUpdate(RDP.RadarTrack updated)
        {
        }
    }
}
