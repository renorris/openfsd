// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The sweatbox's window without the window (SweatboxView.cs), with the checks of tests/unit/test_adapter_window.c.
using System;
using System.Linq;

namespace Openfsd.Adapters.Tests
{
    public static class SweatboxViewTests
    {
        // ---- where things are ----

        private static bool Apart(SbxBox a, SbxBox b)
        {
            return a.X + a.W <= b.X || b.X + b.W <= a.X || a.Y + a.H <= b.Y || b.Y + b.H <= a.Y;
        }

        private static void One(SbxLayout s)
        {
            var b = s.Boxes();
            for (int i = 0; i < b.Length; i++)
            {
                if (!b[i].Shown)
                    continue;
                string at = (SbxPart)i + " in " + s.W + "x" + s.H + ", dpi " + s.Dpi;
                Assert.True(b[i].W >= 16 * s.Dpi / 96 && b[i].H >= s.TextH, "room for " + at);
                Assert.True(b[i].X >= 0 && b[i].Y >= 0 && b[i].X + b[i].W <= s.W && b[i].Y + b[i].H <= s.H, "inside: " + at);
                for (int k = 0; k < i; k++)
                    Assert.True(!b[k].Shown || Apart(b[i], b[k]), "apart from " + (SbxPart)k + ": " + at);
            }
            Assert.True(b[(int)SbxPart.List].H >= 4 * s.TextH && b[(int)SbxPart.Log].H >= 2 * s.TextH, "the lists are high enough");
            Assert.True(b[(int)SbxPart.FileText].Shown == (s.File != 0) && b[(int)SbxPart.FileBar].Shown == (s.File == 1) && b[(int)SbxPart.Action].Shown == s.ActionW.Length > 0, "what is there");
        }

        public static void EverythingHasItsPlaceAtEverySize()
        {
            int[] dpis = { 96, 120, 144, 168, 192, 288 }, texts = { 15, 20, 24, 27, 32, 45 };
            for (int i = 0; i < dpis.Length; i++)
            {
                int w, h;
                SbxLayout.Smallest(dpis[i], texts[i], out w, out h);
                Assert.True(i > 0 || w <= 760 && h <= 560, "fits a small screen");
                for (int extra = 0; extra < 1500; extra += 130)
                    for (int n = 0; n <= SbxLayout.Actions; n += 4)
                        One(new SbxLayout
                        {
                            W = w + extra, H = h + extra / 2, Dpi = dpis[i], TextH = texts[i], File = extra / 130 % 3,
                            ActionW = Enumerable.Range(0, n).Select(k => (40 + 9 * k) * dpis[i] / 96).ToArray(),
                        });
            }
        }

        public static void WhatComesAndGoesMovesNothingElse()
        {
            var a = new SbxLayout { W = 800, H = 600, TextH = 15 }.Boxes();
            var b = new SbxLayout { W = 800, H = 600, TextH = 15, File = 1, ActionW = Enumerable.Repeat(60, SbxLayout.Actions).ToArray() }.Boxes();
            for (int i = 0; i < a.Length; i++)
                Assert.True(!a[i].Shown || i == (int)SbxPart.Clock || a[i].Equals(b[i]), "stays: " + (SbxPart)i);
        }

        // tests/unit/test_adapter_window.c has the same numbers: a change of one window alone shows.
        public static void TheSameAsTheNativeWindow()
        {
            int w, h;
            SbxLayout.Smallest(96, 15, out w, out h);
            Assert.Equal("724x482", w + "x" + h);
            var b = new SbxLayout { W = 800, H = 600, TextH = 15, File = 1, ActionW = new[] { 60, 700, 30 } }.Boxes();
            Func<SbxPart, string> at = p => string.Join(",", b[(int)p].X, b[(int)p].Y, b[(int)p].W, b[(int)p].H);
            Assert.Equal("712,8,80,25 64,39,309,25 268,70,62,25 200,101,62,25 766,70,26,25 609,137,115,15 " +
                "8,163,784,172 8,341,784,15 8,390,718,25 732,390,48,25 8,421,784,119 98,546,626,25", string.Join(" ", new[] { SbxPart.Switch, SbxPart.Session, SbxPart.Close, SbxPart.Skip, SbxPart.ScenarioMore,
                SbxPart.FileBar, SbxPart.List, SbxPart.Chosen, SbxPart.Action + 1, SbxPart.Action + 2, SbxPart.Log, SbxPart.Line }.Select(at)));
        }

        // ---- what can be done ----

        private static bool Can(SbxState s, SbxPart p)
        {
            return s.Can[(int)p];
        }

        public static void WhatItSaysAndWhatCanBePressed()
        {
            var st = new OaSbxStatus();
            var o = new SbxState(st, null, 0);
            Assert.Equal(Text.SweatboxStateNotConnected, o.Status);
            Assert.True(!Can(o, SbxPart.Switch) && !Can(o, SbxPart.Line) && !Can(o, SbxPart.AirportUpload) && Can(o, SbxPart.OnTop) && o.Button == "", "offline");
            st.State = OaSbxState.Unsupported;
            st.MayAdmin = true;
            o = new SbxState(st, null, 0);
            Assert.True(o.Status == Text.SweatboxStateNone && !Can(o, SbxPart.Switch), "none there");
            st.State = OaSbxState.Off;
            st.MayAdmin = false;
            o = new SbxState(st, null, 0);
            Assert.Equal(Text.SweatboxStateOff, o.Status);
            Assert.True(!Can(o, SbxPart.Switch), "not for everyone");
            st.MayAdmin = true;
            o = new SbxState(st, null, 0);
            Assert.True(o.Button == Text.SweatboxStateTurnOn && Can(o, SbxPart.Switch) && !Can(o, SbxPart.New), "off");
            st.State = OaSbxState.Forbidden;
            st.Enabled = true;
            st.MinRating = 8;
            o = new SbxState(st, null, 0);
            Assert.Equal(Text.SweatboxStateNeedsRating("I1"), o.Status);
            Assert.Equal(Text.SweatboxStateTurnOff, o.Button);
            st.Forced = true;
            o = new SbxState(st, null, 0);
            Assert.True(!Can(o, SbxPart.Switch) && o.Button == "", "set by the server's settings");
            st.State = OaSbxState.Ready;
            st.MaxSessions = st.Sessions = 2;
            o = new SbxState(st, null, 2);
            Assert.True(Can(o, SbxPart.Join) && !Can(o, SbxPart.New) && !Can(o, SbxPart.Leave) && !Can(o, SbxPart.Pause) && Can(o, SbxPart.Line), "none joined");
            Assert.True(!Can(o, SbxPart.AirportLoad) && !Can(o, SbxPart.ScenarioLoad), "they would open a third one");
            st.Sessions = 1;
            o = new SbxState(st, null, 2);
            Assert.True(Can(o, SbxPart.New) && Can(o, SbxPart.AirportLoad) && Can(o, SbxPart.ScenarioLoad), "a file opens a session");
            st.Sessions = 2;
            var s = new OaSbxSession { Id = 2, Paused = true, ElapsedS = 3723, Aircraft = 5, Waiting = 2, NextS = 65, FreqKhz = 199997 };
            o = new SbxState(st, s, 2);
            Assert.Equal(Text.SweatboxPaused("1:02:03") + "  \u00b7  199.997  \u00b7  " + Text.SweatboxAircraft(5, 5) + ", " + Text.SweatboxToCome(2, 2, "1:05"), o.Clock);
            Assert.True(!Can(o, SbxPart.Join) && Can(o, SbxPart.Leave) && o.Joined && o.Paused && !o.Steer, "a guest");
            Assert.True(!Can(o, SbxPart.Pause) && !Can(o, SbxPart.Close) && !Can(o, SbxPart.Action) && !Can(o, SbxPart.AirportLoad) && !Can(o, SbxPart.ScenarioLoad) && !Can(o, SbxPart.SavedLoad),
                "a guest looks on");
            s.Mine = true;
            o = new SbxState(st, s, 1);
            Assert.True(Can(o, SbxPart.Join) && Can(o, SbxPart.Pause) && Can(o, SbxPart.Close) && Can(o, SbxPart.ActionLast) && Can(o, SbxPart.AirportLoad), "one's own");
            Assert.True(!Can(o, SbxPart.Back) && Can(o, SbxPart.ScenarioLoad), "at the start, without an airport");
            s.Icao = "EIDW";
            s.RewindS = 5;
            o = new SbxState(st, s, 1);
            Assert.True(Can(o, SbxPart.Back) && Can(o, SbxPart.ScenarioLoad), "later");
            Assert.Equal("2  " + Text.SweatboxNoName + ", EIDW, " + Text.SweatboxAircraft(5, 5), SbxState.SessionText(s));
            s.Name = "Evening class";
            s.Owner = "EIDW_I";
            Assert.Equal("2  Evening class, EIDW, EIDW_I, " + Text.SweatboxAircraft(5, 5), SbxState.SessionText(s));
            Assert.Equal("0:59", SbxState.ClockText(59));
        }

        // ---- the list of aircraft ----

        private static OaSbxAircraft Plane(ulong id, string cs, int st, int alt = 0)
        {
            return new OaSbxAircraft { Session = id, Callsign = cs, St = st, AltFt = alt, OnGround = alt == 0, Status = "Taxiing" };
        }

        private static string Order(SbxTable t)
        {
            return string.Join(",", t.Rows.Select(r => r.Of.Session)) + (t.Changed.Any(c => c) ? " new " + string.Join(",", t.Changed.Select(c => c ? 1 : 0)) : "");
        }

        public static void TheAircraft()
        {
            var t = new SbxTable();
            t.Set(new OaSbxAircraft[0]);
            Assert.True(t.Rows.Length == 0 && t.At(0) == null && t.Type(0, "A") == -1, "none");
            Func<OaSbxAircraft[]> all = () => new[] { Plane(11, "BAW2", 14, 1200), Plane(12, "ein1", 2), Plane(13, "RYR3", 1) };
            var ac = all();
            ac[0].VsFpm = -700;
            ac[0].GsKt = 140;
            ac[0].Dep = "EGLL";
            ac[0].Arr = "EIDW";
            t.Set(ac);
            Assert.Equal("11,12,13 new 1,1,1", Order(t));
            Assert.Equal("BAW2||Taxiing||1200 \u2193|140|EGLL \u2013 EIDW", string.Join("|", t.Rows[0].Cell));
            Assert.Equal("ein1||Taxiing||||", string.Join("|", t.Rows[1].Cell));
            var next = all(); // other objects with the same in them
            next[0].VsFpm = -900;
            next[0].GsKt = 140;
            next[0].Dep = "EGLL";
            next[0].Arr = "EIDW";
            next[2].Lat = 1; // not shown
            t.Set(next);
            Assert.Equal("11,12,13", Order(t));
            next[1].GsKt = 12;
            t.Set(next);
            Assert.Equal("11,12,13 new 0,1,0", Order(t));

            t.Chosen = 12;
            t.SortBy((int)SbxCol.Status);
            Assert.Equal("13,12,11 new 1,0,1", Order(t));
            t.SortBy((int)SbxCol.Status);
            Assert.True(t.Down && t.Rows[0].Of.Session == 11 && t.Find(t.Chosen) == 1, "the other way round");
            t.SortBy((int)SbxCol.Alt);
            Assert.True(!t.Down && t.Rows[2].Of.Session == 11, "by altitude");
            t.SortBy((int)SbxCol.Count);
            t.SortBy(-1);
            t.SortBy((int)SbxCol.Callsign);
            Assert.True(Order(t).StartsWith("11,12,13", StringComparison.Ordinal) && !t.Down, "capitals or not");

            t.Set(next.Concat(new[] { Plane(14, "AAL9", 1) }).ToArray());
            Assert.True(t.Rows[0].Of.Session == 14 && t.Chosen == 12 && t.Find(12) == 2, "the chosen one stays so");
            Assert.True(t.Type(0, "e") == 2 && t.Type(3, "EIN") == 2 && t.Type(9, "a") == 0 && t.Type(0, "X") == -1, "typing a callsign");
            t.Set(next.Take(1).ToArray());
            Assert.True(t.Chosen == 0 && t.Rows.Length == 1 && t.Find(0) == -1, "while it is there");
        }

        // ---- files ----

        public static void WhatAFileIsCalledOnTheServer()
        {
            foreach (var x in new[]
            {
                "C:\\Users\\x\\EIDW.airport.json|EIDW|Airport", "EIDW.APT|EIDW|Airport", "/home/x/Morning rush (2).Scenario.JSON|Morning rush (2)|Scenario",
                "\\\\server\\share\\a.b.air|a.b|Scenario", "D:thing.json|thing|0", "notes.txt|notes.txt|0", " .hidden .apt|hidden|Airport",
                "Z\u00fcrich & co.air|Z_rich _ co|Scenario", "\ud83d\udeec.apt|_|Airport", "C:\\x\\.apt||Airport", "||0",
                new string('a', 190) + ".air|" + new string('a', 48) + "|Scenario",
            })
            {
                var w = x.Split('|');
                OaSbxKind kind;
                Assert.Equal(w[1] + "|" + w[2], SbxFiles.LibraryName(w[0], out kind) + "|" + kind);
            }
        }

        public static void SomebodyElsesFileIsNotReplaced()
        {
            string longest = new string('a', 48);
            var f = new[] { "eidw", "EIDW (2)", longest }.Select(n => new OaSbxFile { Kind = OaSbxKind.Airport, Name = n }).ToArray();
            bool replaces;
            Assert.Equal("EIDW False", SbxFiles.FreeName("EIDW", OaSbxKind.Scenario, f, out replaces) + " " + replaces);
            Assert.Equal("EIDW (3) False", SbxFiles.FreeName("EIDW", OaSbxKind.Airport, f, out replaces) + " " + replaces);
            Assert.Equal(new string('a', 44) + " (2)", SbxFiles.FreeName(longest, OaSbxKind.Airport, f, out replaces));
            f[0].Mine = true;
            Assert.Equal("EIDW True", SbxFiles.FreeName("EIDW", OaSbxKind.Airport, f, out replaces) + " " + replaces);
        }

        public static void AFileOnDiskAndOnItsWay()
        {
            Assert.Equal("EIDW.airport.json", SbxFiles.DiskName("EIDW", OaSbxKind.Airport));
            Assert.Equal("a.Scenario.json", SbxFiles.DiskName("a.Scenario.json", OaSbxKind.Scenario));
            Assert.Equal("airport scenario saved", string.Join(" ", new[] { OaSbxKind.Airport, OaSbxKind.Scenario, OaSbxKind.Saved }.Select(SbxFiles.KindWord)));
            var p = new OaSbxProgress { State = OaSbxEnd.Running, All = 1024 * 1024, Done = 2048 };
            Assert.Equal(Text.SweatboxFileSendingPart("EIDW", 2, 1024), SbxFiles.Progress(true, "EIDW", p));
            p.Done = p.All;
            Assert.Equal(Text.SweatboxFileChecked("EIDW"), SbxFiles.Progress(true, "EIDW", p));
            p.All = 0;
            Assert.Equal(Text.SweatboxFileFetching("EIDW"), SbxFiles.Progress(false, "EIDW", p));
            p.State = OaSbxEnd.Refused;
            Assert.Equal(Text.SweatboxFileNotStored("EIDW"), SbxFiles.Progress(true, "EIDW", p));
            p.State = OaSbxEnd.Done;
            Assert.Equal(Text.SweatboxFileFetched("EIDW"), SbxFiles.Progress(false, "EIDW", p));
        }

        // ---- the conversation ----

        private static string Shown(OaSbxLineKind kind, string cs, string text)
        {
            return SbxLine.Text(new OaSbxLine { Kind = kind, Callsign = cs, Text = text }, new TimeSpan(3, 13, 5, 59));
        }

        public static void TheConversation()
        {
            Assert.Equal("13:05  > EIN123, cto", Shown(OaSbxLineKind.Sent, "EIN123", "cto"));
            Assert.Equal("13:05  > who", Shown(OaSbxLineKind.Sent, "", "who"));
            Assert.Equal("", Shown(OaSbxLineKind.Ok, "EIN123", ""));
            Assert.Equal("13:05      Stored.", Shown(OaSbxLineKind.Ok, "", "Stored."));
            Assert.Equal("13:05      " + Text.SweatboxError("No."), Shown(OaSbxLineKind.Error, "", "No."));
            Assert.Equal("13:05  EIN123: Holding short of 28L", Shown(OaSbxLineKind.Report, "EIN123", "Holding short of 28L"));
            Assert.Equal("13:05  100% {0}", Shown(OaSbxLineKind.Notice, "", "100% {0}"));
        }

        public static void LinesThatWereSentBefore()
        {
            var h = new SbxHistory();
            Assert.True(h.Step(-1, "x") == null && h.Step(1, "x") == null, "none");
            foreach (string s in new[] { "one", "two", "two", "" })
                h.Add(s);
            Assert.Equal("one,two", string.Join(",", h.Lines));
            Assert.Equal("two one - two dra -", string.Join(" ", h.Step(-1, "dra"), h.Step(-1, "two"), h.Step(-1, "one") ?? "-", h.Step(1, "one"),
                h.Step(1, "two"), h.Step(1, "dra") ?? "-"));
            for (int i = 0; i < 2 * SbxHistory.Max; i++)
                h.Add(i.ToString());
            Assert.True(h.Lines.Count == SbxHistory.Max && h.Lines[0] == "50", "not without end");
        }

        public static void LinesForTheAircraftThatIsChosen()
        {
            Func<string, string, int, OaSbxCommand> c = (n, a, f) => new OaSbxCommand { Name = n, Aliases = a, Flags = f };
            var all = new[] { c("cto", "", 1), c("ph", "pos hold", 1), c("p", "pause", 0), c("open", "", 2), c("in", "", 0) };
            foreach (string s in new[] { "cto", " CTO 120", "pos", "in 30 cto", "hold; p", "In  5  ph", "on course", "Resume own navigation", "in 5 as filed" })
                Assert.True(SbxLine.ForAircraft(all, s), s);
            foreach (string s in new[] { "p", "open hold", "", " ", "EIN123, cto", "nonsense", "in 30 p", "in 30", "in", "resume exam", "on" })
                Assert.True(!SbxLine.ForAircraft(all, s), "not: " + s);
        }

        public static void ACompletionGoesIntoTheLine()
        {
            var c = new OaSbxCompletion { At = 8, Text = "taxi " };
            int at = 10;
            Assert.Equal("EIN123, taxi ", SbxLine.Complete("EIN123, ta", ref at, c));
            Assert.Equal(13, at);
            c.At = 0;
            at = 1;
            Assert.Equal("taxi ; hold", SbxLine.Complete("t; hold", ref at, c));
            Assert.Equal(5, at);
            at = 1;
            Assert.Equal(null, SbxLine.Complete("t" + new string('x', SbxLine.Max - 3), ref at, c));
            at = 2;
            Assert.Equal(null, SbxLine.Complete("t", ref at, c));
            c.At = 3;
            at = 1;
            Assert.Equal(null, SbxLine.Complete("tax", ref at, c));
        }

        // ---- its place ----

        public static void ItRemembersItsPlace()
        {
            var p = new SbxPlace { X = -1200, Y = 40, W = 900, H = 700, Dpi = 144, OnTop = true, Col = (int)SbxCol.Todo, Down = true };
            p.Width[0] = 99;
            string t = p.ToString();
            Assert.Equal("v1 -1200 40 900 700 144 0 1 3 1 99 52 180 180 66 50 84\n", t); // as adapters/native writes it
            Assert.Equal(t, SbxPlace.Read(t).ToString());
            Assert.Equal(t, SbxPlace.Read(t.TrimEnd() + "\r\n").ToString());
            Assert.Equal(76, SbxTable.Width[0]);
            foreach (string bad in new[]
            {
                null, "", "v1", "v2 1 1 800 600 96 0 0 0 0 1 1 1 1 1 1 1", "v1 1 1 800 600 96 0 0 0 0 1 1 1 1 1 1", "v1 1 1 0 600 96 0 0 0 0 1 1 1 1 1 1 1",
                "v1 1 1 800 600 9 0 0 0 0 1 1 1 1 1 1 1", "v1 1 1 800 600 96 0 0 7 0 1 1 1 1 1 1 1", "v1 1 1 800 600 96 0 0 0 0 1 1 1 1 1 1 -1",
                "v1 1 1 800 99999999999 96 0 0 0 0 1 1 1 1 1 1 1",
            })
                Assert.True(SbxPlace.Read(bad).W == 0 && SbxPlace.Read(bad).Dpi == 96, "not a place: " + bad);
            p.Fit(0, 0, 1920, 1040);
            Assert.Equal("0 40 900 700", string.Join(" ", p.X, p.Y, p.W, p.H));
            p.X = 1800;
            p.Y = 900;
            p.Fit(0, 0, 1920, 1040);
            Assert.Equal("1020 340 900 700", string.Join(" ", p.X, p.Y, p.W, p.H));
            p.Fit(100, 20, 800, 600);
            Assert.Equal("100 20 700 580", string.Join(" ", p.X, p.Y, p.W, p.H));
        }
    }
}
