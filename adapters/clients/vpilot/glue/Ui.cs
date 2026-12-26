// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// vPilot's windows in an openfsd session: what belongs to another network's account is gone, the network
// and the account are shown, the state is in words. In memory, per window, as it is made; what cannot be
// changed stays as it is and is logged.
using System;
using System.Drawing;
using System.Linq;
using System.Reflection;
using System.Windows.Forms;
using Openfsd.Adapters;

namespace Openfsd.Adapter.Vpilot
{
    internal static class Ui
    {
        private static readonly string[] NotHere = { "Network", "Updates" }, ForVoice = { "Audio", "Push-To-Talk (PTT)" };

        private static AdapterHost host;
        private static string network;
        private static readonly Func<object, TreeView> tree = Fast.Get<TreeView>(T.F(T.SettingsTree));

        public static void Install(AdapterHost h)
        {
            host = h;
            network = NetText.Clean(h.Options.NetworkName, NetText.NameLength);
            Made(typeof(global::cf), "MainWindow");
            Made(typeof(global::ce), "ConnectWindow");
            Made(typeof(global::ca), "SettingsWindow");
            foreach (var opens in new[] { T.ConnectButton, T.MainSettings, T.SmallSettings, T.FirstSettings })
                h.GateWindow(T.M(opens));
            h.Pass(T.M(T.AudioPage), typeof(Ui), postfix: "AudioPage");
            h.Pass(T.M(T.NetworkPageCheck), typeof(Ui), prefix: "PageFine");
            h.Gate(T.M(T.NetworkPageSave), typeof(Ui), "PageNotSaved", byUser: false);
            h.Gate(T.M(T.FlightPlanPage), typeof(Ui), "NoFlightPlanPage", byUser: true);
        }

        // The constructor that builds the window: the one the others call.
        private static void Made(Type window, string hook)
        {
            var c = window.GetConstructors(BindingFlags.Instance | BindingFlags.Public).OrderByDescending(x => x.GetParameters().Length).First();
            host.Pass(c, typeof(Ui), postfix: hook);
        }

        // ---- the main window ----

        private static void MainWindow(global::cf __instance)
        {
            Form f = __instance;
            WinUi.Try(host.Log, "the main window's title", () => WinUi.NetworkInTitle(f, network));
            WinUi.Try(host.Log, "the flight plan button", () => WinUi.RemoveColumns(WinUi.Find<Control>(f, "BtnFlightPlan")));
            WinUi.Try(host.Log, "the state in the main window", () => AddState(f));
        }

        private static void AddState(Form f)
        {
            var exit = WinUi.Find<Control>(f, "BtnExit");
            var callsign = WinUi.All(f).Single(c => c.Name == "LblCallsign");
            int gap = exit.Width / 3;
            var l = new Label
            {
                Name = "OpenfsdState",
                AutoSize = false,
                AutoEllipsis = true,
                UseMnemonic = false,
                TextAlign = ContentAlignment.MiddleLeft,
                Font = f.Font,
                ForeColor = Color.Gray,
                BackColor = Color.Transparent,
                Text = NetText.State(OaState.Offline),
            };
            l.SetBounds(exit.Right + gap, exit.Top, callsign.Left - exit.Right - gap, exit.Height);
            f.Controls.Add(l);
            l.BringToFront();
            var tip = new ToolTip();
            tip.SetToolTip(l, network);
            f.Disposed += (o, e) => tip.Dispose();
            Action<OaState, string> changed = (s, sentence) =>
            {
                l.Text = NetText.State(s);
                l.ForeColor = s == OaState.Offline ? Color.Gray : s == OaState.Online ? f.ForeColor : Color.Gold;
                tip.SetToolTip(l, sentence);
            };
            Network.StateChanged += changed;
            f.Disposed += (o, e) => Network.StateChanged -= changed;
        }

        // Its page is another network's.
        private static bool NoFlightPlanPage()
        {
            return false;
        }

        // ---- the connect window ----

        private static void ConnectWindow(global::ce __instance)
        {
            Form f = __instance;
            host.AccountWindow(f);
            WinUi.Try(host.Log, "the account in the connect window", () => WinUi.AddTopLine(f, NetText.Account(host.Options), NetText.AccountHint));
            WinUi.Try(host.Log, "the aircraft type in the connect window", () =>
            {
                string type = Network.NewType();
                if (type != null)
                    WinUi.Find<TextBox>(f, "TxtTypeCode").Text = type;
            });
            WinUi.Try(host.Log, "the first field of the connect window", () => WinUi.FocusFirst(f, WinUi.Find<TextBox>(f, "TxtCallsign")));
        }

        // ---- the settings window ----

        private static void SettingsWindow(global::ca __instance)
        {
            Form f = __instance;
            host.AccountWindow(f);
            try
            {
                var t = tree(__instance);
                foreach (string page in Network.WithVoice ? NotHere : NotHere.Concat(ForVoice))
                    t.Nodes.Cast<TreeNode>().Single(n => n.Text == page).Remove();
                t.SelectedNode = t.Nodes[0];
            }
            catch (Exception e)
            {
                // One of the pages asks for the account of another network: rather no window than that page.
                host.Log.Write("the settings window stays closed: " + e);
                f.Load += (o, a) => f.Close();
            }
        }

        // The noise of an open radio is the library's too, and there is none between transmissions: nothing to
        // switch off.
        private static void AudioPage(Control __instance)
        {
            WinUi.Try(host.Log, "the audio page", () => WinUi.Hide(WinUi.Find<Control>(__instance, "ChkDisableHfBackgroundNoise")));
        }

        private static bool PageFine(ref global::de __result)
        {
            __result = global::de.a();
            return false;
        }

        private static bool PageNotSaved()
        {
            return false;
        }
    }
}
