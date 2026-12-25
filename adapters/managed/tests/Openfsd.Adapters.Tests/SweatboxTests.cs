// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The sweatbox: the binding against the stand-in library (tests/adapter/fake_sweatbox.h).
using System;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;

namespace Openfsd.Adapters.Tests
{
    public static class SweatboxTests
    {
        [DllImport(OaNative.Dll, CallingConvention = CallingConvention.Cdecl)]
        private static extern void fake_sweatbox(int state);

        [DllImport(OaNative.Dll, CallingConvention = CallingConvention.Cdecl)]
        private static extern int fake_sweatbox_enabled();

        private static OaSession New(OaSbxState state)
        {
            var s = new OaSession(new OaSettings { JoinLink = "openfsd://127.0.0.1:6810#key", ClientName = "Test 1.0" }, null);
            fake_sweatbox((int)state);
            s.SweatboxEnable(true);
            return s;
        }

        public static void Enable()
        {
            using (var s = New(OaSbxState.Unsupported))
            {
                Assert.Equal(1, fake_sweatbox_enabled());
                Assert.Equal(OaSbxState.Unsupported, s.SweatboxStatus().State);
                Assert.Equal(0u, s.SweatboxCommand(0, "who"));
                s.SweatboxEnable(false);
                Assert.Equal(0, fake_sweatbox_enabled());
                Assert.Equal(OaSbxState.Unknown, s.SweatboxStatus().State);
            }
        }

        public static void Lists()
        {
            using (var s = New(OaSbxState.Ready))
            {
                var st = s.SweatboxStatus();
                Assert.True(st.State == OaSbxState.Ready && st.Enabled && !st.Forced && st.MayOperate && st.MayAdmin && st.Session == 1, "status");
                Assert.True(st.MinRating == 8 && st.MaxSessions == 8 && st.MaxAircraft == 200 && st.LastLine == 2 && st.Gen != 0, "status");
                var x = s.SweatboxSessions().Single();
                Assert.Equal("1 Fake class EIDW EIDW Dublin EIDW_I 199997 True False True", string.Join(" ", x.Id, x.Name, x.Icao, x.Airport, x.Owner,
                    x.FreqKhz, x.Mine, x.Paused, x.Reports));
                var a = s.SweatboxAircraft();
                Assert.Equal("BAW456,EIN123,RYR9", string.Join(",", a.Select(y => y.Callsign)));
                Assert.Equal("8 A320 4 Holding short of 28L|Taxi to 28L via B|28L EIDW EGLL I 279 2000 True", string.Join(" ", a[1].Session, a[1].Type, a[1].St,
                    a[1].Status + "|" + a[1].Todo + "|" + a[1].Runway, a[1].Dep, a[1].Arr, a[1].Rules, a[1].Hdg, a[1].Squawk, a[1].OnGround));
                Assert.True(a[1].Lat == 53.42 && a[1].Lon == -6.27, "place");
                Assert.Equal("Airport EIDW Dublin 70000 0,Scenario Morning 9000 3,Saved Before lunch 20000 0", string.Join(",",
                    s.SweatboxFiles().Select(f => f.Kind + " " + f.Name + " " + f.Bytes + " " + f.Aircraft)));
                var l = s.SweatboxLines(0);
                Assert.True(l.Length == 2 && l[0].Kind == OaSbxLineKind.Notice && l[1].Kind == OaSbxLineKind.Report && l[1].Callsign == "BAW456" &&
                    l[1].Text == "Dublin Tower, final 28L" && l[1].Seq == 2, "lines");
                Assert.Equal(1, s.SweatboxLines(1).Length);
                Assert.True(s.SweatboxCommand(0, "crowd") != 0, "crowd");
                Assert.Equal(200, s.SweatboxAircraft().Length);
            }
        }

        public static void Commands()
        {
            using (var s = New(OaSbxState.Ready))
            {
                uint n = s.SweatboxCommand(8, "cto");
                Assert.True(n != 0, "a number");
                Assert.Equal(OaSbxEnd.Done, s.SweatboxProgress(n).State);
                Assert.Equal("Sent EIN123 cto,Ok EIN123 Wilco", string.Join(",", s.SweatboxLines(2).Select(l => l.Kind + " " + l.Callsign + " " + l.Text)));
                Assert.Equal(OaSbxEnd.Refused, s.SweatboxProgress(s.SweatboxCommand(0, "nonsense")).State);
                Assert.Equal(OaSbxEnd.Unknown, s.SweatboxProgress(9999).State);
                Assert.Equal(0u, s.SweatboxCommand(0, null));
                var q = OaSession.SweatboxActions(s.SweatboxAircraft()[1]);
                Assert.Equal("Take off=cto,Line up=pos,Heading...=fh +,Delete=del !", string.Join(",", q.Select(a => a.Label + "=" + a.Line +
                    (a.More ? "+" : "") + (a.Danger ? " !" : ""))));
                Assert.Equal("taxi,p", string.Join(",", OaSession.SweatboxHelp().Select(c => c.Name)));
                Assert.Equal("taxi ,tb", string.Join(",", s.SweatboxComplete(8, "t", 1).Select(c => c.Text)));
                Assert.Equal("5 taxi taxiways: Taxi along these taxiways", s.SweatboxComplete(8, "taxi b", 6).Select(c => c.Kind + " " + c.Hint).Single());
            }
        }

        public static void Files()
        {
            using (var s = New(OaSbxState.Ready))
            {
                Assert.Equal(0u, s.SweatboxUpload(OaSbxKind.Airport, "New", new byte[0]));
                Assert.Equal(0u, s.SweatboxUpload(OaSbxKind.Airport, "New", new byte[OaNative.OA_SBX_FILE_MAX + 1]));
                uint n = s.SweatboxUpload(OaSbxKind.Airport, "New", new byte[OaNative.OA_SBX_FILE_MAX]);
                Assert.True(n != 0, "a number");
                s.SweatboxStatus();
                var p = s.SweatboxProgress(n);
                Assert.True(p.State == OaSbxEnd.Running && p.Done > 0 && p.Done < p.All && p.All == OaNative.OA_SBX_FILE_MAX, "on its way");
                s.SweatboxCancel(n);
                Assert.Equal(OaSbxEnd.Refused, s.SweatboxProgress(n).State);
                n = s.SweatboxUpload(OaSbxKind.Scenario, "Bad", Encoding.ASCII.GetBytes("bad file"));
                for (int i = 0; i < 10; i++)
                    s.SweatboxStatus();
                Assert.Equal(OaSbxEnd.Refused, s.SweatboxProgress(n).State);
                Assert.Equal(null, s.SweatboxTake(n));
                n = s.SweatboxDownload(OaSbxKind.Airport, "EIDW Dublin");
                Assert.Equal(null, s.SweatboxTake(n));
                for (int i = 0; i < 10; i++)
                    s.SweatboxStatus();
                Assert.Equal("{\"fake\":1}\r\n", Encoding.ASCII.GetString(s.SweatboxTake(n)));
                Assert.Equal(null, s.SweatboxTake(n));
            }
        }

        public static void AfterItIsFreed()
        {
            var s = New(OaSbxState.Ready);
            s.Dispose();
            Assert.True(s.SweatboxStatus().State == OaSbxState.Unknown && s.SweatboxAircraft().Length == 0 && s.SweatboxSessions().Length == 0 &&
                s.SweatboxFiles().Length == 0 && s.SweatboxLines(0).Length == 0 && s.SweatboxCommand(0, "who") == 0 &&
                s.SweatboxUpload(OaSbxKind.Airport, "a", new byte[3]) == 0 && s.SweatboxTake(1) == null, "nothing, and no exception");
        }
    }
}
