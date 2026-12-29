// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Voice in the client: what it asks of its own voice library (one class, AfvClient) is answered by ours, so its sound page,
// the switches beside the radios, its messages and what it shows in the simulator go on working. Its library itself never
// opens a microphone or a headset here, never connects and never gets the account: none of its code runs.
//
// The rules (what is said when, when the microphone opens, which setting comes from where) are in ../../native/talk.c, the
// same as in the adapter for Windows. It wants one caller at a time: s_lock. What it wants done is noted meanwhile and
// happens on the client's main thread.
using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using AFV.Sdk.Net;
using AFV.Sdk.Net.Domain.Audio;
using AFV.Sdk.Net.Domain.Events;
using Openfsd.Adapters;
using Vatsim.Xpilot.Ui.MessagesArea;

namespace Openfsd.Adapter.XPilot
{
    internal static unsafe class Voice
    {
        private const int Radios = 2;
        public const int Input = 0, Headset = 1, Speaker = 2; // talk.h's order
        // The first in the list of devices: no choice of the user's, so the one of openfsd's client counts, or the system's.
        private const string NoChoice = "openfsd-default";
        private const string DeviceMark = "coreaudio:";

        // What the client set, as it is now. It takes a radio away and puts it back for every change: that is told to
        // talk.c as the one change it is, at the next step.
        private sealed class Radio
        {
            public uint Hz;
            public bool Rx, Tx, OnHeadset;
            public float Gain = 1;
        }

        private static readonly object s_lock = new object();
        private static readonly Radio[] s_radios = { new Radio(), new Radio() };
        private static readonly bool[] s_heard = new bool[Radios];
        private static readonly uint[] s_heardHz = new uint[Radios];
        private static readonly Dictionary<uint, StationRxEventArgs> s_talkers = new Dictionary<uint, StationRxEventArgs>(); // by transmission
        private static Dictionary<string, string> s_names = new Dictionary<string, string>(); // a device's id: its name
        private static AfvClient s_client;
        private static bool s_running, s_connected, s_down, s_page, s_changed;
        private static double s_simulator = -1e9, s_keyDue, s_levelDue, s_fileDue;
        private static double s_level;
        private static byte[] s_file = new byte[0];

        private delegate void ClientFn(int up);
        private delegate void ShowFn(int voice, uint transmitting, int page, IntPtr text);
        private delegate void SayFn(int error, IntPtr text);
        private delegate void LogFn(IntPtr text);
        private delegate void AskFn();
        private static readonly ClientFn s_clientFn = Connected; // the library calls them for as long as the process lives
        private static readonly ShowFn s_showFn = Show;
        private static readonly SayFn s_sayFn = Said;
        private static readonly LogFn s_logFn = text => Adapter.Say(Marshal.PtrToStringUTF8(text));
        private static readonly AskFn s_askFn = () => ListDevices(false);

        // ---- the client's own events ----

        // An event is a field of the same name in its class.
        private static FieldInfo Field(string name) =>
            typeof(AfvClient).GetField(name, BindingFlags.Instance | BindingFlags.NonPublic) ?? throw new MissingFieldException(nameof(AfvClient), name);

        /// <summary>Is the client what this was made for? Before anything of it runs.</summary>
        public static void Check()
        {
            foreach (string name in new[] { "VoiceServerConnected", "VoiceServerDisconnected", "BackendsChanged", "CaptureDevicesChanged",
                                            "PlaybackDevicesChanged", "VuLevelChanged", "StationRxBegin", "StationRxEnd", "FrequencyRxBegin", "FrequencyRxEnd" })
                Field(name);
        }

        private static void Raise<T>(string name, T e)
        {
            AfvClient c = s_client;
            if (c != null)
                (Field(name).GetValue(c) as EventHandler<T>)?.Invoke(c, e);
        }

        // ---- the session ----

        public static void Begin()
        {
            var calls = new TalkCalls
            {
                Client = Marshal.GetFunctionPointerForDelegate(s_clientFn),
                Show = Marshal.GetFunctionPointerForDelegate(s_showFn),
                Say = Marshal.GetFunctionPointerForDelegate(s_sayFn),
                Log = Marshal.GetFunctionPointerForDelegate(s_logFn),
                AskDevices = Marshal.GetFunctionPointerForDelegate(s_askFn),
            };
            lock (s_lock)
            {
                Parts.xp_talk_begin(Adapter.Session.Handle.DangerousGetHandle(), Host.VoiceFile.Length > 0 ? Host.VoiceFile : null, &calls);
                s_running = true;
            }
        }

        public static void End()
        {
            lock (s_lock)
            {
                if (s_running)
                    Parts.xp_talk_end();
                s_running = false;
            }
        }

        private static void Locked(Action a)
        {
            lock (s_lock)
                if (s_running)
                    a();
        }

        public static void Online(bool allowed) => Locked(() => Parts.xp_talk_session(1, allowed ? 1 : 0, Adapter.Now));

        public static void Offline()
        {
            Locked(() => Parts.xp_talk_session(0, 0, Adapter.Now));
            s_talkers.Clear();
        }

        public static void ConnectionLost() => Locked(Parts.xp_talk_lost);

        /// <summary>The simulator is gone, and the key with it.</summary>
        public static void KeyLost()
        {
            s_down = false;
            Locked(Parts.xp_talk_key_lost);
        }

        /// <summary>It sent something: a key that is down is still down.</summary>
        public static void Simulator(double now) => s_simulator = now;

        /// <summary>The sound page is in front, with its meter.</summary>
        public static void Page(bool open)
        {
            if (s_page == open)
                return;
            s_page = open;
            Locked(() => Parts.xp_talk_page(open ? 1 : 0, Adapter.Now));
        }

        public static void ShowAgain() => Locked(Parts.xp_talk_show_again);

        public static void On(OaEvent e)
        {
            Locked(() => Parts.xp_talk_event((int)e.Type, Adapter.Now));
            if (e.Type == OaEventType.Talk && e.Voice.Radio < Radios)
                Talker(e);
        }

        // Who is heard, for the client's list of the last transmissions and the name in the simulator.
        private static void Talker(OaEvent e)
        {
            uint id = e.Voice.Transmission;
            if (e.Voice.Ends)
            {
                if (s_talkers.Remove(id, out StationRxEventArgs was))
                    Raise("StationRxEnd", was);
                return;
            }
            string name = e.Peer?.Callsign ?? "";
            if (name.Length == 0 || s_talkers.ContainsKey(id))
                return;
            var a = new StationRxEventArgs(s_radios[e.Voice.Radio].Hz, name, new List<uint>());
            s_talkers[id] = a;
            Raise("StationRxBegin", a);
        }

        // ---- the clock, sixty times a second ----

        public static void Step(double now)
        {
            LookAtFile(now);
            bool level = false;
            lock (s_lock)
            {
                if (!s_running)
                    return;
                if (s_changed)
                {
                    s_changed = false;
                    for (uint i = 0; i < Radios; i++)
                    {
                        Radio r = s_radios[i];
                        Parts.xp_talk_tune(i, r.Rx || r.Tx ? r.Hz : 0);
                        Parts.xp_talk_gain(i, r.Rx ? r.Gain : 0);
                        Parts.xp_talk_on_headset(i, r.OnHeadset ? 1 : 0);
                        if (r.Tx)
                            Parts.xp_talk_transmit(i);
                    }
                }
                // The client says once that the key went down. talk.c wants to hear it again and again, so that a simulator
                // that hangs does not leave the user on the air.
                if (s_down && now >= s_keyDue && now - s_simulator < 1)
                {
                    s_keyDue = now + 0.05;
                    Parts.xp_talk_key(1, now);
                }
                Parts.xp_talk_tick(now);
                if ((s_page || s_down || s_level > 0) && now >= s_levelDue)
                {
                    s_levelDue = now + 0.05;
                    s_level = s_page || s_down ? Parts.xp_talk_level() : 0;
                    level = true;
                }
            }
            double v = s_level;
            if (level)
                Ui.Post(() => Raise("VuLevelChanged", v));
            for (int i = 0; i < Radios; i++)
                Heard(i);
        }

        private static void Heard(int radio)
        {
            bool on = Parts.xp_talk_heard((uint)radio) != 0;
            if (on == s_heard[radio])
                return;
            s_heard[radio] = on;
            if (on)
                s_heardHz[radio] = s_radios[radio].Hz;
            var e = new FrequencyRxEventArgs(s_heardHz[radio]);
            Ui.Post(() => Raise(on ? "FrequencyRxBegin" : "FrequencyRxEnd", e));
        }

        // The library reads the file with openfsd's voice settings by itself; what is only in it counts for talk.c too.
        private static void LookAtFile(double now)
        {
            if (Host.VoiceFile.Length == 0 || now < s_fileDue)
                return;
            s_fileDue = now + 1;
            if (!File.Exists(Host.VoiceFile))
                return;
            byte[] text = File.ReadAllBytes(Host.VoiceFile); // when it was written cannot be asked in this client
            if (text.Length == 0 || text.Length > 1 << 16 || Same(text, s_file))
                return;
            s_file = text;
            lock (s_lock)
                fixed (byte* p = text)
                    if (s_running)
                        Parts.xp_talk_file(p, (UIntPtr)text.Length, now);
        }

        private static bool Same(byte[] a, byte[] b)
        {
            if (a.Length != b.Length)
                return false;
            for (int i = 0; i < a.Length; i++)
                if (a[i] != b[i])
                    return false;
            return true;
        }

        // ---- what talk.c wants done: noted under the lock, done on the main thread ----

        private static void Connected(int up)
        {
            s_connected = up != 0;
            Ui.Post(() =>
            {
                if (up != 0)
                    Raise("VoiceServerConnected", new VoiceServerConnectedEventArgs());
                else
                    Raise("VoiceServerDisconnected", new VoiceServerDisconnectedEventArgs());
            });
        }

        private static void Show(int voice, uint transmitting, int page, IntPtr text)
        {
            string line = NetText.Clean(Marshal.PtrToStringUTF8(text), 400);
            Ui.Post(() => MainView.VoiceState(line));
        }

        private static void Said(int error, IntPtr text)
        {
            string line = NetText.Clean(Marshal.PtrToStringUTF8(text), 600);
            Adapter.Say(Text.VoiceLogSaid(line));
            Adapter.Note(error != 0 ? MessageType.Error : MessageType.Info, line);
        }

        // ---- sound devices ----

        // A sound driver can take seconds to say what it has: on a thread of its own.
        private static void ListDevices(bool show)
        {
            new Thread(() => Adapter.Try(() =>
            {
                IntPtr l = Parts.xp_devices_new();
                if (l == IntPtr.Zero)
                    return;
                try
                {
                    var input = new List<AudioDeviceInfo> { new AudioDeviceInfo(NoChoice, Text.VoiceDeviceDefault, true, AudioDeviceType.Capture) };
                    var output = new List<AudioDeviceInfo> { new AudioDeviceInfo(NoChoice, Text.VoiceDeviceDefault, true, AudioDeviceType.Playback) };
                    var names = new Dictionary<string, string>();
                    int n = Parts.xp_devices_count(l);
                    for (int i = 0; i < n; i++)
                    {
                        OaNative.oa_audio_device* d = Parts.xp_devices_at(l, i);
                        string id = ClientId(OaNative.Str(d->id, 256)), name = OaNative.Str(d->name, 128);
                        names[id] = name;
                        (d->input != 0 ? input : output).Add(new AudioDeviceInfo(id, name, false, d->input != 0 ? AudioDeviceType.Capture : AudioDeviceType.Playback));
                    }
                    s_names = names;
                    Locked(() => Parts.xp_talk_devices(l, Adapter.Now));
                    if (show)
                        Ui.Post(() =>
                        {
                            Raise("CaptureDevicesChanged", new CaptureDevicesChangedEventArgs { Devices = input });
                            Raise("PlaybackDevicesChanged", new PlaybackDevicesChangedEventArgs { Devices = output });
                        });
                }
                finally
                {
                    Parts.xp_devices_free(l);
                }
            })) { Name = "openfsd devices", IsBackground = true }.Start();
        }

        // The library's id of a device is a mark and the system's own id, with %XX for what is not a letter or digit. The
        // client has the system's as it is: so the device that was chosen in the client before is chosen here too.
        private static string ClientId(string id)
        {
            if (!id.StartsWith(DeviceMark, StringComparison.Ordinal))
                return id;
            var b = new List<byte>();
            for (int i = DeviceMark.Length; i < id.Length; i++)
            {
                if (id[i] == '%' && i + 2 < id.Length && Digit(id[i + 1]) >= 0 && Digit(id[i + 2]) >= 0)
                {
                    b.Add((byte)(Digit(id[i + 1]) << 4 | Digit(id[i + 2])));
                    i += 2;
                }
                else
                    b.Add((byte)id[i]);
            }
            return Encoding.UTF8.GetString(b.ToArray());
        }

        private static int Digit(char c) => c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;

        // ---- what the client calls (Hooks.cs) ----

        public static void New(AfvClient c) => s_client = c;
        public static bool IsConnected => s_connected;

        public static void Systems() => Ui.Post(() => // after the client's own part that asks is done
            Raise("BackendsChanged", new AudioBackendsChangedEventArgs
            {
                Backends = new Dictionary<AudioBackend, string> { { AudioBackend.CoreAudio, "Core Audio" } },
            }));

        public static void Devices() => ListDevices(true);

        public static bool Choose(int which, string id)
        {
            string name = "";
            if (id != NoChoice && !s_names.TryGetValue(id ?? "", out name))
                return false;
            Locked(() => Parts.xp_talk_device(which, name ?? ""));
            return true;
        }

        public static void Effects(bool on) => Locked(() => Parts.xp_talk_effects(on ? 1 : 0));
        public static void Squelch(bool on) => Locked(() => Parts.xp_talk_squelch(on ? 1 : 0));
        public static void MicrophoneVolume(float gain) => Locked(() => Parts.xp_talk_mic(gain));

        private static void Change(string radio, Action<Radio> a)
        {
            int i = radio == "COM1" ? 0 : radio == "COM2" ? 1 : -1;
            if (i < 0)
                return;
            lock (s_lock)
            {
                a(s_radios[i]);
                s_changed = true;
            }
        }

        public static void Tune(string radio, uint hz) => Change(radio, r => r.Hz = hz);
        public static void Off(string radio) => Change(radio, r => r.Rx = r.Tx = false);
        public static void Receive(string radio, bool on) => Change(radio, r => r.Rx = on);
        public static void Transmit(string radio, bool on) => Change(radio, r => r.Tx = on);
        public static void Volume(string radio, float gain) => Change(radio, r => r.Gain = gain);

        public static void Outputs(string radio, IReadOnlyList<PlaybackOutputConfiguration> to)
        {
            if (to.Count > 0)
                Change(radio, r =>
                {
                    r.OnHeadset = to[0].PlaybackDeviceRoute != PlaybackDeviceRoute.Speaker;
                    r.Gain = to[0].Gain;
                });
        }

        public static bool IsTuned(uint hz)
        {
            lock (s_lock)
                return s_radios[0].Hz == hz || s_radios[1].Hz == hz;
        }

        public static void Key(bool down)
        {
            s_down = down;
            s_keyDue = 0;
            if (!down)
                Locked(() => Parts.xp_talk_key(0, Adapter.Now));
        }
    }
}
