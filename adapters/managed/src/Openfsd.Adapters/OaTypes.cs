// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The typed interface's data, as the glue uses it. src/adapter/adapter.h says what each field means;
// the names here follow it.
using System;
using System.Runtime.InteropServices;

namespace Openfsd.Adapters
{
    public enum OaRole { Pilot = 1, Atc = 2, Observer = 3 }

    public static class OaXpdr
    {
        public const int Standby = 0, ModeC = 1, Ident = 2;
    }

    [Flags]
    public enum OaLights
    {
        Nav = 0x01, Beacon = 0x02, Strobe = 0x04, Landing = 0x08, Taxi = 0x10, Logo = 0x20, Wing = 0x40, Other = 0x80
    }

    [Flags]
    public enum OaAircraftConfig { GearDown = 0x01, Spoilers = 0x02, Reversers = 0x04 }

    public enum OaDest
    {
        Server = 0, Peer = 1, All = 2, Supervisors = 3, AllAtc = 4, AllPilots = 5, Frequency = 6, AtcChat = 7,
        AtcNearby = 8, Nearby = 9
    }

    public enum OaMessageType
    {
        Text = 1, Notice, Error, Query, Reply, PlaneRequest, PlaneInfo, Atis, AtcConfig, Handoff, Pointout, AtcData,
        Squawk, FlightPlan, PlanRequest, MetarRequest, Metar, Kill, VoiceMute
    }

    public static class OaNoticeOp
    {
        public const int Motd = 1, Info = 2, Warning = 3, Maintenance = 4;
    }

    public static class OaAtisOp
    {
        public const int Letter = 1, Line = 2, Logoff = 3, Voice = 4, End = 5;
    }

    public static class OaHandoffOp
    {
        public const int Request = 1, Accept = 2, Refuse = 3, Cancel = 4;
    }

    public static class OaPlanOp
    {
        public const int File = 1, Amend = 2, Answer = 3;
    }

    public enum OaQuery
    {
        Other = 0, Atc = 1, Caps = 2, Com1 = 3, RealName = 4, Server = 5, Atis = 6, Ip = 7, Info = 8, FlightPlan = 9,
        Ipc = 10, Acc = 11, NewInfo = 12, NewAtis = 13, SimData = 14
    }

    public enum OaAtcOp
    {
        WhoHas = 1, IHave = 2, InitTrack = 3, DropTrack = 4, TrackAccepted = 5, TempAlt = 6, FinalAlt = 7, Beacon = 8,
        Scratchpad = 9, VoiceType = 10, GlobalData = 11, Estimate = 12, PushDep = 13, Strip = 14, Relief = 15,
        ReliefCancel = 16, Help = 17, HelpCancel = 18
    }

    public enum OaEventType
    {
        Connecting = 1, Online, Reconnecting, Offline, PeerAppear, PeerRenamed, PeerChanged, PeerLeave, Position, Message,
        Sweatbox, // Code: OaSbxState; Flags: 1 this account may operate, 2 administer
        Voice, Talk, Transmit, VoiceKey, VoiceDevices, // after OaVoice.Start only
        Language // Text: the tag of the language of everything from now on
    }

    public static class OaOffline
    {
        public const int Requested = 0, Refused = 1, Killed = 2, Unreachable = 3, Error = 4;
    }

    public static class OaLeave
    {
        public const int OutOfView = 1, LoggedOff = 2, Killed = 3, TimedOut = 4;
    }

    // oa_pose: where an aircraft is now. For a controller only lat and lon are set.
    [StructLayout(LayoutKind.Sequential)]
    public unsafe struct OaPose
    {
        public double lat, lon;
        public double alt_ft;
        public double pressure_alt_ft;
        public double pitch, bank, heading;
        public double vn, ve, vu;
        public double pitch_rate, bank_rate, yaw_rate;
        public double gs_kt, track;
        public int on_ground;
        public int paused;
        public int teleported;
        public int squawk;
        public int xpdr;
        public int lights, config;
        public int flaps;
        public int engines;
        public uint age_ms;
        public double ground_alt_ft;
        public int have_ground;
        internal fixed int reserved[5];
    }

    // oa_own: the own aircraft, one simulator frame. OaSession.SetOwn sets the size.
    [StructLayout(LayoutKind.Sequential)]
    public struct OaOwn
    {
        internal uint size;
        public int have_velocity;
        public double lat, lon, alt_ft;
        public double pitch, bank, heading;
        public double vn, ve, vu;
        public double pitch_rate, bank_rate, yaw_rate;
        public int on_ground, paused, teleported;
        public int squawk, xpdr;
        public int lights, config, flaps, engines;
        public int have_pressure_alt;
        public double pressure_alt_ft;
        public double ground_alt_ft;
        public int have_ground;
        internal int reserved;
    }

    public sealed class OaPeer
    {
        public ulong Session;
        public uint Cid;
        public uint SimType;
        public OaRole Kind;
        public int Rating;
        public bool Verified;
        public string Callsign;  // unique in this session: what the client shows and addresses
        public string Label;     // what the peer's user chose
        public string Aircraft;
        public string RealName;

        public bool IsAircraft
        {
            get { return Kind == OaRole.Pilot; }
        }
    }

    public sealed class OaPlan
    {
        public string Rules = "", Aircraft = "", Tas = "", Dep = "", DepTime = "", ActDepTime = "", Alt = "", Dest = "";
        public string HrsEnroute = "", MinEnroute = "", HrsFuel = "", MinFuel = "", Alternate = "", Remarks = "", Route = "";
    }

    // oa_msg, both directions. Received strings are never null.
    public sealed class OaMessage
    {
        public OaMessageType Type;
        public ulong From, To, Target;
        public int Op;
        public OaDest Dest;
        public int Code;
        public int Flags;
        public int Facility;
        public uint RangeNm;
        public uint Revision;
        public uint[] FreqKhz = new uint[0];
        public string FromName, ToName, TargetName;
        public string Name;
        public string Text;
        public OaPlan Plan;
        public string[] Args = new string[0];
    }

    public sealed class OaEvent
    {
        public OaEventType Type;
        public int Code;
        public int Error;
        public int Flags;
        public bool Again;       // Online after Reconnecting: the client was connected all along
        public ulong Session;
        public OaPeer Peer;      // peer events and Position
        public OaPose Pose;      // PeerAppear of an aircraft; Position (a controller's: lat and lon)
        public string Text;
        public OaMessage Message;
        public OaVoiceEvent Voice; // Voice, Talk, Transmit, VoiceKey and VoiceDevices
    }

    public sealed class OaLogin
    {
        public OaRole Role = OaRole.Pilot;
        public string Callsign;
        public string Password = "";
        public string RealName = "";
        public uint Cid;
        public int Rating = 1;
        public uint SimType;
    }

    public sealed class OaController
    {
        public int Facility;
        public uint RangeNm;
        public uint[] FreqKhz = new uint[0]; // up to 8, the primary first; empty: none yet
        public double[] Lat = new double[0]; // up to 4 visibility centres, the position first
        public double[] Lon = new double[0];
    }

    public enum OaState { Offline = 0, Connecting = 1, Online = 2, Reconnecting = 3 }

    public struct OaStatus
    {
        public OaState State;
        public bool Holding, DeviceLogin;
        public uint Peers, PeersDirect, RttMs;
        public float DemandHz;
        public ulong Events, MessagesIn, MessagesOut, StatesIn, StatesOut, Reconnects, Resumes;
        public string Callsign;
    }
}
