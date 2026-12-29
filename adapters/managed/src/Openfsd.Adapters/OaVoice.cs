// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Voice for the client: "voice" in src/adapter/adapter.h, which says what each field and call means;
// the names here follow it. OaSession.Voice is the one of a session. Its events (Voice, Talk, Transmit,
// VoiceKey, VoiceDevices) come through OaSession.Handler on the UI thread like all others; received sound
// comes on a thread of its own, straight from the library.
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Threading;

namespace Openfsd.Adapters
{
    // Opus: the client has an audio engine of its own. Devices: the library does it all. Pcm: tests.
    public enum OaVoiceMode { Opus = 1, Devices = 2, Pcm = 3 }

    // Rendered: one finished stream for each radio. Raw: the talkers' frames as they came.
    public enum OaReceive { Rendered = 0, Raw = 1 }

    public enum OaSound { Opus = 0, Float = 1, Short = 2 }

    public enum OaLatency { Normal = 0, Low = 1, Safe = 2 }

    public enum OaVoiceState { Stopped = 0, Offline, None, Elsewhere, ListenOnly, Ready, Muted, Cut }

    [Flags]
    public enum OaVoiceProblems { NoMicrophone = 1, NoHeadset = 2, NoSpeaker = 4, NoSoundIn = 8, NoSettings = 16 }

    [Flags]
    public enum OaFrameFlags { Begin = 1, End = 2, StandIn = 4, Coupled = 8 }

    [Flags]
    public enum OaTalkerFlags { Begin = 1, End = 2 }

    public sealed class OaVoiceConfig
    {
        public OaVoiceMode Mode = OaVoiceMode.Opus;
        public OaReceive Receive = OaReceive.Rendered;
        public OaSound Format = OaSound.Opus; // Rendered
        public int Bitrate;                   // Rendered as Opus; 0: the library's choice
        public bool StandIns;                 // Raw
        public bool ClientPtt;                // Devices, Pcm
        public string SettingsFile;           // null: only Set counts
    }

    public sealed class OaVoiceSettings
    {
        public OaLatency Latency = OaLatency.Normal;
        public string Input, Headset, Speaker; // OaAudioDevice.Id; null: the system's default
        public float MicVolume = 1, HeadsetVolume = 1, SpeakerVolume = 1, Sidetone;
        public bool AutoGain = true, Effects = true, HfSquelch = true, Listen;
        public string Ptt;                     // "tx key LeftCtrl; radio2 joy 044f:b10a 5"
    }

    public sealed class OaAudioDevice
    {
        public string Id;   // for settings
        public string Name; // for the user
        public bool Input;
        public bool IsDefault;
    }

    public sealed class OaRadio
    {
        public int Index;        // 0..31
        public uint FreqKhz;
        public bool Rx, Tx;
        public int Group;        // 1..32: cross-coupled; 0: none
        public bool Mute, Speaker; // Devices, Pcm
        public float Volume = 1;
        public byte[] Sites = new byte[0]; // OaSite.Id; none: at the aircraft or position itself
    }

    public sealed class OaSite
    {
        public byte Id;
        public double Lat, Lon, HeightFt;
        public bool AboveGround;
    }

    public sealed class OaRecording
    {
        public uint FreqKhz;
        public IList<byte[]> Packets = new byte[0][]; // Opus, one frame of 20 ms each
        public uint PauseMs;
        public byte[] Sites = new byte[0];
    }

    public struct OaHeard
    {
        public int Index;     // of the own radio
        public uint FreqKhz;
        public float Ratio;   // 0.1: the edge of reception .. 1: no noise
        public uint Quality;  // 26..255
    }

    public struct OaTalker
    {
        public ulong Session;     // 0: not known yet
        public string Callsign;   // "" with it
        public uint Transmission; // tells talkers apart
        public OaTalkerFlags Flags;
        public float Ratio;
        public uint Quality;
    }

    // 20 ms of received sound. The handler may keep it.
    public sealed class OaVoiceFrame
    {
        public OaFrameFlags Flags;
        public uint Seq, Lost;
        public byte[] Opus;       // the format Opus: one packet; else null
        public float[] Float;     // the format Float: 960 samples
        public short[] Short;     // the format Short
        public OaHeard[] Heard;
        public OaTalker[] Talkers;
    }

    public struct OaRadioState
    {
        public uint FreqKhz;      // 0: no such radio
        public bool Receiving, Transmitting;
        public ulong Session;     // who is heard
        public string Callsign;
        public uint Quality;
    }

    public sealed class OaVoiceStatus
    {
        public OaVoiceState State;
        public bool? Offered;     // the network has voice; null: not known, never connected
        public OaVoiceProblems Problems;
        public uint Seconds;
        public uint Receiving, Transmitting, Keyed; // radios, bit n for index n
        public float MicLevel, HeadsetLevel, SpeakerLevel;
        public uint DelayMs, JitterMs;
        public float LossIn, LossOut; // 0..1
        public bool Copies;
        public uint FramesIn, CopiesIn, Lost, Late, Duplicate, DroppedIn, ConcealedMs, FramesOut, DroppedOut;
        public string Input = "", Headset = "", Speaker = "", Text = "";
        public OaRadioState[] Radios = new OaRadioState[OaNative.OA_RADIOS];
    }

    // What the events of voice say; the fields that belong to OaEvent.Type are set.
    public sealed class OaVoiceEvent
    {
        // Voice (the sentence for the user is OaEvent.Text)
        public OaVoiceState State;
        public OaVoiceProblems Problems;
        public uint Seconds;
        // Talk (who it is: OaEvent.Peer) and Transmit
        public bool Begins, Ends;
        public bool NameOnly;     // Talk: begun before, now it is known who it is
        public int Radio;         // Talk
        public uint FreqKhz;
        public uint Transmission;
        public uint Quality;
        public uint Radios;       // Transmit: bit n for index n
        public bool Cut;          // Transmit ended because it took too long
        // VoiceKey: null if none was pressed
        public string Key;        // for OaVoiceSettings.Ptt
        public string KeyName;    // for the user
    }

    public sealed unsafe class OaVoice
    {
        private const int WaitMs = 100;

        private readonly OaNative.Handle k;
        private readonly Action<int, string> log;
        private readonly object starting = new object();
        private Receiver receiver; // mode Opus, while it runs
        private volatile bool disposed;

        internal OaVoice(OaNative.Handle k, Action<int, string> log)
        {
            this.k = k;
            this.log = log;
        }

        // ---- on and off ----

        // `sound` is called for every received frame in the mode Opus, on a thread of its own that does
        // nothing else: the time it takes delays the next frame, and it must never wait for the UI thread.
        // An exception it throws is logged. False: `why` says what is wrong with the configuration.
        public bool Start(OaVoiceConfig c, Action<OaVoiceFrame> sound, out string why)
        {
            lock (starting)
                using (var str = new OaNative.Strings())
                {
                    var n = new OaNative.oa_voice_config
                    {
                        size = (uint)sizeof(OaNative.oa_voice_config),
                        mode = (int)c.Mode,
                        receive = (int)c.Receive,
                        format = (int)c.Format,
                        bitrate = c.Bitrate,
                        stand_ins = c.StandIns ? 1 : 0,
                        client_ptt = c.ClientPtt ? 1 : 0,
                        settings_file = str.Add(c.SettingsFile),
                    };
                    byte* err = stackalloc byte[512];
                    err[0] = 0;
                    var a = &n;
                    if (c.Mode == OaVoiceMode.Opus && sound == null)
                    {
                        why = Text.ManagedVoiceNoReceiver;
                        return false;
                    }
                    if (Call(() => OaNative.oa_voice_start(k, a, err, (UIntPtr)512)) != 0)
                    {
                        why = disposed ? Text.ManagedVoiceSessionClosed : OaNative.Str(err, 512);
                        return false;
                    }
                    if (c.Mode == OaVoiceMode.Opus)
                        receiver = new Receiver(this, sound);
                    why = "";
                    return true;
                }
        }

        // Returns when the last call of `sound` has returned, unless that takes over two seconds.
        public void Stop()
        {
            lock (starting)
            {
                var r = receiver;
                receiver = null;
                if (r != null)
                    r.Leave();
                Call(() => { OaNative.oa_voice_stop(k); return 0; });
                if (r != null)
                    r.Join();
            }
        }

        internal void Dispose()
        {
            if (disposed)
                return;
            Stop();
            disposed = true;
        }

        private sealed class Receiver
        {
            private readonly OaVoice v;
            private readonly Action<OaVoiceFrame> sound;
            private readonly Thread thread;
            private volatile bool left;
            private int errors;

            public Receiver(OaVoice v, Action<OaVoiceFrame> sound)
            {
                this.v = v;
                this.sound = sound;
                thread = new Thread(Run) { IsBackground = true, Name = "openfsd voice", Priority = ThreadPriority.AboveNormal };
                thread.Start();
            }

            public void Leave()
            {
                left = true;
            }

            public void Join()
            {
                if (Thread.CurrentThread != thread)
                    thread.Join(2000);
            }

            private void Run()
            {
                var f = new OaNative.oa_voice_frame();
                while (!left)
                {
                    f.size = (uint)sizeof(OaNative.oa_voice_frame);
                    var a = &f;
                    int r = v.Call(() => OaNative.oa_voice_next(v.k, a, WaitMs));
                    if (r < 0)
                        return;
                    if (r == 0)
                        continue;
                    var frame = Frame(a);
                    try
                    {
                        sound(frame);
                    }
                    catch (Exception x)
                    {
                        // fifty times a second, if it is broken for good
                        if (errors++ % 500 == 0)
                            v.log(OaNative.OA_LOG_ERROR, Text.ManagedVoiceLogReceived(x.ToString()));
                    }
                }
            }
        }

        // ---- radios ----

        // The whole set each time. False: not valid, nothing changes.
        public bool SetRadios(IList<OaRadio> radios)
        {
            var n = new OaNative.oa_radios { size = (uint)sizeof(OaNative.oa_radios), n = (uint)radios.Count };
            if (radios.Count > OaNative.OA_RADIOS)
                return false;
            var to = (OaNative.oa_radio*)&n.radio;
            foreach (var r in radios)
            {
                to->index = r.Index;
                to->freq_khz = r.FreqKhz;
                to->rx = r.Rx ? 1 : 0;
                to->tx = r.Tx ? 1 : 0;
                to->group = r.Group;
                to->mute = r.Mute ? 1 : 0;
                to->speaker = r.Speaker ? 1 : 0;
                to->volume = r.Volume;
                if (!Sites(r.Sites, to->site, out to->nsites))
                    return false;
                to++;
            }
            var a = &n;
            return Call(() => OaNative.oa_set_radios(k, a)) == 0;
        }

        // New ones first, then the radios on them.
        public bool SetSites(IList<OaSite> sites)
        {
            var n = new OaNative.oa_sites { size = (uint)sizeof(OaNative.oa_sites), n = (uint)sites.Count };
            if (sites.Count > OaNative.OA_SITES)
                return false;
            var to = (OaNative.oa_site*)&n.site;
            foreach (var s in sites)
            {
                to->id = s.Id;
                to->lat = s.Lat;
                to->lon = s.Lon;
                to->height_ft = s.HeightFt;
                to->above_ground = s.AboveGround ? 1 : 0;
                to++;
            }
            var a = &n;
            return Call(() => OaNative.oa_set_sites(k, a)) == 0;
        }

        private static bool Sites(byte[] ids, byte* to, out uint n)
        {
            n = ids == null ? 0 : (uint)ids.Length;
            if (n > OaNative.OA_SITES)
                return false;
            for (int i = 0; i < n; i++)
                to[i] = ids[i];
            return true;
        }

        // ---- transmitting ----

        // The key, in the modes Devices and Pcm. radios: bit n for index n; 0: all with Tx.
        public void Ptt(uint radios, bool down)
        {
            Call(() => { OaNative.oa_ptt(k, radios, down ? 1 : 0); return 0; });
        }

        // Mode Opus: 20 ms of the client's microphone. opus may be null with `last`.
        public bool Send(uint radios, byte[] opus, int offset, int count, bool last)
        {
            if (disposed || count < 0 || offset < 0 || (opus == null ? 0 : opus.Length) - offset < count)
                return false;
            fixed (byte* p = opus)
            {
                try
                {
                    return OaNative.oa_voice_send(k, radios, count > 0 ? p + offset : null, (UIntPtr)count, last ? 1 : 0) == 0;
                }
                catch (ObjectDisposedException)
                {
                    return false;
                }
            }
        }

        // ---- mode Pcm ----

        public void PutPcm(float[] pcm, int count)
        {
            if (pcm.Length < count)
                throw new ArgumentException("count");
            fixed (float* p = pcm)
            {
                var a = p;
                Call(() => { OaNative.oa_voice_put_pcm(k, a, (UIntPtr)count); return 0; });
            }
        }

        // speaker null: headset has both.
        public void GetPcm(float[] headset, float[] speaker, int count)
        {
            if (headset.Length < count || (speaker != null && speaker.Length < count))
                throw new ArgumentException("count");
            Array.Clear(headset, 0, count);
            if (speaker != null)
                Array.Clear(speaker, 0, count);
            fixed (float* h = headset, s = speaker)
            {
                float* a = h, b = s;
                Call(() => { OaNative.oa_voice_get_pcm(k, a, b, (UIntPtr)count); return 0; });
            }
        }

        // ---- settings ----

        // False: a key or a device is not valid, nothing changes.
        public bool Set(OaVoiceSettings s)
        {
            using (var str = new OaNative.Strings())
            {
                var n = new OaNative.oa_voice_settings { size = (uint)sizeof(OaNative.oa_voice_settings) };
                OaNative.oa_voice_settings_init(&n);
                n.latency = (int)s.Latency;
                n.input = str.Add(s.Input);
                n.headset = str.Add(s.Headset);
                n.speaker = str.Add(s.Speaker);
                n.mic_volume = s.MicVolume;
                n.headset_volume = s.HeadsetVolume;
                n.speaker_volume = s.SpeakerVolume;
                n.sidetone = s.Sidetone;
                n.auto_gain = s.AutoGain ? 1 : 0;
                n.effects = s.Effects ? 1 : 0;
                n.hf_squelch = s.HfSquelch ? 1 : 0;
                n.listen = s.Listen ? 1 : 0;
                n.ptt = str.Add(s.Ptt);
                var a = &n;
                return Call(() => OaNative.oa_voice_set(k, a)) == 0;
            }
        }

        // The client's window is in front, or not.
        public void Focus(bool inFront)
        {
            Call(() => { OaNative.oa_voice_focus(k, inFront ? 1 : 0); return 0; });
        }

        // The next key that is pressed comes as an event VoiceKey.
        public void Learn(bool on)
        {
            Call(() => { OaNative.oa_voice_learn(k, on ? 1 : 0); return 0; });
        }

        // The sound devices there are. It can take a moment: not on the UI thread.
        public static OaAudioDevice[] Devices()
        {
            var a = new OaNative.oa_audio_device[64];
            fixed (OaNative.oa_audio_device* p = a)
            {
                int n = Math.Min(a.Length, (int)OaNative.oa_voice_devices(IntPtr.Zero, p, (UIntPtr)a.Length));
                var r = new OaAudioDevice[n];
                for (int i = 0; i < n; i++)
                    r[i] = new OaAudioDevice
                    {
                        Id = OaNative.Str(p[i].id, 256),
                        Name = NetText.Clean(OaNative.Str(p[i].name, 128), 128),
                        Input = p[i].input != 0,
                        IsDefault = p[i].is_default != 0,
                    };
                return r;
            }
        }

        // ---- recordings ----

        // For the server to repeat, as loop 0..3; null stops it. Without Start too.
        public bool Loop(int loop, OaRecording rec)
        {
            if (rec == null)
                return Call(() => OaNative.oa_voice_loop(k, loop, null)) == 0;
            int total = 0, at = 0;
            foreach (var p in rec.Packets)
            {
                if (p.Length > ushort.MaxValue)
                    return false;
                total += p.Length;
            }
            var data = new byte[total];
            var len = new ushort[rec.Packets.Count];
            for (int i = 0; i < len.Length; i++)
            {
                Buffer.BlockCopy(rec.Packets[i], 0, data, at, rec.Packets[i].Length);
                at += len[i] = (ushort)rec.Packets[i].Length;
            }
            fixed (byte* d = data)
            fixed (ushort* l = len)
            {
                var n = new OaNative.oa_recording
                {
                    size = (uint)sizeof(OaNative.oa_recording),
                    freq_khz = rec.FreqKhz,
                    data = (IntPtr)d,
                    len = (IntPtr)l,
                    npackets = (uint)len.Length,
                    pause_ms = rec.PauseMs,
                };
                if (!Sites(rec.Sites, n.site, out n.nsites))
                    return false;
                var a = &n;
                return Call(() => OaNative.oa_voice_loop(k, loop, a)) == 0;
            }
        }

        // ---- status ----

        // Cheap enough for every picture of a level meter.
        public OaVoiceStatus Status()
        {
            var s = new OaNative.oa_voice_status { size = (uint)sizeof(OaNative.oa_voice_status), offered = -1 };
            var a = &s;
            Call(() => { OaNative.oa_get_voice_status(k, a); return 0; });
            var r = new OaVoiceStatus
            {
                State = (OaVoiceState)s.state,
                Offered = s.offered < 0 ? (bool?)null : s.offered != 0,
                Problems = (OaVoiceProblems)s.problems,
                Seconds = s.seconds,
                Receiving = s.receiving,
                Transmitting = s.transmitting,
                Keyed = s.keyed,
                MicLevel = s.mic_level,
                HeadsetLevel = s.headset_level,
                SpeakerLevel = s.speaker_level,
                DelayMs = s.delay_ms,
                JitterMs = s.jitter_ms,
                LossIn = s.loss_in / 1000f,
                LossOut = s.loss_out / 1000f,
                Copies = s.copies != 0,
                FramesIn = s.frames_in,
                CopiesIn = s.copies_in,
                Lost = s.lost,
                Late = s.late,
                Duplicate = s.duplicate,
                DroppedIn = s.dropped_in,
                ConcealedMs = s.concealed_ms,
                FramesOut = s.frames_out,
                DroppedOut = s.dropped_out,
                Input = NetText.Clean(OaNative.Str(s.input, 128), 128),
                Headset = NetText.Clean(OaNative.Str(s.headset, 128), 128),
                Speaker = NetText.Clean(OaNative.Str(s.speaker, 128), 128),
                Text = NetText.Clean(OaNative.Str(s.text, 256), 256),
            };
            var from = (OaNative.oa_radio_state*)&s.radio;
            for (int i = 0; i < OaNative.OA_RADIOS; i++)
                r.Radios[i] = new OaRadioState
                {
                    FreqKhz = from[i].freq_khz,
                    Receiving = from[i].receiving != 0,
                    Transmitting = from[i].transmitting != 0,
                    Session = from[i].session,
                    Callsign = NetText.Clean(OaNative.Str(from[i].callsign, 16), 16),
                    Quality = from[i].quality,
                };
            return r;
        }

        // ---- conversions ----

        private int Call(Func<int> f)
        {
            if (disposed)
                return -1;
            try
            {
                return f();
            }
            catch (ObjectDisposedException)
            {
                return -1;
            }
        }

        private static OaVoiceFrame Frame(OaNative.oa_voice_frame* f)
        {
            var r = new OaVoiceFrame
            {
                Flags = (OaFrameFlags)f->flags,
                Seq = f->seq,
                Lost = f->lost,
                Heard = new OaHeard[Math.Min((uint)OaNative.OA_HEARD_MAX, f->nheard)],
                Talkers = new OaTalker[Math.Min((uint)OaNative.OA_HEARD_MAX, f->ntalkers)],
            };
            switch ((OaSound)f->format)
            {
                case OaSound.Opus:
                    r.Opus = new byte[f->len];
                    if (f->len > 0)
                        Marshal.Copy(f->data, r.Opus, 0, r.Opus.Length);
                    break;
                case OaSound.Float:
                    r.Float = new float[f->len / sizeof(float)];
                    if (r.Float.Length > 0)
                        Marshal.Copy(f->data, r.Float, 0, r.Float.Length);
                    break;
                case OaSound.Short:
                    r.Short = new short[f->len / sizeof(short)];
                    for (int i = 0; i < r.Short.Length; i++)
                        r.Short[i] = ((short*)f->data)[i];
                    break;
            }
            var h = (OaNative.oa_heard*)&f->heard;
            for (int i = 0; i < r.Heard.Length; i++)
                r.Heard[i] = new OaHeard { Index = h[i].index, FreqKhz = h[i].freq_khz, Ratio = h[i].ratio, Quality = h[i].quality };
            var t = (OaNative.oa_talker*)&f->talker;
            for (int i = 0; i < r.Talkers.Length; i++)
                r.Talkers[i] = new OaTalker
                {
                    Session = t[i].session,
                    Callsign = NetText.Clean(OaNative.Str(t[i].callsign, 16), 16),
                    Transmission = t[i].transmission,
                    Flags = (OaTalkerFlags)t[i].flags,
                    Ratio = t[i].ratio,
                    Quality = t[i].quality,
                };
            return r;
        }

        internal static OaVoiceEvent Event(OaNative.oa_event* e)
        {
            switch ((OaEventType)e->type)
            {
                case OaEventType.Voice:
                    return new OaVoiceEvent { State = (OaVoiceState)e->code, Problems = (OaVoiceProblems)e->flags, Seconds = (uint)e->msg.code };
                case OaEventType.Talk:
                    return new OaVoiceEvent
                    {
                        Begins = e->code == 1,
                        Ends = e->code == 0,
                        NameOnly = e->code == 2,
                        Radio = e->flags,
                        FreqKhz = e->msg.freq_khz[0],
                        Transmission = (uint)e->msg.op,
                        Quality = (uint)e->msg.code,
                    };
                case OaEventType.Transmit:
                    return new OaVoiceEvent { Begins = e->code == 1, Ends = e->code == 0, Radios = (uint)e->flags, Cut = e->msg.code == 1 };
                case OaEventType.VoiceKey:
                    return e->code == 1
                        ? new OaVoiceEvent { Key = OaNative.Str(e->text), KeyName = NetText.Clean(OaNative.Str(e->msg.name), 128) }
                        : new OaVoiceEvent();
                default:
                    return new OaVoiceEvent();
            }
        }
    }
}
