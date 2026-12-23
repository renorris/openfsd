// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// OpenfsdVpilot.exe: starts vPilot with the openfsd adapter loaded, so vPilot joins an openfsd v2
// network through liblink inside its own process. Nothing on disk is changed: vPilot runs from
// its install directory in an AppDomain of this process, with its own .config, and its settings
// and log go to the adapter's state directory.
//
//   OpenfsdVpilot.exe [--join openfsd://host:port#key] [--p2p off|group|nearby] [--p2p-group CODE]
//                     [--start] [--vpilot DIR] [--state DIR] [--hold SECONDS] [--no-dialogs]
//                     [--headless] [--cid CID [--name NAME] [--password-stdin]]
//                     [--test-sim SCRIPT] [-- extra vPilot arguments]
//
// --headless starts vPilot at once with no window of the adapter's own (the openfsd client's
// launcher does this: it keeps the network, the account and the settings). --cid logs in with
// that account whatever vPilot's own settings say; --password-stdin reads its password from the
// first line of standard input, so it is never on a command line.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Windows.Forms;
using Microsoft.Win32;
using Openfsd.Vpilot.Adapter;

namespace Openfsd.Vpilot.Launcher
{
    internal sealed class Settings
    {
        public string VpilotDir;
        public string StateDir;
        public string JoinLink;
        public int P2P = -1;
        public int HoldSeconds = 60;
        public bool Start;
        public bool NoDialogs;
        public bool Headless;
        public string P2PGroup;
        public uint LoginCid;
        public string LoginName;
        public string LoginPassword;
        public bool PasswordStdin;
        public string TestSim;
        public List<string> VpilotArgs = new List<string>();
        public string Version;
    }

    internal static class Program
    {
        public const int ExitOk = 0, ExitUsage = 2, ExitUnsupported = 3, ExitAdapter = 4;

        [STAThread]
        private static int Main(string[] args)
        {
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            Settings s;
            try
            {
                s = Parse(args);
            }
            catch (ArgumentException e)
            {
                return Fail(null, ExitUsage, e.Message);
            }

            string exe = Path.Combine(s.VpilotDir ?? "", "vPilot.exe");
            if (s.VpilotDir == null || !File.Exists(exe))
                return Fail(s, ExitUsage, "vPilot is not installed (looked for " + exe + "). Use --vpilot DIR.");
            string hash = Sha256(exe);
            var pin = Pins.Supported.FirstOrDefault(p => p.Sha256 == hash);
            if (pin.Sha256 == null)
                return Fail(s, ExitUnsupported,
                    "This vPilot build is not supported by the openfsd adapter (vPilot.exe SHA-256 " + hash + ").\n\n" +
                    "Supported: " + string.Join(", ", Pins.Supported.Select(p => "vPilot " + p.Version)) + ".\n\n" +
                    "Use `openfsd link` instead: it runs beside any FSD client without changing it. " +
                    "Start `openfsd link <join link>` and connect vPilot to 127.0.0.1 " +
                    "(see https://github.com/renorris/openfsd/blob/main/docs/link.md).");
            s.Version = pin.Version;

            if (s.TestSim != null && Environment.GetEnvironmentVariable("OPENFSD_VPILOT_TEST") != "1")
                return Fail(s, ExitUsage, "--test-sim is for the adapter's tests only (set OPENFSD_VPILOT_TEST=1 in a test VM).");

            Directory.CreateDirectory(s.StateDir);
            // One vPilot per state directory: a second start would share its device key and files.
            FileStream running;
            try
            {
                running = new FileStream(Path.Combine(s.StateDir, "running.lock"), FileMode.OpenOrCreate,
                    FileAccess.ReadWrite, FileShare.None);
            }
            catch (IOException)
            {
                return Fail(s, ExitUsage, "vPilot with the openfsd adapter is running already.");
            }
            using (running)
            {
                if (s.PasswordStdin)
                {
                    using (var r = new StreamReader(Console.OpenStandardInput(), new System.Text.UTF8Encoding(false)))
                        s.LoginPassword = r.ReadLine() ?? "";
                }
                if (s.Headless)
                {
                    if (string.IsNullOrWhiteSpace(s.JoinLink))
                        return Fail(s, ExitUsage, "--headless needs --join");
                    return new Runner(s).RunHere();
                }
                LoadStored(s);
                var form = new MainForm(s);
                Application.Run(form);
                return form.ExitCode;
            }
        }

        public static int Fail(Settings s, int code, string message)
        {
            try
            {
                if (s != null && s.StateDir != null)
                {
                    Directory.CreateDirectory(s.StateDir);
                    File.AppendAllText(Path.Combine(s.StateDir, "launcher.log"),
                        DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss ") + message.Replace("\n", " ") + Environment.NewLine);
                    // for the openfsd launcher, which shows what went wrong
                    File.WriteAllText(Path.Combine(s.StateDir, "status.json"),
                        "{\"stopped\":true,\"error\":\"" + AdapterStatus.Esc(message) + "\"}");
                }
            }
            catch (IOException)
            {
            }
            Console.Error.WriteLine(message);
            if (s == null || !s.NoDialogs)
                MessageBox.Show(message, "openfsd for vPilot", MessageBoxButtons.OK, MessageBoxIcon.Error);
            return code;
        }

        private static Settings Parse(string[] args)
        {
            var s = new Settings();
            for (int i = 0; i < args.Length; i++)
            {
                string a = args[i];
                Func<string> next = () =>
                {
                    if (i + 1 >= args.Length)
                        throw new ArgumentException(a + " needs a value");
                    return args[++i];
                };
                switch (a)
                {
                    case "--join": s.JoinLink = next(); break;
                    case "--p2p": s.P2P = ParseP2P(next()); break;
                    case "--vpilot": s.VpilotDir = next(); break;
                    case "--state": s.StateDir = next(); break;
                    case "--hold":
                        int h;
                        if (!int.TryParse(next(), out h) || h < 0 || h > 86400)
                            throw new ArgumentException("--hold: 0 to 86400 seconds");
                        s.HoldSeconds = h;
                        break;
                    case "--start": s.Start = true; break;
                    case "--no-dialogs": s.NoDialogs = true; break;
                    case "--headless": s.Headless = true; break;
                    case "--p2p-group": s.P2PGroup = next(); break;
                    case "--cid":
                        uint cid;
                        if (!uint.TryParse(next(), out cid) || cid == 0 || cid > 2147483647u)
                            throw new ArgumentException("--cid: a CID");
                        s.LoginCid = cid;
                        break;
                    case "--name": s.LoginName = next(); break;
                    case "--password-stdin": s.PasswordStdin = true; break;
                    case "--test-sim": s.TestSim = Path.GetFullPath(next()); break;
                    case "--":
                        for (i++; i < args.Length; i++)
                            s.VpilotArgs.Add(args[i]);
                        break;
                    default:
                        throw new ArgumentException("unknown option " + a);
                }
            }
            foreach (string v in s.VpilotArgs)
            {
                string l = v.ToLowerInvariant().TrimStart('-', '/');
                // Voice is VATSIM's (Audio for VATSIM); host/remote modes and another config are not supported.
                if (l == "voice" || l == "host" || l == "remote" || l == "cfg" || l == "addvmrfile" || l == "serveraddressoverride")
                    throw new ArgumentException("vPilot option " + v + " is not supported with the openfsd adapter");
            }
            if (s.VpilotDir == null)
                s.VpilotDir = FindVpilot();
            // Test only: the synthetic simulator also from the environment, so a test can start the
            // adapter through the openfsd client's launcher, which never passes --test-sim.
            string envSim = Environment.GetEnvironmentVariable("OPENFSD_VPILOT_TEST_SIM");
            if (s.TestSim == null && !string.IsNullOrEmpty(envSim) && Environment.GetEnvironmentVariable("OPENFSD_VPILOT_TEST") == "1")
                s.TestSim = Path.GetFullPath(envSim);
            if (s.StateDir == null)
                s.StateDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "openfsd-vpilot");
            s.StateDir = Path.GetFullPath(s.StateDir);
            return s;
        }

        public static int ParseP2P(string v)
        {
            switch (v)
            {
                case "off": return 0;
                case "group": return 1;
                case "nearby": return 2;
                case "": case "unset": return -1;
                default: throw new ArgumentException("--p2p: off, group or nearby");
            }
        }

        private static string FindVpilot()
        {
            foreach (var root in new[] { Registry.CurrentUser, Registry.LocalMachine })
            {
                using (var k = root.OpenSubKey(@"Software\vPilot"))
                {
                    var d = k?.GetValue("Install_Dir") as string;
                    if (d != null && File.Exists(Path.Combine(d, "vPilot.exe")))
                        return d;
                }
            }
            string local = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "vPilot");
            return File.Exists(Path.Combine(local, "vPilot.exe")) ? local : null;
        }

        public static string Sha256(string path)
        {
            using (var f = File.OpenRead(path))
            using (var h = SHA256.Create())
                return BitConverter.ToString(h.ComputeHash(f)).Replace("-", "").ToLowerInvariant();
        }

        // launcher.conf: the join link and the P2P choice from the last start.
        private static string StoreFile(Settings s)
        {
            return Path.Combine(s.StateDir, "launcher.conf");
        }

        private static void LoadStored(Settings s)
        {
            if (!File.Exists(StoreFile(s)))
                return;
            foreach (string line in File.ReadAllLines(StoreFile(s)))
            {
                int eq = line.IndexOf('=');
                if (eq < 0)
                    continue;
                string k = line.Substring(0, eq), v = line.Substring(eq + 1);
                if (k == "join" && s.JoinLink == null)
                    s.JoinLink = v;
                if (k == "p2p" && s.P2P == -1)
                {
                    try
                    {
                        s.P2P = ParseP2P(v);
                    }
                    catch (ArgumentException)
                    {
                    }
                }
            }
        }

        public static void Store(Settings s)
        {
            File.WriteAllLines(StoreFile(s), new[]
            {
                "join=" + s.JoinLink,
                "p2p=" + (s.P2P == 0 ? "off" : s.P2P == 1 ? "group" : s.P2P == 2 ? "nearby" : "unset"),
            });
        }

        // The options the adapter runs with; vPilot's own settings file is a copy in the state
        // directory (made from the installed one the first time), so the install is never written.
        public static AdapterOptions Options(Settings s, out string[] vpArgs)
        {
            string adapterDir = AppDomain.CurrentDomain.BaseDirectory;
            string cfg = Path.Combine(s.StateDir, "vPilotConfig.xml");
            if (!File.Exists(cfg))
                File.Copy(Path.Combine(s.VpilotDir, "vPilotConfig.xml"), cfg);
            var a = new List<string> { "-novoice", "-cfg", cfg };
            a.AddRange(s.VpilotArgs);
            vpArgs = a.ToArray();
            return new AdapterOptions
            {
                VpilotDir = s.VpilotDir,
                AdapterDir = adapterDir,
                JoinLink = s.JoinLink,
                P2P = s.P2P,
                StateDir = s.StateDir,
                ResumeFile = Path.Combine(s.StateDir, "resume.state"),
                LoginCid = s.LoginCid,
                LoginPassword = s.LoginPassword,
                LoginName = s.LoginName,
                P2PGroup = s.P2PGroup,
                DeviceName = "vPilot " + s.Version + " (openfsd adapter)",
                HoldSeconds = s.HoldSeconds,
                TestSimAssembly = s.TestSim != null ? Path.Combine(adapterDir, "Openfsd.Vpilot.TestSim.dll") : null,
                TestSimScript = s.TestSim,
            };
        }
    }
}
