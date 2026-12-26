// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

using System;
using System.Collections.Generic;
using System.Linq;
using Openfsd.Adapters;
using Openfsd.Vatsys;
using RossCarlson.Vatsim.Network;
using RossCarlson.Vatsim.Network.PDU;

internal sealed class View : IView
{
    public string Callsign => "EIDW_APP";
    public int Rating => 5;
    public readonly Dictionary<string, OaPeer> Peers = new Dictionary<string, OaPeer>();
    public readonly HashSet<string> Mine = new HashSet<string>();
    public OaPeer Peer(string c) => c != null && Peers.TryGetValue(c, out var p) ? p : null;
    public bool TrackedByMe(string a) => Mine.Contains(a);
    public void Centres(out double[] lat, out double[] lon) { lat = new[] { 53.42, 52.7 }; lon = new[] { -6.27, -8.92 }; }
}

internal static class Tests
{
    private static int run, failed;

    private static void Eq(object got, object want, string what)
    {
        run++;
        if (Equals(got, want)) return;
        failed++;
        Console.WriteLine($"FAIL {what}: got {got ?? "null"}, want {want ?? "null"}");
    }

    private static string A(IEnumerable<string> a) => "[" + string.Join("|", a) + "]";

    private static OaMessage One(PDUBase p, View v, string what)
    {
        var s = Outgoing.Map(p, v);
        Eq(s.Unknown, false, what + ": known");
        Eq(s.Messages.Count, 1, what + ": one message");
        return s.Messages.FirstOrDefault() ?? new OaMessage();
    }

    private static T In<T>(OaMessage m, View v, string what) where T : PDUBase
    {
        var r = Incoming.Map(m, v);
        Eq(r.Unknown, false, what + ": known");
        Eq(r.Objects.Count, 1, what + ": one object");
        Eq(r.Objects.FirstOrDefault()?.GetType().Name, typeof(T).Name, what + ": type");
        return r.Objects.FirstOrDefault() as T;
    }

    private static void PositionNames()
    {
        var all = new List<KeyValuePair<string, string[]>>
        {
            new KeyValuePair<string, string[]>("Dublin Area", new[] { "EIDW_CTR", "EIDW_APP" }),
            new KeyValuePair<string, string[]>("Dublin Approach", new[] { "EIDW_APP", "EIDW_TWR" }),
            new KeyValuePair<string, string[]>("EIDW_GND", new string[0]),
            new KeyValuePair<string, string[]>("Nothing", new string[] { null }),
        };
        var none = Outgoing.Map(new PDUClientQuery("EIDW_APP", "@94835", ClientQueryType.SetTempAltitude, new List<string> { "", "-1" }), new View());
        Eq(none.Messages.Count, 0, "a level for no aircraft: not sent");
        Eq(none.Dropped != null, true, "a level for no aircraft: with a reason");
        Eq(Places.PositionFor("EIDW_GND", all), 2, "position: by its name");
        Eq(Places.PositionFor("EIDW_APP", all), 1, "position: the first sector before any other");
        Eq(Places.PositionFor("eidw_twr", all), 1, "position: any sector, any case");
        Eq(Places.PositionFor("EIDW_CTR", all), 0, "position: the area");
        Eq(Places.PositionFor("EICK_APP", all), -1, "position: another place");
        Eq(Places.PositionFor("", all), -1, "position: no callsign");
        Eq(Places.PositionFor("EIDW", all), -1, "position: half a callsign");
        Eq(Places.PositionFor("EIDW_APP", new List<KeyValuePair<string, string[]>>()), -1, "position: an empty profile");
    }

    // What the network takes: packets of at most 160 bytes, a pause of at most 10 s, 262144 bytes in all.
    private static void Recorded()
    {
        Func<int, int, List<byte[]>> of = (n, bytes) => Enumerable.Range(0, n).Select(i => { var p = new byte[bytes]; p[0] = 0x78 | 1; return p; }).ToList();
        Func<List<byte[]>, uint, int> size = (r, pause) => r.Sum(p => p.Length + (p.Length < 128 ? 1 : 2)) + (int)pause / 20 * 2;

        Eq(Recordings.Rate(0), 16000, "rate: nothing");
        Eq(Recordings.Rate(60 * 96000), 16000, "rate: a minute");
        foreach (int s in new[] { 30, 107, 120, 180, 240 })
        {
            int rate = Recordings.Rate(s * 96000);
            Eq(rate >= 6000 && rate <= 16000, true, "rate: " + s + " s: " + rate);
            var full = Recordings.Of(of(s * 50 + 1, rate / 8 / 50 * 11 / 10), s * 1000 + 3000, out uint wait, out string no);
            Eq(full != null && size(full, wait) <= Recordings.BytesMax, true, "a recording of " + s + " s fits, with a tenth more than its rate: " + no);
        }

        var r = Recordings.Of(of(501, 40), 13000, out uint pause, out string why);
        Eq(r.Count + " " + pause + " " + why, "500 3000 ", "the remainder goes, the client's 3 s stay");
        r = Recordings.Of(of(501, 40), 5000, out pause, out why);
        Eq(r.Count + " " + pause, "500 0", "longer than the time between two");
        r = Recordings.Of(of(2001, 40), 120000, out pause, out why);
        Eq(r.Count + " " + pause, "5500 10000", "80 s until the next: 70 of them as silence");
        Eq(r.Skip(2000).All(p => p.Length == 1 && p[0] == 0x78), true, "silence: a packet without a frame");
        Eq(Recordings.Of(of(6001, 41), 1e9, out pause, out why) is List<byte[]> l && size(l, pause) <= Recordings.BytesMax, true, "silence never makes it too long");

        Eq(Recordings.Of(of(10, 160), 0, out pause, out why)?.Count, 9, "160 bytes");
        Eq(Recordings.Of(of(10, 161), 0, out pause, out why) == null && why != "", true, "161 bytes: " + why);
        Eq(Recordings.Of(of(10, 1).Append(new byte[0]).Append(new byte[1]).ToList(), 0, out pause, out why) == null, true, "an empty packet");
        Eq(Recordings.Of(new List<byte[]>(), 0, out pause, out why) == null && Recordings.Of(null, 0, out pause, out why) == null && why != "", true, "nothing: " + why);
        Eq(Recordings.Of(of(20000, 40), 0, out pause, out why) == null && why == Openfsd.Text.AtisTooLong, true, "too long: " + why);
    }

    private static int Main()
    {
        var v = new View();
        v.Peers["EIN123"] = new OaPeer { Session = 7, Callsign = "EIN123", Kind = OaRole.Pilot, RealName = "Aoife Byrne", Aircraft = "A320", Cid = 2, Rating = 1 };
        v.Peers["EIDW_TWR"] = new OaPeer { Session = 9, Callsign = "EIDW_TWR", Kind = OaRole.Atc, RealName = "Tom Daly", Cid = 5, Rating = 3 };
        v.Peers["EIDW_SUP"] = new OaPeer { Session = 11, Callsign = "EIDW_SUP", Kind = OaRole.Atc, RealName = "S", Cid = 10, Rating = 11 };
        Out(v);
        InMessages(v);
        InTraffic();
        Errors(v);
        PositionNames();
        Text();
        Recorded();
        RoundTrip(v);
        Console.WriteLine($"{run - failed} of {run} checks passed");
        return failed == 0 ? 0 : 1;
    }

    private static void Out(View v)
    {
        const string me = "EIDW_APP";
        var c = Outgoing.Map(new PDUATCPosition(me, new[] { 21100, 99998, 21100 }, NetworkFacility.APP, 150, NetworkRating.C1, 53.42, -6.27), v).Controller;
        Eq(c?.Facility, 5, "position facility");
        Eq(c?.RangeNm, 150u, "position range");
        Eq(string.Join(",", c.FreqKhz), "121100", "position frequency");
        Eq(c.Lat.Length, 2, "visibility centres");
        Eq(Outgoing.Same(c, Outgoing.Map(new PDUATCPosition(me, new[] { 21100 }, NetworkFacility.APP, 150, NetworkRating.C1, 0, 0), v).Controller), true, "same position");
        Eq(Outgoing.Map(new PDUATCPosition(me, new[] { 99998 }, NetworkFacility.APP, 150, NetworkRating.C1, 0, 0), v).Controller.FreqKhz.Length, 0, "no frequency");

        var m = One(new PDUTextMessage(me, "EIN123", "hi: there"), v, "private text");
        Eq((m.Type, m.Dest, m.To, m.Text), (OaMessageType.Text, OaDest.Peer, 7ul, "hi: there"), "private text");
        m = One(new PDUTextMessage(me, "GONE1", "hi"), v, "text to someone not in view");
        Eq((m.To, m.ToName), (0ul, "GONE1"), "by callsign");
        Eq(Outgoing.Map(new PDUTextMessage(me, "FP", "EIN123 release"), v).Dropped != null, true, "plan service dropped");
        m = One(new PDURadioMessage(me, new[] { 21100, 18600 }, "EIN123, contact tower"), v, "radio text");
        Eq((m.Dest, string.Join(",", m.FreqKhz)), (OaDest.Frequency, "121100,118600"), "radio text");
        Eq(One(new PDUATCMessage(me, "x"), v, "atc chat").Dest, OaDest.AtcChat, "atc chat");
        // Commands for the server's training aircraft: as they were written.
        const string taxi = "AAL123, taxi a b; hs 28L";
        m = One(new PDURadioMessage(me, new[] { 99997 }, taxi), v, "command on a frequency");
        Eq((m.Dest, string.Join(",", m.FreqKhz), m.Text), (OaDest.Frequency, "199997", taxi), "command on a frequency");
        m = One(new PDUTextMessage(me, "SWEATBOX", "help taxi"), v, "command to the sweatbox");
        Eq((m.Dest, m.To, m.ToName, m.Text), (OaDest.Peer, 0ul, "SWEATBOX", "help taxi"), "command to the sweatbox");
        m = One(new PDUTextMessage(me, "EIN123", "taxi a b; hs 28L"), v, "command to an aircraft");
        Eq((m.Dest, m.To, m.Text), (OaDest.Peer, 7ul, "taxi a b; hs 28L"), "command to an aircraft");
        Eq(One(new PDUBroadcastMessage(me, "x"), v, "broadcast").Dest, OaDest.All, "broadcast");
        Eq(One(new PDUWallop(me, "x"), v, "wallop").Dest, OaDest.Supervisors, "wallop");

        m = One(new PDUHandoff(me, "EIDW_TWR", "EIN123"), v, "handoff");
        Eq((m.Type, m.Op, m.Dest, m.To, m.Target), (OaMessageType.Handoff, 1, OaDest.Peer, 9ul, 7ul), "handoff");
        Eq(One(new PDUHandoffAccept(me, "EIDW_TWR", "EIN123"), v, "accept").Op, OaHandoffOp.Accept, "accept");
        Eq(One(new PDUHandoffCancelled(me, "EIDW_TWR", "EIN123"), v, "refuse").Op, OaHandoffOp.Refuse, "refuse someone's offer");
        v.Mine.Add("EIN123");
        Eq(One(new PDUHandoffCancelled(me, "EIDW_TWR", "EIN123"), v, "cancel").Op, OaHandoffOp.Cancel, "cancel my offer");
        v.Mine.Clear();
        Eq(One(new PDUIHaveTarget(me, "EIDW_TWR", "EIN123"), v, "i have").Op, (int)OaAtcOp.IHave, "i have");

        foreach (var (t, op, args) in new[]
        {
            (ClientQueryType.WhoHas, OaAtcOp.WhoHas, new string[0]), (ClientQueryType.InitiateTrack, OaAtcOp.InitTrack, new string[0]),
            (ClientQueryType.AcceptHandoff, OaAtcOp.TrackAccepted, new[] { "EIDW_TWR" }), (ClientQueryType.DropTrack, OaAtcOp.DropTrack, new string[0]),
            (ClientQueryType.SetFinalAltitude, OaAtcOp.FinalAlt, new[] { "350" }), (ClientQueryType.SetTempAltitude, OaAtcOp.TempAlt, new[] { "85899345980" }),
            (ClientQueryType.SetBeaconCode, OaAtcOp.Beacon, new[] { "2201" }), (ClientQueryType.SetScratchpad, OaAtcOp.Scratchpad, new[] { "TAXI" }),
            (ClientQueryType.SetGlobalData, OaAtcOp.GlobalData, new[] { "A:B" }),
            (ClientQueryType.Estimate, OaAtcOp.Estimate, new[] { "LIFFY", "0", "1", "2026-12-23T10:11:12Z" }),
            (ClientQueryType.Estimate, OaAtcOp.Estimate, new[] { "", "", "3", "" }),
        })
        {
            m = One(new PDUClientQuery(me, "@94835", t, new[] { "EIN123" }.Concat(args).ToList()), v, t.ToString());
            Eq((m.Type, m.Op, m.Dest, m.Target, A(m.Args)), (OaMessageType.AtcData, (int)op, OaDest.AtcNearby, 7ul, A(args)), t.ToString());
        }
        foreach (var (t, op) in new[] { (ClientQueryType.RequestRelief, OaAtcOp.Relief), (ClientQueryType.CancelRequestRelief, OaAtcOp.ReliefCancel) })
        {
            m = One(new PDUClientQuery(me, "@94835", t), v, t.ToString());
            Eq((m.Op, m.Target, m.TargetName), ((int)op, 0ul, (string)null), t.ToString());
        }
        m = One(new PDUClientQuery(me, "EIDW_TWR", ClientQueryType.Estimate, new List<string> { "EIN123", "LIFFY", "0", "1", "2026-12-23T10:11:12Z" }), v, "estimate to one");
        Eq((m.Dest, m.To, m.Args.Length), (OaDest.Peer, 9ul, 4), "estimate to one");
        foreach (var (t, op) in new[]
        {
            (SharedStateType.Scratchpad, OaAtcOp.Scratchpad), (SharedStateType.BeaconCode, OaAtcOp.Beacon), (SharedStateType.VoiceType, OaAtcOp.VoiceType),
            (SharedStateType.TempAlt, OaAtcOp.TempAlt), (SharedStateType.GlobalData, OaAtcOp.GlobalData),
        })
        {
            m = One(new PDUSharedState(me, "EIDW_TWR", t, "EIN123", "v"), v, "state " + t);
            Eq((m.Type, m.Op, m.Dest, m.To, m.Target, A(m.Args)), (OaMessageType.AtcData, (int)op, OaDest.Peer, 9ul, 7ul, "[v]"), "state " + t);
        }
        Eq(A(One(new PDUFlightStrip(me, "EIDW_TWR", "EIN123", "1", new List<string> { "x" }), v, "strip").Args), "[1|x]", "strip");

        m = One(new PDUFlightPlanAmendment(me, "SERVER", "EIN123", FlightRules.VFR, "A320/M-SDE/LB1", "450", "EIDW", "1015", "", "35000", "EGLL", "1", "5", "", "", "EGKK", "rmk", "LIFFY L975"), v, "amend");
        Eq((m.Type, m.Op, m.Target, m.Plan.Rules, m.Plan.Dep, m.Plan.Alt, m.Plan.Route), (OaMessageType.FlightPlan, 2, 7ul, "V", "EIDW", "35000", "LIFFY L975"), "amend");

        m = One(new PDUClientQuery(me, "SERVER", ClientQueryType.IsValidATC, new List<string> { me }), v, "am I a controller");
        Eq((m.Type, m.Op, m.Dest, m.TargetName), (OaMessageType.Query, 1, OaDest.Server, me), "am I a controller");
        Eq(One(new PDUClientQuery(me, "SERVER", ClientQueryType.IsValidATC, new List<string> { "EIDW_TWR" }), v, "is he").Target, 9ul, "is he a controller");
        m = One(new PDUClientQuery(me, "SERVER", ClientQueryType.FlightPlan, new List<string> { "EIN123" }), v, "plan request");
        Eq((m.Type, m.Target), (OaMessageType.PlanRequest, 7ul), "plan request");
        Eq(One(new PDUClientQuery(me, "SERVER", ClientQueryType.Capabilities), v, "server caps").Dest, OaDest.Server, "server caps");
        Eq(Outgoing.Map(new PDUClientQuery(me, "SERVER", ClientQueryType.PublicIP), v).Dropped != null, true, "own address not asked");

        var s = Outgoing.Map(new PDUClientQuery(me, "EIN123", ClientQueryType.RealName), v);
        Eq((s.Messages.Count, s.Answers.Count), (0, 1), "a pilot's name is known");
        s = Outgoing.Map(new PDUClientQuery(me, "EIDW_TWR", ClientQueryType.RealName), v);
        Eq((s.Messages.Count, s.Answers.Count, ((PDUClientQueryResponse)s.Answers[0]).Payload.Count), (1, 1, 1), "a controller is still asked for its sectors");
        s = Outgoing.Map(new PDUPlaneInfoRequest(me, "EIN123"), v);
        Eq((s.Messages.Count, (s.Answers[0] as PDUPlaneInfoResponse)?.Equipment), (1, "A320"), "plane info");
        Eq(One(new PDUClientQuery(me, "EIDW_TWR", ClientQueryType.ATIS), v, "atis query").Op, (int)OaQuery.Atis, "atis query");

        foreach (var (a, op, text) in new[] { ("A|K", 1, "K"), ("T|WIND 240/10: GUSTS", 2, "WIND 240/10: GUSTS"), ("Z|1800", 3, "1800"), ("E|3", 5, "3") })
        {
            m = One(new PDUClientQueryResponse(me, "EIDW_TWR", ClientQueryType.ATIS, a.Split('|').ToList()), v, "atis " + a);
            Eq((m.Type, m.Op, m.To, m.Text), (OaMessageType.Atis, op, 9ul, text), "atis " + a);
        }
        m = One(new PDUClientQueryResponse(me, "EIDW_TWR", ClientQueryType.RealName, new List<string> { "N", "S", "5" }), v, "name reply");
        Eq((m.Type, m.Op, A(m.Args)), (OaMessageType.Reply, 4, "[N|S|5]"), "name reply");
        Eq(Outgoing.Map(new PDUClientQueryResponse(me, "SERVER", ClientQueryType.Capabilities, new List<string>()), v).Dropped != null, true, "caps to the server");
        Eq(One(new PDUMetarRequest(me, "eidw"), v, "metar").Name, "EIDW", "metar");
        m = One(new PDUKillRequest(me, "EIN123", "why"), v, "kill");
        Eq((m.Type, m.Target, m.Text), (OaMessageType.Kill, 7ul, "why"), "kill");
        foreach (PDUBase p in new PDUBase[]
        {
            new PDUAddATC(me, "", "", "", NetworkRating.C1, 0), new PDUDeleteATC(me, "1"), new PDUClientIdentification(me, 0, "", 0, 0, "", "", ""),
            new PDULandLineCommand(me, "EIDW_TWR", 0, 0), new PDUSecondaryVisCenter(me, 0, 0, 0),
        })
        {
            s = Outgoing.Map(p, v);
            Eq((s.Unknown, s.Messages.Count, s.Dropped != null), (false, 0, true), p.GetType().Name + " has a reason");
        }
    }

    private static OaMessage M(OaMessageType t, int op = 0, string from = "EIDW_TWR", string target = "EIN123", OaDest dest = OaDest.Peer, params string[] args)
    {
        return new OaMessage { Type = t, Op = op, From = from == "" ? 0ul : 9ul, FromName = from, ToName = "EIDW_APP", TargetName = target, Dest = dest, Args = args, Text = "", Name = "" };
    }

    private static OaMessage T(OaDest d, string text, string from = "EIN123")
    {
        var m = M(OaMessageType.Text, 0, from, "", d);
        m.Text = text;
        m.FreqKhz = new uint[] { 121100 };
        return m;
    }

    private static void InMessages(View v)
    {
        var t = In<PDUTextMessage>(T(OaDest.Peer, "hello"), v, "private");
        Eq((t.From, t.To, t.Message), ("EIN123", "EIDW_APP", "hello"), "private");
        Eq(In<PDUTextMessage>(T(OaDest.Peer, "hello", ""), v, "server text").From, "SERVER", "server text");
        Eq(Incoming.Map(T(OaDest.Peer, "a\r\nb\n\nc", ""), v).Objects.Count, 3, "server lines");
        var radio = In<PDURadioMessage>(T(OaDest.Frequency, "req"), v, "radio");
        Eq((radio.Frequencies[0], radio.Message), (21100, "req"), "radio");
        In<PDUBroadcastMessage>(T(OaDest.All, "x"), v, "broadcast");
        In<PDUWallop>(T(OaDest.Supervisors, "x"), v, "wallop");
        In<PDUATCMessage>(T(OaDest.AtcChat, "x"), v, "atc chat");
        t = In<PDUTextMessage>(T(OaDest.Peer, "taxi RUNWAY [VIA ...]; hs 28L", "SWEATBOX"), v, "from the sweatbox");
        Eq((t.From, t.Message), ("SWEATBOX", "taxi RUNWAY [VIA ...]; hs 28L"), "from the sweatbox");
        var n = M(OaMessageType.Notice, 1, "");
        n.Text = "Welcome\nto Dublin";
        Eq(Incoming.Map(n, v).Objects.Count, 2, "notice lines");

        Eq(In<PDUHandoff>(M(OaMessageType.Handoff, 1), v, "offer").Target, "EIN123", "offer");
        In<PDUHandoffAccept>(M(OaMessageType.Handoff, 2), v, "accepted");
        foreach (int op in new[] { 3, 4 })
        {
            v.Mine.Clear();
            var r = Incoming.Map(M(OaMessageType.Handoff, op), v);
            Eq((r.Objects.Count, r.OfferWithdrawn, r.OfferFrom), (0, "EIN123", "EIDW_TWR"), "offer to me withdrawn " + op);
            v.Mine.Add("EIN123");
            In<PDUHandoffCancelled>(M(OaMessageType.Handoff, op), v, "my offer refused " + op);
        }
        v.Mine.Clear();

        foreach (OaAtcOp op in Enum.GetValues(typeof(OaAtcOp)))
            foreach (var dest in new[] { OaDest.AtcNearby, OaDest.Peer })
            {
                var r = Incoming.Map(M(OaMessageType.AtcData, (int)op, dest: dest, args: new[] { "1" }), v);
                Eq(r.Unknown, false, op + " to " + dest + " known");
                Eq(r.Objects.Count, op == OaAtcOp.PushDep || op == OaAtcOp.Strip ? 0 : 1, op + " to " + dest);
            }
        var q = In<PDUClientQuery>(M(OaMessageType.AtcData, (int)OaAtcOp.Estimate, dest: OaDest.AtcNearby, args: new[] { "LIFFY", "0", "1", "2026-12-23T10:11:12Z" }), v, "estimate");
        Eq((q.QueryType, q.To, A(q.Payload)), (ClientQueryType.Estimate, "@94835", "[EIN123|LIFFY|0|1|2026-12-23T10:11:12Z]"), "estimate");
        Eq(In<PDUClientQuery>(M(OaMessageType.AtcData, (int)OaAtcOp.Relief, dest: OaDest.AtcNearby, target: ""), v, "relief").Payload.Count, 0, "relief");
        var ss = In<PDUSharedState>(M(OaMessageType.AtcData, (int)OaAtcOp.Beacon, args: new[] { "2201" }), v, "squawk");
        Eq((ss.SharedStateType, ss.Target, ss.Value), (SharedStateType.BeaconCode, "EIN123", "2201"), "squawk");
        Eq(In<PDUClientQuery>(M(OaMessageType.AtcData, (int)OaAtcOp.FinalAlt, args: new[] { "350" }), v, "final").QueryType, ClientQueryType.SetFinalAltitude, "final");

        var fp = M(OaMessageType.FlightPlan, 3, "");
        fp.Plan = new OaPlan { Rules = "I", Aircraft = "A320/M-SDE/LB1", Dep = "eidw", Dest = "EGLL", HrsEnroute = "x", MinEnroute = "75", HrsFuel = "", MinFuel = "10", Alt = "35000", Route = "A\u0007B" };
        var pl = In<PDUFlightPlan>(fp, v, "plan");
        Eq((pl.From, pl.Rules, pl.DepAirport, pl.HoursEnroute, pl.MinutesEnroute, pl.FuelAvailHours, pl.FuelAvailMinutes, pl.Route), ("EIN123", FlightRules.IFR, "EIDW", "0", "0", "0", "10", "AB"), "plan");
        fp.Op = 2;
        Eq(In<PDUFlightPlanAmendment>(fp, v, "amendment").Callsign, "EIN123", "amendment");

        var rp = In<PDUClientQueryResponse>(M(OaMessageType.Reply, 1, "", "EIDW_APP", args: new[] { "Y" }), v, "valid");
        Eq((rp.From, A(rp.Payload)), ("SERVER", "[Y|EIDW_APP]"), "valid");
        Eq(A(In<PDUClientQueryResponse>(M(OaMessageType.Reply, 1, "", "EIDW_TWR", args: new[] { "N" }), v, "not valid").Payload), "[N|EIDW_TWR]", "not valid");
        Eq(Incoming.Map(M(OaMessageType.Reply, 1, "EIN123", "EIDW_APP", args: new[] { "Y" }), v).Objects.Count, 0, "only the server says so");
        Eq(In<PDUTextMessage>(M(OaMessageType.Reply, 8, "EIN123", "", args: new[] { "PID=2 LT=53.42 LO=-6.27" }), v, "details").From, "EIN123", "details");
        Eq(Incoming.Map(M(OaMessageType.Query, 8, "EIDW_TWR", ""), v).Objects.Count, 0, "details not for controllers");
        In<PDUClientQuery>(M(OaMessageType.Query, 8, "EIDW_SUP", ""), v, "details for supervisors");
        In<PDUClientQuery>(M(OaMessageType.Query, 6, "EIN123", ""), v, "atis asked");
        var at = M(OaMessageType.Atis, 2);
        at.Text = "RWY 28: ILS";
        Eq(A(In<PDUClientQueryResponse>(at, v, "atis line").Payload), "[T|RWY 28: ILS]", "atis line");
        var mt = M(OaMessageType.Metar, 0, "");
        mt.Name = "EIDW";
        mt.Text = "231200Z 24010KT";
        Eq(In<PDUMetarResponse>(mt, v, "metar").Metar, "EIDW 231200Z 24010KT", "metar names its station");
        mt.Text = "METAR EIDW 231200Z";
        Eq(In<PDUMetarResponse>(mt, v, "metar").Metar, "METAR EIDW 231200Z", "metar as it is");
        var pi = In<PDUPlaneInfoResponse>(M(OaMessageType.PlaneInfo, 0, "EIN123", "", OaDest.Peer, "EQUIPMENT", "A320", "AIRLINE", "EIN"), v, "plane");
        Eq((pi.Equipment, pi.Airline, pi.Livery), ("A320", "EIN", ""), "plane");
        foreach (OaMessageType type in Enum.GetValues(typeof(OaMessageType)))
            if (type != OaMessageType.Handoff && type != OaMessageType.AtcConfig && type != OaMessageType.Kill && type != OaMessageType.VoiceMute && type != OaMessageType.PlanRequest && type != OaMessageType.MetarRequest)
                Eq(Incoming.Map(M(type, 1), v).Unknown, false, type + " is handled");
    }

    private static void InTraffic()
    {
        var p = new OaPeer { Callsign = "EIN123", Kind = OaRole.Pilot, Cid = 2, Rating = 0 };
        var o = new OaPose { lat = 53.42, lon = -6.27, alt_ft = 5000.4, pressure_alt_ft = 5120.6, gs_kt = 210.5, heading = -10, squawk = 2201, xpdr = 2 };
        var x = Incoming.Pilot(p, o);
        Eq((x.SquawkCode, x.IsSquawkingCharlie, x.IsIdenting, x.TrueAltitude, x.PressureAltitude, x.Heading, x.Rating), (2201, true, true, 5000, 5121, 350.0, NetworkRating.OBS), "pilot");
        o.xpdr = 0;
        o.alt_ft = double.NaN;
        x = Incoming.Pilot(p, o);
        Eq((x.IsSquawkingCharlie, x.TrueAltitude), (false, 0), "standby, nonsense altitude");
        var a = new OaPeer { Callsign = "EIDW_TWR", Kind = OaRole.Atc, Rating = 3 };
        var c = Incoming.Controller(a, null, 0, 0);
        Eq((c.Facility, c.Frequencies[0], c.Rating), (NetworkFacility.OBS, 99998, NetworkRating.S2), "controller before its configuration");
        var cfg = new OaMessage { Facility = 4, RangeNm = 50, FreqKhz = new uint[] { 118600, 121800 } };
        c = Incoming.Controller(a, cfg, 53.42, -6.27);
        Eq((c.Facility, c.Frequencies.Length, c.Frequencies[0], c.VisibilityRange, c.Lat), (NetworkFacility.TWR, 2, 18600, 50, 53.42), "controller");
        a.Kind = OaRole.Observer;
        Eq(Incoming.Controller(a, cfg, 0, 0).Facility, NetworkFacility.OBS, "an observer has no facility");
        Eq(Incoming.Leave(p).GetType().Name + Incoming.Leave(a).GetType().Name, "PDUDeletePilotPDUDeleteATC", "leave");
    }

    // The client logs off for every error number except these.
    private static void Errors(View v)
    {
        var safe = new[] { NetworkError.Ok, NetworkError.SyntaxError, NetworkError.PDUSourceInvalid, NetworkError.NoSuchCallsign, NetworkError.NoFlightPlan, NetworkError.NoWeatherProfile };
        for (int code = 0; code <= 41; code++)
            foreach (OaMessageType refused in Enum.GetValues(typeof(OaMessageType)))
            {
                var m = M(OaMessageType.Error, (int)refused, "");
                m.Code = code;
                m.Text = "text";
                var r = Incoming.Map(m, v);
                Eq(r.Unknown, false, $"error {code} for {refused} handled");
                foreach (var e in r.Objects.OfType<PDUProtocolError>())
                {
                    Eq(safe.Contains(e.ErrorType), true, $"error {code} for {refused} does not end the session");
                    if (e.ErrorType == NetworkError.NoSuchCallsign)
                        Eq(refused, OaMessageType.PlanRequest, "deletes a plan only when the plan was asked for");
                }
            }
        var gone = M(OaMessageType.Error, (int)OaMessageType.Text, "", "EIN999");
        gone.Code = 7;
        Eq(In<PDUTextMessage>(gone, v, "gone").Message, Openfsd.Text.MessageNotOnline("EIN999"), "text to someone gone");
    }

    private static void Text()
    {
        Eq(SafeText.ToNetwork("a\u0001b\u202ec:d é ✈ 😀", true), "abc d é ✈ 😀", "outgoing text keeps its letters");
        Eq(SafeText.ToNetwork("x\ud800y", false), "xy", "lone surrogate");
        Eq(SafeText.Line("a\r\nb"), "a  b", "one line");
        Eq(SafeText.Line(new string('x', 20), 5).Length, 5, "cut");
        Eq(SafeText.Number("007", 99), "7", "number");
        Eq(SafeText.Number("-1", 99), "0", "negative");
        Eq((Freq.FromKhz(121100u), Freq.ToKhz(21100), Freq.ToKhz(99998), Freq.FromKhz(0u)), (21100, 121100u, 0u, 99998), "frequencies");
        Eq((Freq.FromKhz(5598u), Freq.ToKhz(-94402), Freq.ToKhz(-50000), Freq.ToKhz(-100000), Freq.ToKhz(int.MinValue)), (-94402, 5598u, 0u, 0u, 0u), "HF");
        Eq(string.Join(",", Freq.ToKhz(new[] { -94402, 21100, 99998 })), "121100,5598", "HF is never the primary one");
        Eq(string.Join(",", Freq.FromKhz(new[] { 121100u, 5598u }, true)), "21100,-94402", "text on HF");
        Eq(string.Join(",", Freq.FromKhz(new[] { 121100u, 5598u })), "21100", "a controller's position");
    }

    // vatSys to vatSys: what one sends arrives at the other as the same object.
    private static void RoundTrip(View v)
    {
        var sent = new PDUBase[]
        {
            new PDUHandoff("EIDW_TWR", "EIDW_APP", "EIN123"), new PDUHandoffAccept("EIDW_TWR", "EIDW_APP", "EIN123"), new PDUIHaveTarget("EIDW_TWR", "EIDW_APP", "EIN123"),
            new PDUSharedState("EIDW_TWR", "EIDW_APP", SharedStateType.TempAlt, "EIN123", "85899345980"),
            new PDUClientQuery("EIDW_TWR", "@94835", ClientQueryType.InitiateTrack, new List<string> { "EIN123" }),
            new PDUClientQuery("EIDW_TWR", "@94835", ClientQueryType.AcceptHandoff, new List<string> { "EIN123", "EIDW_APP" }),
            new PDUClientQuery("EIDW_TWR", "@94835", ClientQueryType.Estimate, new List<string> { "EIN123", "LIFFY", "0", "1", "2026-12-23T10:11:12Z" }),
            new PDUClientQuery("EIDW_TWR", "EIDW_APP", ClientQueryType.Estimate, new List<string> { "EIN123", "", "", "3", "" }),
            new PDUClientQueryResponse("EIDW_TWR", "EIDW_APP", ClientQueryType.ATIS, new List<string> { "T", "A:B" }),
            new PDURadioMessage("EIDW_TWR", new[] { 18600 }, "x"), new PDUATCMessage("EIDW_TWR", "y"),
        };
        foreach (var p in sent)
        {
            var m = Outgoing.Map(p, v).Messages.Single();
            m.From = 9;
            m.FromName = "EIDW_TWR";
            m.ToName = "EIDW_APP";
            m.TargetName = m.Target == 7 ? "EIN123" : "";
            var got = Incoming.Map(m, v).Objects.Single();
            Eq(Show(got), Show(p), "round trip");
        }
    }

    private static string Show(PDUBase p)
    {
        return p.GetType().Name + " " + string.Join(" ", p.GetType().GetProperties().OrderBy(x => x.Name).Select(x =>
        {
            object o = x.GetValue(p);
            return x.Name + "=" + (o is IEnumerable<string> l ? A(l) : o is int[] i ? string.Join(",", i) : o);
        }));
    }
}
