// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The client with the adapter in memory: an AppDomain with the client's directory as its base, the
// hooks installed in it, and the client's own entry point run on an STA thread.
using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Security;
using System.Security.Policy;
using System.Text;
using System.Threading;
using System.Windows.Forms;

namespace Openfsd.Adapters.Launcher
{
    internal sealed class Runner
    {
        private readonly LaunchOptions o;
        private readonly ClientInfo client;
        private readonly string glue;
        private volatile Bootstrap boot;
        private AppDomain domain;
        private string[] args;
        private Thread restart;

        // Lets another process use the state directory; set by Program.
        public Action ReleaseState = () => { };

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
            // .NET keeps a program's user settings (user.config) in a directory named after the domain and
            // a hash of its URL evidence. These are the adapter's own and constant: the client neither
            // reads nor writes the settings of its normal starts, and finds those of its openfsd starts
            // wherever the adapter is installed. The URL is only hashed; nothing is ever fetched from it.
            var who = new Evidence(new EvidenceBase[]
            {
                new Url("http://openfsd.invalid/" + client.Id), new Zone(SecurityZone.MyComputer),
            }, null);
            domain = AppDomain.CreateDomain("openfsd-" + client.Id, who, new AppDomainSetup
            {
                ApplicationBase = o.ClientDir,
                ConfigurationFile = File.Exists(config) ? config : null,
                ApplicationName = client.Name,
            });
            var b = (Bootstrap)domain.CreateInstanceFromAndUnwrap(typeof(Bootstrap).Assembly.Location, typeof(Bootstrap).FullName);
            string why = b.Install(o, glue, client.ProgramAssembly, client.Name + " " + o.ClientVersion, new Restarter(this));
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
                if (restart != null)
                {
                    // The domain was unloaded under this call. The restart ends the process.
                    if (e is ThreadAbortException)
                        Thread.ResetAbort();
                    restart.Join();
                }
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

        // AdapterHost.RestartClient, called in the client's domain, which has logged off.
        private sealed class Restarter : ClientRestarter
        {
            private readonly Runner r;

            public Restarter(Runner runner)
            {
                r = runner;
            }

            public override void Restart(string password)
            {
                r.restart = new Thread(() => r.StartAgain(password)) { Name = "restart", IsBackground = false };
                r.restart.Start();
            }
        }

        // End the client by unloading its domain, so that nothing it holds (a mutex, a file, a port) is in
        // the new one's way; then start this program again as it was started, wait for it and end like it.
        private void StartAgain(string password)
        {
            int rc = Program.ExitAdapter;
            try
            {
                try
                {
                    AppDomain.Unload(domain);
                }
                catch (CannotUnloadAppDomainException e)
                {
                    Program.Note(o, "restart: the client did not end cleanly: " + e.Message);
                }
                ReleaseState();
                var a = Environment.GetCommandLineArgs().Skip(1).ToList();
                int own = a.IndexOf("--");
                own = own < 0 ? a.Count : own;
                if (!o.Headless && !o.Start)
                    a.Insert(own, "--start");
                if (!o.PasswordStdin)
                    a.Insert(own, "--password-stdin");
                using (var p = Process.Start(new ProcessStartInfo(Application.ExecutablePath, LaunchOptions.CommandLine(a))
                {
                    UseShellExecute = false,
                    RedirectStandardInput = true,
                    WorkingDirectory = o.AdapterDir,
                }))
                {
                    byte[] line = new UTF8Encoding(false).GetBytes(password + "\n");
                    p.StandardInput.BaseStream.Write(line, 0, line.Length);
                    Array.Clear(line, 0, line.Length);
                    p.StandardInput.Close();
                    p.WaitForExit();
                    rc = p.ExitCode;
                }
            }
            catch (Exception e)
            {
                rc = Program.Fail(o, client, Program.ExitAdapter, client.Name + " could not start again: " + e.GetBaseException().Message);
            }
            Environment.Exit(rc);
        }

        public bool Restarting
        {
            get { return restart != null; }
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
