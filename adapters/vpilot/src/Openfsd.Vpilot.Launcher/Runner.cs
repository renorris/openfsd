// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// vPilot with the adapter loaded: an AppDomain with vPilot's directory as its base, the adapter's
// hooks installed in it, and vPilot's own entry point run on an STA thread. Used by the window
// (MainForm) and by --headless, where the openfsd launcher has given everything already.
using System;
using System.IO;
using System.Threading;
using Openfsd.Vpilot.Adapter;

namespace Openfsd.Vpilot.Launcher
{
    internal sealed class Runner
    {
        private readonly Settings s;
        private Bootstrap boot;
        private string[] vpArgs;

        public Runner(Settings settings)
        {
            s = settings;
        }

        // Load the adapter into vPilot's domain. null, or why it could not.
        public string Install()
        {
            AdapterOptions o = Program.Options(s, out vpArgs);
            s.LoginPassword = null; // the options carry it to liblink, which wipes its copy
            var setup = new AppDomainSetup
            {
                ApplicationBase = s.VpilotDir,
                ConfigurationFile = Path.Combine(s.VpilotDir, "vPilot.exe.config"),
                ApplicationName = "vPilot",
            };
            AppDomain domain = AppDomain.CreateDomain("vPilot", null, setup);
            boot = (Bootstrap)domain.CreateInstanceFromAndUnwrap(typeof(Bootstrap).Assembly.Location, typeof(Bootstrap).FullName);
            string err = boot.Install(o);
            if (err != null)
                boot = null;
            return err;
        }

        // vPilot's Main on the calling thread (STA); its exit code.
        public int Run()
        {
            try
            {
                return boot.Run(vpArgs);
            }
            catch (Exception e)
            {
                return Program.Fail(s, Program.ExitAdapter, "vPilot stopped: " + e.GetBaseException().Message);
            }
            finally
            {
                boot = null;
            }
        }

        // --headless: install and run here, on the main (STA) thread.
        public int RunHere()
        {
            string err = Install();
            if (err != null)
                return Program.Fail(s, Program.ExitAdapter, "The openfsd adapter could not start: " + err);
            return Run();
        }

        public AdapterStatus Status()
        {
            try
            {
                return boot?.GetStatus();
            }
            catch (AppDomainUnloadedException)
            {
                return null;
            }
        }

        public bool Running
        {
            get { return boot != null; }
        }
    }
}
