// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The launcher's window: the join link and the P2P choice before vPilot starts, then the
// connection status while it runs. vPilot's own windows are untouched.
using System;
using System.Drawing;
using System.IO;
using System.Threading;
using System.Windows.Forms;
using Openfsd.Vpilot.Adapter;

namespace Openfsd.Vpilot.Launcher
{
    internal sealed class MainForm : Form
    {
        private readonly Settings s;
        private readonly TextBox join = new TextBox { Width = 420, Name = "JoinLink" };
        private readonly ComboBox p2p = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Width = 420, Name = "P2P" };
        private readonly Button start = new Button { Text = "Start vPilot", AutoSize = true, Name = "Start" };
        private readonly Label status = new Label { AutoSize = true, Name = "Status", Text = "Not started" };
        private readonly Label counters = new Label { AutoSize = true, Name = "Counters" };
        private readonly System.Windows.Forms.Timer poll = new System.Windows.Forms.Timer { Interval = 1000 };
        private AppDomain domain;
        private Bootstrap boot;
        public int ExitCode = Program.ExitOk;

        public MainForm(Settings settings)
        {
            s = settings;
            Text = "openfsd for vPilot " + s.Version;
            Name = "OpenfsdVpilotLauncher";
            FormBorderStyle = FormBorderStyle.FixedSingle;
            MaximizeBox = false;
            AutoSize = true;
            AutoSizeMode = AutoSizeMode.GrowAndShrink;
            Padding = new Padding(10);

            p2p.Items.AddRange(new object[]
            {
                "Peer to peer: not chosen (server default, off)",
                "Peer to peer: off",
                "Peer to peer: with my group only",
                "Peer to peer: with anyone nearby (shows my IP address to them)",
            });
            p2p.SelectedIndex = s.P2P + 1;
            join.Text = s.JoinLink ?? "";

            var layout = new TableLayoutPanel { ColumnCount = 1, AutoSize = true, Dock = DockStyle.Fill };
            layout.Controls.Add(new Label { AutoSize = true, Text = "vPilot " + s.Version + " in " + s.VpilotDir });
            layout.Controls.Add(new Label { AutoSize = true, Text = "Join link (openfsd://host:port#key):" });
            layout.Controls.Add(join);
            layout.Controls.Add(p2p);
            layout.Controls.Add(start);
            layout.Controls.Add(status);
            layout.Controls.Add(counters);
            Controls.Add(layout);

            start.Click += (o, e) => Start();
            poll.Tick += (o, e) => Poll();
            Shown += (o, e) =>
            {
                if (s.Start && !string.IsNullOrWhiteSpace(s.JoinLink))
                    Start();
            };
            FormClosing += (o, e) =>
            {
                // Closing the launcher while vPilot runs would take vPilot down with it.
                if (boot != null && e.CloseReason == CloseReason.UserClosing)
                {
                    e.Cancel = true;
                    WindowState = FormWindowState.Minimized;
                }
            };
        }

        private void Start()
        {
            s.JoinLink = join.Text.Trim();
            s.P2P = p2p.SelectedIndex - 1;
            if (!s.JoinLink.StartsWith("openfsd://", StringComparison.Ordinal) || s.JoinLink.IndexOf('#') < 0)
            {
                status.Text = "Enter the network's join link: openfsd://host:port#key";
                return;
            }
            Program.Store(s);
            join.Enabled = p2p.Enabled = start.Enabled = false;
            status.Text = "Starting vPilot...";

            string[] vpArgs;
            AdapterOptions o = Program.Options(s, out vpArgs);
            var setup = new AppDomainSetup
            {
                ApplicationBase = s.VpilotDir,
                ConfigurationFile = Path.Combine(s.VpilotDir, "vPilot.exe.config"),
                ApplicationName = "vPilot",
            };
            domain = AppDomain.CreateDomain("vPilot", null, setup);
            boot = (Bootstrap)domain.CreateInstanceFromAndUnwrap(typeof(Bootstrap).Assembly.Location, typeof(Bootstrap).FullName);
            string err = boot.Install(o);
            if (err != null)
            {
                boot = null;
                ExitCode = Program.Fail(s, Program.ExitAdapter, "The openfsd adapter could not start: " + err +
                    "\n\nYou can still use `openfsd link` with this vPilot.");
                Close();
                return;
            }
            var t = new Thread(() =>
            {
                int rc = 0;
                try
                {
                    rc = boot.Run(vpArgs);
                }
                catch (Exception e)
                {
                    rc = Program.Fail(s, Program.ExitAdapter, "vPilot stopped: " + e.GetBaseException().Message);
                }
                BeginInvoke((Action)(() =>
                {
                    if (rc != 0 && ExitCode == Program.ExitOk)
                        ExitCode = rc;
                    boot = null;
                    Close();
                }));
            }) { Name = "vPilot", IsBackground = false };
            t.SetApartmentState(ApartmentState.STA);
            t.Start();
            poll.Start();
        }

        private void Poll()
        {
            AdapterStatus st;
            try
            {
                st = boot?.GetStatus();
            }
            catch (AppDomainUnloadedException)
            {
                return;
            }
            if (st == null)
                return;
            status.Text = st.Online ? "Online as " + st.Callsign + (st.Attached ? "" : " (vPilot disconnected; session held)")
                : st.Reconnecting ? "Reconnecting to the network..."
                : st.Attached ? "Logging in..."
                : "vPilot is running; connect from vPilot (server: openfsd)";
            status.ForeColor = st.Online ? Color.DarkGreen : st.Reconnecting ? Color.DarkOrange : SystemColors.ControlText;
            counters.Text = string.Format("lines in {0} / out {1}   positions in {2} / out {3}   aliases {4}   resumes {5}",
                st.LinesIn, st.LinesOut, st.PositionsIn, st.PositionsOut, st.Aliases, st.Resumes);
        }
    }
}
