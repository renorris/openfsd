// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

using System;
using System.Collections.Generic;
using System.IO;
using Microsoft.Win32;
using Openfsd.Adapters;

[assembly: ClientAdapter(typeof(Openfsd.Vatsys.Info), typeof(Openfsd.Vatsys.Glue))]

namespace Openfsd.Vatsys
{
    public sealed class Info : ClientInfo
    {
        public override string Id { get { return "vatsys"; } }
        public override string Name { get { return "vatSys"; } }
        public override string Program { get { return "vatSys.exe"; } }

        // ../supports has the same versions.
        public override IList<ClientBuild> Builds
        {
            get { return new[] { new ClientBuild("1.4.20", "2d4973e953d2e507fb2c435cc6bdd9e52f162b16513778e60fbf7842d7de0e37") }; }
        }

        public override string FindInstall()
        {
            foreach (string key in new[] { @"SOFTWARE\Sawbe\vatSys", @"SOFTWARE\WOW6432Node\Sawbe\vatSys" })
            {
                using (var k = Registry.LocalMachine.OpenSubKey(key))
                {
                    string path = k == null ? null : k.GetValue("Path") as string;
                    if (!string.IsNullOrEmpty(path) && File.Exists(Path.Combine(path, "bin", Program)))
                        return Path.Combine(path, "bin");
                }
            }
            string usual = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86), "vatSys", "bin");
            return File.Exists(Path.Combine(usual, Program)) ? usual : null;
        }

        // The openfsd app names the installation, whose program is in its folder bin; a user may choose either.
        public override string ProgramFolder(string dir)
        {
            string bin = Path.Combine(dir, "bin");
            return !File.Exists(Path.Combine(dir, Program)) && File.Exists(Path.Combine(bin, Program)) ? bin : dir;
        }

        // It takes none: its only one is a sign-in answer from the browser, for its own program.
        public override string[] Arguments(LaunchOptions o, string[] given)
        {
            if (given.Length > 0)
                throw new ArgumentException("vatSys has no options: " + given[0]);
            return given;
        }
    }
}
