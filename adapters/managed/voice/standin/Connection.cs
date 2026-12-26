// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Stand-in for a library of the clients (see Shared.cs). Its own ways out throw: no test may get there.
using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Threading.Tasks;
using GeoVR.Shared;

#pragma warning disable 0067 // the events are raised by the bridge

namespace GeoVR.Connection
{
    public class ClientConnectionData
    {
        public bool IsConnected { get; set; }
        public bool ReceiveAudio { get; set; }
    }

    public class ClientConnection
    {
        private readonly ClientConnectionData connection = new ClientConnectionData();

        public ClientConnection(string apiServer)
        {
            ApiServerConnection = new ApiServerConnection(apiServer);
            VoiceServerTransmitQueue = new BlockingCollection<IMsgPackTypeName>();
            VoiceServerReceiveQueue = new BlockingCollection<IMsgPackTypeName>();
        }

        public BlockingCollection<IMsgPackTypeName> VoiceServerTransmitQueue { get; private set; }
        public BlockingCollection<IMsgPackTypeName> VoiceServerReceiveQueue { get; private set; }
        public bool IsConnected { get { return connection.IsConnected; } }

        public bool ReceiveAudio
        {
            get { return connection.ReceiveAudio; }
            set { connection.ReceiveAudio = value; }
        }

        public ApiServerConnection ApiServerConnection { get; private set; }

        public event EventHandler<ConnectedEventArgs> Connected;
        public event EventHandler<DisconnectedEventArgs> Disconnected;

        public Task Connect(string username, string password, string callsign, string client)
        {
            throw new InvalidOperationException("its own connect");
        }

        public Task Disconnect(string reason)
        {
            throw new InvalidOperationException("its own disconnect");
        }

        private Task GetVoiceCredentials(string callsign)
        {
            throw new InvalidOperationException("its own credentials");
        }

        private void ConnectToVoiceServer()
        {
            throw new InvalidOperationException("its own socket");
        }

        private void Reconnect()
        {
            throw new InvalidOperationException("its own reconnect");
        }
    }

    public class ApiServerConnection
    {
        public ApiServerConnection(string address)
        {
        }

        public Task Connect(string username, string password, string client)
        {
            return CheckExpiry();
        }

        public Task UpdateTransceivers(string callsign, List<TransceiverDto> transceivers)
        {
            return CheckExpiry();
        }

        public Task UpdateCrossCoupleGroups(string callsign, List<CrossCoupleGroupDto> crossCoupleGroups)
        {
            return CheckExpiry();
        }

        public Task<IEnumerable<StationDto>> GetAllAliasedStations()
        {
            throw new InvalidOperationException("its own request");
        }

        public Task AddOrUpdateBot(string callsign, PutBotRequestDto addBotRequestDto)
        {
            return CheckExpiry();
        }

        public Task RemoveBot(string callsign)
        {
            return CheckExpiry();
        }

        private Task CheckExpiry()
        {
            throw new InvalidOperationException("its own request");
        }
    }
}
