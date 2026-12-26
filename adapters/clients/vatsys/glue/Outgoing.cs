// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// What vatSys sends, as openfsd messages. The hook hands over the typed objects before anything is
// written to a line. Pure: tested without the client (../tests).
//
// Every type the client can send is here. What has no message is dropped with its reason; an
// unknown type is counted and logged, so that a new version's additions show.
using System;
using System.Collections.Generic;
using System.Linq;
using Openfsd.Adapters;
using RossCarlson.Vatsim.Network;
using RossCarlson.Vatsim.Network.PDU;

namespace Openfsd.Vatsys
{
    // What the translation has to know of the client and the session.
    internal interface IView
    {
        string Callsign { get; }
        int Rating { get; }
        OaPeer Peer(string callsign);        // by the callsign the client knows; null: not told of
        bool TrackedByMe(string acid);
        void Centres(out double[] lat, out double[] lon); // the client's visibility centres, the position first
    }

    // The outcome of one object: at most one of these is set, or several messages.
    internal sealed class Sent
    {
        public readonly List<OaMessage> Messages = new List<OaMessage>();
        public readonly List<PDUBase> Answers = new List<PDUBase>(); // known here: given back, not asked
        public OaController Controller;
        public string Dropped;
        public bool Unknown;
    }

    internal static class Outgoing
    {
        public const string Nearby = "@94835", AtcChat = "@49999", Server = "SERVER", PlanService = "FP";

        public static Sent Map(PDUBase p, IView v)
        {
            var r = new Sent();
            Map(p, v, r);
            if (r.Messages.Count == 0 && r.Answers.Count == 0 && r.Controller == null && r.Dropped == null)
                r.Unknown = true;
            return r;
        }

        private static void Map(PDUBase p, IView v, Sent r)
        {
            switch (p)
            {
                case PDUATCPosition x:
                    r.Controller = Position(x, v);
                    break;
                case PDUSecondaryVisCenter _:
                    r.Dropped = Openfsd.Text.LogDroppedWithPosition;
                    break;
                case PDUTextMessage x:
                    if (x.To == PlanService)
                        r.Dropped = Openfsd.Text.LogDroppedNetworkKeeps;
                    else if (x.To == Nearby || x.To == AtcChat)
                        r.Messages.Add(new OaMessage { Type = OaMessageType.Text, Dest = OaDest.AtcChat, Text = x.Message });
                    else
                        r.Messages.Add(To(v, x.To, new OaMessage { Type = OaMessageType.Text, Text = x.Message }));
                    break;
                case PDURadioMessage x:
                    var khz = Freq.ToKhz(x.Frequencies);
                    if (khz.Length == 0)
                        r.Dropped = Openfsd.Text.LogDroppedNoFrequency;
                    else
                        r.Messages.Add(new OaMessage { Type = OaMessageType.Text, Dest = OaDest.Frequency, FreqKhz = khz, Text = x.Message });
                    break;
                case PDUATCMessage x:
                    r.Messages.Add(new OaMessage { Type = OaMessageType.Text, Dest = OaDest.AtcChat, Text = x.Message });
                    break;
                case PDUBroadcastMessage x:
                    r.Messages.Add(new OaMessage { Type = OaMessageType.Text, Dest = OaDest.All, Text = x.Message });
                    break;
                case PDUWallop x:
                    r.Messages.Add(new OaMessage { Type = OaMessageType.Text, Dest = OaDest.Supervisors, Text = x.Message });
                    break;
                case PDUHandoff x:
                    r.Messages.Add(Handoff(v, x.To, x.Target, OaHandoffOp.Request));
                    break;
                case PDUHandoffAccept x:
                    r.Messages.Add(Handoff(v, x.To, x.Target, OaHandoffOp.Accept));
                    break;
                case PDUHandoffCancelled x:
                    // One object for both: taking back an offer of mine, or refusing someone else's.
                    r.Messages.Add(Handoff(v, x.To, x.Target, v.TrackedByMe(x.Target) ? OaHandoffOp.Cancel : OaHandoffOp.Refuse));
                    break;
                case PDUIHaveTarget x:
                    r.Messages.Add(Data(v, x.To, x.Target, OaAtcOp.IHave));
                    break;
                case PDUSharedState x:
                    OaAtcOp state;
                    if (SharedOps.TryGetValue(x.SharedStateType, out state))
                        r.Messages.Add(Data(v, x.To, x.Target, state, x.Value));
                    break;
                case PDUFlightStrip x:
                    r.Messages.Add(Data(v, x.To, x.Target, OaAtcOp.Strip,
                        new[] { x.FormatID ?? "" }.Concat(x.Annotations ?? new List<string>()).ToArray()));
                    break;
                case PDUFlightPlanAmendment x: // before PDUFlightPlan: it is one
                    r.Messages.Add(Plan(v, x));
                    break;
                case PDUPlaneInfoRequest x:
                    PlaneInfo(v, x, r);
                    break;
                case PDUClientQuery x:
                    Query(v, x, r);
                    break;
                case PDUClientQueryResponse x:
                    Reply(v, x, r);
                    break;
                case PDUMetarRequest x:
                    r.Messages.Add(new OaMessage { Type = OaMessageType.MetarRequest, Name = (x.Station ?? "").Trim().ToUpperInvariant() });
                    break;
                case PDUKillRequest x:
                    r.Messages.Add(Target(v, x.To, new OaMessage { Type = OaMessageType.Kill, Text = x.Reason }));
                    break;
                case PDUClientIdentification _:
                case PDUAddATC _:
                case PDUDeleteATC _:
                    r.Dropped = Openfsd.Text.LogDroppedLibraryLogsIn;
                    break;
                case PDULandLineCommand _:
                    r.Dropped = Openfsd.Text.LogDroppedVoiceLine;
                    break;
            }
        }

        // ---- positions ----

        private static OaController Position(PDUATCPosition x, IView v)
        {
            double[] lat, lon;
            v.Centres(out lat, out lon);
            if (lat == null || lat.Length == 0)
            {
                lat = new[] { x.Lat };
                lon = new[] { x.Lon };
            }
            return new OaController
            {
                Facility = (int)x.Facility,
                RangeNm = (uint)Math.Max(0, x.VisibilityRange),
                FreqKhz = Freq.ToKhz(x.Frequencies),
                Lat = lat.Take(4).ToArray(),
                Lon = lon.Take(4).ToArray(),
            };
        }

        public static bool Same(OaController a, OaController b)
        {
            return a != null && b != null && a.Facility == b.Facility && a.RangeNm == b.RangeNm &&
                   a.FreqKhz.SequenceEqual(b.FreqKhz) && a.Lat.SequenceEqual(b.Lat) && a.Lon.SequenceEqual(b.Lon);
        }

        // ---- addresses ----

        // To one session: by its id when the client knows it, so that a callsign that changes hands in
        // between cannot misdirect it.
        private static OaMessage To(IView v, string callsign, OaMessage m)
        {
            var p = v.Peer(callsign);
            m.Dest = OaDest.Peer;
            if (p != null)
                m.To = p.Session;
            else
                m.ToName = (callsign ?? "").ToUpperInvariant();
            return m;
        }

        private static OaMessage Target(IView v, string callsign, OaMessage m)
        {
            var p = v.Peer(callsign);
            if (p != null)
                m.Target = p.Session;
            else
                m.TargetName = (callsign ?? "").ToUpperInvariant();
            return m;
        }

        // ---- coordination ----

        private static OaMessage Handoff(IView v, string to, string acid, int op)
        {
            return Target(v, acid, To(v, to, new OaMessage { Type = OaMessageType.Handoff, Op = op }));
        }

        private static OaMessage Data(IView v, string to, string acid, OaAtcOp op, params string[] args)
        {
            var m = new OaMessage { Type = OaMessageType.AtcData, Op = (int)op, Args = args.Select(a => a ?? "").ToArray() };
            if (acid != null)
                Target(v, acid, m);
            if (to != Nearby)
                return To(v, to, m);
            m.Dest = OaDest.AtcNearby;
            return m;
        }

        private static readonly Dictionary<SharedStateType, OaAtcOp> SharedOps = new Dictionary<SharedStateType, OaAtcOp>
        {
            { SharedStateType.Scratchpad, OaAtcOp.Scratchpad },
            { SharedStateType.BeaconCode, OaAtcOp.Beacon },
            { SharedStateType.VoiceType, OaAtcOp.VoiceType },
            { SharedStateType.TempAlt, OaAtcOp.TempAlt },
            { SharedStateType.GlobalData, OaAtcOp.GlobalData },
        };

        // The queries that are coordination: the first part is the aircraft, the rest the value.
        internal static readonly Dictionary<ClientQueryType, OaAtcOp> QueryOps = new Dictionary<ClientQueryType, OaAtcOp>
        {
            { ClientQueryType.WhoHas, OaAtcOp.WhoHas },
            { ClientQueryType.InitiateTrack, OaAtcOp.InitTrack },
            { ClientQueryType.AcceptHandoff, OaAtcOp.TrackAccepted },
            { ClientQueryType.DropTrack, OaAtcOp.DropTrack },
            { ClientQueryType.SetFinalAltitude, OaAtcOp.FinalAlt },
            { ClientQueryType.SetTempAltitude, OaAtcOp.TempAlt },
            { ClientQueryType.SetBeaconCode, OaAtcOp.Beacon },
            { ClientQueryType.SetScratchpad, OaAtcOp.Scratchpad },
            { ClientQueryType.SetVoiceType, OaAtcOp.VoiceType },
            { ClientQueryType.SetGlobalData, OaAtcOp.GlobalData },
            { ClientQueryType.Estimate, OaAtcOp.Estimate },
            { ClientQueryType.RequestRelief, OaAtcOp.Relief },
            { ClientQueryType.CancelRequestRelief, OaAtcOp.ReliefCancel },
            { ClientQueryType.RequestHelp, OaAtcOp.Help },
            { ClientQueryType.CancelRequestHelp, OaAtcOp.HelpCancel },
        };

        // ---- queries ----

        private static bool AboutAircraft(OaAtcOp op)
        {
            return op != OaAtcOp.Relief && op != OaAtcOp.ReliefCancel && op != OaAtcOp.Help && op != OaAtcOp.HelpCancel;
        }

        private static void Query(IView v, PDUClientQuery x, Sent r)
        {
            var args = (x.Payload ?? new List<string>()).Select(a => a ?? "").ToList();
            OaAtcOp op;
            if (QueryOps.TryGetValue(x.QueryType, out op))
            {
                // It also sends these for a flight that has no callsign yet.
                if (AboutAircraft(op) && (args.Count == 0 || args[0].Length == 0))
                    r.Dropped = Openfsd.Text.LogDroppedCoordinationUnnamed;
                else
                    r.Messages.Add(Data(v, x.To, args.Count > 0 ? args[0] : null, op, args.Skip(1).ToArray()));
                return;
            }
            if (x.To == Server)
            {
                switch (x.QueryType)
                {
                    case ClientQueryType.IsValidATC:
                        r.Messages.Add(Subject(v, args.Count > 0 ? args[0] : v.Callsign,
                            new OaMessage { Type = OaMessageType.Query, Op = (int)OaQuery.Atc, Dest = OaDest.Server }));
                        break;
                    case ClientQueryType.FlightPlan:
                        if (args.Count > 0)
                            r.Messages.Add(Target(v, args[0], new OaMessage { Type = OaMessageType.PlanRequest }));
                        else
                            r.Dropped = Openfsd.Text.LogDroppedPlanRequestUnnamed;
                        break;
                    case ClientQueryType.Capabilities:
                        r.Messages.Add(new OaMessage { Type = OaMessageType.Query, Op = (int)OaQuery.Caps, Dest = OaDest.Server });
                        break;
                    case ClientQueryType.PublicIP:
                        r.Dropped = Openfsd.Text.LogDroppedAddressOnly;
                        break;
                }
                return;
            }
            OaQuery q;
            switch (x.QueryType)
            {
                case ClientQueryType.RealName:
                    q = OaQuery.RealName;
                    var p = v.Peer(x.To);
                    if (p != null && !string.IsNullOrEmpty(p.RealName))
                    {
                        r.Answers.Add(Incoming.RealName(p, v.Callsign));
                        if (p.IsAircraft)
                            return;
                        // A controller's answer also names its sectors.
                    }
                    break;
                case ClientQueryType.Capabilities:
                    q = OaQuery.Caps;
                    break;
                case ClientQueryType.ATIS:
                    q = OaQuery.Atis;
                    break;
                case ClientQueryType.INF:
                    q = OaQuery.Info;
                    break;
                case ClientQueryType.COM1Freq:
                    q = OaQuery.Com1;
                    break;
                default:
                    return;
            }
            r.Messages.Add(To(v, x.To, new OaMessage { Type = OaMessageType.Query, Op = (int)q, Args = args.ToArray() }));
        }

        // Whom a question to the server is about: also the own session, which is nobody's peer.
        private static OaMessage Subject(IView v, string callsign, OaMessage m)
        {
            if (callsign != v.Callsign)
                return Target(v, callsign, m);
            m.TargetName = callsign;
            return m;
        }

        private static void Reply(IView v, PDUClientQueryResponse x, Sent r)
        {
            if (x.To == Server)
            {
                r.Dropped = Openfsd.Text.LogDroppedServerAsksNot;
                return;
            }
            var args = (x.Payload ?? new List<string>()).Select(a => a ?? "").ToArray();
            if (x.QueryType == ClientQueryType.ATIS)
            {
                int op;
                switch (args.Length > 0 ? args[0] : "")
                {
                    case "A": op = OaAtisOp.Letter; break;
                    case "T": op = OaAtisOp.Line; break;
                    case "Z": op = OaAtisOp.Logoff; break;
                    case "E": op = OaAtisOp.End; break;
                    default: return;
                }
                r.Messages.Add(To(v, x.To, new OaMessage
                {
                    Type = OaMessageType.Atis,
                    Op = op,
                    Text = string.Join(":", args.Skip(1).ToArray()),
                }));
                return;
            }
            OaQuery q;
            switch (x.QueryType)
            {
                case ClientQueryType.RealName: q = OaQuery.RealName; break;
                case ClientQueryType.Capabilities: q = OaQuery.Caps; break;
                case ClientQueryType.COM1Freq: q = OaQuery.Com1; break;
                default: return;
            }
            r.Messages.Add(To(v, x.To, new OaMessage { Type = OaMessageType.Reply, Op = (int)q, Args = args }));
        }

        private static void PlaneInfo(IView v, PDUPlaneInfoRequest x, Sent r)
        {
            var p = v.Peer(x.To);
            if (p != null && !string.IsNullOrEmpty(p.Aircraft))
                r.Answers.Add(Incoming.Plane(p, v.Callsign)); // the type shows at once; the livery follows
            r.Messages.Add(To(v, x.To, new OaMessage { Type = OaMessageType.PlaneRequest }));
        }

        private static OaMessage Plan(IView v, PDUFlightPlanAmendment x)
        {
            return Target(v, x.Callsign, new OaMessage
            {
                Type = OaMessageType.FlightPlan,
                Op = OaPlanOp.Amend,
                Dest = OaDest.Server,
                Plan = new OaPlan
                {
                    Rules = x.Rules.ToICAOString(),
                    Aircraft = x.Equipment,
                    Tas = x.TAS,
                    Dep = x.DepAirport,
                    DepTime = x.EstimatedDepTime,
                    ActDepTime = x.ActualDepTime,
                    Alt = x.CruiseAlt,
                    Dest = x.DestAirport,
                    HrsEnroute = x.HoursEnroute,
                    MinEnroute = x.MinutesEnroute,
                    HrsFuel = x.FuelAvailHours,
                    MinFuel = x.FuelAvailMinutes,
                    Alternate = x.AltAirport,
                    Remarks = x.Remarks,
                    Route = x.Route,
                },
            });
        }
    }
}
