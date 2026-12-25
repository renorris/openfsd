// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The client's start, as a guest in the adapter's process: its command line is not ours, restarting is
// the launcher's work, and it does not report to, update from or ask its maker for anything here.
using System;
using System.Globalization;
using System.Linq;
using System.Diagnostics;
using System.Threading.Tasks;
using Openfsd.Adapters;

namespace Openfsd.Vatsys
{
    internal static class Startup
    {
        public const string ServerAddress = "openfsd"; // a name only: nothing is looked up

        private static AdapterHost host;
        private static Func<object, Uri> pageAddress;

        public static void Install(AdapterHost h)
        {
            host = h;
            var main = Targets.Method("vatsys.Program::Main()");
            h.Pass(main, typeof(Startup), prefix: "BeforeMain");
            Swap.Call(h, main, "System.Environment", "Exit", typeof(Startup), "Exit");
            Swap.Call(h, main, "System.Windows.Forms.Application", "SetCompatibleTextRenderingDefault", typeof(Startup), "TextModeIsSet");
            Swap.Call(h, main, "System.Windows.Forms.Application", "SetUnhandledExceptionMode", typeof(Startup), "ErrorModeIsSet");
            Swap.Call(h, main, "System.Environment", "GetCommandLineArgs", typeof(Startup), "NoArguments");
            Swap.Gate(h, main, "System.Windows.Forms.Application", "Restart", typeof(Startup), "Restart");
            Swap.Gate(h, main, "Microsoft.AppCenter.AppCenter", "Start", typeof(Startup), "NoReports");

            // Another version of vatSys would not be the one this adapter knows. Users update vatSys itself.
            h.Gate(Targets.Method("vatsys.AppUpdater::CheckForUpdates()"), typeof(Startup), "Nothing", false);
            h.Gate(Targets.Method("vatsys.AppUpdater::DownloadUpdate(System.String)"), typeof(Startup), "Nothing", false);

            // Its browser runs only in a process's first domain, which is the launcher's: pages open in
            // the user's own browser.
            Swap.Call(h, Targets.Constructor("vatsys.MainForm::.ctor()"), "CefSharp.Cef", "Initialize", typeof(Startup), "NoBrowser");
            Swap.Call(h, Targets.Body("vatsys.MainForm::mainForm_FormClosing(System.Object,System.Windows.Forms.FormClosingEventArgs)"),
                "CefSharp.Cef", "Shutdown", typeof(Startup), "NoShutdown");
            pageAddress = Fast.Get<Uri>(Targets.Field("vatsys.MET/InfoBrowser::URL"));
            h.Pass(Targets.Method("vatsys.MainForm::browserItem_Click(System.Object,System.EventArgs)"), typeof(Startup), prefix: "OpenPage");

            // Its own server list, account server, sequence server and machine id: another network's.
            // The list has an entry in any case, also after a failure: vatSys does not start without one.
            var list = Targets.Method("vatsys.Network::LoadServers()");
            h.Gate(list, typeof(Startup), "Nothing", false);
            h.Pass(list, typeof(Startup), postfix: "OneServer");
            h.Gate(Targets.Method("vatsys.Network::SetPasswordToken(System.String,System.String)"), typeof(Startup), "NoToken", false);
            h.Gate(Targets.Method("vatsys.Network::GenerateSysUID()"), typeof(Startup), "Nothing", false);
            h.Gate(Targets.Method("vatsys.Network::GetClientProperties()"), typeof(Startup), "Properties", false);
            h.Gate(Targets.Method("vatsys.Network::IsLanIP(System.String)"), typeof(Startup), "Local", false, true);
            h.Pass(Targets.Method("vatsys.Network::MakeNetworkSafe(System.String,System.Boolean)"), typeof(Startup), prefix: "Safe");
            h.Pass(Targets.Method("vatsys.Profile::Load()"), typeof(Startup), postfix: "AfterProfile");
            h.Gate(Targets.Method("vatsys.SequenceLadder::TestConnection()"), typeof(Startup), "Nothing", false);
            h.Gate(Targets.Method("vatsys.SequenceLadder::Start()"), typeof(Startup), "Nothing", false);
            h.Gate(Targets.Method("vatsys.SequenceLadder::GetSequenceAsync(System.String,System.Int32)"), typeof(Startup), "Done", false);
            h.Gate(Targets.Method("vatsys.SequenceLadder::SetSequenceAsync(vatsys.SequenceLadder/LadderFlight,System.Int32,System.Threading.CancellationTokenSource)"),
                typeof(Startup), "NotDone", false);

            servers = Fast.Set<object>(Targets.Field("vatsys.Network::servers"));
            localServer = Fast.Set<string>(Targets.Field("vatsys.Network::LocalServerURL"));
            appVersion = Fast.Call<Func<Version>>(Targets.Method("vatsys.Network::get_AppVersion()"));
        }

        private static Action<object, object> servers;
        private static Action<object, string> localServer;
        private static Func<Version> appVersion;

        // What the client's entry point does before anything else, and what Windows Forms allows only
        // while there is no window.
        public static void First()
        {
            CultureInfo.DefaultThreadCurrentCulture = CultureInfo.InvariantCulture;
            CultureInfo.DefaultThreadCurrentUICulture = CultureInfo.InvariantCulture;
            System.Windows.Forms.Application.EnableVisualStyles();
            System.Windows.Forms.Application.SetCompatibleTextRenderingDefault(false);
            System.Windows.Forms.Application.SetUnhandledExceptionMode(System.Windows.Forms.UnhandledExceptionMode.ThrowException);
        }

        // Not earlier: where .NET keeps the settings depends on whose entry point runs.
        private static void BeforeMain()
        {
            OwnSettings.Prepare();
        }

        private static void TextModeIsSet(bool compatible)
        {
        }

        private static void ErrorModeIsSet(System.Windows.Forms.UnhandledExceptionMode mode)
        {
        }

        private static string[] NoArguments()
        {
            return new[] { "vatSys.exe" };
        }

        private static bool restarting;

        // Not the client's own restart, which would start a vatSys without the adapter. The entry point goes on
        // to its end.
        private static void Restart()
        {
            restarting = true;
            foreach (var f in System.Windows.Forms.Application.OpenForms.Cast<System.Windows.Forms.Form>().ToList())
                if (!f.InvokeRequired)
                    f.Hide(); // nothing of it stays on the screen beside the new one
            host.RestartClient();
        }

        private static void Exit(int code)
        {
            if (!restarting)
                Environment.Exit(code);
        }

        private static void NoReports(string secret, Type[] services)
        {
        }

        private static bool NoBrowser(object settings)
        {
            return true;
        }

        private static void NoShutdown()
        {
        }

        private static bool Nothing()
        {
            return false;
        }

        private static bool Done(ref Task __result)
        {
            __result = Task.CompletedTask;
            return false;
        }

        private static bool NotDone(ref Task<bool> __result)
        {
            __result = Task.FromResult(false);
            return false;
        }

        // A profile's page on the information menu; null for other items.
        public static Uri PageOf(System.Windows.Forms.ToolStripItem item)
        {
            return item == null || item.Tag == null || item.Tag.GetType() != Targets.Type("vatsys.MET/InfoBrowser") ? null : pageAddress(item.Tag);
        }

        // An openfsd session has nothing to do with that network.
        public static bool OfVatsim(Uri u)
        {
            return u != null && u.IsAbsoluteUri && u.Host.IndexOf("vatsim", StringComparison.OrdinalIgnoreCase) >= 0;
        }

        private static bool OpenPage(object __0)
        {
            var u = PageOf(__0 as System.Windows.Forms.ToolStripItem);
            if (u != null && u.IsAbsoluteUri && !OfVatsim(u) && (u.Scheme == Uri.UriSchemeHttp || u.Scheme == Uri.UriSchemeHttps))
                Process.Start(u.AbsoluteUri);
            return false;
        }

        private static void OneServer(object __instance)
        {
            servers(__instance, new System.Collections.Generic.List<RossCarlson.Vatsim.Network.NetworkServerInfo>
            {
                new RossCarlson.Vatsim.Network.NetworkServerInfo { Name = host.Options.NetworkName, Address = ServerAddress },
            });
        }

        // Never asked for: that needs a server the client takes for a live one.
        private static bool NoToken(ref bool __result)
        {
            __result = false;
            return false;
        }

        private static bool Properties(ref object __result)
        {
            __result = new RossCarlson.Vatsim.Network.ClientProperties("VATSYS", appVersion(), 0, "");
            return false;
        }

        private static bool Local(ref bool __result)
        {
            __result = true;
            return false;
        }

        private static bool Safe(string __0, bool __1, ref string __result)
        {
            __result = SafeText.ToNetwork(__0, __1);
            return false;
        }

        // A profile may name a server of its own; the client would log in there differently.
        private static void AfterProfile()
        {
            localServer(null, "");
        }
    }
}
