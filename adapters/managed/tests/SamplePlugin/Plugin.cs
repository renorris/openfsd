// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: see SamplePlugin.csproj. Says which Harmony it got, hooks a method that the adapter hooks too
// and one that it does not, and says when they are called. With SAMPLE_PLUGIN_TAKES=1 it takes
// everybody's hooks away at the third press.
using System;
using System.IO;
using HarmonyLib;

namespace SamplePlugin
{
    public static class Plugin
    {
        private static Action<string> say;
        private static Harmony harmony;
        private static int presses;

        public static void Start(Action<string> to)
        {
            say = to;
            var from = typeof(Harmony).Assembly;
            bool own = Path.GetDirectoryName(from.Location) == Path.GetDirectoryName(typeof(Plugin).Assembly.Location);
            say("plugin: Harmony " + from.GetName().Version + (own ? ", its own" : ", from " + from.Location));
            harmony = new Harmony("sample.plugin");
            harmony.Patch(AccessTools.Method(typeof(SampleClient.Network), "Connect"), postfix: new HarmonyMethod(typeof(Plugin), "Connected"));
            harmony.Patch(AccessTools.Method(typeof(SampleClient.MainForm), "Press"), prefix: new HarmonyMethod(typeof(Plugin), "Pressed"));
        }

        private static void Connected()
        {
            say("plugin: connect");
        }

        private static void Pressed()
        {
            say("plugin: press");
            if (++presses == 3 && Environment.GetEnvironmentVariable("SAMPLE_PLUGIN_TAKES") == "1")
                harmony.UnpatchAll();
        }
    }
}
