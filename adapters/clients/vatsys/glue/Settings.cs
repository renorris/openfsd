// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The client's own settings. In an openfsd session they live in a file of the adapter's (the client's
// domain has a name and an origin of its own), so whatever the client saves never reaches the user's
// normal vatSys. On the first start harmless preferences are copied over once, from the list below; the
// normal file is only ever read, and nothing about its account is.
using System;
using System.Collections.Generic;
using System.Configuration;
using System.IO;
using System.Linq;
using System.Xml;
using Openfsd.Adapters;

namespace Openfsd.Vatsys
{
    internal static class OwnSettings
    {
        // Looks, sounds and habits. Not here, on purpose: callsign, name, number, password, server,
        // controller information, rating, facility, sign-in tokens, pending updates. Nor Position, the
        // map that was open: its name is often the callsign. The user opens one once, on the first start.
        internal static readonly string[] Copied =
        {
            "ScaleMarker", "CompassRose", "FontSize", "LeaderLength", "SRPType", "SRPValue", "VelocityValue", "HistoryDots",
            "ExtendedLabels", "ScaleMarkerPosition", "DatasetPath", "LoadLastDataset", "ATCList", "SRPDefaultOn", "AlertVolume",
            "VSCSToneVolume", "AFVInputVolume", "G2GVolume", "AFVOutputVolume", "MainFormState", "ATCListFilterNonATC", "LabelFontSize",
            "MapFontSize", "SharedLabels", "FPASD", "OutputID", "InputID", "BaseFormPlacementsJSON", "AdditionalAudioDevicePairs",
            "HfSquelch", "BrightnessMap", "BrightnessAltMap", "BrightnessInfill", "BrightnessTool", "BrightnessJurisAnn",
            "BrightnessNonJurisLabel", "BrightnessNonJurisTrack",
        };

        private const string Plain = "vatSys.exe_"; // the first part of the normal client's directory

        private static AdapterHost host;

        public static void Install(AdapterHost h)
        {
            host = h;
            // The account is the launcher's, and the client's fields are read from here.
            Fixed("vatsys.Properties.Settings::get_VATSIMID()", "Cid");
            Fixed("vatsys.Properties.Settings::get_RealName()", "Name");
            Fixed("vatsys.Properties.Settings::get_Password()", "Empty");
            Fixed("vatsys.Properties.Settings::get_Server()", "Server");
            foreach (string s in new[]
            {
                "vatsys.Properties.Settings::set_VATSIMID(System.String)",
                "vatsys.Properties.Settings::set_RealName(System.String)",
                "vatsys.Properties.Settings::set_Password(System.String)",
                "vatsys.Properties.Settings::set_Server(System.String)",
                "vatsys.Properties.Settings::set_UpdateAppURL(System.String)",
            })
                h.Gate(Targets.Method(s), typeof(OwnSettings), "Skip", false);
            Fixed("vatsys.Properties.Settings::get_UpdateAppURL()", "Empty");
        }

        private static void Fixed(string getter, string with)
        {
            host.Gate(Targets.Method(getter), typeof(OwnSettings), with, false);
        }

        private static bool Skip()
        {
            return false;
        }

        private static bool Cid(ref string __result)
        {
            __result = host.Options.Cid.ToString();
            return false;
        }

        private static bool Name(ref string __result)
        {
            __result = host.Options.RealName ?? "";
            return false;
        }

        private static bool Empty(ref string __result)
        {
            __result = "";
            return false;
        }

        private static bool Server(ref string __result)
        {
            __result = Startup.ServerAddress;
            return false;
        }

        // Before the client reads any of them. Throws when they would be the normal client's: then
        // nothing starts.
        public static void Prepare()
        {
            string mine = ConfigurationManager.OpenExeConfiguration(ConfigurationUserLevel.PerUserRoamingAndLocal).FilePath;
            string version = Path.GetDirectoryName(mine), place = Path.GetDirectoryName(version);
            if (string.IsNullOrEmpty(place) || Path.GetFileName(place).StartsWith(Plain, StringComparison.OrdinalIgnoreCase))
                throw new HookException("vatSys would use its normal settings");
            host.Log.Write("settings in " + mine);
            if (Directory.Exists(place) && Directory.GetFiles(place, "user.config", SearchOption.AllDirectories).Length > 0)
            {
                Profiles.Prepare(host.Log, false);
                return;
            }
            try
            {
                Copy(Newest());
            }
            catch (Exception e)
            {
                host.Log.Write("no preferences copied: " + e.GetBaseException().Message);
            }
            Profiles.Prepare(host.Log, true);
        }

        private static string Newest()
        {
            var root = new DirectoryInfo(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Sawbe.com"));
            if (!root.Exists)
                return null;
            return root.GetDirectories(Plain + "*").SelectMany(d => d.GetDirectories()).SelectMany(d => d.GetFiles("user.config"))
                .OrderByDescending(f => f.LastWriteTimeUtc).Select(f => f.FullName).FirstOrDefault();
        }

        private static void Copy(string file)
        {
            if (file == null)
            {
                host.Log.Write("no normal vatSys settings to copy preferences from");
                return;
            }
            var doc = new XmlDocument { XmlResolver = null };
            using (var f = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
            using (var r = XmlReader.Create(f, new XmlReaderSettings { DtdProcessing = DtdProcessing.Prohibit, XmlResolver = null, MaxCharactersInDocument = 10000000 }))
                doc.Load(r);
            int n = Copy(doc, "vatsys.Properties.Settings", Copied) + Copy(doc, "vatsys.Properties.Keys", null) + Copy(doc, "vatsys.Properties.InputMaps", null);
            host.Log.Write("preferences copied once from the normal vatSys: " + n);
        }

        private static int Copy(XmlDocument doc, string section, string[] only)
        {
            var settings = (ApplicationSettingsBase)Targets.Type(section).GetProperty("Default", Il.All).GetValue(null, null);
            int n = 0;
            foreach (XmlElement s in doc.SelectNodes("/configuration/userSettings/" + section + "/setting").OfType<XmlElement>())
            {
                string name = s.GetAttribute("name");
                var p = settings.Properties[name];
                var v = s["value"];
                if (p == null || v == null || only != null && !only.Contains(name))
                    continue;
                var x = new SettingsPropertyValue(p) { SerializedValue = s.GetAttribute("serializeAs") == "String" ? v.InnerText : v.InnerXml };
                object value = x.PropertyValue;
                if (value == null || name == "DatasetPath" && !File.Exists(Path.Combine((string)value, "Profile.xml")))
                    continue;
                settings[name] = value;
                n++;
            }
            if (n > 0)
                settings.Save();
            return n;
        }
    }
}
