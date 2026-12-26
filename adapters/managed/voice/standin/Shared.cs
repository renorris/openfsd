// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Stand-in for a library of the clients: the declarations ours uses, to compile against and for the tests.
// Never shipped. voice/check compares them with the real ones.
using System;
using System.Collections.Generic;

namespace GeoVR.Shared
{
    public interface IMsgPackTypeName
    {
    }

    public interface IAudioDto
    {
    }

    public class TransceiverDto
    {
        public ushort ID { get; set; }
        public uint Frequency { get; set; }
        public double LatDeg { get; set; }
        public double LonDeg { get; set; }
        public double HeightMslM { get; set; }
        public double HeightAglM { get; set; }
    }

    public class RxTransceiverDto
    {
        public ushort ID { get; set; }
        public uint Frequency { get; set; }
        public float DistanceRatio { get; set; }
    }

    public class TxTransceiverDto
    {
        public ushort ID { get; set; }
    }

    public class CrossCoupleGroupDto
    {
        public ushort ID { get; set; }
        public List<ushort> TransceiverIDs { get; set; }
    }

    public class RadioRxDto : IMsgPackTypeName, IAudioDto
    {
        public string Callsign { get; set; }
        public uint SequenceCounter { get; set; }
        public byte[] Audio { get; set; }
        public bool LastPacket { get; set; }
        public List<RxTransceiverDto> Transceivers { get; set; }
    }

    public class RadioTxDto : IMsgPackTypeName, IAudioDto
    {
        public string Callsign { get; set; }
        public uint SequenceCounter { get; set; }
        public byte[] Audio { get; set; }
        public bool LastPacket { get; set; }
        public TxTransceiverDto[] Transceivers { get; set; }
    }

    public class PutBotRequestDto
    {
        public List<TransceiverDto> Transceivers { get; set; }
        public TimeSpan Interval { get; set; }
        public List<byte[]> OpusData { get; set; }
    }

    public class StationDto
    {
    }

    public class ConnectedEventArgs
    {
    }

    public class DisconnectedEventArgs
    {
        public string Reason { get; set; }
        public bool AutoReconnect { get; set; }
    }

    public class TransceiverReceivingCallsignsChangedEventArgs
    {
        public ushort TransceiverID { get; private set; }
        public List<string> ReceivingCallsigns { get; private set; }

        public TransceiverReceivingCallsignsChangedEventArgs(ushort transceiverID, List<string> receivingCallsigns)
        {
            TransceiverID = transceiverID;
            ReceivingCallsigns = receivingCallsigns;
        }
    }
}
