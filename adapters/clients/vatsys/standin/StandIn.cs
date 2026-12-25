// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Stand-ins for the public types of the client's network library that the glue uses, written from its
// public signatures; tools/check compares them with the real one. Two uses: the glue is compiled against
// this library, which has the real one's name, so that a build needs no file of the client's; and the
// translation is tested with it without running any of the client's code. Never shipped: at run time the
// client's own library is there.
using System;
using System.Collections.Generic;

namespace RossCarlson.Vatsim.Network
{
    public enum NetworkError { Ok, CallsignInUse, CallsignInvalid, AlreadyRegistered, SyntaxError, PDUSourceInvalid, InvalidLogon, NoSuchCallsign, NoFlightPlan, NoWeatherProfile, InvalidProtocolRevision, RequestedLevelTooHigh, ServerFull, CertificateSuspended, InvalidControl, InvalidPositionForRating, UnauthorizedSoftware, AuthenticationResponseTimeout, InvalidClientVersion }
    public enum NetworkRating { OBS = 1, S1, S2, S3, C1, C2, C3, I1, I2, I3, SUP, ADM }
    public enum NetworkFacility { OBS, FSS, DEL, GND, TWR, APP, CTR }
    public enum ClientQueryType { Unknown, IsValidATC, Capabilities, COM1Freq, RealName, Server, ATIS, PublicIP, INF, FlightPlan, IPC, RequestRelief, CancelRequestRelief, RequestHelp, CancelRequestHelp, WhoHas, InitiateTrack, AcceptHandoff, DropTrack, SetFinalAltitude, SetTempAltitude, SetBeaconCode, SetScratchpad, SetVoiceType, AircraftConfiguration, NewInfo, NewATIS, Estimate, SetGlobalData }
    public enum SharedStateType { Unknown, Scratchpad, BeaconCode, VoiceType, TempAlt, GlobalData }
    public enum FlightRules { IFR, VFR, DVFR, SVFR }
    public enum LandLineType { A } public enum LandLineCommand { A } public enum ProtocolRevision { A }
    public class ClientProperties { public ClientProperties(string name, Version ver, ushort clientID, string key) { } }
    public class NetworkServerInfo { public string Name { get; set; } public string Address { get; set; } }
    public class FSDSession { }
    public class NetworkEventArgs : EventArgs { public NetworkEventArgs(object userData) { } }
    public class NetworkErrorEventArgs : EventArgs { public NetworkErrorEventArgs(string error, object userData) { } }
    public class DataReceivedEventArgs<T> : EventArgs { public T PDU { get; } public DataReceivedEventArgs(T pdu, object userData) { PDU = pdu; } }
    public static class FlightRulesExtensions
    {
        public static string ToICAOString(this FlightRules r) { return r == FlightRules.IFR ? "I" : "V"; }
    }
}

namespace RossCarlson.Vatsim.Network.PDU
{
    public abstract class PDUBase
    {
        public string From { get; set; }
        public string To { get; set; }
        protected PDUBase(string from, string to) { From = from; To = to; }
    }
    public class PDUATCPosition : PDUBase
    {
        public int[] Frequencies { get; set; } public NetworkFacility Facility { get; set; } public int VisibilityRange { get; set; }
        public NetworkRating Rating { get; set; } public double Lat { get; set; } public double Lon { get; set; }
        public PDUATCPosition(string from, int[] freqs, NetworkFacility facility, int visRange, NetworkRating rating, double lat, double lon) : base(from, "") { Frequencies = freqs; Facility = facility; VisibilityRange = visRange; Rating = rating; Lat = lat; Lon = lon; }
    }
    public class PDUPilotPosition : PDUBase
    {
        public int SquawkCode { get; set; } public bool IsSquawkingCharlie { get; set; } public bool IsIdenting { get; set; } public NetworkRating Rating { get; set; }
        public double Lat { get; set; } public double Lon { get; set; } public int TrueAltitude { get; set; } public int PressureAltitude { get; set; }
        public int GroundSpeed { get; set; } public double Pitch { get; set; } public double Heading { get; set; } public double Bank { get; set; }
        public PDUPilotPosition(string from, int txCode, bool squawkingModeC, bool identing, NetworkRating rating, double lat, double lon, int trueAlt, int pressureAlt, int gs, double pitch, double heading, double bank) : base(from, "") { SquawkCode = txCode; IsSquawkingCharlie = squawkingModeC; IsIdenting = identing; Rating = rating; Lat = lat; Lon = lon; TrueAltitude = trueAlt; PressureAltitude = pressureAlt; GroundSpeed = gs; Pitch = pitch; Heading = heading; Bank = bank; }
    }
    public class PDUSecondaryVisCenter : PDUBase { public PDUSecondaryVisCenter(string from, int index, double lat, double lon) : base(from, "") { } }
    public class PDUTextMessage : PDUBase { public string Message { get; set; } public PDUTextMessage(string from, string to, string message) : base(from, to) { Message = message; } }
    public class PDUATCMessage : PDUBase { public string Message { get; set; } public PDUATCMessage(string from, string message) : base(from, "@49999") { Message = message; } }
    public class PDUBroadcastMessage : PDUBase { public string Message { get; set; } public PDUBroadcastMessage(string from, string message) : base(from, "*") { Message = message; } }
    public class PDUWallop : PDUBase { public string Message { get; set; } public PDUWallop(string from, string message) : base(from, "*S") { Message = message; } }
    public class PDURadioMessage : PDUBase { public int[] Frequencies { get; set; } public string Message { get; set; } public PDURadioMessage(string from, int[] freqs, string message) : base(from, "") { Frequencies = freqs; Message = message; } }
    public class PDUClientQuery : PDUBase { public ClientQueryType QueryType { get; set; } public List<string> Payload { get; set; } public PDUClientQuery(string from, string to, ClientQueryType queryType) : base(from, to) { QueryType = queryType; Payload = new List<string>(); } public PDUClientQuery(string from, string to, ClientQueryType queryType, List<string> payload) : base(from, to) { QueryType = queryType; Payload = payload; } }
    public class PDUClientQueryResponse : PDUBase { public ClientQueryType QueryType { get; set; } public List<string> Payload { get; set; } public PDUClientQueryResponse(string from, string to, ClientQueryType queryType, List<string> payload) : base(from, to) { QueryType = queryType; Payload = payload; } }
    public class PDUSharedState : PDUBase { public SharedStateType SharedStateType { get; set; } public string Target { get; set; } public string Value { get; set; } public PDUSharedState(string from, string to, SharedStateType sharedStateType, string target, string value) : base(from, to) { SharedStateType = sharedStateType; Target = target; Value = value; } }
    public class PDUHandoff : PDUBase { public string Target { get; set; } public PDUHandoff(string from, string to, string target) : base(from, to) { Target = target; } }
    public class PDUHandoffAccept : PDUBase { public string Target { get; set; } public PDUHandoffAccept(string from, string to, string target) : base(from, to) { Target = target; } }
    public class PDUHandoffCancelled : PDUBase { public string Target { get; set; } public PDUHandoffCancelled(string from, string to, string target) : base(from, to) { Target = target; } }
    public class PDUIHaveTarget : PDUBase { public string Target { get; set; } public PDUIHaveTarget(string from, string to, string target) : base(from, to) { Target = target; } }
    public class PDUFlightStrip : PDUBase { public string Target { get; set; } public string FormatID { get; set; } public List<string> Annotations { get; set; } public PDUFlightStrip(string from, string to, string target, string formatID, List<string> annotations) : base(from, to) { Target = target; FormatID = formatID; Annotations = annotations; } }
    public class PDUFlightPlan : PDUBase
    {
        public FlightRules Rules { get; set; } public string Equipment { get; set; } public string TAS { get; set; } public string DepAirport { get; set; } public string EstimatedDepTime { get; set; } public string ActualDepTime { get; set; } public string CruiseAlt { get; set; } public string DestAirport { get; set; }
        public string HoursEnroute { get; set; } public string MinutesEnroute { get; set; } public string FuelAvailHours { get; set; } public string FuelAvailMinutes { get; set; } public string AltAirport { get; set; } public string Remarks { get; set; } public string Route { get; set; }
        public PDUFlightPlan(string from, string to, FlightRules rules, string equipment, string tas, string depAirport, string estimatedDepTime, string actualDepTime, string cruiseAlt, string destAirport, string hoursEnroute, string minutesEnroute, string fuelAvailHours, string fuelAvailMinutes, string altAirport, string remarks, string route) : base(from, to) { Rules = rules; Equipment = equipment; TAS = tas; DepAirport = depAirport; EstimatedDepTime = estimatedDepTime; ActualDepTime = actualDepTime; CruiseAlt = cruiseAlt; DestAirport = destAirport; HoursEnroute = hoursEnroute; MinutesEnroute = minutesEnroute; FuelAvailHours = fuelAvailHours; FuelAvailMinutes = fuelAvailMinutes; AltAirport = altAirport; Remarks = remarks; Route = route; }
    }
    public class PDUFlightPlanAmendment : PDUFlightPlan { public string Callsign { get; set; } public PDUFlightPlanAmendment(string from, string to, string callsign, FlightRules rules, string equipment, string tas, string depAirport, string estimatedDepTime, string actualDepTime, string cruiseAlt, string destAirport, string hoursEnroute, string minutesEnroute, string fuelAvailHours, string fuelAvailMinutes, string altAirport, string remarks, string route) : base(from, to, rules, equipment, tas, depAirport, estimatedDepTime, actualDepTime, cruiseAlt, destAirport, hoursEnroute, minutesEnroute, fuelAvailHours, fuelAvailMinutes, altAirport, remarks, route) { Callsign = callsign; } }
    public class PDUMetarRequest : PDUBase { public string Station { get; set; } public PDUMetarRequest(string from, string station) : base(from, "SERVER") { Station = station; } }
    public class PDUMetarResponse : PDUBase { public string Metar { get; set; } public PDUMetarResponse(string to, string metar) : base("SERVER", to) { Metar = metar; } }
    public class PDUPlaneInfoRequest : PDUBase { public PDUPlaneInfoRequest(string from, string to) : base(from, to) { } }
    public class PDUPlaneInfoResponse : PDUBase { public string Equipment { get; set; } public string Airline { get; set; } public string Livery { get; set; } public string CSL { get; set; } public PDUPlaneInfoResponse(string from, string to, string equipment, string airline, string livery, string csl) : base(from, to) { Equipment = equipment; Airline = airline; Livery = livery; CSL = csl; } }
    public class PDUServerIdentification : PDUBase { public PDUServerIdentification(string from, string to, string version, string initialChallengeKey) : base(from, to) { } }
    public class PDUKillRequest : PDUBase { public string Reason { get; set; } public PDUKillRequest(string from, string victim, string reason) : base(from, victim) { Reason = reason; } }
    public class PDUDeleteATC : PDUBase { public string CID { get; set; } public PDUDeleteATC(string from, string cid) : base(from, "") { CID = cid; } }
    public class PDUDeletePilot : PDUBase { public string CID { get; set; } public PDUDeletePilot(string from, string cid) : base(from, "") { CID = cid; } }
    public class PDUProtocolError : PDUBase { public NetworkError ErrorType { get; set; } public string Param { get; set; } public string Message { get; set; } public bool Fatal { get; set; } public PDUProtocolError(string from, string to, NetworkError type, string param, string msg, bool fatal) : base(from, to) { ErrorType = type; Param = param; Message = msg; Fatal = fatal; } }
    public class PDUClientIdentification : PDUBase { public PDUClientIdentification(string from, ushort clientID, string clientName, int majorVersion, int minorVersion, string cid, string sysUID, string initialChallenge) : base(from, "SERVER") { } }
    public class PDUAddATC : PDUBase { public PDUAddATC(string callsign, string realName, string cid, string password, NetworkRating rating, ProtocolRevision proto) : base(callsign, "SERVER") { } }
    public class PDULandLineCommand : PDUBase { public PDULandLineCommand(string from, string to, LandLineType landLineType, LandLineCommand cmd) : base(from, to) { } }
}
