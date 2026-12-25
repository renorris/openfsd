// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: a vatSys plug-in as anybody could write one. When DIR\plugin.txt appears it asks for an ATIS
// through the client's public method and writes what happened to DIR\plugin-out.txt. With "unpatch" in the file
// it does what a careless plug-in with Harmony does: it removes everybody's patches, not only its own.
using System;
using System.ComponentModel.Composition;
using System.IO;
using System.Linq;
using System.Threading;
using vatsys;
using vatsys.Plugin;

namespace OpenfsdTestPlugin
{
    [Export(typeof(IPlugin))]
    public sealed class AtisPlugin : IPlugin
    {
        private const string Dir = @"C:\openfsd-test\vatsys\t";

        public string Name { get { return "openfsd test"; } }

        public AtisPlugin()
        {
            new Thread(Loop) { IsBackground = true }.Start();
        }

        private static void Loop()
        {
            string ask = Path.Combine(Dir, "plugin.txt"), answer = Path.Combine(Dir, "plugin-out.txt");
            for (; ; Thread.Sleep(100))
            {
                if (!File.Exists(ask))
                    continue;
                string s = "";
                try
                {
                    Thread.Sleep(50); // it has just been written
                    s = File.ReadAllText(ask);
                    File.Delete(ask);
                    if (s.Trim() == "unpatch")
                    {
                        var harmony = AppDomain.CurrentDomain.GetAssemblies().Single(a => a.GetName().Name == "Openfsd.Harmony").GetType("HarmonyLib.Harmony", true);
                        File.WriteAllText(answer, "unpatching");
                        harmony.GetMethod("UnpatchAll").Invoke(Activator.CreateInstance(harmony, "a.careless.plugin"), new object[] { null });
                        File.WriteAllText(answer, "unpatched");
                        continue;
                    }
                    string ask1 = s.Trim(); // the callsign
                    Network.ConnectATIS(1, ask1, "EIDW", 24525, new Coordinate(53.42, -6.27));
                    for (int i = 0; i < 80 && !Network.GetATISConnected(1); i++)
                        Thread.Sleep(100);
                    s = "connected=" + Network.GetATISConnected(1);
                    if (Network.GetATISConnected(1))
                    {
                        Thread.Sleep(3000);
                        Network.DisconnectATIS(1);
                    }
                }
                catch (Exception e)
                {
                    s = "refused: " + e.Message;
                }
                File.WriteAllText(answer, s);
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
