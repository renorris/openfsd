// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The client with the adapter in memory: an AppDomain with the client's directory as its base, the
// hooks installed in it, and the client's own entry point run on an STA thread.
using System;
using System.IO;

namespace Openfsd.Adapters.Launcher
{
    internal sealed class Runner
    {
        private readonly LaunchOptions o;
        private readonly ClientInfo client;
        private readonly string glue;
        private volatile Bootstrap boot;
        private string[] args;

        public Runner(LaunchOptions options, ClientInfo client, string glue)
        {
            o = options;
            this.client = client;
            this.glue = glue;
        }

        // Load the adapter into the client's domain. An exit code; the user has been told when it is not 0.
        public int Install()
        {
            try
            {
                args = client.Arguments(o, o.ClientArguments);
            }
            catch (ArgumentException e)
            {
                return Program.Fail(o, client, Program.ExitUsage, e.Message);
            }
            catch (Exception e) when (e is IOException || e is UnauthorizedAccessException)
            {
                return Program.Fail(o, client, Program.ExitAdapter, e.Message);
            }
            string config = Path.Combine(o.ClientDir, client.Program + ".config");
            var domain = AppDomain.CreateDomain(client.Name, null, new AppDomainSetup
            {
                ApplicationBase = o.ClientDir,
                ConfigurationFile = File.Exists(config) ? config : null,
                ApplicationName = client.Name,
            });
            var b = (Bootstrap)domain.CreateInstanceFromAndUnwrap(typeof(Bootstrap).Assembly.Location, typeof(Bootstrap).FullName);
            string why = b.Install(o, glue, client.ProgramAssembly, client.Name + " " + o.ClientVersion);
            o.Password = null; // the client's domain has its own copy
            if (why != null)
                return Program.Fail(o, client, Program.ExitAdapter, "The openfsd adapter could not start: " + why);
            boot = b;
            return Program.ExitOk;
        }

        // The client's entry point on the calling (STA) thread; its exit code.
        public int Run()
        {
            try
            {
                return boot.Run(client.ProgramAssembly, args);
            }
            catch (Exception e)
            {
                return Program.Fail(o, client, Program.ExitAdapter, client.Name + " stopped: " + e.GetBaseException().Message);
            }
            finally
            {
                boot = null;
            }
        }

        // --headless: install and run here, on the main (STA) thread.
        public int RunHere()
        {
            int rc = Install();
            return rc != Program.ExitOk ? rc : Run();
        }

        public bool Running
        {
            get { return boot != null; }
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
    }
}
