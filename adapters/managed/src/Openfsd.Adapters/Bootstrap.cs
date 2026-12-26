// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Runs inside the AppDomain the launcher creates for the client (application base: the client's
// install directory, configuration: the client's own). Loads the network library and the glue,
// installs the hooks, then runs the client's own entry point. Nothing is written to the client's
// directory.
using System;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Threading;
using HarmonyLib;

namespace Openfsd.Adapters
{
    // The launcher's side of an end of the client that the adapter brings about; lives in the launcher's domain.
    public abstract class ClientRestarter : MarshalByRefObject
    {
        // The client will end; its session logs off now.
        public abstract void Ending();

        // It has logged off. Returns at once; the client's domain is unloaded soon after.
        public abstract void Restart(string password);

        // It has logged off. The process ends now, and the user is told why.
        public abstract void End(string why);

        public override object InitializeLifetimeService()
        {
            return null;
        }
    }

    public sealed class Bootstrap : MarshalByRefObject
    {
        private readonly object ending = new object();
        private AdapterHost host;
        private ClientGlue glue;
        private Timer statusTimer;
        private string error;
        private bool ended, leaving, gone; // gone: the status is the launcher's now
        private int lost;
        private readonly ManualResetEvent loggedOff = new ManualResetEvent(false);

        public Bootstrap()
        {
            string dir = Path.GetDirectoryName(typeof(Bootstrap).Assembly.Location);
            AppDomain.CurrentDomain.AssemblyResolve += (o, e) => Resolve(new AssemblyName(e.Name), dir, AppDomain.CurrentDomain.GetAssemblies());
            AppDomain.CurrentDomain.TypeResolve += (o, e) => Patched(e.Name, AppDomain.CurrentDomain.GetAssemblies());
        }

        // Where Harmony keeps its list of what is patched, for every copy of it in the process. A plug-in
        // that brings a copy must find the list that ours has begun. Harmony 2.2 to 2.3 looks for it by the
        // type's name alone, which finds nothing, and would begin a second list: where it then hooked a method
        // that we hook, ours would be gone, and our own list would still show it. This event is the
        // last question before that. Older and newer versions look through all assemblies by themselves.
        internal static Assembly Patched(string type, Assembly[] loaded)
        {
            const string list = "HarmonySharedState";
            return type == list ? loaded.FirstOrDefault(a => a.GetName().Name == list) : null;
        }

        // This assembly, our Harmony and the glue are loaded from the adapter's directory (load-from context),
        // outside the domain's application base, so requests by name that nobody else can answer end here: with
        // the file beside this assembly, or with what is loaded already. Never with an older version than
        // was asked for: a plug-in of the client may bring a newer copy of a library than another one.
        internal static Assembly Resolve(AssemblyName want, string dir, Assembly[] loaded)
        {
            string f = Path.Combine(dir, want.Name + ".dll");
            if (File.Exists(f) && Enough(AssemblyName.GetAssemblyName(f), want))
                return Assembly.LoadFrom(f);
            foreach (var a in loaded)
                if (Enough(a.GetName(), want))
                    return a;
            return null;
        }

        private static bool Enough(AssemblyName have, AssemblyName want)
        {
            return string.Equals(have.Name, want.Name, StringComparison.OrdinalIgnoreCase) && (want.Version == null || have.Version >= want.Version);
        }

        public override object InitializeLifetimeService()
        {
            return null; // as long as the domain
        }

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern IntPtr LoadLibraryW(string path);

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern bool SetDllDirectoryW(string path);

        // null, or why the adapter cannot run.
        public string Install(LaunchOptions o, string glueFile, string programAssembly, string name, ClientRestarter restarter)
        {
            Log log = null;
            string clientName = name + " " + o.ClientVersion;
            Text.Use(o.Language); // this domain has a copy of the assembly of its own
            try
            {
                log = new Log(Path.Combine(o.StateDir, "adapter.log"));
                log.Write(Text.ManagedLogStart(clientName, o.ClientDir));
                // The domain has evidence of its own (see the launcher); it must not cost the client rights.
                var domain = AppDomain.CurrentDomain;
                if (!domain.IsFullyTrusted || !domain.PermissionSet.IsUnrestricted() || !Assembly.GetExecutingAssembly().IsFullyTrusted)
                    return Failed(log, Text.ManagedFitNotTrusted);

                // Loaded by full path, so that every later call by name binds to this one.
                string dll = Path.Combine(o.AdapterDir, OaNative.Dll);
                if (LoadLibraryW(dll) == IntPtr.Zero)
                    return Failed(log, Text.ManagedFitNoLibrary(dll, Marshal.GetLastWin32Error()));

                // The client's native libraries are found in its directory when it runs as its own
                // program; this process's directory is the launcher's.
                SetDllDirectoryW(o.ClientDir);
                Environment.CurrentDirectory = o.ClientDir;

                host = new AdapterHost
                {
                    Options = o,
                    Log = log,
                    Harmony = new Harmony("org.openfsd.adapter"),
                    Client = Assembly.Load(programAssembly),
                    ClientName = name,
                };
                host.Restart = () => Restart(restarter);
                var attr = Assembly.LoadFrom(glueFile).GetCustomAttribute<ClientAdapterAttribute>();
                glue = (ClientGlue)Activator.CreateInstance(attr.Glue);
                host.Failing = glue.Failed;
                host.Session = new OaSession(new OaSettings
                {
                    JoinLink = o.JoinLink,
                    StateDir = o.StateDir,
                    ClientName = clientName,
                    P2P = o.P2P,
                    P2PGroup = o.P2PGroup,
                    HoldSeconds = o.HoldSeconds,
                    Language = o.Language,
                    LanguageChosen = o.LanguageChosen,
                    PositionMs = glue.PositionMs,
                }, log.Library);
                log.Write(Text.ManagedLogLibrary(OaSession.LibraryVersion));
                glue.Install(host);
                if (host.OpenGate != null)
                    throw new HookException(host.OpenGate);

                if (o.TestModule != null)
                {
                    if (!LaunchOptions.TestMode)
                        return Failed(log, Text.ManagedFitTestMode);
                    var t = Assembly.LoadFrom(o.TestModule).GetTypes().First(x => x.IsPublic && typeof(ITestModule).IsAssignableFrom(x));
                    ((ITestModule)Activator.CreateInstance(t)).Install(host, o.TestArgument);
                    log.Write(Text.ManagedLogTestModule(t.FullName));
                }

                AppDomain.CurrentDomain.ProcessExit += (s, e) => End();
                AppDomain.CurrentDomain.UnhandledException += (s, e) =>
                {
                    log.Write(Text.ManagedLogClientCrashed(clientName, "" + e.ExceptionObject));
                    log.Flush();
                    host.Session.Abandon();
                };
                statusTimer = new Timer(_ =>
                {
                    Look(restarter);
                    WriteStatus();
                }, null, 0, 1000);
                return null;
            }
            catch (HookException e)
            {
                return Failed(log, Text.ManagedFitStructure(clientName, e.Message));
            }
            catch (Exception e)
            {
                log?.Write(e.ToString());
                return Failed(log, e.GetBaseException().Message);
            }
        }

        private string Failed(Log log, string why)
        {
            log?.Write(Text.ManagedLogFailed(why));
            host?.Session?.Dispose();
            log?.Flush();
            return error = why;
        }

        // The client's own entry point, on the calling (STA) thread, in this domain.
        public int Run(string programAssembly, string[] args)
        {
            try
            {
                return AppDomain.CurrentDomain.ExecuteAssemblyByName(programAssembly, args);
            }
            catch (Exception e)
            {
                host.Log.Write(Text.ManagedLogClientStopped(e.ToString()));
                error = e.GetBaseException().Message;
                throw new InvalidOperationException(error); // a type the launcher's domain knows
            }
            finally
            {
                End();
            }
        }

        public AdapterStatus GetStatus()
        {
            var s = host?.Session != null ? AdapterStatus.From(host.Session.Status(), host.Session.Voice.Status()) : new AdapterStatus();
            s.Error = error ?? (host != null && host.HasFailed ? NetText.Stopped(host.ClientName) : host?.UserError) ?? "";
            s.Stopped = ended;
            return s;
        }

        private void WriteStatus()
        {
            // Under the lock, so that nothing is written after the last one.
            lock (ending)
            {
                if (!ended)
                    GetStatus().Write(host.StateDir);
            }
        }

        // A gate has lost its hooks (Gates.cs). The client's own code may have run since the last look, so
        // putting them back is not enough: the client ends. In this one case it ends at once, by no way of its
        // own, and what it has not saved is lost: its code must not go on without the gates.
        private void Look(ClientRestarter restarter)
        {
            string gate = Gates.Lost();
            if (gate == null || Interlocked.Exchange(ref lost, 1) != 0)
                return;
            error = NetText.TakenOut(host.ClientName);
            var ui = host.Session.Ui;
            var clock = System.Diagnostics.Stopwatch.StartNew();
            host.Log.Write(Text.ManagedLogGateLost(gate));
            try
            {
                Gates.PutBack();
            }
            catch (Exception e)
            {
                // It must not run without them, not even for its way out.
                host.Log.Write(Text.ManagedLogGateNotBack(e.ToString()));
                ended = true;
                var s = GetStatus();
                s.Write(host.StateDir);
                host.Log.Flush(200);
                System.Diagnostics.Process.GetCurrentProcess().Kill();
            }
            host.Fail(Text.ManagedLogGateGone);
            Leave(Text.ManagedLogClientEnds, restarter, 1000, () =>
            {
                Heard(ui, 1000 - (int)clock.ElapsedMilliseconds);
                restarter.End(error);
            });
            // Whoever took them may not be done yet. Until the process is gone:
            for (bool noted = false; ; Thread.Sleep(100))
                try
                {
                    Gates.PutBack();
                }
                catch (Exception e) when (!(e is ThreadAbortException) && !noted)
                {
                    noted = true;
                    host.Log.Write(Text.ManagedLogGateBack(e.ToString()));
                }
                catch (Exception e) when (!(e is ThreadAbortException))
                {
                }
        }

        // The glue has told the client that it is offline, by a message to the thread of its windows. Until that
        // has been handled, or for so long: the thread may be busy, or stuck.
        private void Heard(SynchronizationContext ui, int ms)
        {
            if (ui == null || ms <= 0)
                return;
            var heard = new ManualResetEventSlim(); // not disposed: its turn may come later
            try
            {
                ui.Post(_ => heard.Set(), null);
                heard.Wait(ms);
            }
            catch (Exception e) // the thread has ended, for one; whatever it is, the client ends
            {
                host.Log.Write(Text.ManagedLogClientWindows(e.Message));
            }
        }

        private void Restart(ClientRestarter restarter)
        {
            Leave(Text.ManagedLogClientAgain, restarter, Timeout.Infinite, () =>
            {
                EndLoop();
                restarter.Restart(host.Options.Password ?? "");
            });
        }

        // On a thread of its own: .NET does not abort a thread that is in a catch or finally block, so a
        // caller waiting in one for its end would hold up the domain's.
        private void Leave(string what, ClientRestarter restarter, int patience, Action then)
        {
            lock (ending)
            {
                if (ended || leaving)
                    return;
                leaving = true;
            }
            host.Log.Write(what);
            restarter.Ending();
            new Thread(() =>
            {
                var off = new Thread(() =>
                {
                    try
                    {
                        End();
                    }
                    catch (Exception e)
                    {
                        host.Log.Write(Text.ManagedLogLogoffError(e.ToString()));
                    }
                }) { Name = "log off", IsBackground = true };
                off.Start();
                if (!off.Join(patience))
                {
                    host.Log.Write(Text.ManagedLogLogoffSlow);
                    host.Log.Flush();
                    lock (ending)
                        gone = true;
                }
                then();
            }) { Name = "end the client", IsBackground = true }.Start();
        }

        // The client's message loop ends, and with it, in most clients, the program, by its own way out. Aborting
        // a thread that has windows, which is what unloading a domain does, is only for those that stay.
        private void EndLoop()
        {
#if !NET
            try
            {
                host.Session.Ui?.Post(_ => System.Windows.Forms.Application.ExitThread(), null);
            }
            catch (Exception e)
            {
                host.Log.Write(Text.ManagedLogMessageLoop(e.ToString()));
            }
#endif
        }

        // Log off and say so; once, however the client ends. When the launcher goes on after it (Leave), the
        // last status from here is that of a client that is offline, not stopped. A second caller waits for the first.
        private void End()
        {
            bool first;
            lock (ending)
            {
                first = !ended;
                ended = true;
            }
            if (!first)
            {
                loggedOff.WaitOne(10000);
                return;
            }
            try
            {
                LogOff();
            }
            finally
            {
                host.Log.Flush();
                loggedOff.Set();
            }
        }

        private void LogOff()
        {
            statusTimer?.Dispose();
            try
            {
                glue.Stopping();
            }
            catch (Exception e)
            {
                host.Log.Write(Text.ManagedLogStopping(e.ToString()));
            }
            host.Ending = true;
            host.CloseWindows();
            // The client gave the session up without its user asking, and now it ends, as some do when their
            // simulator crashed. Logging off would end the session; left alone, a new start goes on with it. Not
            // when only the client's domain goes: the library would call into what is no longer there.
            if (!leaving && host.Session.Status().Holding)
                host.Log.Write(Text.ManagedLogLogoffKept);
            else
            {
                host.Log.Write(Text.ManagedLogLogoff);
                host.Session.Dispose();
            }
            lock (ending)
            {
                if (gone)
                    return;
                var s = GetStatus();
                s.Stopped = !leaving;
                s.Write(host.StateDir);
            }
        }
    }
}
