// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Runs inside the AppDomain the launcher creates for vPilot (application base: vPilot's install
// directory, configuration: vPilot.exe.config). Installs the hooks, then runs vPilot's own entry
// point. Nothing is written to vPilot's directory.
using System;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Threading;
using HarmonyLib;

namespace Openfsd.Vpilot.Adapter
{
    [Serializable]
    public sealed class AdapterOptions
    {
        public string VpilotDir;
        public string AdapterDir;
        public string JoinLink;
        public int P2P = -1;
        public string StateDir;
        public string ResumeFile;
        public string DeviceName;
        public int HoldSeconds = 60;
        public int LogLevel = 1;
        // The account liblink logs in with, whatever vPilot's own settings say (0: vPilot's);
        // given by the openfsd launcher. The group code for P2P "group".
        public uint LoginCid;
        public string LoginPassword;
        public string LoginName;
        public string P2PGroup;
        // Test only (the launcher refuses these outside test mode): the synthetic simulator.
        public string TestSimAssembly;
        public string TestSimScript;
    }

    [Serializable]
    public sealed class AdapterStatus
    {
        public bool Attached, ClientConnected, Online, Reconnecting, Stopped;
        public string Callsign;
        public ulong LinesIn, LinesOut, PositionsIn, PositionsOut, Aliases, Resumes;
        public string Error;

        public string ToJson()
        {
            return string.Format(
                "{{\"attached\":{0},\"client_connected\":{1},\"online\":{2},\"reconnecting\":{3},\"callsign\":\"{4}\"," +
                "\"lines_in\":{5},\"lines_out\":{6},\"positions_in\":{7},\"positions_out\":{8},\"aliases\":{9},\"resumes\":{10}," +
                "\"stopped\":{11},\"error\":\"{12}\"}}",
                B(Attached), B(ClientConnected), B(Online), B(Reconnecting), Esc(Callsign), LinesIn, LinesOut, PositionsIn,
                PositionsOut, Aliases, Resumes, B(Stopped), Esc(Error));
        }

        private static string B(bool b)
        {
            return b ? "true" : "false";
        }

        // A JSON string's contents.
        public static string Esc(string s)
        {
            if (s == null)
                return "";
            var b = new System.Text.StringBuilder(s.Length + 8);
            foreach (char c in s)
            {
                if (c == '"' || c == '\\')
                    b.Append('\\').Append(c);
                else if (c < ' ')
                    b.AppendFormat("\\u{0:x4}", (int)c);
                else
                    b.Append(c);
            }
            return b.ToString();
        }
    }

    public sealed class Bootstrap : MarshalByRefObject
    {
        private LinkHost link;
        private Log log;
        private string error;
        private Timer statusTimer;
        private string statusFile;

        public Bootstrap()
        {
            // This assembly and Harmony are loaded from the adapter's directory (load-from
            // context), outside the domain's application base (vPilot's directory). Requests by
            // name, such as deserializing AdapterOptions, are answered with what is loaded already
            // or with the file beside this assembly.
            string dir = Path.GetDirectoryName(typeof(Bootstrap).Assembly.Location);
            AppDomain.CurrentDomain.AssemblyResolve += (o, e) =>
            {
                string name = new AssemblyName(e.Name).Name;
                foreach (var a in AppDomain.CurrentDomain.GetAssemblies())
                    if (a.GetName().Name == name)
                        return a;
                string f = Path.Combine(dir, name + ".dll");
                return File.Exists(f) ? Assembly.LoadFrom(f) : null;
            };
        }

        public override object InitializeLifetimeService()
        {
            return null;
        }

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern IntPtr LoadLibraryW(string path);

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern bool SetDllDirectoryW(string path);

        // null, or why the adapter cannot run.
        public string Install(AdapterOptions o)
        {
            try
            {
                Directory.CreateDirectory(o.StateDir);
                log = new Log(Path.Combine(o.StateDir, "adapter.log"));
                log.Write("adapter starting; vPilot in " + o.VpilotDir);

                // link.dll sits beside the adapter; load it by full path so P/Invoke binds to it.
                string dll = Path.Combine(o.AdapterDir, "link.dll");
                if (LoadLibraryW(dll) == IntPtr.Zero)
                    return "cannot load " + dll + " (error " + Marshal.GetLastWin32Error() + ")";

                // vPilot's native dependencies (SimConnect.dll beside vPilot.exe) are found in its
                // directory when it runs as vPilot.exe; this process's directory is the launcher's.
                SetDllDirectoryW(o.VpilotDir);

                Assembly vp = Assembly.Load("vPilot");
                var s = SessionTargets.Find(vp);
                var m = ManagerTargets.Find(vp, s);
                log.Write("hook targets: session " + s.Type.Name + ", manager " + m.Type.Name);

                var h = new Harmony("org.openfsd.vpilot");
                RedirectLog(h, o);
                Files.Install(h, vp, o.VpilotDir, o.StateDir);
                link = new LinkHost(o, log);
                Hooks.Install(h, s, m, link, log);

                if (o.TestSimAssembly != null)
                {
                    if (Environment.GetEnvironmentVariable("OPENFSD_VPILOT_TEST") != "1")
                        return "the synthetic simulator runs only in test mode (OPENFSD_VPILOT_TEST=1)";
                    var t = Assembly.LoadFrom(o.TestSimAssembly).GetType("Openfsd.Vpilot.TestSim.FakeSim", true);
                    t.GetMethod("Install").Invoke(null, new object[] { vp, h, o.TestSimScript, o.StateDir });
                    log.Write("test mode: synthetic simulator installed");
                }

                statusFile = Path.Combine(o.StateDir, "status.json");
                statusTimer = new Timer(_ => WriteStatus(), null, 1000, 1000);
                return null;
            }
            catch (HookException e)
            {
                error = "this vPilot build does not have the expected structure (" + e.Message + ")";
            }
            catch (Exception e)
            {
                error = e.GetBaseException().Message;
                log?.Write("adapter: " + e);
            }
            log?.Write("adapter: " + error);
            return error;
        }

        // vPilot's own Main, on the calling (STA) thread, in this domain.
        public int Run(string[] args)
        {
            try
            {
                return AppDomain.CurrentDomain.ExecuteAssemblyByName("vPilot", args);
            }
            finally
            {
                Shutdown();
            }
        }

        public AdapterStatus GetStatus()
        {
            var st = link != null ? link.Status() : new AdapterStatus();
            st.Error = error;
            return st;
        }

        public void Shutdown()
        {
            statusTimer?.Dispose();
            statusTimer = null;
            WriteStatus(true);
            if (link != null)
            {
                log.Write("adapter: logging off and stopping liblink");
                link.Dispose();
                link = null;
            }
        }

        private void WriteStatus()
        {
            WriteStatus(false);
        }

        private void WriteStatus(bool stopped)
        {
            try
            {
                if (statusFile != null && link != null)
                {
                    var st = link.Status();
                    st.Stopped = stopped;
                    st.Error = error;
                    File.WriteAllText(statusFile, st.ToJson());
                }
            }
            catch (IOException)
            {
            }
        }

        // vPilot writes its log next to vPilot.exe. Send it to the adapter's directory instead,
        // so the install stays exactly as it was (Serilog.Sinks.File is a public library).
        private static string vpilotDir, stateDir;

        private static void RedirectLog(Harmony h, AdapterOptions o)
        {
            vpilotDir = Path.GetFullPath(o.VpilotDir).TrimEnd('\\') + "\\";
            stateDir = o.StateDir;
            Assembly sinks = Assembly.Load("Serilog.Sinks.File");
            Type ext = sinks.GetType("Serilog.FileLoggerConfigurationExtensions", true);
            var prefix = new HarmonyMethod(typeof(Bootstrap).GetMethod("LogPath", BindingFlags.Static | BindingFlags.NonPublic));
            foreach (var m in ext.GetMethods(BindingFlags.Public | BindingFlags.Static).Where(x => x.Name == "File" &&
                         x.GetParameters().Any(p => p.Name == "path" && p.ParameterType == typeof(string))))
                h.Patch(m, prefix: prefix);
        }

        private static void LogPath(ref string path)
        {
            if (path != null && Path.GetFullPath(path).StartsWith(vpilotDir, StringComparison.OrdinalIgnoreCase))
                path = Path.Combine(stateDir, "vpilot-" + Path.GetFileName(path));
        }
    }
}
