// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The launch contract's command line, the same for every adapter (docs/adapters.md):
//
//   --join LINK --cid N [--name NAME] [--password-stdin] [--p2p off|group|nearby] [--p2p-group CODE]
//   [--network NAME] [--state DIR] [--client DIR] [--voice FILE] [--language TAG] [--hold SECONDS]
//   [--headless] [--no-dialogs] [-- client options]
//
// Also: --start (the window starts the client at once), and for tests --test-module DLL and
// --test-argument TEXT, refused unless OPENFSD_ADAPTER_TEST=1.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;

namespace Openfsd.Adapters
{
    [Serializable]
    public sealed class LaunchOptions
    {
        public const string TestVariable = "OPENFSD_ADAPTER_TEST";

        public string JoinLink;
        public string Network;          // --network as given; show NetworkName
        public uint Cid;                // the account on the network; never the client's own setting
        public string RealName;
        public string Password;         // null: none was given
        public bool PasswordStdin;
        public int P2P = OaNative.OA_P2P_UNSET;
        public string P2PGroup;
        public string StateDir;
        public string ClientDir;
        public string VoiceFile;        // the openfsd client's voice settings; the file may not be there (yet)
        public string Language;         // a tag: the one the user chose in openfsd's client, else Windows'
        public bool LanguageChosen;
        public int HoldSeconds = 60;
        public bool Headless, NoDialogs, Start;
        public string TestModule, TestArgument;
        public string[] ClientArguments = new string[0]; // after "--"

        // Filled in by the launcher.
        public string AdapterDir;       // the launcher, the glue and openfsd_adapter.dll
        public string ClientVersion;    // of the supported build

        // The client's domain starts from its directory as Windows starts a program there: with a backslash at
        // the end. A client that takes its folder from it would otherwise look one level too high.
        public static string DomainBase(string clientDir)
        {
            return clientDir.TrimEnd('\\') + "\\";
        }

        public static bool TestMode
        {
            get { return Environment.GetEnvironmentVariable(TestVariable) == "1"; }
        }

        // Throws ArgumentException with a message for the user.
        public static LaunchOptions Parse(string[] args)
        {
            var o = new LaunchOptions { Language = CultureInfo.CurrentUICulture.Name };
            for (int i = 0; i < args.Length; i++)
            {
                string a = args[i];
                Func<string> next = () =>
                {
                    if (i + 1 >= args.Length)
                        throw new ArgumentException(Text.LaunchOptionNoValue(a));
                    return args[++i];
                };
                switch (a)
                {
                    case "--join": o.JoinLink = next(); break;
                    case "--network": o.Network = next(); break;
                    case "--cid":
                        if (!uint.TryParse(next(), out o.Cid) || o.Cid == 0 || o.Cid > int.MaxValue)
                            throw new ArgumentException(Text.LaunchOptionCid);
                        break;
                    case "--name": o.RealName = next(); break;
                    case "--password-stdin": o.PasswordStdin = true; break;
                    case "--p2p": o.P2P = ParseP2P(next()); break;
                    case "--p2p-group": o.P2PGroup = next(); break;
                    case "--state": o.StateDir = Path.GetFullPath(next()); break;
                    case "--client": o.ClientDir = Path.GetFullPath(next()); break;
                    case "--voice": o.VoiceFile = Path.GetFullPath(next()); break;
                    case "--language": o.Language = next(); o.LanguageChosen = true; break;
                    case "--hold":
                        if (!int.TryParse(next(), out o.HoldSeconds) || o.HoldSeconds < 0 || o.HoldSeconds > 86400)
                            throw new ArgumentException(Text.LaunchOptionHold);
                        break;
                    case "--headless": o.Headless = true; break;
                    case "--no-dialogs": o.NoDialogs = true; break;
                    case "--start": o.Start = true; break;
                    case "--test-module": o.TestModule = Path.GetFullPath(next()); break;
                    case "--test-argument": o.TestArgument = next(); break;
                    case "--":
                        var rest = new List<string>();
                        for (i++; i < args.Length; i++)
                            rest.Add(args[i]);
                        o.ClientArguments = rest.ToArray();
                        break;
                    default:
                        throw new ArgumentException(Text.LaunchOptionUnknown(a));
                }
            }
            // A test may have to start the adapter through a program that passes no test options.
            if (o.TestModule == null && TestMode)
            {
                string m = Environment.GetEnvironmentVariable(TestVariable + "_MODULE");
                if (!string.IsNullOrEmpty(m))
                {
                    o.TestModule = Path.GetFullPath(m);
                    o.TestArgument = Environment.GetEnvironmentVariable(TestVariable + "_ARGUMENT");
                }
            }
            if (o.TestModule != null && !TestMode)
                throw new ArgumentException(Text.ManagedLaunchOptionTestModule(TestVariable));
            if (o.Headless && (string.IsNullOrWhiteSpace(o.JoinLink) || o.Cid == 0))
                throw new ArgumentException(Text.ManagedLaunchOptionHeadless);
            return o;
        }

        // For the client's window title and account line: --network, else the join link's host. Safe to
        // show (NetText.Clean).
        public string NetworkName
        {
            get
            {
                string given = NetText.Clean(Network, NetText.NameLength).Trim();
                if (given.Length > 0)
                    return given;
                string s = JoinLink ?? "";
                int at = s.IndexOf("://", StringComparison.Ordinal);
                s = at >= 0 ? s.Substring(at + 3) : s;
                int end = s.IndexOfAny(new[] { '#', '/', '?' });
                s = end >= 0 ? s.Substring(0, end) : s;
                int colon = s.LastIndexOf(':');
                s = NetText.Clean(colon > 0 && s.IndexOf(']', colon) < 0 ? s.Substring(0, colon) : s, NetText.NameLength).Trim();
                return s.Length > 0 ? s : "openfsd";
            }
        }

        // Arguments as one Windows command line, quoted so that the program gets them back unchanged.
        public static string CommandLine(IEnumerable<string> args)
        {
            var b = new StringBuilder();
            foreach (string a in args)
            {
                if (b.Length > 0)
                    b.Append(' ');
                if (a.Length > 0 && a.IndexOfAny(new[] { ' ', '\t', '"' }) < 0)
                {
                    b.Append(a);
                    continue;
                }
                b.Append('"');
                int slashes = 0;
                foreach (char c in a)
                {
                    // backslashes are doubled only before a quote
                    if (c == '"')
                        b.Append('\\', slashes + 1);
                    slashes = c == '\\' ? slashes + 1 : 0;
                    b.Append(c);
                }
                b.Append('\\', slashes).Append('"');
            }
            return b.ToString();
        }

        public static int ParseP2P(string v)
        {
            switch (v)
            {
                case "off": return OaNative.OA_P2P_OFF;
                case "group": return OaNative.OA_P2P_GROUP;
                case "nearby": return OaNative.OA_P2P_NEARBY;
                case "": case "unset": return OaNative.OA_P2P_UNSET;
                default: throw new ArgumentException(Text.LaunchOptionP2p);
            }
        }

        public static string P2PName(int v)
        {
            return v == OaNative.OA_P2P_OFF ? "off" : v == OaNative.OA_P2P_GROUP ? "group"
                : v == OaNative.OA_P2P_NEARBY ? "nearby" : "unset";
        }
    }
}
