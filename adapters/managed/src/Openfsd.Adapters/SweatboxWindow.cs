// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The sweatbox's window (Sweatbox.cs), the same as the one of the native adapters
// (adapters/native/sweatbox_win.c): change both. Everything here runs on the window's own thread and touches
// the session and this window's controls, nothing of the client. A few times a second it looks at what the
// library has, and changes only what is not on the screen already. What is shown and what can be done is
// decided in SweatboxView.cs.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Linq;
using System.Text;
using System.Windows.Forms;

namespace Openfsd.Adapters
{
    internal sealed unsafe class SweatboxWindow : Form
    {
        public const int WM_SHOW_AGAIN = 0x8001; // WM_APP + 1: come to the front
        private const string PlaceFile = "sweatbox-window.txt";
        private string seenPlace, storedPlace;
        private const int FirstId = 100;         // of the parts, as in the native window: one test uses both
        private const int PollMs = 250, FileShownMs = 12000; // how a file's way ended stays to be seen
        private const int HoldMs = 3000;         // buttons under the mouse stay as they are this long at most
        private const int ListLines = 8;         // of completions

        private sealed class Transfer
        {
            public uint Cmd;
            public bool Up;
            public OaSbxKind Kind;
            public string Name, To;              // To: fetched: where it goes on this computer
            public long Ended = -1;              // -1: on its way
        }

        private readonly AdapterHost host;
        private readonly Sweatbox box;
        private readonly Stopwatch clock = Stopwatch.StartNew();
        private readonly Control[] part = new Control[(int)SbxPart.Count];
        private readonly SweatboxChoices choices = new SweatboxChoices();
        private readonly SweatboxList list;
        private readonly SweatboxLog log = new SweatboxLog();
        private readonly SweatboxField line = new SweatboxField();
        private readonly CheckBox onTop;
        private readonly ProgressBar bar;
        private readonly SbxBox[] at = new SbxBox[(int)SbxPart.Count]; // where they are
        private readonly System.Windows.Forms.Timer timer = new System.Windows.Forms.Timer { Interval = PollMs };
        private readonly SbxPlace place;
        private Font font, bold;
        private int dpi, textH;

        // What the library had at the last look.
        private OaSbxStatus st = new OaSbxStatus();
        private OaSbxSession[] sessions = new OaSbxSession[0];
        private OaSbxFile[] files = new OaSbxFile[0];
        private readonly OaSbxFile[][] shown = { null, new OaSbxFile[0], new OaSbxFile[0], new OaSbxFile[0] }; // by kind, as in its list
        private bool looked;
        private SbxState state = new SbxState(new OaSbxStatus(), null, 0);
        private readonly SbxTable table = new SbxTable();
        private ulong seen;                      // the newest line shown
        private Transfer file;                   // the last one, as long as something of it is to be seen
        private readonly string[] pick = { "", "", "", "" }; // by kind: to be chosen in its list once it is there
        private OaSbxAction[] actions = new OaSbxAction[0];
        private ulong actionsOf;                 // the aircraft they are for
        private long held = -1;                  // since when the buttons wait
        private readonly SbxHistory history = new SbxHistory();
        private OaSbxCompletion[] completions = new OaSbxCompletion[0];
        private bool chosenOne;                  // the user has chosen among them
        private readonly OaSbxCommand[] help = OaSession.SweatboxHelp();
        private int quiet;                       // the window itself changes a control: its events mean nothing

        public SweatboxWindow(AdapterHost host, Sweatbox box)
        {
            this.host = host;
            this.box = box;
            place = LoadPlace();
            table.Col = place.Col;
            table.Down = place.Down;
            list = new SweatboxList(SbxTable.Name, SbxTable.Name.Select((n, i) => i == (int)SbxCol.Alt || i == (int)SbxCol.Speed).ToArray())
            {
                Cell = (row, col) => row >= 0 && row < table.Rows.Length && col >= 0 && col < (int)SbxCol.Count ? table.Rows[row].Cell[col] : "",
                Typed = (from, begins) => table.Type(from, begins),
                Moved = RowChosen,
                Opened = () => line.Select(),
                Heading = SortBy,
                Menu = AircraftMenu,
                AccessibleName = Openfsd.Adapters.Text.SweatboxAircraftTable,
            };
            onTop = new CheckBox { Text = Openfsd.Adapters.Text.SweatboxKeepOnTop, FlatStyle = FlatStyle.System, Checked = place.OnTop };
            bar = new ProgressBar { Maximum = 1000, Style = ProgressBarStyle.Continuous };

            SuspendLayout();
            AutoScaleMode = AutoScaleMode.None;
            Text = Openfsd.Adapters.Text.SweatboxTitle;
            Icon = SystemIcons.Application;
            ClientSize = new Size(800, 640);
            TopMost = place.OnTop;
            MakeParts();
            ResumeLayout(false);

            NewDpi(SbxNative.DpiOf(Handle));
            GoThere();
            list.Arrow(table.Col, table.Down);
            if (place.Maximized)
                WindowState = FormWindowState.Maximized;
        }

        protected override CreateParams CreateParams
        {
            get
            {
                var p = base.CreateParams;
                p.Style |= 0x02000000; // WS_CLIPCHILDREN
                return p;
            }
        }

        private void MakeParts()
        {
            Put(SbxPart.Status, new SweatboxLabel());
            Put(SbxPart.OnTop, onTop);
            Push(SbxPart.Switch, Openfsd.Adapters.Text.SweatboxStateTurnOn);
            Named(SbxPart.SessionLabel, Openfsd.Adapters.Text.SweatboxSession);
            Choice(SbxPart.Session, Openfsd.Adapters.Text.SweatboxSession);
            Push(SbxPart.Join, Openfsd.Adapters.Text.SweatboxJoin);
            Push(SbxPart.New, Openfsd.Adapters.Text.SweatboxNew);
            Push(SbxPart.Leave, Openfsd.Adapters.Text.SweatboxLeave);
            Push(SbxPart.Close, Openfsd.Adapters.Text.SweatboxClose);
            Push(SbxPart.Pause, Openfsd.Adapters.Text.SweatboxPause);
            Push(SbxPart.Back, Openfsd.Adapters.Text.SweatboxBack);
            Push(SbxPart.Skip, Openfsd.Adapters.Text.SweatboxSkip);
            Put(SbxPart.Clock, new SweatboxLabel());
            Named(SbxPart.AirportLabel, Openfsd.Adapters.Text.SweatboxAirport);
            Choice(SbxPart.Airport, Openfsd.Adapters.Text.SweatboxAirport);
            Push(SbxPart.AirportLoad, Openfsd.Adapters.Text.SweatboxLoad);
            Push(SbxPart.AirportUpload, Openfsd.Adapters.Text.SweatboxUpload);
            Push(SbxPart.AirportMore, "\u25be", Openfsd.Adapters.Text.ManagedSweatboxMoreAirport);
            Named(SbxPart.ScenarioLabel, Openfsd.Adapters.Text.SweatboxScenario);
            Choice(SbxPart.Scenario, Openfsd.Adapters.Text.SweatboxScenario);
            Push(SbxPart.ScenarioLoad, Openfsd.Adapters.Text.SweatboxLoad);
            Push(SbxPart.ScenarioUpload, Openfsd.Adapters.Text.SweatboxUpload);
            Push(SbxPart.ScenarioMore, "\u25be", Openfsd.Adapters.Text.ManagedSweatboxMoreScenario);
            Named(SbxPart.SavedLabel, Openfsd.Adapters.Text.SweatboxSaved);
            Choice(SbxPart.Saved, Openfsd.Adapters.Text.SweatboxSaved);
            Push(SbxPart.SavedLoad, Openfsd.Adapters.Text.SweatboxResume);
            Push(SbxPart.SavedSave, Openfsd.Adapters.Text.SweatboxSave);
            Push(SbxPart.SavedMore, "\u25be", Openfsd.Adapters.Text.ManagedSweatboxMoreSaved);
            Put(SbxPart.FileText, new SweatboxLabel());
            Put(SbxPart.FileBar, bar);
            Push(SbxPart.FileCancel, Openfsd.Adapters.Text.SweatboxCancel);
            Put(SbxPart.List, list);
            Put(SbxPart.Chosen, new SweatboxLabel());
            for (var p = SbxPart.Action; p <= SbxPart.ActionLast; p++)
                Push(p, "");
            log.AccessibleName = Openfsd.Adapters.Text.ManagedSweatboxConversation;
            Put(SbxPart.Log, log);
            Put(SbxPart.LineLabel, new SweatboxLabel());
            Put(SbxPart.Line, line);
            Push(SbxPart.Send, Openfsd.Adapters.Text.SweatboxSend);
            Put(SbxPart.Hint, new SweatboxLabel { ForeColor = SystemColors.GrayText });
            for (int i = 0; i < part.Length; i++)
                Controls.Add(part[i]);
            Controls.Add(choices);
            choices.HandleCreated += (o, e) => SbxNative.SetWindowLongW(choices.Handle, -12, FirstId + (int)SbxPart.Count);
            AcceptButton = (Button)P(SbxPart.Send);

            onTop.CheckedChanged += (o, e) => KeepOnTop(onTop.Checked);
            line.MaxLength = SbxLine.Max;
            line.AccessibleName = Openfsd.Adapters.Text.SweatboxCommand;
            line.Key = LineKey;
            line.TakesTab = () => completions.Length > 0;
            line.TextChanged += (o, e) =>
            {
                if (quiet > 0)
                    HideChoices();
                else
                    Complete();
            };
            line.LostFocus += (o, e) => choices.Visible = false;
            line.GotFocus += (o, e) => choices.Visible = completions.Length > 0;
            choices.Picked = Accept;
            timer.Tick += (o, e) =>
            {
                Look();
                StorePlace(false);
            };
        }

        private Control P(SbxPart p)
        {
            return part[(int)p];
        }

        private void Put(SbxPart p, Control c)
        {
            part[(int)p] = c;
            c.Name = p.ToString();
            c.Visible = false; // until it has a place
            c.HandleCreated += (o, e) => SbxNative.SetWindowLongW(c.Handle, -12, FirstId + (int)p); // GWL_ID
        }

        private void Named(SbxPart p, string text)
        {
            Put(p, new SweatboxLabel { Text = text });
        }

        private void Push(SbxPart p, string text, string accessible = null)
        {
            var b = new Button { Text = text, FlatStyle = FlatStyle.System, AccessibleName = accessible };
            b.Click += (o, e) => Press(p);
            Put(p, b);
        }

        private void Choice(SbxPart p, string accessible)
        {
            var c = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, MaxDropDownItems = 14, AccessibleName = accessible };
            c.SelectedIndexChanged += (o, e) =>
            {
                if (quiet == 0)
                    ShowState();
            };
            c.DropDownClosed += (o, e) => ShowState();
            Put(p, c);
        }

        private ComboBox Combo(SbxPart p)
        {
            return (ComboBox)P(p);
        }

        private int Px(int at96)
        {
            return Scale(at96, dpi, 96);
        }

        private static int Scale(int v, int by, int over)
        {
            return (int)Math.Round((double)v * by / over, MidpointRounding.AwayFromZero);
        }

        // ---- the window ----

        // Without what Form does here: it would put this window into the client's list of its open forms, on
        // another thread than theirs.
        protected override void OnLoad(EventArgs e)
        {
            Arrange();
            Look();
            Complete();
            ActiveControl = line.Enabled ? (Control)line : onTop;
            timer.Start();
            box.Opened(Handle);
            BeginInvoke((Action)(() =>
            {
                SbxNative.SetForegroundWindow(Handle);
                if (place.OnTop)
                    KeepOnTop(true);
            }));
        }

        protected override void OnResize(EventArgs e)
        {
            base.OnResize(e);
            if (dpi == 0)
                return;
            HideChoices();
            Arrange();
        }

        protected override void OnFormClosing(FormClosingEventArgs e)
        {
            // Without base: nobody else has a say in it. A client that asks its own forms does not know this one.
            box.Closing(Handle);
        }

        protected override void WndProc(ref Message m)
        {
            switch (m.Msg)
            {
                case WM_SHOW_AGAIN:
                    if (WindowState == FormWindowState.Minimized)
                        SbxNative.ShowWindow(Handle, 9); // SW_RESTORE
                    SbxNative.SetForegroundWindow(Handle);
                    return;
                case SbxNative.WM_GETMINMAXINFO:
                    base.WndProc(ref m);
                    if (dpi != 0)
                    {
                        var s = SbxNative.Outer(Smallest(), (uint)CreateParams.Style, (uint)CreateParams.ExStyle, dpi);
                        ((int*)m.LParam)[6] = s.Width; // ptMinTrackSize
                        ((int*)m.LParam)[7] = s.Height;
                    }
                    return;
                case SbxNative.WM_ACTIVATE:
                    base.WndProc(ref m);
                    if (((long)m.WParam & 0xFFFF) != 0 && place.OnTop && !IsOnTop)
                        KeepOnTop(true);
                    return;
                case SbxNative.WM_DPICHANGED:
                    var r = *(SbxNative.RECT*)m.LParam;
                    NewDpi((int)((long)m.WParam >> 16 & 0xFFFF));
                    SbxNative.SetWindowPos(Handle, IntPtr.Zero, r.left, r.top, r.right - r.left, r.bottom - r.top, 0x14); // NOZORDER, NOACTIVATE
                    Arrange();
                    Invalidate(true);
                    return;
                case SbxNative.WM_DESTROY: // also when the thread is told to end
                    timer.Stop();
                    StorePlace(true);
                    break;
            }
            base.WndProc(ref m);
        }

        protected override void Dispose(bool disposing)
        {
            base.Dispose(disposing);
            if (!disposing)
                return;
            timer.Dispose();
            font?.Dispose();
            bold?.Dispose();
        }

        private bool IsOnTop { get { return (SbxNative.GetWindowLongW(Handle, -20) & 8) != 0; } } // WS_EX_TOPMOST

        // Windows may refuse it to a program that is not in front: once more when the window is activated.
        private void KeepOnTop(bool on)
        {
            place.OnTop = on;
            TopMost = on;
            SbxNative.SetWindowPos(Handle, (IntPtr)(on ? -1 : -2), 0, 0, 0, 0, 0x13); // NOSIZE, NOMOVE, NOACTIVATE
            if (IsOnTop != on)
                host.Log.Write(on ? Openfsd.Adapters.Text.ManagedSweatboxLogNotKeptOnTop : Openfsd.Adapters.Text.ManagedSweatboxLogStillOnTop);
        }

        // ---- where things are ----

        private Size Smallest()
        {
            int w, h;
            SbxLayout.Smallest(dpi, textH, out w, out h);
            return new Size(w, h);
        }

        private void NewDpi(int d)
        {
            Font oldFont = null, oldBold = null, now = SbxNative.MessageFont(d);
            if (dpi != 0)
                ReadColumns();
            dpi = d;
            if (now.Equals(font)) // a control keeps the one it has then, which must not go
            {
                now.Dispose();
            }
            else
            {
                oldFont = font;
                oldBold = bold;
                font = now;
                bold = new Font(font, FontStyle.Bold);
                Font = font;
                P(SbxPart.Chosen).Font = P(SbxPart.Clock).Font = bold;
            }
            textH = SbxNative.Measure(Handle, font, "Ag").Height;
            for (int i = 0; i < place.Width.Length; i++)
                list.SetWidth(i, Px(place.Width[i]));
            for (int i = 0; i < at.Length; i++)
                at[i].W = -1; // each is put in its place again
            oldFont?.Dispose();
            oldBold?.Dispose();
        }

        private void ReadColumns()
        {
            for (int i = 0; i < place.Width.Length; i++)
                place.Width[i] = Scale(list.GetWidth(i), 96, dpi);
        }

        private void Arrange()
        {
            var size = ClientSize;
            if (dpi == 0 || size.Width == 0 || WindowState == FormWindowState.Minimized)
                return;
            var b = new SbxLayout
            {
                W = size.Width,
                H = size.Height,
                Dpi = dpi,
                TextH = textH,
                File = file == null ? 0 : file.Ended < 0 ? 1 : 2,
                ActionW = actions.Select(a => SbxNative.Measure(Handle, font, a.Label).Width).ToArray(),
            }.Boxes();
            SuspendLayout();
            for (int i = 0; i < b.Length; i++)
            {
                var c = part[i];
                if (b[i].Shown && !b[i].Equals(at[i]))
                {
                    c.SetBounds(b[i].X, b[i].Y, b[i].W, b[i].H);
                    if (!at[i].Shown)
                        c.Visible = true;
                }
                else if (!b[i].Shown && at[i].Shown)
                {
                    if (c.Focused)
                        line.Select();
                    c.Visible = false;
                }
                at[i] = b[i];
            }
            ResumeLayout(false);
            foreach (var p in new[] { SbxPart.Session, SbxPart.Airport, SbxPart.Scenario, SbxPart.Saved })
            {
                // Its field as high as the buttons beside it: CB_GETITEMHEIGHT, CB_SETITEMHEIGHT, -1 is the field.
                var c = Combo(p);
                int inner = c.Send(0x154, -1), want = at[(int)p].H;
                if (c.Height != want && inner > 0)
                    c.Send(0x153, -1, inner + want - c.Height);
            }
        }

        // ---- commands ----

        // The number, 0: the library did not take it.
        private uint Command(ulong aircraft, string text)
        {
            uint n = host.Session.SweatboxCommand(aircraft, text);
            if (n == 0)
            {
                SetText(SbxPart.Hint, Openfsd.Adapters.Text.SweatboxNotSent);
                System.Media.SystemSounds.Exclamation.Play();
            }
            return n;
        }

        private void SetText(SbxPart p, string s)
        {
            if (P(p).Text != s)
                P(p).Text = s;
        }

        // A question with "no" as the answer that a careless Enter gives.
        private bool Sure(string what)
        {
            return box.Asking(() => MessageBox.Show(this, what, Openfsd.Adapters.Text.SweatboxTitle, MessageBoxButtons.YesNo, MessageBoxIcon.Question,
                MessageBoxDefaultButton.Button2)) == DialogResult.Yes;
        }

        private void Say(string what)
        {
            box.Asking(() => MessageBox.Show(this, what, Openfsd.Adapters.Text.SweatboxTitle, MessageBoxButtons.OK, MessageBoxIcon.Warning));
        }

        // The beginning of a command, for the user to finish.
        private void BeginLine(string s)
        {
            line.Text = s;
            line.Select();
            line.Select(line.TextLength, 0);
        }

        private OaSbxAircraft Chosen
        {
            get { return table.At(table.Find(table.Chosen)); }
        }

        private void Act(OaSbxAction a)
        {
            var ac = Chosen;
            if (ac == null || !state.Can[(int)SbxPart.Action])
                return;
            if (a.More)
                BeginLine(a.Line);
            else if (!a.Danger || Sure(Openfsd.Adapters.Text.SweatboxQuestionRemoveAircraft(ac.Callsign)))
                Command(ac.Session, a.Line);
        }

        private void SendLine()
        {
            string t = line.Text.TrimEnd(' ');
            if (t.Length == 0 || !state.Can[(int)SbxPart.Line])
                return;
            if (Encoding.UTF8.GetByteCount(t) > SbxLine.Max)
            {
                SetText(SbxPart.Hint, Openfsd.Adapters.Text.ManagedSweatboxLineLong);
                return;
            }
            if (Command(SbxLine.ForAircraft(help, t) ? table.Chosen : 0, t) == 0)
                return;
            history.Add(t);
            line.Text = "";
            HideChoices();
        }

        // ---- files on this computer ----

        private bool FileUnderWay
        {
            get { return file != null && file.Ended < 0; }
        }

        // The system's dialog. It runs on this thread, so the client goes on, and leaves the program's current
        // folder alone. name: null to open one, or what to call the file that is saved. Or null.
        private string AskFile(OaSbxKind kind, string name)
        {
            bool s = kind == OaSbxKind.Scenario;
            using (var d = name == null ? (FileDialog)new OpenFileDialog() : new SaveFileDialog())
            {
                d.Title = name == null ? (s ? Openfsd.Adapters.Text.SweatboxFileUploadScenario : Openfsd.Adapters.Text.SweatboxFileUploadAirport)
                    : s ? Openfsd.Adapters.Text.SweatboxFileSaveScenario : Openfsd.Adapters.Text.SweatboxFileSaveAirport;
                string patterns = name != null ? (s ? "*.scenario.json" : "*.airport.json") : s ? "*.scenario.json;*.air" : "*.airport.json;*.apt";
                d.Filter = (s ? Openfsd.Adapters.Text.SweatboxFileScenarios(patterns) : Openfsd.Adapters.Text.SweatboxFileAirports(patterns)) + "|" + patterns +
                    (name == null ? "|" + Openfsd.Adapters.Text.SweatboxFileAllFiles + "|*.*" : "");
                d.FileName = name ?? "";
                d.AddExtension = false; // it knows only the last part of ours
                d.SupportMultiDottedExtensions = true;
                d.RestoreDirectory = true;
                return box.Asking(() => d.ShowDialog(this)) == DialogResult.OK ? d.FileName : null;
            }
        }

        private static byte[] ReadFile(string path, out string why)
        {
            why = Openfsd.Adapters.Text.SweatboxFileUnreadable;
            try
            {
                long n = new FileInfo(path).Length;
                if (n == 0)
                    why = Openfsd.Adapters.Text.SweatboxFileEmpty;
                else if (n > OaNative.OA_SBX_FILE_MAX)
                    why = Openfsd.Adapters.Text.SweatboxFileTooLarge;
                else
                    return File.ReadAllBytes(path);
            }
            catch (Exception e) when (e is IOException || e is UnauthorizedAccessException || e is NotSupportedException || e is ArgumentException)
            {
            }
            return null;
        }

        private void Upload(OaSbxKind kind)
        {
            string path = AskFile(kind, null), why = null;
            if (path == null)
                return;
            OaSbxKind says;
            byte[] data = null;
            string name = SbxFiles.LibraryName(path, out says);
            if (name.Length == 0)
                why = Openfsd.Adapters.Text.SweatboxFileNeedsName;
            else if (says != 0 && says != kind)
                why = says == OaSbxKind.Airport ? Openfsd.Adapters.Text.SweatboxFileIsAirport : Openfsd.Adapters.Text.SweatboxFileIsScenario;
            else
                data = ReadFile(path, out why);
            if (data == null)
            {
                Say(why);
                return;
            }
            bool replaces;
            name = SbxFiles.FreeName(name, kind, files, out replaces);
            if (replaces && !Sure(Openfsd.Adapters.Text.SweatboxQuestionReplace(name)) || FileUnderWay)
                return;
            uint cmd = host.Session.SweatboxUpload(kind, name, data);
            if (cmd == 0)
            {
                Say(Openfsd.Adapters.Text.SweatboxFileNotSent);
                return;
            }
            NewTransfer(new Transfer { Cmd = cmd, Up = true, Kind = kind, Name = name });
            host.Log.Write(Openfsd.Adapters.Text.SweatboxLogFileGoes(SbxFiles.KindWord(kind), name, data.Length));
        }

        private void Download(OaSbxKind kind, string name)
        {
            string path = AskFile(kind, SbxFiles.DiskName(name, kind));
            if (path == null)
                return;
            uint cmd = FileUnderWay ? 0 : host.Session.SweatboxDownload(kind, name);
            if (cmd == 0)
                Say(Openfsd.Adapters.Text.SweatboxFileNotFetched);
            else
                NewTransfer(new Transfer { Cmd = cmd, Kind = kind, Name = name, To = path });
        }

        private void NewTransfer(Transfer t)
        {
            file = t;
            bar.Value = 0;
        }

        // How far the file is.
        private void ShowTransfer()
        {
            if (file == null)
                return;
            if (file.Ended >= 0)
            {
                if (clock.ElapsedMilliseconds - file.Ended > FileShownMs)
                {
                    file = null;
                    Arrange();
                }
                return;
            }
            var p = host.Session.SweatboxProgress(file.Cmd);
            byte[] data = p.State == OaSbxEnd.Done && !file.Up ? host.Session.SweatboxTake(file.Cmd) : null;
            SetText(SbxPart.FileText, SbxFiles.Progress(file.Up, file.Name, p));
            if (p.State == OaSbxEnd.Running)
            {
                int far = p.All > 0 ? (int)Math.Min(1000, (ulong)p.Done * 1000 / p.All) : 0;
                if (bar.Value != far)
                    bar.Value = far;
                if (!at[(int)SbxPart.FileBar].Shown)
                    Arrange();
                return;
            }
            file.Ended = clock.ElapsedMilliseconds;
            if (file.Up && p.State == OaSbxEnd.Done)
                pick[(int)file.Kind] = file.Name;
            Arrange();   // the bar goes: a full one would look like success
            ShowState(); // the next file can go at once
            if (data == null)
                return;
            try // the last thing: it may ask, and that runs a message loop
            {
                File.WriteAllBytes(file.To, data);
            }
            catch (Exception e) when (e is IOException || e is UnauthorizedAccessException || e is NotSupportedException || e is ArgumentException)
            {
                Say(Openfsd.Adapters.Text.SweatboxFileNotWritten);
            }
        }

        // ---- the lists to choose from ----

        private uint ChosenSession
        {
            get
            {
                int i = Combo(SbxPart.Session).SelectedIndex;
                return i >= 0 && i < sessions.Length ? sessions[i].Id : 0;
            }
        }

        private static SbxPart PartOf(OaSbxKind k)
        {
            return k == OaSbxKind.Airport ? SbxPart.Airport : k == OaSbxKind.Scenario ? SbxPart.Scenario : SbxPart.Saved;
        }

        private OaSbxFile ChosenFile(OaSbxKind k)
        {
            int i = Combo(PartOf(k)).SelectedIndex;
            return i >= 0 && i < shown[(int)k].Length ? shown[(int)k][i] : null;
        }

        // Changes only the entries that are others now.
        private void Fill(ComboBox c, string[] text, int select)
        {
            quiet++;
            for (int i = 0; i < text.Length; i++)
                if (i >= c.Items.Count)
                    c.Items.Add(text[i]);
                else if ((string)c.Items[i] != text[i])
                    c.Items[i] = text[i];
            while (c.Items.Count > text.Length)
                c.Items.RemoveAt(c.Items.Count - 1);
            if (select < 0 && text.Length > 0)
                select = 0;
            if (c.SelectedIndex != select)
                c.SelectedIndex = select;
            quiet--;
        }

        private void ShowSessions(uint was)
        {
            Fill(Combo(SbxPart.Session), sessions.Select(SbxState.SessionText).ToArray(), Array.FindIndex(sessions, s => s.Id == (was != 0 ? was : st.Session)));
        }

        private void ShowFiles(OaSbxKind kind, string was)
        {
            int k = (int)kind;
            var mine = shown[k] = files.Where(f => f.Kind == kind).ToArray();
            int select = pick[k].Length > 0 ? Array.FindIndex(mine, f => f.Name == pick[k]) : -1;
            if (select >= 0)
                pick[k] = "";
            else
                select = Array.FindIndex(mine, f => f.Name == was);
            Fill(Combo(PartOf(kind)), mine.Select(f => f.Name + "  (" + (f.Icao.Length > 0 ? f.Icao : "?") +
                (kind == OaSbxKind.Scenario ? ", " + Openfsd.Adapters.Text.SweatboxAircraft(f.Aircraft, f.Aircraft) : "") + ")").ToArray(), select);
        }

        // ---- the aircraft ----

        // The same ones stay chosen and at the top, and only the rows that are new are drawn.
        private void ShowAircraft(OaSbxAircraft[] ac)
        {
            var first = list.Top0 > 0 ? table.At(list.Top0) : null; // at the very top it stays there
            table.Set(ac);
            list.Show(table.Changed, table.Find(table.Chosen), first != null ? table.Find(first.Session) : -1);
        }

        private void SortBy(int col)
        {
            table.SortBy(col);
            list.Show(table.Changed, table.Find(table.Chosen), -1);
            list.Arrow(table.Col, table.Down);
        }

        private void RowChosen()
        {
            var ac = table.At(list.Row);
            table.Chosen = ac != null ? ac.Session : 0;
            ShowChosen(true);
            ShowState();
        }

        // May the buttons change now? Not while the mouse is about to press one.
        private bool ButtonsFree()
        {
            var mouse = Cursor.Position;
            bool over = SbxNative.GetForegroundWindow() == Handle && Enumerable.Range((int)SbxPart.Action, actions.Length)
                .Any(i => at[i].Shown && part[i].RectangleToScreen(part[i].ClientRectangle).Contains(mouse));
            if (!over)
                held = -1;
            else if (held < 0)
                held = clock.ElapsedMilliseconds;
            return !over || clock.ElapsedMilliseconds - held > HoldMs && (MouseButtons & MouseButtons.Left) == 0;
        }

        private static bool Same(OaSbxAction a, OaSbxAction b)
        {
            return a.Label == b.Label && a.Line == b.Line && a.More == b.More && a.Danger == b.Danger;
        }

        private void ShowChosen(bool now)
        {
            var ac = Chosen;
            var a = ac == null ? new OaSbxAction[0] : OaSession.SweatboxActions(ac).Take(SbxLayout.Actions).ToArray();
            SetText(SbxPart.Chosen, ac != null ? ac.Callsign + "  " + ac.Type + "  " + ac.Status
                : table.Rows.Length > 0 ? Openfsd.Adapters.Text.SweatboxChooseAircraft : "");
            SetText(SbxPart.LineLabel, ac != null ? Openfsd.Adapters.Text.SweatboxCommandFor(ac.Callsign) : Openfsd.Adapters.Text.SweatboxCommand);
            if (a.Length == actions.Length && a.Zip(actions, Same).All(x => x) || !now && actionsOf == table.Chosen && !ButtonsFree())
                return;
            actionsOf = table.Chosen;
            actions = a;
            for (int i = 0; i < a.Length; i++)
                SetText(SbxPart.Action + i, a[i].Label.Replace("&", "&&"));
            Arrange();
        }

        // ---- the conversation ----

        private static TimeSpan LocalTime(long unix)
        {
            return unix > 0 && unix < 32503680000 ? DateTimeOffset.FromUnixTimeSeconds(unix).ToLocalTime().TimeOfDay : TimeSpan.Zero;
        }

        private void ShowLines()
        {
            for (int rounds = 0; rounds < 40; rounds++)
            {
                var some = host.Session.SweatboxLines(seen);
                if (some.Length == 0)
                    return;
                foreach (var l in some)
                {
                    string t = SbxLine.Text(l, LocalTime(l.At));
                    seen = l.Seq;
                    if (t.Length > 0)
                        log.Add(t);
                }
            }
        }

        // ---- completion ----

        private void HideChoices()
        {
            completions = new OaSbxCompletion[0];
            chosenOne = false;
            choices.Visible = false;
        }

        private void Complete()
        {
            string t = line.Text;
            HideChoices();
            var c = t.Length > 0 && state.Can[(int)SbxPart.Line] ? host.Session.SweatboxComplete(table.Chosen, t, line.SelectionStart + line.SelectionLength)
                : new OaSbxCompletion[0];
            SetText(SbxPart.Hint, c.Length > 0 ? c[0].Hint : t.Length > 0 ? "" : Openfsd.Adapters.Text.SweatboxHint);
            if (c.Length == 0 || c[0].Kind == 5)
                return;
            completions = c;
            choices.BeginUpdate();
            choices.Items.Clear();
            choices.Items.AddRange(c.Select(x => (object)(x.Text + "\t" + x.Hint)).ToArray());
            choices.SelectedIndex = 0;
            choices.EndUpdate();
            var b = at[(int)SbxPart.Line];
            // LB_GETITEMHEIGHT: ListBox itself guesses as long as it was never seen
            int rows = Math.Min(c.Length, ListLines) * choices.Send(0x1A1) + 2;
            choices.SetBounds(b.X, b.Y - rows, b.W, rows);
            choices.Visible = true;
            choices.BringToFront();
        }

        private void Accept()
        {
            int i = choices.SelectedIndex, cursor = line.SelectionStart + line.SelectionLength;
            string s = i >= 0 && i < completions.Length ? SbxLine.Complete(line.Text, ref cursor, completions[i]) : null;
            if (s == null)
                return;
            quiet++;
            line.Text = s;
            line.Select(cursor, 0);
            quiet--;
            line.Select();
            Complete();
        }

        // A key in the command line. true: it is done with.
        private bool LineKey(Keys k)
        {
            bool open = completions.Length > 0;
            int step = k == Keys.Up ? -1 : 1;
            switch (k)
            {
                case Keys.Enter:
                    if (open && chosenOne)
                        Accept();
                    else
                        SendLine();
                    return true;
                case Keys.Tab:
                    if (open)
                        Accept();
                    return open;
                case Keys.Escape:
                    if (open)
                        HideChoices();
                    else
                        line.Text = "";
                    return true;
                case Keys.Up:
                case Keys.Down:
                    if (open)
                    {
                        int i = choices.SelectedIndex + step;
                        if (i >= 0 && i < completions.Length)
                            choices.SelectedIndex = i;
                        chosenOne = true;
                        SetText(SbxPart.Hint, completions[choices.SelectedIndex].Hint);
                        return true;
                    }
                    string s = history.Step(step, line.Text);
                    if (s != null)
                    {
                        quiet++;
                        BeginLine(s);
                        quiet--;
                    }
                    return true;
                default:
                    return false;
            }
        }

        // ---- one look ----

        private void ShowState()
        {
            state = new SbxState(st, st.Session != 0 ? sessions.FirstOrDefault(s => s.Id == st.Session) : null, ChosenSession);
            var can = state.Can;
            if (Chosen == null)
                for (var p = SbxPart.Action; p <= SbxPart.ActionLast; p++)
                    can[(int)p] = false;
            if (FileUnderWay)
                can[(int)SbxPart.AirportUpload] = can[(int)SbxPart.ScenarioUpload] = false;
            can[(int)SbxPart.FileCancel] = FileUnderWay;
            can[(int)SbxPart.AirportLoad] &= ChosenFile(OaSbxKind.Airport) != null;
            can[(int)SbxPart.ScenarioLoad] &= ChosenFile(OaSbxKind.Scenario) != null;
            can[(int)SbxPart.SavedLoad] &= ChosenFile(OaSbxKind.Saved) != null;
            can[(int)SbxPart.AirportMore] &= ChosenFile(OaSbxKind.Airport) != null;
            can[(int)SbxPart.ScenarioMore] &= ChosenFile(OaSbxKind.Scenario) != null;
            can[(int)SbxPart.SavedMore] &= ChosenFile(OaSbxKind.Saved) != null;
            SetText(SbxPart.Status, state.Status);
            SetText(SbxPart.Clock, state.Clock);
            if (state.Button.Length > 0) // no switch for who may not use it
                SetText(SbxPart.Switch, state.Button);
            SetText(SbxPart.Pause, state.Paused ? Openfsd.Adapters.Text.SweatboxGoOn : Openfsd.Adapters.Text.SweatboxPause);
            for (int i = 0; i < part.Length; i++)
            {
                var c = part[i];
                if (c is SweatboxLabel || c == bar || c == log || c == list || c.Enabled == can[i])
                    continue;
                if (!can[i] && c.Focused) // the keyboard must not get lost
                    (can[(int)SbxPart.Line] && c != line ? (Control)line : onTop).Select();
                c.Enabled = can[i];
            }
            part[(int)SbxPart.Switch].Visible = state.Button.Length > 0; // after the focus has left it
        }

        private void Look()
        {
            if (host.Closed)
                return;
            var now = host.Session.SweatboxStatus();
            uint session = now.Session != st.Session ? now.Session : ChosenSession;
            var kinds = new[] { OaSbxKind.Airport, OaSbxKind.Scenario, OaSbxKind.Saved };
            var was = kinds.Select(k => ChosenFile(k)?.Name ?? "").ToArray(); // before the files behind the choices change
            // A list that is open under the user's eyes stays as it is.
            bool newSessions = (!looked || now.GenSessions != st.GenSessions || now.Session != st.Session) && !Combo(SbxPart.Session).DroppedDown;
            bool newAircraft = !looked || now.GenAircraft != st.GenAircraft;
            bool newFiles = (!looked || now.GenFiles != st.GenFiles) && !kinds.Any(k => Combo(PartOf(k)).DroppedDown);
            if (newSessions)
                sessions = host.Session.SweatboxSessions();
            else
                now.GenSessions = st.GenSessions; // the next time
            if (newFiles)
                files = host.Session.SweatboxFiles();
            else
                now.GenFiles = st.GenFiles;
            st = now;
            looked = true;
            if (newSessions)
                ShowSessions(session);
            if (newFiles)
                for (int i = 0; i < kinds.Length; i++)
                    ShowFiles(kinds[i], was[i]);
            if (newAircraft)
                ShowAircraft(host.Session.SweatboxAircraft());
            ShowChosen(false);
            ShowState();
            ShowLines();
            ShowTransfer();
        }

        // ---- what the user does ----

        // A menu. Which one was chosen, or -1. on: null: all of them can be.
        private int Pick(Point screen, bool right, string[] text, bool[] on)
        {
            IntPtr m = SbxNative.CreatePopupMenu();
            for (int i = 0; i < text.Length; i++)
                SbxNative.AppendMenuW(m, on == null || on[i] ? 0u : 1u, (UIntPtr)(uint)(i + 1), text[i].Replace("&", "&&"));
            int r = SbxNative.TrackPopupMenu(m, 0x100u | (right ? 8u : 0u), screen.X, screen.Y, 0, Handle, IntPtr.Zero); // TPM_RETURNCMD, RIGHTALIGN
            SbxNative.DestroyMenu(m);
            return r - 1;
        }

        private void More(SbxPart button, OaSbxKind kind)
        {
            var f = ChosenFile(kind);
            if (f == null)
                return;
            var b = P(button);
            var text = new List<string> { Openfsd.Adapters.Text.SweatboxFileDelete };
            var on = new List<bool> { f.Mine };
            if (kind != OaSbxKind.Saved)
            {
                text.Insert(0, Openfsd.Adapters.Text.SweatboxFileSaveHere);
                on.Insert(0, !FileUnderWay);
            }
            int i = Pick(b.PointToScreen(new Point(b.Width, b.Height)), true, text.ToArray(), on.ToArray());
            if (i < 0)
                return;
            if (i < text.Count - 1)
                Download(kind, f.Name);
            else if (Sure(Openfsd.Adapters.Text.SweatboxQuestionDelete(f.Name)))
                Command(0, "rm " + SbxFiles.KindWord(kind) + " " + f.Name);
        }

        // The same as the buttons, all of them.
        private void AircraftMenu(Point p)
        {
            if (Chosen == null || !state.Can[(int)SbxPart.Action])
                return;
            ShowChosen(true);
            var a = actions;
            ulong who = table.Chosen;
            int i = Pick(list.PointToScreen(p), false, a.Select(x => x.Label).ToArray(), null);
            if (i >= 0 && table.Chosen == who)
                Act(a[i]);
        }

        private void With(string word, OaSbxKind kind)
        {
            var f = ChosenFile(kind);
            if (f != null)
                Command(0, word + " " + f.Name);
        }

        private void Press(SbxPart p)
        {
            switch (p)
            {
                case SbxPart.Switch:
                    if (!st.Enabled)
                        Command(0, "sweatbox on");
                    else if (st.Sessions == 0 || Sure(Openfsd.Adapters.Text.SweatboxQuestionTurnOff))
                        Command(0, "sweatbox off");
                    break;
                case SbxPart.Join:
                    if (ChosenSession != 0)
                        Command(0, "join " + ChosenSession);
                    break;
                case SbxPart.New: Command(0, "open"); break;
                case SbxPart.Leave: Command(0, "leave"); break;
                case SbxPart.Close:
                    if (Sure(Openfsd.Adapters.Text.SweatboxQuestionClose))
                        Command(0, "close");
                    break;
                case SbxPart.Pause: Command(0, state.Paused ? "un" : "p"); break;
                case SbxPart.Back: Command(0, "back 30"); break;
                case SbxPart.Skip: Command(0, "skip 30"); break;
                case SbxPart.AirportLoad: With("airport", OaSbxKind.Airport); break;
                case SbxPart.ScenarioLoad: With("scenario", OaSbxKind.Scenario); break;
                case SbxPart.SavedLoad: With("resume", OaSbxKind.Saved); break;
                case SbxPart.SavedSave: BeginLine("save "); break; // the name is the user's
                case SbxPart.AirportUpload: Upload(OaSbxKind.Airport); break;
                case SbxPart.ScenarioUpload: Upload(OaSbxKind.Scenario); break;
                case SbxPart.AirportMore: More(p, OaSbxKind.Airport); break;
                case SbxPart.ScenarioMore: More(p, OaSbxKind.Scenario); break;
                case SbxPart.SavedMore: More(p, OaSbxKind.Saved); break;
                case SbxPart.FileCancel:
                    if (FileUnderWay)
                        host.Session.SweatboxCancel(file.Cmd);
                    break;
                case SbxPart.Send: SendLine(); break;
                default:
                    if (p >= SbxPart.Action && p < SbxPart.Action + actions.Length)
                        Act(actions[p - SbxPart.Action]);
                    break;
            }
        }

        // ---- its place ----

        private string PlacePath
        {
            get { return Path.Combine(host.StateDir, PlaceFile); }
        }

        private SbxPlace LoadPlace()
        {
            try
            {
                var f = new FileInfo(PlacePath);
                if (f.Exists && f.Length < 400)
                    return SbxPlace.Read(File.ReadAllText(f.FullName));
            }
            catch (Exception e) when (e is IOException || e is UnauthorizedAccessException)
            {
            }
            return new SbxPlace();
        }

        // While the window is open, too, once nothing of it moves: a client that ends takes it away without a message.
        private void StorePlace(bool now)
        {
            var p = new SbxNative.WINDOWPLACEMENT { length = (uint)sizeof(SbxNative.WINDOWPLACEMENT) };
            if (dpi == 0 || !looked || !SbxNative.GetWindowPlacement(Handle, ref p))
                return;
            var r = p.normal;
            if (p.show == 1) // the other one does not count a taskbar at the top or on the left
                SbxNative.GetWindowRect(Handle, out r);
            place.Maximized = p.show == 3 || p.show == 2 && (p.flags & 2) != 0; // WPF_RESTORETOMAXIMIZED
            place.X = r.left;
            place.Y = r.top;
            place.W = r.right - r.left;
            place.H = r.bottom - r.top;
            place.Dpi = dpi;
            place.Col = table.Col;
            place.Down = table.Down;
            ReadColumns();
            string text = place.ToString();
            bool still = text == seenPlace;
            seenPlace = text;
            if (text == storedPlace || !now && !still)
                return;
            storedPlace = text;
            try
            {
                File.WriteAllText(PlacePath, text);
            }
            catch (Exception e) when (e is IOException || e is UnauthorizedAccessException)
            {
            }
        }

        // Where it was, on a monitor that is there now, and as large as it was to the eye.
        private void GoThere()
        {
            const uint still = 0x14; // SWP_NOZORDER | SWP_NOACTIVATE
            var mi = new SbxNative.MONITORINFO { size = sizeof(SbxNative.MONITORINFO) };
            if (place.W == 0) // the first time: where Windows puts it, but all of it on the screen
            {
                var s = Smallest();
                SbxNative.RECT at;
                SbxNative.SetWindowPos(Handle, IntPtr.Zero, 0, 0, s.Width + Px(120), s.Height + Px(140), still | 2); // NOMOVE
                if (!SbxNative.GetWindowRect(Handle, out at) || !SbxNative.GetMonitorInfoW(SbxNative.MonitorFromRect(ref at, 2), ref mi))
                    return;
                place.X = at.left;
                place.Y = at.top;
                place.W = at.right - at.left;
                place.H = at.bottom - at.top;
                place.Dpi = dpi;
                place.Fit(mi.work.left, mi.work.top, mi.work.right, mi.work.bottom);
                SbxNative.SetWindowPos(Handle, IntPtr.Zero, place.X, place.Y, place.W, place.H, still);
                return;
            }
            var r = new SbxNative.RECT { left = place.X, top = place.Y, right = place.X + place.W, bottom = place.Y + place.H };
            if (!SbxNative.GetMonitorInfoW(SbxNative.MonitorFromRect(ref r, 2), ref mi)) // the nearest
                return;
            // First there, so that the scaling is that monitor's.
            SbxNative.SetWindowPos(Handle, IntPtr.Zero, mi.work.left, mi.work.top, 0, 0, still | 1); // NOSIZE
            place.W = Scale(place.W, dpi, place.Dpi);
            place.H = Scale(place.H, dpi, place.Dpi);
            place.Dpi = dpi;
            place.Fit(mi.work.left, mi.work.top, mi.work.right, mi.work.bottom);
            SbxNative.SetWindowPos(Handle, IntPtr.Zero, place.X, place.Y, place.W, place.H, still);
        }
    }
}
