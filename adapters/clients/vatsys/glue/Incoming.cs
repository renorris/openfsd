// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// openfsd events as the typed objects vatSys's network class takes. Pure: tested without the client
// (../tests). Nothing here is ever a line of text; the client's handlers get the objects themselves.
using System;
using System.Collections.Generic;
using System.Linq;
using Openfsd.Adapters;
using RossCarlson.Vatsim.Network;
using RossCarlson.Vatsim.Network.PDU;

namespace Openfsd.Vatsys
{
    internal sealed class Received
    {
        public readonly List<PDUBase> Objects = new List<PDUBase>();
        // An offer to me was taken back: the client has no notification for it.
        public string OfferWithdrawn, OfferFrom;
        public string Dropped;   // known, and why the client gets nothing
        public bool Unknown;
    }

    internal static class Incoming
    {
        private const string Server = Outgoing.Server;

        // Everything this class (or the links) gives the client: each must have its event.
        public static readonly Type[] Types =
        {
            typeof(PDUPilotPosition), typeof(PDUATCPosition), typeof(PDUDeletePilot), typeof(PDUDeleteATC),
            typeof(PDUClientQuery), typeof(PDUClientQueryResponse), typeof(PDUPlaneInfoResponse), typeof(PDUTextMessage),
            typeof(PDURadioMessage), typeof(PDUBroadcastMessage), typeof(PDUWallop), typeof(PDUATCMessage),
            typeof(PDUProtocolError), typeof(PDUHandoff), typeof(PDUHandoffAccept), typeof(PDUHandoffCancelled),
            typeof(PDUIHaveTarget), typeof(PDUSharedState), typeof(PDUFlightPlan), typeof(PDUFlightPlanAmendment),
            typeof(PDUMetarResponse), typeof(PDUServerIdentification), typeof(PDUKillRequest),
        };

        // ---- traffic ----

        public static PDUPilotPosition Pilot(OaPeer p, OaPose o)
        {
            return new PDUPilotPosition(p.Callsign, o.squawk, o.xpdr != OaXpdr.Standby, o.xpdr == OaXpdr.Ident,
                Rating(p.Rating), o.lat, o.lon, Round(o.alt_ft), Round(o.pressure_alt_ft), Round(o.gs_kt),
                o.pitch, Turn(o.heading), o.bank);
        }

        // A controller or observer. Facility and frequencies follow in its own message; until then it
        // is an observer without a frequency, as the client shows someone who has not said more.
        public static PDUATCPosition Controller(OaPeer p, OaMessage config, double lat, double lon)
        {
            int facility = config != null ? config.Facility : 0;
            if (facility < 0 || facility > 6 || p.Kind == OaRole.Observer)
                facility = 0;
            return new PDUATCPosition(p.Callsign, Freq.FromKhz(config != null ? config.FreqKhz : null), (NetworkFacility)facility,
                config != null ? (int)Math.Min(config.RangeNm, 10000u) : 0, Rating(p.Rating), lat, lon);
        }

        public static PDUBase Leave(OaPeer p)
        {
            return p.IsAircraft ? (PDUBase)new PDUDeletePilot(p.Callsign, p.Cid.ToString()) : new PDUDeleteATC(p.Callsign, p.Cid.ToString());
        }

        // The name alone: a controller's own answer also has its sectors, which must not be wiped.
        public static PDUBase RealName(OaPeer p, string me)
        {
            return new PDUClientQueryResponse(p.Callsign, me, ClientQueryType.RealName, new List<string> { SafeText.Line(p.RealName, 100) });
        }

        public static PDUBase Plane(OaPeer p, string me)
        {
            return new PDUPlaneInfoResponse(p.Callsign, me, SafeText.Line(p.Aircraft, 32), "", "", "");
        }

        private static NetworkRating Rating(int r)
        {
            return (NetworkRating)(r >= 1 && r <= 12 ? r : 1);
        }

        private static int Round(double d)
        {
            return double.IsNaN(d) || d < -100000 || d > 1000000 ? 0 : (int)Math.Round(d);
        }

        private static double Turn(double d)
        {
            d = double.IsNaN(d) || double.IsInfinity(d) ? 0 : d % 360.0;
            return d < 0 ? d + 360.0 : d;
        }

        // ---- messages ----

        public static Received Map(OaMessage m, IView v)
        {
            var r = new Received();
            Map(m, v, r);
            if (r.Objects.Count == 0 && r.OfferWithdrawn == null && r.Dropped == null)
                r.Unknown = true;
            return r;
        }

        private static void Map(OaMessage m, IView v, Received r)
        {
            string me = v.Callsign;
            string from = m.From == 0 || string.IsNullOrEmpty(m.FromName) ? Server : m.FromName.ToUpperInvariant();
            string acid = (m.TargetName ?? "").ToUpperInvariant();
            switch (m.Type)
            {
                case OaMessageType.Text:
                    Text(m, from, me, r);
                    break;
                case OaMessageType.Notice:
                    Say(r, me, m.Text);
                    if (r.Objects.Count == 0)
                        r.Dropped = Openfsd.Text.LogDroppedEmptyNotice;
                    break;
                case OaMessageType.Error:
                    Error(m, me, acid, r);
                    break;
                case OaMessageType.Query:
                    Query(m, v, from, me, r);
                    break;
                case OaMessageType.Reply:
                    Reply(m, from, me, acid, r);
                    break;
                case OaMessageType.PlaneRequest:
                    r.Dropped = Openfsd.Text.LogDroppedNoAircraft;
                    break;
                case OaMessageType.PlaneInfo:
                    var kv = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                    for (int i = 0; i + 1 < m.Args.Length; i += 2)
                        kv[m.Args[i]] = SafeText.Line(m.Args[i + 1], 64);
                    r.Objects.Add(new PDUPlaneInfoResponse(from, me, Of(kv, "EQUIPMENT"), Of(kv, "AIRLINE"), Of(kv, "LIVERY"), Of(kv, "CSL")));
                    break;
                case OaMessageType.Atis:
                    Atis(m, from, me, r);
                    break;
                case OaMessageType.Handoff:
                    Handoff(m, v, from, me, acid, r);
                    break;
                case OaMessageType.Pointout:
                    r.Dropped = Openfsd.Text.LogDroppedNoPointOuts;
                    break;
                case OaMessageType.AtcData:
                    Data(m, from, me, acid, r);
                    break;
                case OaMessageType.Squawk:
                    r.Dropped = Openfsd.Text.LogDroppedForPilots;
                    break;
                case OaMessageType.FlightPlan:
                    if (m.Plan == null || acid.Length == 0)
                        r.Dropped = Openfsd.Text.LogDroppedPlanUnnamed;
                    else
                        r.Objects.Add(Plan(m.Plan, m.Op, acid, me));
                    break;
                case OaMessageType.Metar:
                    string station = (m.Name ?? "").Trim().ToUpperInvariant(), metar = SafeText.Line(m.Text);
                    // The client takes the station from the text's first word.
                    if (station.Length > 0 && !metar.StartsWith(station, StringComparison.OrdinalIgnoreCase) &&
                        !metar.StartsWith("METAR ", StringComparison.Ordinal) && !metar.StartsWith("SPECI ", StringComparison.Ordinal))
                        metar = station + " " + metar;
                    r.Objects.Add(new PDUMetarResponse(me, metar));
                    break;
            }
        }

        private static string Of(Dictionary<string, string> kv, string key)
        {
            string s;
            return kv.TryGetValue(key, out s) ? s : "";
        }

        private static void Say(Received r, string me, string text)
        {
            foreach (string l in SafeText.Lines(text))
                r.Objects.Add(new PDUTextMessage(Server, me, l));
        }

        private static void Text(OaMessage m, string from, string me, Received r)
        {
            string text = SafeText.Line(m.Text);
            if (text.Length == 0)
            {
                r.Dropped = Openfsd.Text.LogDroppedEmptyText;
                return;
            }
            switch (m.Dest)
            {
                case OaDest.Peer:
                case OaDest.Server:
                    if (from == Server)
                        Say(r, me, m.Text);
                    else
                        r.Objects.Add(new PDUTextMessage(from, me, text));
                    break;
                case OaDest.Frequency:
                    r.Objects.Add(new PDURadioMessage(from, Freq.FromKhz(m.FreqKhz, true), text));
                    break;
                case OaDest.All:
                case OaDest.AllAtc:
                    r.Objects.Add(new PDUBroadcastMessage(from, text));
                    break;
                case OaDest.Supervisors:
                    r.Objects.Add(new PDUWallop(from, text));
                    break;
                case OaDest.AtcChat:
                case OaDest.AtcNearby:
                case OaDest.Nearby:
                    r.Objects.Add(new PDUATCMessage(from, text));
                    break;
                case OaDest.AllPilots:
                    r.Dropped = Openfsd.Text.LogDroppedForPilots;
                    break;
            }
        }

        // The client logs itself off for most error numbers, and deletes a flight's data for two of
        // them. So it gets a number only where its handling is right; the rest is text for the user, or
        // only logged when the question was the client's own.
        private static void Error(OaMessage m, string me, string acid, Received r)
        {
            string about = acid.Length > 0 ? acid : (m.Name ?? "").Trim().ToUpperInvariant();
            var refused = (OaMessageType)m.Op;
            string why = SafeText.Line(m.Text, 300);
            if (m.Code == (int)NetworkError.NoFlightPlan && about.Length > 0 && refused != OaMessageType.FlightPlan ||
                m.Code == (int)NetworkError.NoSuchCallsign && refused == OaMessageType.PlanRequest && about.Length > 0)
            {
                r.Objects.Add(new PDUProtocolError(Server, me, (NetworkError)m.Code, about, why, false));
                return;
            }
            if (m.Code == (int)NetworkError.NoWeatherProfile || refused == OaMessageType.MetarRequest)
            {
                r.Objects.Add(new PDUProtocolError(Server, me, NetworkError.NoWeatherProfile, about, why, false));
                return;
            }
            switch (refused)
            {
                case OaMessageType.Query:
                case OaMessageType.Reply:
                case OaMessageType.PlaneRequest:
                case OaMessageType.PlaneInfo:
                case OaMessageType.Atis:
                case OaMessageType.PlanRequest:
                case OaMessageType.AtcData:
                    r.Dropped = Openfsd.Text.LogDroppedRefused(refused.ToString(), about, why);
                    return;
            }
            if (m.Code == (int)NetworkError.NoSuchCallsign)
                why = about.Length > 0 ? Openfsd.Text.MessageNotOnline(about) : Openfsd.Text.MessageSomeNotOnline;
            else if (m.Code == 32)
                why = Openfsd.Text.MessageTooMany;
            else if (why.Length == 0)
                why = Openfsd.Text.MessageRefused(m.Code);
            r.Objects.Add(new PDUTextMessage(Server, me, why));
        }

        private static void Query(OaMessage m, IView v, string from, string me, Received r)
        {
            ClientQueryType t;
            switch ((OaQuery)m.Op)
            {
                case OaQuery.RealName: t = ClientQueryType.RealName; break;
                case OaQuery.Caps: t = ClientQueryType.Capabilities; break;
                case OaQuery.Atis: t = ClientQueryType.ATIS; break;
                case OaQuery.Com1: t = ClientQueryType.COM1Freq; break;
                case OaQuery.Acc: t = ClientQueryType.AircraftConfiguration; break;
                case OaQuery.Info:
                    // Its answer has the account's number and name: for supervisors only.
                    var p = v.Peer(from);
                    if (p == null || p.Rating < 11)
                    {
                        r.Dropped = Openfsd.Text.LogDroppedForSupervisors;
                        return;
                    }
                    t = ClientQueryType.INF;
                    break;
                default:
                    r.Dropped = Openfsd.Text.LogDroppedNotAnswered(m.Op);
                    return;
            }
            r.Objects.Add(new PDUClientQuery(from, me, t, m.Args.Select(a => a ?? "").ToList()));
        }

        private static void Reply(OaMessage m, string from, string me, string acid, Received r)
        {
            var args = m.Args.Select(a => SafeText.Line(a, 200)).ToList();
            switch ((OaQuery)m.Op)
            {
                case OaQuery.Atc:
                    if (from == Server && args.Count > 0)
                        r.Objects.Add(new PDUClientQueryResponse(Server, me, ClientQueryType.IsValidATC, new List<string>
                        {
                            args[0] == "Y" ? "Y" : "N",
                            acid.Length > 0 ? acid : args.Count > 1 ? args[1].ToUpperInvariant() : me,
                        }));
                    else
                        r.Dropped = Openfsd.Text.LogDroppedServerOnly;
                    break;
                case OaQuery.Caps:
                    r.Objects.Add(new PDUClientQueryResponse(from, me, ClientQueryType.Capabilities, args));
                    break;
                case OaQuery.RealName:
                    r.Objects.Add(new PDUClientQueryResponse(from, me, ClientQueryType.RealName, args));
                    break;
                case OaQuery.Com1:
                    r.Objects.Add(new PDUClientQueryResponse(from, me, ClientQueryType.COM1Freq, args));
                    break;
                case OaQuery.Info:
                    // The client reads these details from a private message.
                    if (args.Count > 0)
                        r.Objects.Add(new PDUTextMessage(from, me, string.Join(" ", args.ToArray())));
                    else
                        r.Dropped = Openfsd.Text.LogDroppedEmptyReply;
                    break;
                default:
                    r.Dropped = Openfsd.Text.LogDroppedNotAsked(m.Op);
                    break;
            }
        }

        private static void Atis(OaMessage m, string from, string me, Received r)
        {
            string part;
            switch (m.Op)
            {
                case OaAtisOp.Letter: part = "A"; break;
                case OaAtisOp.Line: part = "T"; break;
                case OaAtisOp.Logoff: part = "Z"; break;
                case OaAtisOp.End: part = "E"; break;
                default:
                    r.Dropped = Openfsd.Text.LogDroppedNoVoiceServer;
                    return;
            }
            r.Objects.Add(new PDUClientQueryResponse(from, me, ClientQueryType.ATIS, new List<string> { part, SafeText.Line(m.Text, 300) }));
        }

        private static void Handoff(OaMessage m, IView v, string from, string me, string acid, Received r)
        {
            string to = string.IsNullOrEmpty(m.ToName) ? me : m.ToName.ToUpperInvariant();
            switch (m.Op)
            {
                case OaHandoffOp.Request:
                    r.Objects.Add(new PDUHandoff(from, to, acid));
                    break;
                case OaHandoffOp.Accept:
                    r.Objects.Add(new PDUHandoffAccept(from, to, acid));
                    break;
                case OaHandoffOp.Refuse:
                case OaHandoffOp.Cancel:
                    // FSD has one word for both, so a refusal may arrive as a cancellation: what it is
                    // depends on who has the aircraft.
                    if (v.TrackedByMe(acid))
                        r.Objects.Add(new PDUHandoffCancelled(from, to, acid));
                    else
                    {
                        r.OfferWithdrawn = acid;
                        r.OfferFrom = from;
                    }
                    break;
            }
        }

        private static readonly Dictionary<OaAtcOp, ClientQueryType> OpQueries =
            Outgoing.QueryOps.ToDictionary(kv => kv.Value, kv => kv.Key);

        private static void Data(OaMessage m, string from, string me, string acid, Received r)
        {
            var op = (OaAtcOp)m.Op;
            string value = m.Args.Length > 0 ? m.Args[0] ?? "" : "";
            if (op == OaAtcOp.IHave)
            {
                r.Objects.Add(new PDUIHaveTarget(from, me, acid));
                return;
            }
            if (op == OaAtcOp.PushDep || op == OaAtcOp.Strip)
            {
                r.Dropped = Openfsd.Text.LogDroppedNoStrips;
                return;
            }
            if (m.Dest == OaDest.Peer)
            {
                SharedStateType? s = null;
                switch (op)
                {
                    case OaAtcOp.Scratchpad: s = SharedStateType.Scratchpad; break;
                    case OaAtcOp.Beacon: s = SharedStateType.BeaconCode; break;
                    case OaAtcOp.VoiceType: s = SharedStateType.VoiceType; break;
                    case OaAtcOp.TempAlt: s = SharedStateType.TempAlt; break;
                    case OaAtcOp.GlobalData: s = SharedStateType.GlobalData; break;
                }
                if (s != null)
                {
                    r.Objects.Add(new PDUSharedState(from, me, s.Value, acid, value));
                    return;
                }
            }
            ClientQueryType t;
            if (!OpQueries.TryGetValue(op, out t))
                return;
            var payload = new List<string>();
            if (op < OaAtcOp.Relief)
            {
                payload.Add(acid);
                payload.AddRange(m.Args.Select(a => a ?? ""));
            }
            r.Objects.Add(new PDUClientQuery(from, m.Dest == OaDest.Peer ? me : Outgoing.Nearby, t, payload));
        }

        private static PDUBase Plan(OaPlan p, int op, string acid, string me)
        {
            FlightRules rules;
            switch ((p.Rules ?? "").Trim().ToUpperInvariant())
            {
                case "V": case "VFR": rules = FlightRules.VFR; break;
                case "D": case "DVFR": rules = FlightRules.DVFR; break;
                case "S": case "SVFR": rules = FlightRules.SVFR; break;
                default: rules = FlightRules.IFR; break;
            }
            string aircraft = SafeText.Line(p.Aircraft, 64), tas = SafeText.Line(p.Tas, 8), dep = Icao(p.Dep), dest = Icao(p.Dest),
                   etd = SafeText.Line(p.DepTime, 8), atd = SafeText.Line(p.ActDepTime, 8), alt = SafeText.Line(p.Alt, 16),
                   hrs = SafeText.Number(p.HrsEnroute, 99), min = SafeText.Number(p.MinEnroute, 59),
                   fuelHrs = SafeText.Number(p.HrsFuel, 99), fuelMin = SafeText.Number(p.MinFuel, 59),
                   alternate = Icao(p.Alternate), remarks = SafeText.Line(p.Remarks, 1000), route = SafeText.Line(p.Route, 2000);
            if (op == OaPlanOp.Amend)
                return new PDUFlightPlanAmendment(Server, me, acid, rules, aircraft, tas, dep, etd, atd, alt, dest, hrs, min,
                    fuelHrs, fuelMin, alternate, remarks, route);
            return new PDUFlightPlan(acid, me, rules, aircraft, tas, dep, etd, atd, alt, dest, hrs, min, fuelHrs, fuelMin,
                alternate, remarks, route);
        }

        private static string Icao(string s)
        {
            return SafeText.Line(s, 8).ToUpperInvariant();
        }
    }
}
