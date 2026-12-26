// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Stand-in for a library of the clients (see Shared.cs): enough of an engine to see that the hooks do what they
// should. A receiver has one voice here, and what it would play is in Played.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Threading.Tasks;
using GeoVR.Connection;
using GeoVR.Shared;
using NAudio.CoreAudioApi;
using NAudio.Wave;

namespace NAudio.CoreAudioApi
{
    internal sealed class MMDevice
    {
        public string FriendlyName;
    }
}

namespace NAudio.Wave
{
    internal sealed class WaveInEventArgs : EventArgs
    {
        public readonly byte[] Buffer;
        public readonly int BytesRecorded;

        public WaveInEventArgs(byte[] buffer, int bytes)
        {
            Buffer = buffer;
            BytesRecorded = bytes;
        }
    }
}

namespace GeoVR.Client
{
    public class BaseClient
    {
        protected ClientConnection Connection { get; private set; }
        public ApiServerConnection ApiServerConnection { get { return Connection.ApiServerConnection; } }
        public string Callsign { get; private set; }
        public bool IsConnected { get { return Connection.IsConnected; } }

        public event EventHandler<ConnectedEventArgs> Connected
        {
            add { Connection.Connected += value; }
            remove { Connection.Connected -= value; }
        }

        public event EventHandler<DisconnectedEventArgs> Disconnected
        {
            add { Connection.Disconnected += value; }
            remove { Connection.Disconnected -= value; }
        }

        internal ClientConnection Line { get { return Connection; } } // for tests

        public BaseClient(string apiServer)
        {
            Connection = new ClientConnection(apiServer);
        }

        public Task Connect(string username, string password, string callsign, string client)
        {
            Callsign = callsign;
            return Connection.Connect(username, password, callsign, client);
        }

        public Task Disconnect(string reason)
        {
            return Connection.Disconnect(reason);
        }

        public virtual void UpdateTransceivers(List<TransceiverDto> transceivers)
        {
            Connection.ApiServerConnection.UpdateTransceivers(Callsign, transceivers);
        }

        public void UpdateCrossCoupleGroups(List<CrossCoupleGroupDto> groups)
        {
            Connection.ApiServerConnection.UpdateCrossCoupleGroups(Callsign, groups);
        }
    }

    public class UserClient : BaseClient
    {
        private readonly List<Soundcard> soundcards = new List<Soundcard>();

        public UserClient(string apiServer, EventHandler<TransceiverReceivingCallsignsChangedEventArgs> eventHandler, bool enableSelcal = false)
            : base(apiServer)
        {
            Add(new Soundcard());
        }

        private void Add(Soundcard s)
        {
            s.RadioTxAvailable += Soundcard_RadioTxAvailable;
            soundcards.Add(s);
        }

        // For tests without hooks: what the hook of the next method would answer.
        internal Func<object, bool> Hook = e => true;

        private void Soundcard_RadioTxAvailable(object sender, SoundcardRadioTxAvailableEventArgs e)
        {
            if (Hook(e) && Connection.IsConnected)
                Connection.VoiceServerTransmitQueue.Add(e.RadioTx);
        }

        public void PTT(bool active)
        {
            PTT(soundcards[0], active);
        }

        [MethodImpl(MethodImplOptions.NoInlining)] // the engine's is too large for that
        public void PTT(Soundcard soundcard, bool active)
        {
            soundcard.PTT(active);
        }

        public Soundcard[] Soundcards { get { return soundcards.ToArray(); } }

        public bool BypassEffects
        {
            set
            {
                foreach (var s in soundcards)
                    s.BypassEffects = value;
            }
        }

        public bool Started { get; private set; }

        public void Start(string outputAudioDeviceName, List<ushort> transceiverIDs)
        {
            soundcards.Clear();
            Add(new Soundcard(null, outputAudioDeviceName));
            Start();
        }

        public void Start(string inputAudioDeviceName, string outputAudioDeviceName, List<ushort> transceiverIDs)
        {
            soundcards.Clear();
            Add(new Soundcard(ClientAudioUtilities.Find(inputAudioDeviceName), outputAudioDeviceName));
            Start();
        }

        public void Start()
        {
            foreach (var s in soundcards)
                s.Start();
            Connection.ReceiveAudio = true;
            Started = true;
        }

        public void ChangeSoundcardInputDevice(Soundcard soundcard, string inputAudioDeviceName)
        {
            soundcard.ChangeInputDevice(ClientAudioUtilities.Find(inputAudioDeviceName));
        }
    }

    public class NAudioUserClient : UserClient
    {
        public NAudioUserClient(string apiServer, EventHandler<TransceiverReceivingCallsignsChangedEventArgs> eventHandler, bool enableSelcal = false)
            : base(apiServer, eventHandler, enableSelcal)
        {
        }
    }

    public static class ClientAudioUtilities
    {
        // Of the computer: a name that starts with "bad" does not open.
        internal static string[] Inputs = { "mic" }, Outputs = { "speaker" };

        public static bool IsInputDevicePresent()
        {
            return Inputs.Length > 0;
        }

        public static IEnumerable<string> GetInputDevices()
        {
            return Inputs.Select(d => d);
        }

        public static IEnumerable<string> GetOutputDevices()
        {
            return Outputs.Select(d => d);
        }

        internal static MMDevice Find(string name)
        {
            return new MMDevice { FriendlyName = Inputs.Contains(name) ? name : Inputs[0] };
        }
    }

    public interface IInput
    {
        string DeviceName { get; }
        bool Started { get; }
        void Stop();
    }

    public class SampleInput : IInput
    {
        internal readonly MemoryStream Heard = new MemoryStream();

        public string DeviceName { get { return "SampleInput"; } }
        public bool Started { get; private set; }

        public void AddSamples(byte[] buffer, int offset, int count)
        {
            lock (Heard)
                Heard.Write(buffer, offset, count);
        }

        public void Stop()
        {
            Started = false;
        }
    }

    // Counts how many of its steps run at once. The first one is slow.
    public class SelcalInput
    {
        internal static int Steps, Most;
        private static int inside;
        private readonly System.Timers.Timer playbackTimer = new System.Timers.Timer(10.0);

        public SelcalInput(int sampleRate)
        {
            playbackTimer.Elapsed += PlaybackTimer_Elapsed;
        }

        public void Play(string code)
        {
            playbackTimer.Start();
        }

        public void Stop()
        {
            playbackTimer.Stop();
        }

        private void PlaybackTimer_Elapsed(object sender, System.Timers.ElapsedEventArgs e)
        {
            Most = Math.Max(Most, System.Threading.Interlocked.Increment(ref inside));
            if (System.Threading.Interlocked.Increment(ref Steps) == 1)
                System.Threading.Thread.Sleep(200);
            System.Threading.Interlocked.Decrement(ref inside);
        }
    }

    public class Input : IInput
    {
        internal sealed class Capture : IDisposable
        {
            public static int Open;
            private bool closed;

            public Capture()
            {
                Open++;
            }

            public void Dispose()
            {
                if (!closed)
                    Open--;
                closed = true;
            }
        }

        internal readonly MemoryStream Heard = new MemoryStream();
        private MMDevice inputDevice;
        private Capture wasapiCapture;
        private EventArgs opusDataAvailableArgs;

        internal Input(MMDevice device)
        {
            inputDevice = device;
        }

        public string DeviceName { get { return inputDevice.FriendlyName; } }
        public bool Started { get; private set; }

        internal void Start(MMDevice audioDevice)
        {
            inputDevice = audioDevice;
            Start();
        }

        public void Start()
        {
            if (Started)
                throw new InvalidOperationException("Input already started");
            wasapiCapture = new Capture();
            opusDataAvailableArgs = null;
            if (inputDevice.FriendlyName.StartsWith("bad"))
                throw new UnauthorizedAccessException("no access");
            opusDataAvailableArgs = EventArgs.Empty;
            Started = true;
        }

        // Other tests call this before the hooks are in place, which must reach the callers compiled then, too.
        [MethodImpl(MethodImplOptions.NoInlining)]
        public void Stop()
        {
            Started = false;
            wasapiCapture.Dispose();
            wasapiCapture = null;
        }

        private void WasapiCapture_DataAvailable(object sender, WaveInEventArgs e)
        {
            if (opusDataAvailableArgs == null)
                throw new InvalidOperationException("never started");
            lock (Heard)
                Heard.Write(e.Buffer, 0, e.BytesRecorded);
        }
    }

    internal class SoundcardRadioTxAvailableEventArgs : EventArgs
    {
        internal RadioTxDto RadioTx { get; private set; }

        internal SoundcardRadioTxAvailableEventArgs(RadioTxDto dto)
        {
            RadioTx = dto;
        }
    }

    public class Soundcard
    {
        private bool transmitActive, transmitActiveHistory;

        internal event EventHandler<SoundcardRadioTxAvailableEventArgs> RadioTxAvailable;

        internal bool Keyed { get { return transmitActive; } }

        internal void PTT(bool active)
        {
            transmitActive = active;
        }

        // The microphone has 20 ms more: sent while the key is down, and once more, marked as the last, after it.
        internal void Input_OpusDataAvailable(object sender, EventArgs e)
        {
            if (on.Count == 0)
                return;
            if (transmitActive || transmitActiveHistory)
                RadioTxAvailable?.Invoke(this, new SoundcardRadioTxAvailableEventArgs(
                    new RadioTxDto { Audio = new byte[40], LastPacket = !transmitActive, Transceivers = TransmittingTransceivers }));
            transmitActiveHistory = transmitActive;
        }

        private readonly IInput input;
        private List<ushort> on = new List<ushort>();

        internal Soundcard(MMDevice inputDevice = null, string outputDevice = null)
        {
            input = inputDevice == null ? (IInput)new SampleInput() : new Input(inputDevice);
        }

        public string InputDeviceName { get { return input.DeviceName; } }

        internal void Start()
        {
            var i = input as Input;
            if (i != null)
                i.Start();
        }

        internal void ChangeInputDevice(MMDevice inputDevice)
        {
            if (!input.Started)
                return;
            input.Stop();
            ((Input)input).Start(inputDevice);
        }

        public bool BypassEffects { get; set; }

        public TxTransceiverDto[] TransmittingTransceivers
        {
            get { return on.Select(id => new TxTransceiverDto { ID = id }).ToArray(); }
        }

        public void UpdateTransmittingTransceivers(List<ushort> txTranceiverIDs)
        {
            on = txTranceiverIDs.ToList();
        }

        public void UpdateTransmittingTransceivers(ushort singleTxTransID)
        {
            on = new List<ushort> { singleTxTransID };
        }
    }

    public class ReceiverSampleProvider
    {
        private int lastNumberOfInUseInputs = 0;

        internal readonly CallsignSampleProvider Voice = new CallsignSampleProvider();
        internal string Speaking = "";

        internal ReceiverSampleProvider(ushort id)
        {
            ID = id;
        }

        public ushort ID { get; private set; }

        public event EventHandler<TransceiverReceivingCallsignsChangedEventArgs> ReceivingCallsignsChanged;

        public int Read(float[] buffer, int offset, int count)
        {
            int n = Speaking.Length > 0 ? 1 : 0;
            if (n != lastNumberOfInUseInputs && ReceivingCallsignsChanged != null)
                ReceivingCallsignsChanged(this, new TransceiverReceivingCallsignsChangedEventArgs(ID, n == 0 ? new List<string>() : new List<string> { Speaking }));
            lastNumberOfInUseInputs = n;
            return count;
        }
    }

    public class CallsignSampleProvider
    {
        internal sealed class Waiting
        {
            public readonly MemoryStream Played = new MemoryStream();
            public int Dropped;

            public int BufferedBytes { get { return (int)Played.Length; } }

            public void ClearBuffer()
            {
                Dropped += BufferedBytes;
                Played.SetLength(0);
            }
        }

        private readonly Waiting audioInput = new Waiting();
        private readonly byte[] decoderByteBuffer = new byte[1920];

        internal Waiting Input { get { return audioInput; } }

        internal void Add(byte[] audio)
        {
            DecodeOpus(audio);
            audioInput.Played.Write(decoderByteBuffer, 0, decoderByteBuffer.Length);
        }

        private void DecodeOpus(byte[] opusData)
        {
            throw new InvalidOperationException("its own decoder");
        }
    }
}
