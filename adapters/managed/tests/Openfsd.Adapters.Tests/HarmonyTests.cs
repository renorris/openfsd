// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY, on Windows with .NET Framework: run-windows.ps1. A plug-in's own copy of Harmony beside ours,
// older and newer, on the same method.
using System;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using HarmonyLib;

namespace Openfsd.Adapters.Tests
{
    internal static class HarmonyTests
    {
        private static int ran, theirs;

        [MethodImpl(MethodImplOptions.NoInlining)]
        public static void Way() { ran++; }

        public static bool Shut() { return false; }
        public static void Theirs() { theirs++; }

        // The plug-in's copy, through its own types.
        private sealed class Copy
        {
            private readonly Type type, method;
            private readonly object harmony;

            public Copy(string file)
            {
                var a = Assembly.LoadFrom(file);
                Assert.Equal(Path.GetFullPath(file), a.Location, "its own file");
                type = a.GetType("HarmonyLib.Harmony", true);
                method = a.GetType("HarmonyLib.HarmonyMethod", true);
                harmony = Activator.CreateInstance(type, "a plug-in");
            }

            public void Patch(MethodBase target)
            {
                var hook = method.GetConstructor(new[] { typeof(MethodInfo) }).Invoke(new object[] { typeof(HarmonyTests).GetMethod("Theirs") });
                type.GetMethod("Patch").Invoke(harmony, new[] { target, null, hook, null, null });
            }

            public void UnpatchAll(string id)
            {
                type.GetMethod("UnpatchAll").Invoke(harmony, new object[] { id });
            }
        }

        private static void Called(int own, int plugin, string when)
        {
            ran = theirs = 0;
            Way();
            Assert.Equal(own, ran, when + ": the client's own code");
            Assert.Equal(plugin, theirs, when + ": the plug-in's hook");
        }

        // Each version in a domain of its own: in one, .NET takes the second 0Harmony for the first.
        public static void BesideAPluginsOwn()
        {
            string here = AppDomain.CurrentDomain.BaseDirectory;
            var files = Directory.GetFiles(Path.Combine(here, "..", "plugins"), "0Harmony.dll", SearchOption.AllDirectories);
            Assert.True(files.Length >= 3, "older and newer ones to test with");
            Assert.True(typeof(Harmony).Assembly.GetName().Name != "0Harmony", "ours has another name");
            foreach (var f in files)
            {
                var d = AppDomain.CreateDomain("plug-in", null, new AppDomainSetup { ApplicationBase = here });
                d.SetData("file", Path.GetFullPath(f));
                d.DoCallBack(Beside);
                AppDomain.Unload(d);
            }
        }

        private static void Beside()
        {
            AppDomain.CurrentDomain.TypeResolve += (o, e) => Bootstrap.Patched(e.Name, AppDomain.CurrentDomain.GetAssemblies());
            string f = (string)AppDomain.CurrentDomain.GetData("file"), v = Path.GetFileName(Path.GetDirectoryName(f));
            var way = typeof(HarmonyTests).GetMethod("Way");
            var ours = new Harmony("ours");
            Func<int> ourHooks = () => { var p = Harmony.GetPatchInfo(way); return p == null ? 0 : p.Prefixes.Count(x => x.owner == "ours"); };
            var plugin = new Copy(f);
            ours.Patch(way, prefix: new HarmonyMethod(typeof(HarmonyTests), "Shut"));
            plugin.Patch(way);
            Called(0, 1, v + ", after ours");
            plugin.UnpatchAll("a plug-in");
            Called(0, 0, v + ", its own taken out");
            plugin.Patch(way);
            Assert.Equal(1, ourHooks(), v);
            plugin.UnpatchAll(null);
            Called(1, 0, v + ", all taken out");
            Assert.Equal(0, ourHooks(), v + ", and we see it");

            plugin.Patch(way);
            Called(1, 1, v + ", alone");
            ours.Patch(way, prefix: new HarmonyMethod(typeof(HarmonyTests), "Shut"));
            Called(0, 1, v + ", before ours");
        }
    }
}
