// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// openfsd-<id>.exe: starts a client with its openfsd adapter in memory, so the client joins an openfsd
// v2 network from inside its own process. Nothing on disk is changed: the client runs from its install
// directory in an AppDomain of this process, with its own .config, and what the adapter keeps goes to
// the state directory. The command line is LaunchOptions.cs (docs/adapters.md).
//
// Exit codes: 0, or the client's own; 2 usage, or the client is not installed; 3 this build of the
// client is not supported; 4 the adapter could not start.
using System;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Windows.Forms;

namespace Openfsd.Adapters.Launcher
{
    internal static class Program
    {
        public const int ExitOk = 0, ExitUsage = 2, ExitUnsupported = 3, ExitAdapter = 4;

        [STAThread]
        private static int Main(string[] args)
        {
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);

            LaunchOptions o;
            ClientInfo client;
            string glue;
            Text.Use(CultureInfo.CurrentUICulture.Name); // what is wrong with the options, too, is in the user's language
            try
            {
                client = LoadClient(out glue);
                o = LaunchOptions.Parse(args);
                Text.Use(o.Language);
            }
            catch (Exception e) when (e is ArgumentException || e is IOException || e is InvalidOperationException)
            {
                return Fail(null, null, ExitUsage, e.Message);
            }
            o.AdapterDir = AppDomain.CurrentDomain.BaseDirectory;
            if (o.StateDir == null)
                o.StateDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "openfsd-" + client.Id);

            FileStream running = null;
            try
            {
                Directory.CreateDirectory(o.StateDir);
                // One client per state directory: a second would share its device key and files, and
                // write over its status.
                running = new FileStream(Path.Combine(o.StateDir, "running.lock"), FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None);
            }
            catch (UnauthorizedAccessException e)
            {
                return Fail(null, client, ExitUsage, e.Message, o.NoDialogs);
            }
            catch (IOException e)
            {
                bool there = Directory.Exists(o.StateDir);
                return Fail(null, client, ExitUsage, there ? Text.LaunchRunning(client.Name) : e.Message, o.NoDialogs);
            }
            using (running)
                return Start(o, client, glue, running);
        }

        private static int Start(LaunchOptions o, ClientInfo client, string glue, FileStream running)
        {
            o.ClientDir = o.ClientDir ?? client.FindInstall();
            if (o.ClientDir != null)
                o.ClientDir = client.ProgramFolder(o.ClientDir);
            string exe = o.ClientDir != null ? Path.Combine(o.ClientDir, client.Program) : null;
            if (exe == null || !File.Exists(exe))
                return Fail(o, client, ExitUsage, exe != null ? Text.ManagedLaunchNotInFolder(client.Name, exe) : Text.ManagedLaunchNotInstalled(client.Name));
            string hash;
            try
            {
                hash = Sha256(exe);
            }
            catch (Exception e) when (e is IOException || e is UnauthorizedAccessException)
            {
                return Fail(o, client, ExitUsage, Text.ManagedLaunchUnreadable(exe, e.Message));
            }
            var build = client.Builds.FirstOrDefault(b => string.Equals(b.Sha256, hash, StringComparison.OrdinalIgnoreCase));
            if (build.Sha256 == null)
            {
                Note(o, Text.ManagedLaunchLogUnsupported(exe, hash));
                return Fail(o, client, ExitUnsupported,
                    Text.ManagedLaunchUnsupported(client.Name, client.Builds.Select(b => b.Version).Distinct().Aggregate(Text.LaunchVersionsMore)));
            }
            o.ClientVersion = build.Version;

            if (o.PasswordStdin)
            {
                // The first line; empty when there is none (the device key logs in then).
                using (var r = new StreamReader(Console.OpenStandardInput(), new UTF8Encoding(false)))
                    o.Password = r.ReadLine() ?? "";
            }
            var runner = new Runner(o, client, glue) { ReleaseState = running.Dispose };
            if (o.Headless)
                return runner.RunHere();
            var form = new MainForm(o, client, runner);
            Application.Run(form);
            return form.ExitCode;
        }

        private static ClientInfo LoadClient(out string glue)
        {
            string id = Assembly.GetExecutingAssembly().GetCustomAttributes<AssemblyMetadataAttribute>()
                .First(a => a.Key == "openfsd-adapter").Value;
            glue = Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "Openfsd.Adapter." + id + ".dll");
            if (!File.Exists(glue))
                throw new InvalidOperationException(Text.ManagedLaunchIncomplete(glue));
            var attr = Assembly.LoadFrom(glue).GetCustomAttribute<ClientAdapterAttribute>();
            if (attr == null)
                throw new InvalidOperationException(Text.ManagedLaunchNoAdapter(glue));
            return (ClientInfo)Activator.CreateInstance(attr.Info);
        }

        // Say what went wrong: to the user, in the log, and in status.json for the openfsd client.
        // o is null when the state directory is not ours to write.
        public static int Fail(LaunchOptions o, ClientInfo client, int code, string message, bool quiet = false)
        {
            if (o != null)
            {
                Note(o, message);
                new AdapterStatus { Stopped = true, Error = message }.Write(o.StateDir);
            }
            Console.Error.WriteLine(message);
            if (o != null ? !o.NoDialogs : !quiet && !Environment.GetCommandLineArgs().Contains("--no-dialogs"))
                MessageBox.Show(message, client != null ? Text.Title(client.Name) : "openfsd", MessageBoxButtons.OK, MessageBoxIcon.Error);
            return code;
        }

        public static void Note(LaunchOptions o, string line)
        {
            var log = new Log(Path.Combine(o.StateDir, "adapter.log"));
            log.Write(Text.ManagedLaunchLogLine(line));
            log.Flush();
        }

        private static string Sha256(string path)
        {
            using (var f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read))
            using (var h = SHA256.Create())
                return BitConverter.ToString(h.ComputeHash(f)).Replace("-", "").ToLowerInvariant();
        }
    }
}
