// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The launcher's own window, for starting an adapter by hand (the openfsd client passes --headless and
// it never appears): the join link and the peer-to-peer choice before the client starts, then the
// connection's status while it runs. The choice is kept in launcher.conf in the state directory.
using System;
using System.Drawing;
using System.IO;
using System.Threading;
using System.Windows.Forms;

namespace Openfsd.Adapters.Launcher
{
    internal sealed class MainForm : Form
    {
        private readonly LaunchOptions o;
        private readonly ClientInfo client;
        private readonly Runner runner;
        private readonly TextBox join = new TextBox { Width = 420, Name = "JoinLink" };
        private readonly ComboBox p2p = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Width = 420, Name = "P2P" };
        private readonly Button start = new Button { AutoSize = true, Name = "Start" };
        private readonly Label status = new Label { AutoSize = true, Name = "Status", Text = "Not started" };
        private readonly Label counters = new Label { AutoSize = true, Name = "Counters" };
        private readonly System.Windows.Forms.Timer poll = new System.Windows.Forms.Timer { Interval = 1000 };
        public int ExitCode = Program.ExitOk;

        private string StoreFile
        {
            get { return Path.Combine(o.StateDir, "launcher.conf"); }
        }

        public MainForm(LaunchOptions options, ClientInfo client, Runner runner)
        {
            o = options;
            this.client = client;
            this.runner = runner;
            LoadStored();
            Text = "openfsd for " + client.Name + " " + o.ClientVersion;
            Name = "OpenfsdAdapterLauncher";
            FormBorderStyle = FormBorderStyle.FixedSingle;
            MaximizeBox = false;
            AutoSize = true;
            AutoSizeMode = AutoSizeMode.GrowAndShrink;
            Padding = new Padding(10);
            start.Text = "Start " + client.Name;
            p2p.Items.AddRange(new object[]
            {
                "Peer to peer: not chosen (server default, off)",
                "Peer to peer: off",
                "Peer to peer: with my group only",
                "Peer to peer: with anyone nearby (shows my IP address to them)",
            });
            p2p.SelectedIndex = o.P2P + 1;
            join.Text = o.JoinLink ?? "";

            var layout = new TableLayoutPanel { ColumnCount = 1, AutoSize = true, Dock = DockStyle.Fill };
            layout.Controls.Add(new Label { AutoSize = true, Text = client.Name + " " + o.ClientVersion + " in " + o.ClientDir });
            layout.Controls.Add(new Label { AutoSize = true, Text = "Join link (openfsd://host:port#key):" });
            layout.Controls.Add(join);
            layout.Controls.Add(p2p);
            layout.Controls.Add(start);
            layout.Controls.Add(status);
            layout.Controls.Add(counters);
            Controls.Add(layout);

            start.Click += (s, e) => StartClient();
            poll.Tick += (s, e) => Poll();
            Shown += (s, e) =>
            {
                if (o.Start && !string.IsNullOrWhiteSpace(o.JoinLink))
                    StartClient();
            };
            FormClosing += (s, e) =>
            {
                // Closing this window while the client runs would take the client down with it.
                if (this.runner.Running && e.CloseReason == CloseReason.UserClosing)
                {
                    e.Cancel = true;
                    WindowState = FormWindowState.Minimized;
                }
            };
        }

        private void StartClient()
        {
            o.JoinLink = join.Text.Trim();
            o.P2P = p2p.SelectedIndex - 1;
            if (!o.JoinLink.StartsWith("openfsd://", StringComparison.Ordinal) || o.JoinLink.IndexOf('#') < 0)
            {
                status.Text = "Enter the network's join link: openfsd://host:port#key";
                return;
            }
            Store();
            join.Enabled = p2p.Enabled = start.Enabled = false;
            status.Text = "Starting " + client.Name + "...";
            ExitCode = runner.Install();
            if (ExitCode != Program.ExitOk)
            {
                Close();
                return;
            }
            var t = new Thread(() =>
            {
                int rc = runner.Run();
                BeginInvoke((Action)(() =>
                {
                    ExitCode = rc;
                    Close();
                }));
            }) { Name = client.Name, IsBackground = false };
            t.SetApartmentState(ApartmentState.STA);
            t.Start();
            poll.Start();
        }

        private void Poll()
        {
            AdapterStatus st = runner.Status();
            if (st == null)
                return;
            status.Text = st.Online ? "Online as " + st.Callsign
                : st.Reconnecting ? "Reconnecting to the network..."
                : st.Attached ? "Logging in..."
                : client.Name + " is running; connect from " + client.Name;
            status.ForeColor = st.Online ? Color.DarkGreen : st.Reconnecting ? Color.DarkOrange : SystemColors.ControlText;
            counters.Text = string.Format("messages in {0} / out {1}   positions in {2} / out {3}   others here {4}   resumes {5}",
                st.MessagesIn, st.MessagesOut, st.StatesIn, st.StatesOut, st.Peers, st.Resumes);
        }

        private void LoadStored()
        {
            if (!File.Exists(StoreFile))
                return;
            foreach (string line in File.ReadAllLines(StoreFile))
            {
                int eq = line.IndexOf('=');
                if (eq < 0)
                    continue;
                string k = line.Substring(0, eq), v = line.Substring(eq + 1);
                if (k == "join" && o.JoinLink == null)
                    o.JoinLink = v;
                if (k == "p2p" && o.P2P == OaNative.OA_P2P_UNSET && (v == "off" || v == "group" || v == "nearby"))
                    o.P2P = LaunchOptions.ParseP2P(v);
            }
        }

        private void Store()
        {
            File.WriteAllLines(StoreFile, new[] { "join=" + o.JoinLink, "p2p=" + LaunchOptions.P2PName(o.P2P) });
        }
    }
}
