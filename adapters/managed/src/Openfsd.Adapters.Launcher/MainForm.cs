// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The launcher's own window, for starting an adapter by hand (the openfsd client passes --headless and
// it never appears): the join link, the account and the peer-to-peer choice before the client starts,
// then the connection's status while it runs. All but the password is kept in launcher.conf in the
// state directory; after the first login the network knows this device, and the password may stay empty.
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
        private readonly TextBox cid = new TextBox { Width = 140, Name = "Cid" };
        private readonly TextBox name = new TextBox { Width = 420, Name = "RealName" };
        private readonly TextBox password = new TextBox { Width = 420, Name = "Password", UseSystemPasswordChar = true };
        private readonly ComboBox p2p = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Width = 420, Name = "P2P" };
        private readonly Button start = new Button { AutoSize = true, Name = "Start" };
        private readonly Label status = new Label { AutoSize = true, Name = "Status", Text = Openfsd.Adapters.Text.ManagedWindowStateNotStarted };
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
            HandleCreated += (o, e) => runner.OwnWindow = Handle;
            LoadStored();
            Text = Openfsd.Adapters.Text.ManagedWindowTitle(client.Name, o.ClientVersion);
            Name = "OpenfsdAdapterLauncher";
            FormBorderStyle = FormBorderStyle.FixedSingle;
            MaximizeBox = false;
            AutoSize = true;
            AutoSizeMode = AutoSizeMode.GrowAndShrink;
            Padding = new Padding(10);
            start.Text = Openfsd.Adapters.Text.ManagedWindowStart(client.Name);
            p2p.Items.AddRange(new object[]
            {
                Openfsd.Adapters.Text.ManagedWindowP2pUnset,
                Openfsd.Adapters.Text.ManagedWindowP2pOff,
                Openfsd.Adapters.Text.ManagedWindowP2pGroup,
                Openfsd.Adapters.Text.ManagedWindowP2pNearby,
            });
            p2p.SelectedIndex = o.P2P + 1;
            join.Text = o.JoinLink ?? "";
            cid.Text = o.Cid != 0 ? o.Cid.ToString() : "";
            name.Text = o.RealName ?? "";

            var layout = new TableLayoutPanel { ColumnCount = 1, AutoSize = true, Dock = DockStyle.Fill };
            layout.Controls.Add(new Label { AutoSize = true, Text = Openfsd.Adapters.Text.ManagedWindowFound(client.Name, o.ClientVersion, o.ClientDir) });
            layout.Controls.Add(new Label { AutoSize = true, Text = Openfsd.Adapters.Text.ManagedWindowJoinLink });
            layout.Controls.Add(join);
            layout.Controls.Add(new Label { AutoSize = true, Text = Openfsd.Adapters.Text.ManagedWindowCid });
            layout.Controls.Add(cid);
            layout.Controls.Add(new Label { AutoSize = true, Text = Openfsd.Adapters.Text.ManagedWindowName });
            layout.Controls.Add(name);
            layout.Controls.Add(new Label { AutoSize = true, Text = Openfsd.Adapters.Text.ManagedWindowPassword });
            layout.Controls.Add(password);
            layout.Controls.Add(p2p);
            layout.Controls.Add(start);
            layout.Controls.Add(status);
            layout.Controls.Add(counters);
            Controls.Add(layout);

            start.Click += (s, e) => StartClient();
            poll.Tick += (s, e) => Poll();
            Shown += (s, e) =>
            {
                if (o.Start && !string.IsNullOrWhiteSpace(o.JoinLink) && o.Cid != 0)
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
                status.Text = Openfsd.Adapters.Text.ManagedWindowStateNeedsLink;
                return;
            }
            uint n;
            if (!uint.TryParse(cid.Text.Trim(), out n) || n == 0 || n > int.MaxValue)
            {
                status.Text = Openfsd.Adapters.Text.ManagedWindowStateNeedsCid;
                return;
            }
            o.Cid = n;
            o.RealName = name.Text.Trim();
            if (password.Text.Length > 0 || o.Password == null)
                o.Password = password.Text;
            password.Clear();
            Store();
            foreach (var c in new Control[] { join, cid, name, password, p2p, start })
                c.Enabled = false;
            status.Text = Openfsd.Adapters.Text.ManagedWindowStateStarting(client.Name);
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
            if (runner.Leaving)
            {
                Hide(); // a new start has its own window
                return;
            }
            AdapterStatus st = runner.Status();
            if (st == null)
                return;
            status.Text = st.Online ? Openfsd.Adapters.Text.ManagedWindowStateOnline(st.Callsign)
                : st.Reconnecting ? Openfsd.Adapters.Text.ManagedWindowStateReconnecting
                : st.Attached ? Openfsd.Adapters.Text.ManagedWindowStateLoggingIn
                : Openfsd.Adapters.Text.ManagedWindowStateRunning(client.Name);
            status.ForeColor = st.Online ? Color.DarkGreen : st.Reconnecting ? Color.DarkOrange : SystemColors.ControlText;
            counters.Text = Openfsd.Adapters.Text.ManagedWindowStateCounters((long)st.MessagesIn, (long)st.MessagesOut,
                (long)st.StatesIn, (long)st.StatesOut, st.Peers, (long)st.Resumes);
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
                if (k == "cid" && o.Cid == 0)
                    uint.TryParse(v, out o.Cid);
                if (k == "name" && o.RealName == null)
                    o.RealName = v;
                if (k == "p2p" && o.P2P == OaNative.OA_P2P_UNSET && (v == "off" || v == "group" || v == "nearby"))
                    o.P2P = LaunchOptions.ParseP2P(v);
            }
        }

        private void Store()
        {
            File.WriteAllLines(StoreFile, new[]
            {
                "join=" + o.JoinLink, "cid=" + o.Cid, "name=" + o.RealName, "p2p=" + LaunchOptions.P2PName(o.P2P),
            });
        }
    }
}
