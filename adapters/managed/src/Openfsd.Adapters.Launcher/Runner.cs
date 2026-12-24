// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The client with the adapter in memory: an AppDomain with the client's directory as its base, the
// hooks installed in it, and the client's own entry point run on an STA thread.
using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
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
        private volatile bool leaving; // the adapter ends the client, and the process ends with that

        // Lets another process use the state directory; set by Program.
        public Action ReleaseState = () => { };

        // The launcher's own window, when it has one; set by MainForm.
        public IntPtr OwnWindow;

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
                ApplicationBase = LaunchOptions.DomainBase(o.ClientDir),
                ConfigurationFile = File.Exists(config) ? config : null,
                ApplicationName = client.Name,
            });
            var b = (Bootstrap)domain.CreateInstanceFromAndUnwrap(typeof(Bootstrap).Assembly.Location, typeof(Bootstrap).FullName);
            string why = b.Install(o, glue, client.ProgramAssembly, client.Name, new Restarter(this));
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
                int rc = boot.Run(client.ProgramAssembly, args);
                clientEnded.Set();
                if (leaving) // and then the client ended by itself
                    WaitForTheEnd();
                return rc;
            }
            catch (Exception e)
            {
                if (leaving)
                {
                    // The domain was unloaded under this call.
                    if (e is ThreadAbortException)
                        Thread.ResetAbort();
                    WaitForTheEnd();
                }
                return Program.Fail(o, client, Program.ExitAdapter, client.Name + " stopped: " + e.GetBaseException().Message);
            }
            finally
            {
                boot = null;
            }
        }

        private readonly ManualResetEvent clientEnded = new ManualResetEvent(false);

        // StartAgain or Stop ends the process.
        private static void WaitForTheEnd()
        {
            ClientWindows.CloseMine();
            // Join and not Sleep: only that lets COM calls into this thread's apartment through. What the client
            // held of COM is let go while its domain is unloaded, by calls to the thread that made it, and the
            // unloading waits for them, without an end.
            Thread.CurrentThread.Join();
        }

        // --headless: install and run here, on the main (STA) thread.
        public int RunHere()
        {
            int rc = Install();
            return rc != Program.ExitOk ? rc : Run();
        }

        // Called in the client's domain.
        private sealed class Restarter : ClientRestarter
        {
            private readonly Runner r;

            public Restarter(Runner runner)
            {
                r = runner;
            }

            public override void Ending()
            {
                r.leaving = true;
                ClientWindows.Hide(r.OwnWindow);
            }

            public override void Restart(string password)
            {
                new Thread(() => r.StartAgain(password)) { Name = "restart", IsBackground = false }.Start();
            }

            public override void End(string why)
            {
                new Thread(() => r.Stop(why)) { Name = "stop", IsBackground = false }.Start();
            }
        }

        private const int UnloadMs = 8000;

        // Unload the client's domain, so that nothing it holds (a mutex, a file, a port) is in the new one's way.
        // That runs its finalizers, and one that hangs holds it up for ever. So the user waits for it only so long;
        // then false, and the new start has to do with what is left of the old one.
        private bool EndClient()
        {
            ClientWindows.Settle(OwnWindow, clientEnded);
            bool done = false;
            string why = "it takes too long";
            var unload = new Thread(() =>
            {
                try
                {
                    using (ClientWindows.Wake(OwnWindow))
                        AppDomain.Unload(domain);
                    done = true;
                }
                catch (CannotUnloadAppDomainException e)
                {
                    why = e.Message;
                }
            }) { Name = "unload", IsBackground = true };
            unload.Start();
            if (unload.Join(UnloadMs) && done)
                return true;
            Program.Note(o, "restart: the client did not end cleanly: " + why);
            return false;
        }

        [DllImport("kernel32.dll")]
        private static extern IntPtr GetCurrentProcess();

        [DllImport("kernel32.dll")]
        private static extern bool TerminateProcess(IntPtr process, uint code);

        // End the client and this process, with nothing more run of the client's: no exit handler, and no
        // finalizer. Unloading its domain would take seconds and run them all, and some clients crash in theirs.
        private void Stop(string why)
        {
            o.NoDialogs = true; // while a message box is open, the client's code would go on
            int rc = Program.Fail(o, client, Program.ExitAdapter, why); // the log, status.json and standard error
            TerminateProcess(GetCurrentProcess(), (uint)rc);
        }

        // End the client, then start this program again as it was started, wait for it and end like it.
        private void StartAgain(string password)
        {
            int rc = Program.ExitAdapter;
            bool clean = false;
            try
            {
                clean = EndClient();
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
            if (!clean) // what hung then would do it again
                TerminateProcess(GetCurrentProcess(), (uint)rc);
            Environment.Exit(rc);
        }

        public bool Leaving
        {
            get { return leaving; }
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
