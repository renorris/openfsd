// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

using System;
using System.Drawing;
using System.IO;
using System.Linq;
using System.Reflection;
using HarmonyLib;

namespace Openfsd.Adapters.Tests
{
    public static class OptionTests
    {
        private static LaunchOptions P(string line)
        {
            return LaunchOptions.Parse(line.Split(new[] { ' ' }, StringSplitOptions.RemoveEmptyEntries));
        }

        public static void Contract()
        {
            var o = P("--headless --no-dialogs --join openfsd://h:6810#k --state s --p2p group --p2p-group G --cid 7 --name Ann --client c --network Net --hold 5 --password-stdin -- -x --join");
            Assert.True(o.Headless && o.NoDialogs && o.PasswordStdin && !o.Start, "flags");
            Assert.Equal("openfsd://h:6810#k G Ann Net", string.Join(" ", o.JoinLink, o.P2PGroup, o.RealName, o.Network));
            Assert.Equal(7u, o.Cid);
            Assert.Equal(OaNative.OA_P2P_GROUP, o.P2P);
            Assert.Equal(5, o.HoldSeconds);
            Assert.Equal(Path.GetFullPath("s"), o.StateDir);
            Assert.Equal(Path.GetFullPath("c"), o.ClientDir);
            Assert.Equal("-x --join", string.Join(" ", o.ClientArguments));
        }

        public static void Refusals()
        {
            foreach (var bad in new[] { "--nope", "--join", "--cid 0", "--cid x", "--cid 4294967295", "--p2p all", "--hold -1", "--headless",
                "--headless --join openfsd://h#k", "--headless --cid 5", "--test-module x.dll" })
                Assert.Throws<ArgumentException>(() => P(bad));
        }

        public static void NetworkName()
        {
            Assert.Equal("play.example.org", P("--join openfsd://play.example.org:6810#key").NetworkName);
            Assert.Equal("play.example.org", P("--join openfsd://play.example.org#key").NetworkName);
            Assert.Equal("[::1]", P("--join openfsd://[::1]:6810#key").NetworkName);
            Assert.Equal("My", P("--join openfsd://h:1#k --network My").NetworkName);
            Assert.Equal("openfsd", P("").NetworkName);
        }
    }

    public static class TextTests
    {
        public static void Clean()
        {
            Assert.Equal("a b c", NetText.Clean("  a\r\n\tb \u0007 c  ", 20));
            Assert.Equal("ab", NetText.Clean("a\u202e\u200bb", 20), "formatting characters");
            Assert.Equal("", NetText.Clean(null, 5));
            Assert.Equal("Dublin Tést", NetText.Clean("Dublin Tést", 11));
            Assert.Equal("Dublin T…", NetText.Clean("Dublin Test", 9));
            Assert.Equal("\U0001F6EB", NetText.Clean("\U0001F6EB", 2));
            Assert.Equal("a…", NetText.Clean("a\U0001F6EB\U0001F6EB", 3));
            Assert.Equal("ab", NetText.Clean("a\ud83db", 9), "half a character");
            for (int max = 1; max < 12; max++)
                Assert.True(NetText.Clean("a\U0001F6EB b \U0001F6EB\U0001F6EBcdefg", max).Length <= max, "at most " + max);
        }

        public static void Account()
        {
            var o = new LaunchOptions { Network = "Dublin\nNet", RealName = "Ann Example", Cid = 1234 };
            Assert.Equal("Dublin Net · Ann Example (1234)", NetText.Account(o));
            o.RealName = null;
            Assert.Equal("Dublin Net · CID 1234", NetText.Account(o));
            o.Network = new string('x', 500);
            Assert.True(NetText.Account(o).Length < 80, "short");
        }

        public static void Offline()
        {
            Func<int, int, string, string> f = (code, error, text) => NetText.Offline(new OaEvent { Code = code, Error = error, Text = text }, "Net");
            Assert.Equal("Disconnected from Net.", f(OaOffline.Requested, 0, "x"));
            Assert.True(f(OaOffline.Refused, 6, "").Contains("does not know this CID and password"), "password");
            Assert.Equal("Net refused the login: odd reason", f(OaOffline.Refused, 99, "odd\nreason"));
            Assert.Equal("You were removed from Net: be nice", f(OaOffline.Killed, 0, "be nice"));
            Assert.True(f(OaOffline.Unreachable, 0, "timeout").StartsWith("Could not reach Net."), "unreachable");
            for (int code = 0; code <= 5; code++)
                for (int error = 0; error <= 42; error++)
                    Assert.True(f(code, error, null).EndsWith("."), "a sentence for " + code + "/" + error);
        }
    }

    public static class StatusTests
    {
        public static void Json()
        {
            var s = AdapterStatus.From(new OaStatus { State = OaState.Reconnecting, Callsign = "VPT123", MessagesIn = 1, StatesOut = 2, Peers = 3, Resumes = 4 });
            s.Error = "a \"b\" \\ \n";
            string j = s.ToJson();
            foreach (var part in new[] { "\"client_connected\":true", "\"online\":false", "\"reconnecting\":true", "\"callsign\":\"VPT123\"", "\"stopped\":false",
                "\"error\":\"a \\\"b\\\" \\\\ \\u000a\"", "\"lines_in\":1", "\"positions_out\":2", "\"peers\":3", "\"resumes\":4" })
                Assert.True(j.Contains(part), part + " in " + j);
        }

        public static void WritesWhole()
        {
            string dir = Path.Combine(Path.GetTempPath(), "openfsd-adapter-test-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(dir);
            try
            {
                string f = Path.Combine(dir, "status.json");
                for (int i = 0; i < 3; i++)
                {
                    new AdapterStatus { Stopped = i == 2 }.Write(dir);
                    Assert.True(File.ReadAllText(f).EndsWith("}"), "whole");
                }
                Assert.True(File.ReadAllText(f).Contains("\"stopped\":true"), "the last one");
                Assert.Equal(1, Directory.GetFiles(dir).Length, "no temporary file left");
            }
            finally
            {
                Directory.Delete(dir, true);
            }
        }
    }

    public static class UiLayoutTests
    {
        private static Rectangle R(int x, int y, int w = 50, int h = 20)
        {
            return new Rectangle(x, y, w, h);
        }

        private static string Rows(Rectangle[] kept, params Rectangle[] gone)
        {
            int closed;
            return string.Join(" ", UiLayout.CloseRows(kept, gone, out closed)) + " / " + closed;
        }

        public static void RowsClose()
        {
            var kept = new[] { R(10, 10), R(10, 90), R(10, 130) };
            Assert.Equal("0 40 40 / 40", Rows(kept, R(10, 50)), "one row, with the space below it");
            Assert.Equal("0 40 40 / 40", Rows(kept, R(10, 50), R(70, 50)), "two in a row");
            Assert.Equal("0 0 0 / 0", Rows(new[] { R(10, 10), R(70, 50), R(10, 90) }, R(10, 50)), "something is left in the row");
            Assert.Equal("0 0 / 30", Rows(new[] { R(10, 10), R(10, 50) }, R(10, 80)), "the last row: back to the one before");
        }

        public static void NeighboursCloseTogether()
        {
            // a label above its field, twice; both pairs go
            var kept = new[] { R(10, 0), R(10, 100) };
            Assert.Equal("0 75 / 75", Rows(kept, R(10, 25, 50, 13), R(10, 40), R(10, 62, 50, 13), R(10, 77)));
            // the first and the third of four rows go
            Assert.Equal("30 60 / 60", Rows(new[] { R(10, 40), R(10, 100) }, R(10, 10), R(10, 70)));
        }

        public static void ColumnsClose()
        {
            // buttons in a row, one of them goes; the row below stays
            var kept = new[] { R(6, 6, 75), R(168, 6, 75), R(330, 6, 75), R(411, 6, 18), R(6, 38, 775) };
            Assert.Equal("0 0 81 81 0", string.Join(" ", UiLayout.CloseColumns(kept, new[] { R(249, 6, 75) })));
            Assert.Equal("0 81 81 81 0", string.Join(" ", UiLayout.CloseColumns(kept, new[] { R(87, 6, 75) })));
            Assert.Equal("0 81 162 162 0", string.Join(" ", UiLayout.CloseColumns(kept, new[] { R(249, 6, 75), R(87, 6, 75) })));
        }
    }

    public static class ReflectionTests
    {
        private sealed class Target
        {
#pragma warning disable 169, 649
            private int number;
            private DayOfWeek day;
            private static string shared;
#pragma warning restore 169, 649
            public event EventHandler Changed;

            private string Name { get; set; }

            private string Join(string a, DayOfWeek d)
            {
                Changed?.Invoke(this, EventArgs.Empty);
                return a + "/" + d + "/" + number + "/" + day + "/" + shared + "/" + Name;
            }

            private Target(int n)
            {
                number = n;
            }
        }

        private static FieldInfo F(string n)
        {
            return typeof(Target).GetField(n, Il.All);
        }

        public static void FastAccess()
        {
            var make = Fast.New<Func<int, object>>(typeof(Target).GetConstructors(Il.Inst).Single());
            object t = make(5);
            Assert.Equal(5, Fast.Get<int>(F("number"))(t));
            Fast.Set<int>(F("day"))(t, 3);
            Assert.Equal(3, Fast.Get<int>(F("day"))(t), "an enum as a number");
            Fast.Set<string>(F("shared"))(null, "s");
            var p = typeof(Target).GetProperty("Name", Il.All);
            Fast.Set<string>(p)(t, "n");
            Assert.Equal("n", Fast.Get<string>(p)(t));
            var join = typeof(Target).GetMethod("Join", Il.All);
            Assert.Equal("a/Friday/5/Wednesday/s/n", Fast.Call<Func<object, string, int, string>>(join)(t, "a", 5));
            Assert.Throws<HookException>(() => Fast.Call<Func<object, string>>(join));
        }

        public static void Shapes()
        {
            var join = typeof(Target).GetMethod("Join", Il.All);
            Assert.True(Il.Is(join, typeof(string), typeof(string), typeof(DayOfWeek)), "signature");
            Assert.True(!Il.Is(join, typeof(string), typeof(string)), "another signature");
            Assert.True(Il.LoadsString(join, "/"), "literal");
            Assert.True(Il.Calls(join, typeof(string), "Concat"), "calls Concat");
            Assert.Equal("Changed", Il.EventField(typeof(Target).GetEvent("Changed")).Name);
            Assert.Throws<HookException>(() => Il.One(new[] { "a", "b" }, "two"));
            Assert.Equal("a", Il.One(new[] { "a", "a" }, "one"));
        }
    }
}
