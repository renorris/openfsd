// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// What openfsd's launcher must know about vPilot before it starts it.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Xml;
using Microsoft.Win32;
using Openfsd.Adapters;

[assembly: ClientAdapter(typeof(Openfsd.Adapter.Vpilot.VpilotInfo), typeof(Openfsd.Adapter.Vpilot.VpilotGlue))]

namespace Openfsd.Adapter.Vpilot
{
    public sealed class VpilotInfo : ClientInfo
    {
        public const string SettingsFile = "vPilotConfig.xml";

        public override string Id { get { return "vpilot"; } }
        public override string Name { get { return "vPilot"; } }
        public override string Program { get { return "vPilot.exe"; } }

        public override IList<ClientBuild> Builds
        {
            get { return new[] { new ClientBuild("3.12.1", "c743f204929309db6f49e8b543db2d661ad09c32a2a7bc71fe419c685d244bff") }; }
        }

        public override string FindInstall()
        {
            foreach (var root in new[] { Registry.CurrentUser, Registry.LocalMachine })
                using (var k = root.OpenSubKey(@"Software\vPilot"))
                {
                    var d = k?.GetValue("Install_Dir") as string;
                    if (d != null && File.Exists(Path.Combine(d, Program)))
                        return d;
                }
            string local = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "vPilot");
            return File.Exists(Path.Combine(local, Program)) ? local : null;
        }

        // Options that make no sense on openfsd, or that would undo what is arranged here.
        private static readonly string[] Refused = { "host", "remote", "voice", "cfg", "addvmrfile", "serveraddressoverride" };

        // vPilot runs with a settings file of its own for openfsd. Who wants it without voice says -novoice, as
        // always. With nothing to listen on there is no use for it, and vPilot does not even save its settings.
        public override string[] Arguments(LaunchOptions o, string[] given)
        {
            foreach (var a in given)
                if (a.Length > 1 && (a[0] == '-' || a[0] == '/') && Refused.Contains(a.Substring(1).ToLowerInvariant()))
                    throw new ArgumentException("vPilot's option " + a + " cannot be used with openfsd");
            if (!LaunchOptions.TestMode && !File.Exists(Path.Combine(o.ClientDir, "SimConnect.dll")))
                throw new ArgumentException("vPilot has not finished its installation. Start vPilot once without openfsd and close it again, " +
                    "then start it from the openfsd app.");
            string ours = Path.Combine(o.StateDir, SettingsFile);
            if (!File.Exists(ours))
                CopySettings(Path.Combine(o.ClientDir, SettingsFile), ours);
            var args = new[] { "-cfg", ours }.Concat(given);
            if (!given.Any(a => a == "-novoice" || a == "/novoice") && NoSound)
                args = new[] { "-novoice" }.Concat(args);
            return args.ToArray();
        }

        // Neither speakers nor a headset. A missing microphone is no reason: see Microphone.cs.
        internal static bool NoSound { get { return waveOutGetNumDevs() == 0; } }

        [DllImport("winmm.dll")]
        private static extern uint waveOutGetNumDevs();

        // What is not copied: the VATSIM account, the name, the server and the server list.
        private static readonly string[] Theirs =
        {
            "NetworkStatusURL", "CachedServers", "ServerName", "NetworkLogin", "NetworkPassword", "FullName", "HomeAirport"
        };

        // On the first start the user finds their own windows, sounds, fonts and model matching again. The
        // original is only read; the account in it is skipped unread.
        internal static void CopySettings(string from, string to)
        {
            string part = to + ".new";
            Directory.CreateDirectory(Path.GetDirectoryName(to));
            using (var w = XmlWriter.Create(part, new XmlWriterSettings { Indent = true }))
            {
                bool any = false;
                if (File.Exists(from))
                    using (var f = new FileStream(from, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
                    using (var r = XmlReader.Create(f, new XmlReaderSettings { DtdProcessing = DtdProcessing.Prohibit, IgnoreWhitespace = true }))
                    {
                        r.MoveToContent();
                        if (r.LocalName == "vPilotConfig" && !r.IsEmptyElement)
                        {
                            any = true;
                            w.WriteStartElement(r.Prefix, r.LocalName, r.NamespaceURI);
                            r.ReadStartElement();
                            while (r.NodeType != XmlNodeType.EndElement && !r.EOF)
                                if (r.NodeType == XmlNodeType.Element && Theirs.Contains(r.LocalName))
                                    r.Skip();
                                else
                                    w.WriteNode(r, false);
                            w.WriteEndElement();
                        }
                    }
                if (!any)
                {
                    w.WriteStartElement("vPilotConfig");
                    w.WriteElementString("Version", "4");
                    w.WriteEndElement();
                }
            }
            File.Delete(to);
            File.Move(part, to);
        }
    }
}
