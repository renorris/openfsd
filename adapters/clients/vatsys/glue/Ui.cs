// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// vatSys's windows for this network. The connect window asks for callsign, rating, position, range and
// controller information; the account and the server are the openfsd app's and shown in one line. A
// change that cannot be made is logged and left out: it never keeps the user from connecting.
using System;
using System.Collections;
using System.Drawing;
using System.Linq;
using System.Reflection;
using System.Windows.Forms;
using Openfsd.Adapters;

namespace Openfsd.Vatsys
{
    internal static class Ui
    {
        private const string LeaveNetwork = "This will restart vatSys. You will be disconnected from VATSIM.";

        private static AdapterHost host;
        private static readonly object mu = new object();
        private static string state = "";
        private static Form window;          // the connect window, once it exists
        private static Label stateLabel;
        private static Button connect;
        private static Control callsign;
        private static Func<object, int> rating;

        public static void Install(AdapterHost h)
        {
            host = h;
            // The method that decides whether Connect can be pressed looks at fields that are gone.
            h.Pass(Targets.Method("vatsys.ConnectWindow::TestConnectButton()"), typeof(Ui), prefix: "TestConnect");
            // Not a matter of looks: without it the client's own fields for another network's account show.
            h.GateWindow(Targets.Method("vatsys.MainForm::connectToolStripMenuItem_Click(System.Object,System.EventArgs)"));
            h.Pass(Targets.Constructor("vatsys.ConnectWindow::.ctor()"), typeof(Ui), postfix: "ConnectWindowMade");
            WinUi.Try(h.Log, Text.LogPartWindows, () =>
            {
                foreach (string s in new[]
                {
                    "vatsys.ConnectWindow::VATSIM_NetworkConnected(System.Object,System.EventArgs)",
                    "vatsys.ConnectWindow::VATSIM_NetworkDisconnected(System.Object,System.EventArgs)",
                    "vatsys.ConnectWindow::VATSIM_NetworkError(System.Object,RossCarlson.Vatsim.Network.NetworkErrorEventArgs)",
                })
                    h.Pass(Targets.Method(s), typeof(Ui), postfix: "ShowState");
                h.Pass(Targets.Constructor("vatsys.MainForm::.ctor()"), typeof(Ui), postfix: "MainWindowMade");
                h.Pass(Targets.Constructor("vatsys.METWindow::.ctor()"), typeof(Ui), postfix: "WeatherWindowMade");
                h.Pass(Targets.Constructor("vatsys.AudioSettingsWindow::.ctor()"), typeof(Ui), postfix: "AudioWindowMade");
                h.Pass(Targets.Constructor("vatsys.KeyboardSettingsWindow::.ctor()"), typeof(Ui), postfix: "KeyboardWindowMade");
                Swap.Text(h, Targets.Method("vatsys.MainForm::changeProfileToolStripMenuItem_Click(System.Object,System.EventArgs)"),
                    LeaveNetwork, LeaveNetwork.Replace("VATSIM", h.Options.NetworkName));
            });
        }

        // What the connection is doing, in one sentence; any thread.
        public static void State(string text)
        {
            lock (mu)
                state = text;
            ShowState();
        }

        private static void ShowState()
        {
            OnWindow(() =>
            {
                lock (mu)
                    stateLabel.Text = state;
            });
        }

        // Posted, so that it comes after what the client's own handlers have posted.
        private static void OnWindow(Action a)
        {
            var w = window;
            if (w == null || w.IsDisposed || !w.IsHandleCreated)
                return;
            try
            {
                w.BeginInvoke((MethodInvoker)(() => WinUi.Try(host.Log, Text.LogPartConnect, a)));
            }
            catch (InvalidOperationException)
            {
                // it closed in between
            }
        }

        private static bool TestConnect(object __instance)
        {
            var w = window;
            if (w == null || !ReferenceEquals(w, __instance))
                return false; // still being made; ConnectWindowMade asks again
            Action test = () => connect.Enabled = MainLink.Online || callsign.Text.Trim().Length > 1 && rating(null) >= 0;
            if (w.InvokeRequired)
                OnWindow(test);
            else
                test();
            return false;
        }

        // ---- the connect window ----

        private static T Get<T>(object form, string field) where T : class
        {
            return Targets.Field(field).GetValue(form) as T ?? throw new HookException(Text.FitEmptyField(field));
        }

        private static void ConnectWindowMade(Form __instance)
        {
            host.AccountWindow(__instance);
            try
            {
                Take(__instance);
            }
            catch (Exception e)
            {
                // Never the original window: a password could be typed into it. It closes before it is drawn.
                host.Fail(Text.LogConnectWindow(e.ToString()));
                window = null;
                __instance.Shown += (o, x) => __instance.Hide(); // vatSys hides a window that is closed, and then shows this one
                host.Say(Fsd.Stopped);
                __instance.Controls.Clear();
                __instance.Controls.Add(new Label { Text = Fsd.Stopped, Dock = DockStyle.Fill, TextAlign = ContentAlignment.MiddleCenter, UseMnemonic = false });
            }
        }

        // The rows of the account and the server: the openfsd app has them.
        private static string[] account =
        {
            "vatsys.ConnectWindow::textLabel1", "vatsys.ConnectWindow::RealNameField", "vatsys.ConnectWindow::textLabel2",
            "vatsys.ConnectWindow::IDField", "vatsys.ConnectWindow::textLabel3", "vatsys.ConnectWindow::PasswordField",
            "vatsys.ConnectWindow::textLabel6", "vatsys.ConnectWindow::serverDropDown",
        };

        private static void Take(Form f)
        {
            foreach (var c in account.Select(n => Get<Control>(f, n)).ToList())
                WinUi.Hide(c);
            connect = Get<Button>(f, "vatsys.ConnectWindow::ConnectButton");
            callsign = Get<Control>(f, "vatsys.ConnectWindow::CallsignComboField");
            stateLabel = Get<Label>(f, "vatsys.ConnectWindow::ErrorLabel");
            var ratings = Get<Control>(f, "vatsys.ConnectWindow::ratingDropDown");
            var index = ratings.GetType().GetProperty("SelectedIndex");
            rating = _ => (int)index.GetValue(ratings, null);
            window = f;

            WinUi.Try(host.Log, Text.LogPartConnect, () => Arrange(f, ratings));
            f.HandleCreated += (o, e) => ShowState();
            TestConnect(f);
        }

        private static void Arrange(Form f, Control ratings)
        {
            var leftLabels = Get<TableLayoutPanel>(f, "vatsys.ConnectWindow::tableLayoutPanel1");
            var left = Get<TableLayoutPanel>(f, "vatsys.ConnectWindow::tableLayoutPanel2");
            var rightLabels = Get<TableLayoutPanel>(f, "vatsys.ConnectWindow::tableLayoutPanel4");
            var right = Get<TableLayoutPanel>(f, "vatsys.ConnectWindow::tableLayoutPanel3");
            var infoLabels = Get<TableLayoutPanel>(f, "vatsys.ConnectWindow::tableLayoutPanel6");
            var info = Get<TableLayoutPanel>(f, "vatsys.ConnectWindow::tableLayoutPanel5");
            var statePanel = Get<Control>(f, "vatsys.ConnectWindow::ErrorPanel");
            var ratingLabel = Get<Control>(f, "vatsys.ConnectWindow::textLabel7");
            var rangeLabel = Get<Control>(f, "vatsys.ConnectWindow::textLabel5");
            var range = Get<Control>(f, "vatsys.ConnectWindow::rangeDropDown");
            var callsignLabel = Get<Label>(f, "vatsys.ConnectWindow::label1");
            var tables = new[] { leftLabels, left, rightLabels, right };

            f.SuspendLayout();
            foreach (var t in tables)
                t.SuspendLayout();

            // Two rows of two: callsign and position, rating and range.
            leftLabels.Controls.Add(ratingLabel, 0, 1);
            left.Controls.Add(ratings, 0, 1);
            ratings.Width = callsign.Width;
            ratings.TabIndex = callsign.TabIndex + 1;
            rightLabels.SetRow(rangeLabel, 1);
            right.SetRow(range, 1);
            range.TabIndex = Get<Control>(f, "vatsys.ConnectWindow::positionDropDown").TabIndex + 1;
            int up = (int)Math.Round(left.RowStyles[2].Height + left.RowStyles[3].Height);
            foreach (var t in tables)
                t.Height -= up;
            foreach (var t in tables)
                t.ResumeLayout(true);

            // Room for a sentence of two lines, next to the button.
            int more = Math.Max(0, 2 * stateLabel.Font.Height + stateLabel.Margin.Vertical + 2 - statePanel.Height);
            foreach (var c in new Control[] { infoLabels, info, statePanel, connect })
                c.Top -= up;
            statePanel.Height += more;
            stateLabel.TextAlign = ContentAlignment.MiddleLeft;
            stateLabel.MaximumSize = new Size(statePanel.Width - stateLabel.Margin.Horizontal, 0);
            f.ClientSize = new Size(f.ClientSize.Width, f.ClientSize.Height - up + more);
            f.ResumeLayout(true);

            var who = WinUi.AddTopLine(f, NetText.Account(host.Options), NetText.AccountHint);
            who.Font = callsignLabel.Font;
            who.ForeColor = callsignLabel.ForeColor;

            var most = callsign.GetType().GetProperty("MaxLength");
            if (most != null)
                most.SetValue(callsign, 10, null); // the longest the network takes
            connect.TabStop = true;
            f.AcceptButton = connect;
            WinUi.FocusFirst(f, callsign);
            f.VisibleChanged += (o, e) =>
            {
                if (f.Visible && callsign.Enabled)
                    callsign.Select();
            };
        }

        // ---- the others ----

        private static void MainWindowMade(Form __instance)
        {
            WinUi.Try(host.Log, Text.LogPartTitle, () => WinUi.NetworkInTitle(__instance, host.Options.NetworkName));
            WinUi.Try(host.Log, Text.LogPartInformation, () =>
            {
                var pages = Get<ToolStripMenuItem>(__instance, "vatsys.MainForm::aISToolStripMenuItem").DropDownItems.Cast<ToolStripItem>().Where(i => Startup.PageOf(i) != null).ToList();
                foreach (var p in pages.Where(p => Startup.OfVatsim(Startup.PageOf(p))))
                    p.Visible = false;
                if (pages.Count > 0 && pages.All(p => Startup.OfVatsim(Startup.PageOf(p))))
                    Get<ToolStripItem>(__instance, "vatsys.MainForm::infoStripSeparator").Visible = false;
            });
            WinUi.Try(host.Log, Text.LogPartUpdate, () =>
            {
                var m = Get<ToolStripMenuItem>(__instance, "vatsys.MainForm::checkForUpdatesToolStripMenuItem");
                m.Enabled = false;
                m.ToolTipText = Text.WindowNoUpdate;
            });
            WinUi.Try(host.Log, Text.LogPartSweatbox, () =>
            {
                ToolStripItem top = Get<ToolStripMenuItem>(__instance, "vatsys.MainForm::checkForUpdatesToolStripMenuItem");
                while (top.OwnerItem != null)
                    top = top.OwnerItem;
                host.Sweatbox.Entry(top.Owner); // the menu bar
            });
        }

        // The radio effects are the library's, and there are no lines between controllers: those two go. On a
        // network without voice vatSys still plays its warning tones: then only the output device and
        // their volumes stay.
        private static void AudioWindowMade(Form __instance)
        {
            var f = __instance;
            if (!Voice.Absent)
            {
                WinUi.Try(host.Log, Text.LogPartAudio, () =>
                {
                    WinUi.RemoveRows(Get<Control>(f, "vatsys.AudioSettingsWindow::textLabel8"), Get<Control>(f, "vatsys.AudioSettingsWindow::opusVolumeSlider"));
                    WinUi.Hide(Get<Control>(f, "vatsys.AudioSettingsWindow::tableLayoutPanel4"));
                });
                return;
            }
            WinUi.Try(host.Log, Text.LogPartAudio, () =>
            {
                var devices = Get<Control>(f, "vatsys.AudioSettingsWindow::tableLayoutPanel1");
                var tones = Get<Control>(f, "vatsys.AudioSettingsWindow::flowLayoutPanel1");
                var title = Get<Label>(f, "vatsys.AudioSettingsWindow::textLabel3");
                WinUi.RemoveRows(Get<Control>(f, "vatsys.AudioSettingsWindow::textLabel5"), Get<Control>(f, "vatsys.AudioSettingsWindow::insetPanel1"),
                    Get<Control>(f, "vatsys.AudioSettingsWindow::inputVolSlider"), Get<Control>(f, "vatsys.AudioSettingsWindow::textLabel6"),
                    Get<Control>(f, "vatsys.AudioSettingsWindow::afvOutputSlider"), Get<Control>(f, "vatsys.AudioSettingsWindow::textLabel8"),
                    Get<Control>(f, "vatsys.AudioSettingsWindow::opusVolumeSlider"), Get<Control>(f, "vatsys.AudioSettingsWindow::additionalLabel"),
                    Get<Control>(f, "vatsys.AudioSettingsWindow::insetPanel2"));
                WinUi.Hide(Get<Control>(f, "vatsys.AudioSettingsWindow::tableLayoutPanel4"));
                int gap = tones.Top - devices.Bottom;
                WinUi.RemoveRows(Get<Control>(f, "vatsys.AudioSettingsWindow::textLabel1"), Get<Control>(f, "vatsys.AudioSettingsWindow::inputDropDown"));
                WinUi.RemoveRows(Get<Control>(f, "vatsys.AudioSettingsWindow::advancedButton"));
                tones.Top = devices.Bottom + gap;
                f.ClientSize = new Size(f.ClientSize.Width, tones.Bottom);
                title.Text = Text.WindowTones;
                var line = WinUi.AddTopLine(f, Text.WindowNoVoice, Text.WindowNoVoiceMore);
                line.Font = title.Font;
                line.ForeColor = title.ForeColor;
            });
        }

        // Muting is for the lines between controllers only; without voice there are no keys for talking either.
        private static void KeyboardWindowMade(Form __instance)
        {
            WinUi.Try(host.Log, Text.LogPartKeyboard, () => WinUi.RemoveRows((Voice.Absent ? new[]
            {
                "vatsys.KeyboardSettingsWindow::textLabel18", "vatsys.KeyboardSettingsWindow::ptt1ToggleButton",
                "vatsys.KeyboardSettingsWindow::textLabel26", "vatsys.KeyboardSettingsWindow::ptt2ToggleButton",
                "vatsys.KeyboardSettingsWindow::textLabel37", "vatsys.KeyboardSettingsWindow::ptt3ToggleButton",
                "vatsys.KeyboardSettingsWindow::textLabel38", "vatsys.KeyboardSettingsWindow::ptt4ToggleButton",
            } : new string[0]).Concat(new[]
            {
                "vatsys.KeyboardSettingsWindow::textLabel39", "vatsys.KeyboardSettingsWindow::muteToggleButton",
                "vatsys.KeyboardSettingsWindow::textLabel40", "vatsys.KeyboardSettingsWindow::ptmToggleButton",
            }).Select(n => Get<Control>(__instance, n)).ToArray()));
        }

        // The first kind of report is the network's own.
        private static void WeatherWindowMade(Form __instance)
        {
            WinUi.Try(host.Log, Text.LogPartWeather, () =>
            {
                var kinds = Get<Control>(__instance, "vatsys.METWindow::typeDropDown");
                var items = (IList)kinds.GetType().GetProperty("Items").GetValue(kinds, null);
                if (items.Count > 0 && (items[0] as string ?? "").StartsWith("VATSIM", StringComparison.Ordinal))
                {
                    items[0] = Text.WindowMetar;
                    kinds.Text = Text.WindowMetar;
                }
            });
        }
    }
}
