// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The sweatbox's window (SweatboxWindow.cs) without the window: where things are, what is written in
// them, what can be pressed, and what changed in the list of aircraft since it was last looked at. Pure.
// The same as adapters/native/sweatbox_view.c, so that the window is the same in every client: change both.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text;

namespace Openfsd.Adapters
{
    internal enum SbxPart
    {
        Status, OnTop, Switch,
        SessionLabel, Session, Join, New, Leave, Close,
        Pause, Back, Skip, Clock,
        AirportLabel, Airport, AirportLoad, AirportUpload, AirportMore,
        ScenarioLabel, Scenario, ScenarioLoad, ScenarioUpload, ScenarioMore,
        SavedLabel, Saved, SavedLoad, SavedSave, SavedMore,
        FileText, FileBar, FileCancel,
        List, Chosen,
        Action, ActionLast = Action + SbxLayout.Actions - 1,
        Log, LineLabel, Line, Send, Hint,
        Count
    }

    internal struct SbxBox
    {
        public int X, Y, W, H;
        public bool Shown;
    }

    // ---- where things are ----

    internal sealed class SbxLayout
    {
        public const int Actions = 12;
        private const int LeftMin = 330, RightMin = 370; // the session's half and the files'
        private const int ListRows = 4, LogRows = 3;

        public int W, H;               // of the client area, in pixels
        public int Dpi = 96, TextH;    // 96: 100 %; of a line of the font, in pixels
        public int File;               // 1: a file is on its way, 2: its end is still to be seen, 0: none
        public int[] ActionW = new int[0]; // the widths of the buttons' texts, in pixels

        private readonly SbxBox[] o = new SbxBox[(int)SbxPart.Count];
        private int row, gap;

        private static int At(int at96, int dpi)
        {
            return (at96 * dpi + 48) / 96;
        }

        private int Px(int at96)
        {
            return At(at96, Dpi);
        }

        private static int RowHeight(int dpi, int textH)
        {
            return textH + At(10, dpi);
        }

        public static void Smallest(int dpi, int textH, out int w, out int h)
        {
            int row = RowHeight(dpi, textH), gap = At(6, dpi);
            w = At(LeftMin + RightMin + 3 * 8, dpi);
            // the rows above the list, two of buttons, the line and its hint; the two lists
            h = 8 * row + 14 * gap + 2 * textH + (ListRows + 1 + LogRows) * (textH + gap);
        }

        private void Set(SbxPart p, int x, int y, int w, int h)
        {
            o[(int)p] = new SbxBox { X = x, Y = y, W = Math.Max(0, w), H = Math.Max(0, h), Shown = true };
        }

        // Buttons from the right edge of a row leftwards; returns where the space left of them ends.
        private int FromRight(int right, int y, params object[] partsAndWidths)
        {
            for (int n = partsAndWidths.Length; n > 0; n -= 2)
            {
                int w = Px((int)partsAndWidths[n - 1]);
                Set((SbxPart)partsAndWidths[n - 2], right - w, y, w, row);
                right -= w + gap;
            }
            return right;
        }

        // A label, a list to choose from, and buttons for what is chosen.
        private void Choice(SbxPart label, int left, int right, int y)
        {
            int lw = Px(56), end = FromRight(right, y, label + 2, 62, label + 3, 70, label + 4, 26);
            Set(label, left, y + (row - TextH) / 2, lw, TextH);
            Set(label + 1, left + lw, y, end - left - lw, row);
        }

        // Nothing overlaps and nothing is outside from the smallest size on.
        public SbxBox[] Boxes()
        {
            Array.Clear(o, 0, o.Length);
            row = RowHeight(Dpi, TextH);
            gap = Px(6);
            int edge = Px(8), pad = (row - TextH) / 2, right = W - edge, step = row + gap, y = edge;

            int end = FromRight(right, y, SbxPart.OnTop, 96, SbxPart.Switch, 80);
            Set(SbxPart.Status, edge, y + pad, end - edge, TextH);
            y += step;

            // the session on the left, the files on the right
            int mid = edge + (W - 3 * edge) * LeftMin / (LeftMin + RightMin), x = edge + Px(56), w = Px(62);
            Set(SbxPart.SessionLabel, edge, y + pad, Px(56), TextH);
            Set(SbxPart.Session, x, y, mid - x, row);
            for (int i = 0; i < 4; i++)
                Set(SbxPart.Join + i, x + i * (w + gap), y + step, w, row);
            for (int i = 0; i < 3; i++)
                Set(SbxPart.Pause + i, x + i * (w + gap), y + 2 * step, w, row);
            Choice(SbxPart.AirportLabel, mid + edge, right, y);
            Choice(SbxPart.ScenarioLabel, mid + edge, right, y + step);
            Choice(SbxPart.SavedLabel, mid + edge, right, y + 2 * step);
            y += 3 * step;
            Set(SbxPart.Clock, edge, y + pad, (File != 0 ? mid : right) - edge, TextH);
            int rest;
            if (File == 1)
            {
                rest = FromRight(right, y, SbxPart.FileCancel, 62) - mid - edge;
                Set(SbxPart.FileText, mid + edge, y + pad, rest * 2 / 3 - gap, TextH);
                Set(SbxPart.FileBar, mid + edge + rest * 2 / 3, y + pad, rest - rest * 2 / 3, TextH);
            }
            else if (File != 0)
                Set(SbxPart.FileText, mid + edge, y + pad, right - mid - edge, TextH);
            y += step;

            // From the bottom up: the hint, the line, and what is left in the middle.
            end = H - edge - TextH;
            Set(SbxPart.Hint, edge, end, right - edge, TextH);
            end -= row + gap;
            Set(SbxPart.LineLabel, edge, end + pad, Px(90), TextH);
            x = FromRight(right, end, SbxPart.Send, 62);
            Set(SbxPart.Line, edge + Px(90), end, x - edge - Px(90), row);
            end -= gap;

            // The buttons take two rows at most, whether there are any or not: nothing jumps.
            rest = end - y - 2 * step - TextH - 2 * gap;
            int list = rest * 6 / 10, line = 0;
            Set(SbxPart.List, edge, y, right - edge, list);
            y += list + gap;
            Set(SbxPart.Chosen, edge, y, right - edge, TextH);
            y += TextH + gap / 2;
            x = edge;
            for (int i = 0; i < ActionW.Length && i < Actions; i++)
            {
                w = ActionW[i] + Px(18);
                if (x + w > right && x > edge)
                {
                    if (++line == 2)
                        break; // the rest is in the list's menu
                    x = edge;
                }
                Set(SbxPart.Action + i, x, y + line * step, Math.Min(w, right - x), row);
                x += w + gap;
            }
            y += 2 * step;
            Set(SbxPart.Log, edge, y, right - edge, end - y);
            return (SbxBox[])o.Clone();
        }
    }

    // ---- what can be done ----

    internal sealed class SbxState
    {
        public string Status = "";     // a sentence
        public string Button = "";     // the switch: "Turn on", "Turn off"; "": not for this account
        public string Clock = "";
        public bool Steer;             // the session joined is this account's to steer
        public bool Joined, Paused;
        public readonly bool[] Can = new bool[(int)SbxPart.Count];

        private static readonly string[] ratings = { "OBS", "S1", "S2", "S3", "C1", "C2", "C3", "I1", "I2", "I3", "SUP", "ADM" };

        private void May(bool can, params SbxPart[] parts)
        {
            foreach (var p in parts)
                Can[(int)p] = can;
        }

        // cur: the session joined, or null. chosen: the id of the session chosen in the list of sessions, 0.
        public SbxState(OaSbxStatus st, OaSbxSession cur, uint chosen)
        {
            May(true, SbxPart.OnTop);
            Status = Sentence(st);
            if (st.MayAdmin && !st.Forced && st.State >= OaSbxState.Off)
            {
                Button = st.Enabled ? Text.SweatboxStateTurnOff : Text.SweatboxStateTurnOn;
                May(true, SbxPart.Switch);
            }
            if (st.State != OaSbxState.Ready)
                return;
            May(true, SbxPart.Session, SbxPart.Log, SbxPart.Line, SbxPart.Send, SbxPart.Airport, SbxPart.Scenario, SbxPart.Saved,
                SbxPart.AirportUpload, SbxPart.ScenarioUpload, SbxPart.List, SbxPart.SavedMore, SbxPart.AirportMore, SbxPart.ScenarioMore);
            May(st.MaxSessions == 0 || st.Sessions < st.MaxSessions, SbxPart.New);
            May(chosen != 0 && (cur == null || cur.Id != chosen), SbxPart.Join);
            May(true, SbxPart.SavedLoad); // it opens a session of its own if there is none
            if (cur == null)
            {
                May(Can[(int)SbxPart.New], SbxPart.AirportLoad, SbxPart.ScenarioLoad); // they open one, too
                Clock = Text.SweatboxLoadOrJoin;
                return;
            }
            Joined = true;
            Steer = cur.Mine;
            Paused = cur.Paused;
            Clock = SessionLine(cur);
            May(true, SbxPart.Leave);
            May(Steer, SbxPart.Close, SbxPart.Pause, SbxPart.Skip, SbxPart.AirportLoad, SbxPart.ScenarioLoad, SbxPart.SavedSave,
                SbxPart.SavedLoad);
            May(Steer && cur.RewindS > 0, SbxPart.Back);
            for (var p = SbxPart.Action; p <= SbxPart.ActionLast; p++)
                May(Steer, p);
        }

        private static string Sentence(OaSbxStatus st)
        {
            string r = st.MinRating >= 1 && st.MinRating <= 12 ? ratings[st.MinRating - 1] : "";
            switch (st.State)
            {
                case OaSbxState.Unsupported: return Text.SweatboxStateNone;
                case OaSbxState.Off:
                    return st.MayAdmin ? Text.SweatboxStateOffAdmin : Text.SweatboxStateOff;
                case OaSbxState.Forbidden:
                    return r.Length > 0 ? Text.SweatboxStateNeedsRating(r) : Text.SweatboxStateNotAllowed;
                case OaSbxState.Ready: return r.Length > 0 && st.MinRating > 1 ? Text.SweatboxStateOnFromRating(r) : Text.SweatboxStateOn;
                default: return Text.SweatboxStateNotConnected;
            }
        }

        private static string SessionLine(OaSbxSession s)
        {
            const string dot = "  \u00b7  ";
            string time = ClockText(s.ElapsedS);
            return (s.Paused ? Text.SweatboxPaused(time) : time) + (s.Icao.Length > 0 ? dot + s.Icao : "") +
                   (s.FreqKhz != 0 ? dot + s.FreqKhz / 1000 + "." + (s.FreqKhz % 1000).ToString("000", CultureInfo.InvariantCulture) : "") +
                   dot + Text.SweatboxAircraft(s.Aircraft, s.Aircraft) +
                   (s.Waiting > 0 ? ", " + Text.SweatboxToCome(s.Waiting, s.Waiting, ClockText(s.NextS)) : "");
        }

        // "1:02:03", "2:03"
        public static string ClockText(uint s)
        {
            return s >= 3600 ? string.Format(CultureInfo.InvariantCulture, "{0}:{1:00}:{2:00}", s / 3600, s / 60 % 60, s % 60)
                : string.Format(CultureInfo.InvariantCulture, "{0}:{1:00}", s / 60, s % 60);
        }

        // "2  Evening class, EIDW, EIDW_I, 5 aircraft": a session in the list of them.
        public static string SessionText(OaSbxSession s)
        {
            return s.Id + "  " + (s.Name.Length > 0 ? s.Name : Text.SweatboxNoName) + (s.Icao.Length > 0 ? ", " + s.Icao : "") +
                   (s.Owner.Length > 0 ? ", " + s.Owner : "") + ", " + Text.SweatboxAircraft(s.Aircraft, s.Aircraft);
        }
    }

    // ---- the list of aircraft ----

    internal enum SbxCol { Callsign, Type, Status, Todo, Alt, Speed, Plan, Count }

    internal sealed class SbxRow
    {
        public OaSbxAircraft Of;
        public string[] Cell;

        public bool Same(SbxRow b)
        {
            return Of.Session == b.Of.Session && Of.St == b.Of.St && Cell.SequenceEqual(b.Cell);
        }
    }

    internal sealed class SbxTable
    {
        public static string[] Name
        {
            get
            {
                return new[]
                {
                    Openfsd.Adapters.Text.SweatboxColumnCallsign, Openfsd.Adapters.Text.SweatboxColumnType, Openfsd.Adapters.Text.SweatboxColumnStatus,
                    Openfsd.Adapters.Text.SweatboxColumnInstruction, Openfsd.Adapters.Text.SweatboxColumnAltitude, Openfsd.Adapters.Text.SweatboxColumnSpeed,
                    Openfsd.Adapters.Text.SweatboxColumnFromTo,
                };
            }
        }

        public static readonly int[] Width = { 76, 52, 180, 180, 66, 50, 84 }; // at 96 dpi

        public SbxRow[] Rows = new SbxRow[0];
        public bool[] Changed = new bool[0]; // by row: not what was there before the last Set
        public int Col;
        public bool Down;                    // sorted by it, the other way round
        public ulong Chosen;                 // the aircraft that is selected, 0

        // Takes the new list and sorts it. An aircraft that is chosen stays so as long as it is there.
        public void Set(OaSbxAircraft[] ac)
        {
            Sort(ac.Select(RowOf));
            if (Find(Chosen) < 0)
                Chosen = 0;
        }

        // The same column again: the other way round.
        public void SortBy(int col)
        {
            if (col < 0 || col >= (int)SbxCol.Count)
                return;
            Down = col == Col && !Down;
            Col = col;
            Sort(Rows);
        }

        private void Sort(IEnumerable<SbxRow> rows)
        {
            var was = Rows;
            Rows = rows.OrderBy(r => r, Comparer<SbxRow>.Create(Order)).ToArray();
            Changed = Rows.Select((r, i) => i >= was.Length || !r.Same(was[i])).ToArray();
        }

        private static SbxRow RowOf(OaSbxAircraft a)
        {
            var i = CultureInfo.InvariantCulture;
            return new SbxRow
            {
                Of = a,
                Cell = new[]
                {
                    a.Callsign, a.Type, a.Status, a.Todo,
                    a.OnGround ? "" : a.AltFt.ToString(i) + (a.VsFpm > 150 ? " \u2191" : a.VsFpm < -150 ? " \u2193" : ""),
                    a.GsKt > 0 ? a.GsKt.ToString(i) : "",
                    a.Dep.Length > 0 || a.Arr.Length > 0 ? a.Dep + " \u2013 " + a.Arr : "",
                },
            };
        }

        private int Order(SbxRow x, SbxRow y)
        {
            OaSbxAircraft a = x.Of, b = y.Of;
            int r = 0;
            switch ((SbxCol)Col)
            {
                case SbxCol.Type: r = Text(a.Type, b.Type); break;
                case SbxCol.Status: // from the stand to the sky and back
                    r = a.St.CompareTo(b.St);
                    if (r == 0)
                        r = Text(a.Status, b.Status);
                    break;
                case SbxCol.Todo: r = Text(a.Todo, b.Todo); break;
                case SbxCol.Alt: r = (a.OnGround ? -99999 : a.AltFt).CompareTo(b.OnGround ? -99999 : b.AltFt); break;
                case SbxCol.Speed: r = a.GsKt.CompareTo(b.GsKt); break;
                case SbxCol.Plan:
                    r = Text(a.Dep, b.Dep);
                    if (r == 0)
                        r = Text(a.Arr, b.Arr);
                    break;
            }
            if (r == 0) // always one order
                r = Text(a.Callsign, b.Callsign);
            if (r == 0)
                r = a.Session.CompareTo(b.Session);
            return Down ? -r : r;
        }

        private static int Text(string a, string b)
        {
            return string.Compare(a, b, StringComparison.OrdinalIgnoreCase);
        }

        public OaSbxAircraft At(int row)
        {
            return row >= 0 && row < Rows.Length ? Rows[row].Of : null;
        }

        public int Find(ulong id) // -1: it is not there
        {
            return id == 0 ? -1 : Array.FindIndex(Rows, r => r.Of.Session == id);
        }

        // The next row from `from` on, around the end, whose callsign begins with that; -1: none.
        public int Type(int from, string begins)
        {
            for (int i = 0; i < Rows.Length; i++)
            {
                int k = (Math.Max(0, from) + i) % Rows.Length;
                if (Rows[k].Of.Callsign.StartsWith(begins, StringComparison.OrdinalIgnoreCase))
                    return k;
            }
            return -1;
        }
    }

    // ---- files ----

    internal static class SbxFiles
    {
        public const int NameMax = OaNative.OA_SBX_NAME_MAX;

        private static readonly KeyValuePair<string, OaSbxKind>[] known =
        {
            new KeyValuePair<string, OaSbxKind>(".airport.json", OaSbxKind.Airport),
            new KeyValuePair<string, OaSbxKind>(".scenario.json", OaSbxKind.Scenario),
            new KeyValuePair<string, OaSbxKind>(".apt", OaSbxKind.Airport),
            new KeyValuePair<string, OaSbxKind>(".air", OaSbxKind.Scenario),
            new KeyValuePair<string, OaSbxKind>(".json", 0),
        };

        // What a file on this computer is called in the server's library, by its path: its name without the
        // folder and the extension, with nothing in it that a name there cannot have; "": nothing is left.
        // kind: as the extension says, or 0.
        public static string LibraryName(string path, out OaSbxKind kind)
        {
            string p = path.Substring(path.LastIndexOfAny(new[] { '/', '\\', ':' }) + 1);
            kind = 0;
            foreach (var x in known)
                if (p.EndsWith(x.Key, StringComparison.OrdinalIgnoreCase))
                {
                    p = p.Substring(0, p.Length - x.Key.Length);
                    kind = x.Value;
                    break;
                }
            var b = new StringBuilder();
            foreach (char c in p)
            {
                if (b.Length == NameMax)
                    break;
                if (char.IsLowSurrogate(c))
                    continue; // the rest of a character
                bool plain = c >= '0' && c <= '9' || c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || "_-().".IndexOf(c) >= 0;
                char d = plain ? c : c == ' ' || c == '\t' ? ' ' : '_';
                if (b.Length > 0 || d != ' ' && d != '.')
                    b.Append(d);
            }
            return b.ToString().TrimEnd(' ', '.');
        }

        // That name, or one with a number after it when the library has the name and the file there belongs
        // to someone else. replaces: it is there and will be replaced.
        public static string FreeName(string name, OaSbxKind kind, OaSbxFile[] library, out bool replaces)
        {
            string n = name;
            for (int k = 2; ; k++)
            {
                var have = library.FirstOrDefault(f => f.Kind == kind && string.Equals(f.Name, n, StringComparison.OrdinalIgnoreCase));
                replaces = have != null && have.Mine;
                if (have == null || have.Mine || k == 100) // the server says what it thinks of it
                    return n;
                string end = " (" + k + ")";
                n = name.Substring(0, Math.Min(name.Length, NameMax - end.Length)) + end;
            }
        }

        // The name on disk of a file that was fetched: with openfsd's extension, unless it has it.
        public static string DiskName(string name, OaSbxKind kind)
        {
            string ext = kind == OaSbxKind.Airport ? ".airport.json" : ".scenario.json";
            return name.EndsWith(ext, StringComparison.OrdinalIgnoreCase) ? name : name + ext;
        }

        // As in `rm airport NAME`.
        public static string KindWord(OaSbxKind kind)
        {
            return kind == OaSbxKind.Airport ? "airport" : kind == OaSbxKind.Scenario ? "scenario" : "saved";
        }

        // "Sending EIDW, 320 of 1024 KB"
        public static string Progress(bool up, string name, OaSbxProgress p)
        {
            if (p.State == OaSbxEnd.Done)
                return up ? Text.SweatboxFileStored(name) : Text.SweatboxFileFetched(name);
            if (p.State != OaSbxEnd.Running)
                return up ? Text.SweatboxFileNotStored(name) : Text.SweatboxFileNotArrived(name);
            if (up && p.All > 0 && p.Done >= p.All)
                return Text.SweatboxFileChecked(name);
            if (p.All == 0 || p.Done >= p.All)
                return up ? Text.SweatboxFileSending(name) : Text.SweatboxFileFetching(name);
            long done = p.Done / 1024, all = ((long)p.All + 1023) / 1024;
            return up ? Text.SweatboxFileSendingPart(name, done, all) : Text.SweatboxFileFetchingPart(name, done, all);
        }
    }

    // ---- the conversation ----

    internal static class SbxLine
    {
        public const int Max = OaNative.OA_SBX_LINE_MAX; // bytes

        // One line of it, "" when there is nothing to show. at: the user's clock.
        public static string Text(OaSbxLine l, TimeSpan at)
        {
            if (l.Kind == OaSbxLineKind.Ok && l.Text.Length == 0)
                return "";
            string s = at.Hours.ToString("00", CultureInfo.InvariantCulture) + ":" + at.Minutes.ToString("00", CultureInfo.InvariantCulture) + "  ";
            switch (l.Kind)
            {
                case OaSbxLineKind.Sent: return s + "> " + (l.Callsign.Length > 0 ? l.Callsign + ", " : "") + l.Text;
                case OaSbxLineKind.Error: return s + "    " + Openfsd.Adapters.Text.SweatboxError(l.Text);
                case OaSbxLineKind.Text:
                case OaSbxLineKind.Ok: return s + "    " + l.Text;
                default: return s + (l.Callsign.Length > 0 ? l.Callsign + ": " : "") + l.Text;
            }
        }

        private static string Word(string line, ref int p)
        {
            while (p < line.Length && line[p] == ' ')
                p++;
            int from = p;
            while (p < line.Length && line[p] != ' ' && line[p] != ';')
                p++;
            return line.Substring(from, p - from);
        }

        // "on course", "resume own navigation", "cleared as filed": what is said in several words, by the first two.
        // The server decides what it is; here only whether the aircraft that is chosen goes with it.
        private static readonly string[][] Two =
        {
            new[] { "on", "course" }, new[] { "continue", "on" }, new[] { "as", "filed" }, new[] { "cleared", "as" },
            new[] { "flight", "planned" }, new[] { "resume", "own", "nav", "navigation", "flight", "flightplan" },
        };

        private static bool Said(string w, string next)
        {
            var two = Two.FirstOrDefault(x => string.Equals(x[0], w, StringComparison.OrdinalIgnoreCase));
            return two != null && two.Skip(1).Contains(next, StringComparer.OrdinalIgnoreCase);
        }

        // Is this line for an aircraft, so that the one that is chosen has to go with it? Not when it names
        // one, or says nothing that is.
        public static bool ForAircraft(OaSbxCommand[] all, string line)
        {
            int p = 0;
            string w = Word(line, ref p);
            if (w.IndexOf(',') >= 0)
                return false;
            if (string.Equals(w, "in", StringComparison.OrdinalIgnoreCase)) // in 30 cto
            {
                Word(line, ref p);
                w = Word(line, ref p);
            }
            if (w.Length == 0)
                return false;
            if (Said(w, Word(line, ref p)))
                return true;
            var c = all.FirstOrDefault(x => (x.Name + " " + x.Aliases).Split(' ').Contains(w, StringComparer.OrdinalIgnoreCase));
            return c != null && (c.Flags & OaNative.OA_SBX_C_AIRCRAFT) != 0;
        }

        // A completion put into the line, and where the cursor is then; null: it does not fit.
        public static string Complete(string line, ref int cursor, OaSbxCompletion c)
        {
            if (cursor > line.Length || c.At > cursor)
                return null;
            string s = line.Substring(0, c.At) + c.Text + line.Substring(cursor);
            if (Encoding.UTF8.GetByteCount(s) > Max)
                return null;
            cursor = c.At + c.Text.Length;
            return s;
        }
    }

    // What was sent before, for the arrow keys.
    internal sealed class SbxHistory
    {
        public const int Max = 50;
        public readonly List<string> Lines = new List<string>(); // oldest first
        private int at;                // Lines.Count: the line being written
        private string draft = "";     // what was there before the first step back

        public void Add(string line)
        {
            if (line.Length > 0 && (Lines.Count == 0 || Lines[Lines.Count - 1] != line))
                Lines.Add(line);
            if (Lines.Count > Max)
                Lines.RemoveAt(0);
            at = Lines.Count;
            draft = "";
        }

        // step -1: older, 1: newer. now: what is in the field. null: nothing there.
        public string Step(int step, string now)
        {
            if (step < 0 ? at == 0 : at == Lines.Count)
                return null;
            if (at == Lines.Count)
                draft = now;
            at += step < 0 ? -1 : 1;
            return at < Lines.Count ? Lines[at] : draft;
        }
    }

    // ---- its place ----

    internal sealed class SbxPlace
    {
        public int X, Y, W, H;         // of the whole window when it is not maximized; W 0: wherever Windows puts it
        public int Dpi = 96;           // that this was at
        public bool Maximized, OnTop;
        public int Col;
        public bool Down;
        public int[] Width = (int[])SbxTable.Width.Clone(); // of the columns, at 96 dpi

        private const int Numbers = 9 + (int)SbxCol.Count;

        // The file's text; the default when that is not one.
        public static SbxPlace Read(string text)
        {
            var w = (text ?? "").TrimEnd('\r', '\n').Split(' ');
            var v = new int[Numbers];
            if (w.Length != Numbers + 1 || w[0] != "v1")
                return new SbxPlace();
            for (int i = 0; i < Numbers; i++)
                if (!int.TryParse(w[i + 1], NumberStyles.AllowLeadingSign, CultureInfo.InvariantCulture, out v[i]) || v[i] < -100000 || v[i] > 100000)
                    return new SbxPlace();
            if (v[2] < 100 || v[2] > 20000 || v[3] < 100 || v[3] > 20000 || v[4] < 96 || v[4] > 960 || v[7] < 0 || v[7] >= (int)SbxCol.Count ||
                v.Skip(9).Any(x => x < 0 || x > 2000))
                return new SbxPlace();
            return new SbxPlace
            {
                X = v[0], Y = v[1], W = v[2], H = v[3], Dpi = v[4], Maximized = v[5] != 0, OnTop = v[6] != 0, Col = v[7], Down = v[8] != 0,
                Width = v.Skip(9).ToArray(),
            };
        }

        public override string ToString()
        {
            var v = new[] { X, Y, W, H, Dpi, Maximized ? 1 : 0, OnTop ? 1 : 0, Col, Down ? 1 : 0 }.Concat(Width);
            return "v1 " + string.Join(" ", v.Select(x => x.ToString(CultureInfo.InvariantCulture)).ToArray()) + "\n";
        }

        // Into the work area of a monitor: moved, and made smaller if it has to be.
        public void Fit(int left, int top, int right, int bottom)
        {
            W = Math.Min(W, right - left);
            H = Math.Min(H, bottom - top);
            X = Math.Max(left, Math.Min(X, right - W));
            Y = Math.Max(top, Math.Min(Y, bottom - H));
        }
    }
}
