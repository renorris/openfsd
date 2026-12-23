// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The vPilot builds this adapter supports, by the SHA-256 of vPilot.exe. The hooks are found by
// shape at run time (Targets.cs), but only builds listed here are ever injected; anything else
// is refused and the user is pointed at `openfsd link`, which needs no changes to vPilot.
namespace Openfsd.Vpilot.Launcher
{
    internal static class Pins
    {
        public struct Build
        {
            public string Version;
            public string Sha256;
        }

        public static readonly Build[] Supported =
        {
            // vPilot-Setup-3.12.1.exe (installer SHA-256 528a51bf0e71ada11103314d18a9fc0321afac94e2706f2fb13e0fbf5bb4beaa)
            new Build { Version = "3.12.1", Sha256 = "c743f204929309db6f49e8b543db2d661ad09c32a2a7bc71fe419c685d244bff" },
        };
    }
}
