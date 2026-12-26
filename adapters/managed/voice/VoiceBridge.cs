// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Between a client's own voice engine and the network's voice in the adapter library. The engine
// keeps the microphone, the devices, the volumes and the push-to-talk key. Where it would have a
// connection of its own there is the session here: what it wants to send is taken out of its one queue, what the
// library received is put into the other one.
//
// The library makes the finished sound of each radio, noise and squelch included, and the engine plays
// it as it is. So there is one voice on a radio at any time, by the name of Marker, and who is really
// heard there is what Names says.
//
//   VoiceEngine.cs   the hooks in the engine, which call this
//   Microphone.cs    those in its microphone, for a client that leaves it to the engine
//   RadioTable.cs    its transceivers as radios of the library
using System;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using System.Threading;
using GeoVR.Connection;
using GeoVR.Shared;

namespace Openfsd.Adapters.VoiceClients
{
    // What the bridge needs of the session: SessionVoice, and a stand-in for the tests.
    public interface IVoice
    {
        bool Start(Action<OaVoiceFrame> sound, out string why);
        void Stop();
        bool SetRadios(IList<OaRadio> radios);
        bool Send(uint radios, byte[] opus, bool last);
        void Effects(bool on);
        OaVoiceState State { get; }
        string Text { get; }        // a sentence for the user, or ""
        bool SessionOver { get; }   // logged off for good, not only out of reach
    }

    public sealed class SessionVoice : IVoice
    {
        private readonly OaSession session;
        private readonly string settings;

        public SessionVoice(OaSession session, string settingsFile)
        {
            this.session = session;
            settings = settingsFile;
        }

        public bool Start(Action<OaVoiceFrame> sound, out string why)
        {
            return session.Voice.Start(new OaVoiceConfig
            {
                Mode = OaVoiceMode.Opus,
                Receive = OaReceive.Rendered,
                Format = OaSound.Short,
                SettingsFile = settings,
            }, sound, out why);
        }

        public void Stop()
        {
            session.Voice.Stop();
        }

        public bool SetRadios(IList<OaRadio> radios)
        {
            return session.Voice.SetRadios(radios);
        }

        public bool Send(uint radios, byte[] opus, bool last)
        {
            return session.Voice.Send(radios, opus, 0, opus == null ? 0 : opus.Length, last);
        }

        public void Effects(bool on)
        {
            session.Voice.Set(new OaVoiceSettings { Effects = on });
        }

        public OaVoiceState State { get { return session.Voice.Status().State; } }
        public string Text { get { return session.Voice.Status().Text; } }
        public bool SessionOver { get { return session.Status().State == OaState.Offline; } }
    }

    public sealed class VoiceBridge
    {
        public const string Marker = "openfsd";
        public const int FrameBytes = 1920;     // 20 ms of 48 kHz, 16 bits; no Opus packet is longer than 1275
        private const int MostWaiting = 200;    // frames nobody takes
        private const int WaitMs = 100;

        // Of the push-to-talk key, since voice is there.
        private enum Pressed { No, Down, Up } // Up: the end of what was said is still to come

        private const BindingFlags Own = BindingFlags.Instance | BindingFlags.NonPublic;
        private static readonly Func<object, object> data = Fast.Get<object>(Field("connection"));
        private static readonly Action<object, bool> setConnected = Fast.Set<bool>(Field("connection").FieldType.GetProperty("IsConnected"));
        private static readonly Func<object, EventHandler<ConnectedEventArgs>> connected = Fast.Get<EventHandler<ConnectedEventArgs>>(Field("Connected"));
        private static readonly Func<object, EventHandler<DisconnectedEventArgs>> disconnected = Fast.Get<EventHandler<DisconnectedEventArgs>>(Field("Disconnected"));

        private readonly IVoice voice;
        private readonly Action<string> log;
        private readonly object mu = new object();
        private readonly object life = new object(); // starting and stopping; never taken with mu held

        private volatile ClientConnection line;  // the engine's, while it wants voice
        private volatile bool up;                // connected, as the client sees it
        private bool muted;                      // and by a supervisor
        private volatile bool failed;
        private bool stopping;                   // under life: voice.Stop is still to come
        private Sender sender;
        private uint seq;                        // the receiving thread's
        private string told;

        private List<KeyValuePair<ushort, uint>> tuned = new List<KeyValuePair<ushort, uint>>();
        private HashSet<ushort> tx = new HashSet<ushort>();
        private Dictionary<ushort, int> groups = new Dictionary<ushort, int>();
        private volatile RadioTable table = RadioTable.Empty;
        private string pushed = "";              // the radios the library has
        private volatile bool holding;           // the numbers changed, and which of them transmit is not told yet
        private bool? effects;                   // what the user has chosen in the client
        private int kept;
        private volatile bool settling;          // what the library has made ready is from before it knew
        private int since;
        private Pressed key;
        private bool telling, held;              // Mute: the client is told, and pressed its key by itself
        private Action released;
        private volatile int round;

        public VoiceBridge(IVoice voice, Action<string> log)
        {
            this.voice = voice;
            this.log = log;
        }

        // The client gives its transceivers new numbers whenever it tunes, and says each time which of them
        // transmit and are coupled. Otherwise a number is one radio for good.
        public bool Renumbers;

        // A sentence for the user: why there is no voice.
        public Action<string> Say;

        // The client's own push-to-talk is released: whenever voice goes, and when it comes back.
        public Action LetGo = () => { };

        // The client wants a recording repeated by the network, or (null) no longer: its callsign. False: nobody can.
        public Func<string, PutBotRequestDto, bool> Recording;

        internal int KeepMs = 100;
        internal int SettleMs = 100;

        internal Action<Action> Later = a => ThreadPool.QueueUserWorkItem(_ => a());

        public bool Up { get { return up; } }

        private static FieldInfo Field(string name)
        {
            return typeof(ClientConnection).GetField(name, Own) ?? throw new HookException(Text.ManagedFitNoField("ClientConnection." + name));
        }

        // ---- the connection ----

        // Throws when there can be no voice at all. That there is none now, or not yet, is no error: it
        // comes when the network has it.
        public void Connect(ClientConnection c)
        {
            if (failed)
                throw new InvalidOperationException(Text.ManagedVoiceAdapterStopped);
            var other = line;
            if (other != null && other != c)
                Disconnect(other, Text.ManagedVoiceOtherConnection);
            lock (life)
            {
                if (line == null)
                {
                    if (stopping)
                        voice.Stop();
                    stopping = false;
                    string why;
                    if (!voice.Start(Sound, out why))
                        throw new InvalidOperationException(why);
                    lock (mu)
                    {
                        line = c;
                        told = null;
                        sender = new Sender(this, c);
                    }
                }
            }
            Look();
            Tell(voice.State, voice.Text);
        }

        // The client's own end of it.
        public void Disconnect(ClientConnection c, string reason)
        {
            if (c == line)
                End(reason);
        }

        // The session is over, for good; or the adapter has failed. After the client's own handlers of that.
        public void Over(string reason)
        {
            End(reason);
        }

        // From now on nothing goes through. Any thread; the client is told by Over.
        public void Stop()
        {
            failed = true;
            var c = line;
            lock (mu)
            {
                if (sender != null)
                    sender.Leave();
                sender = null;
            }
            if (c != null)
                setConnected(data(c), false);
        }

        private void End(string reason)
        {
            ClientConnection c;
            bool was;
            lock (life)
            {
                lock (mu)
                {
                    c = line;
                    was = up;
                    if (c == null)
                        return;
                    line = null;
                    up = false;
                    key = Pressed.No;
                    if (sender != null)
                        sender.Leave();
                    sender = null;
                }
                stopping = true;
            }
            setConnected(data(c), false);
            Release();
            Later(StopLater);
            if (was)
                Raise(c, reason, false);
        }

        private void StopLater()
        {
            try
            {
                lock (life)
                {
                    if (!stopping)
                        return;
                    stopping = false;
                    voice.Stop();
                }
            }
            catch (Exception e)
            {
                log(Text.ManagedVoiceLogStopping(e.ToString()));
            }
        }

        private void Raise(ClientConnection c, string reason, bool again)
        {
            var h = disconnected(c);
            if (h != null)
                h(c, new DisconnectedEventArgs { Reason = reason, AutoReconnect = again });
        }

        // The session's event Voice, on the thread its handler runs on.
        public void On(OaEvent e)
        {
            if (failed || e.Type != OaEventType.Voice)
                return;
            // When voice has come back before anyone heard that it was gone, Look finds nothing changed.
            if (!Usable(e.Voice.State) || e.Voice.State == OaVoiceState.Muted)
            {
                lock (mu)
                    key = Pressed.No;
                Release();
            }
            Look();
            Tell(e.Voice.State, e.Text);
        }

        private static bool Usable(OaVoiceState s)
        {
            return s == OaVoiceState.ListenOnly || s == OaVoiceState.Ready || s == OaVoiceState.Muted || s == OaVoiceState.Cut;
        }

        private void Look()
        {
            var s = voice.State;
            bool now = Usable(s);
            if (!now && voice.SessionOver)
                return; // the client leaves by itself, or Over says so
            string why = s == OaVoiceState.Offline ? "" : NetText.Clean(voice.Text, NetText.SentenceLength);
            if (why.Length == 0)
                why = "Lost server connection";
            bool mute = s == OaVoiceState.Muted, same;
            ClientConnection c;
            if (now && !up)
                Settle();
            lock (mu)
            {
                c = line;
                if (c == null || failed || now == up && mute == muted)
                    return;
                same = now == up;
                up = now;
                muted = mute;
                key = Pressed.No;
                if (!now)
                    told = Key(s, voice.Text); // the reason says it
            }
            setConnected(data(c), now);
            Release();
            if (same)
                return;
            log(now ? Text.ManagedVoiceLogConnected : Text.ManagedVoiceLogNotConnected(why));
            if (!now)
            {
                Raise(c, why, true);
                return;
            }
            var h = connected(c);
            if (h != null)
                h(c, new ConnectedEventArgs());
        }

        private static string Key(OaVoiceState s, string text)
        {
            return s + " " + text;
        }

        // Once for each reason. That the network is out of reach the client says itself, and that it does not
        // know our place yet is over in a moment.
        private void Tell(OaVoiceState s, string text)
        {
            lock (mu)
            {
                if (line == null || failed || told == Key(s, text))
                    return;
                if (s == OaVoiceState.Offline || s == OaVoiceState.Stopped)
                    return;
                told = Key(s, text);
            }
            text = NetText.Clean(text, NetText.SentenceLength);
            if (text.Length == 0)
                return;
            log(Text.ManagedVoiceLogSaid(text));
            if (Say != null && s != OaVoiceState.ListenOnly)
                Say(text);
        }

        // ---- the push-to-talk key ----
        //
        // A client may pass its key on only while it has voice, or keep it down for itself. A key released while there
        // was none would then leave the microphone open, and the others would hear it once voice is back. So the
        // key is released for the client each time, and whatever the client and its engine believe, nothing is
        // sent before the key is pressed anew. The same when a supervisor's mute begins and ends.

        // As the client tells its engine; any thread.
        public void Key(bool down)
        {
            Action then = null;
            lock (mu)
            {
                if (telling)
                {
                    held |= down;
                    return;
                }
                key = !down ? key == Pressed.Down ? Pressed.Up : key : up && !muted ? Pressed.Down : Pressed.No;
                if (!down)
                {
                    then = released;
                    released = null;
                }
            }
            then?.Invoke();
        }

        // For a client that knows a mute itself, and transmits by itself at its end while the key is still down: it
        // stays muted until the key is released, and so does not show that it transmits. The client hears of both
        // in turn with what is posted to the thread that calls this.
        public void Mute(bool on, Action mute, Action unmute, Action<Action> post)
        {
            int now;
            lock (mu)
            {
                now = ++round;
                released = null;
                telling = !on;
                held = false;
            }
            if (on)
            {
                mute();
                return;
            }
            Func<bool> last = () => now == round;
            unmute();
            post(() =>
            {
                lock (mu)
                {
                    if (!last())
                        return;
                    telling = false;
                    if (!held)
                        return;
                }
                mute();
                post(() => // the client has let go of the key for it
                {
                    lock (mu)
                        if (last())
                            released = () => post(() =>
                            {
                                if (last())
                                    unmute();
                            });
                });
            });
        }

        // The engine has something from the microphone to send. False: it must not.
        public bool Spoken(bool last)
        {
            lock (mu)
            {
                if (key == Pressed.No)
                    return false;
                if (last && key == Pressed.Up)
                    key = Pressed.No;
                return true;
            }
        }

        private void Release()
        {
            try
            {
                LetGo();
            }
            catch (Exception e)
            {
                log(Text.ManagedVoiceLogReleasing(e.ToString()));
            }
        }

        // ---- radios ----

        public void Tune(IEnumerable<TransceiverDto> transceivers)
        {
            var now = transceivers.Select(t => new KeyValuePair<ushort, uint>(t.ID, t.Frequency)).ToList();
            lock (mu)
            {
                if (now.SequenceEqual(tuned))
                    return; // told again every minute or so
                tuned = now;
                if (Renumbers)
                {
                    // The old numbers mean other frequencies now: what was said about them holds for their
                    // channels, and a packet that still has them must not go out.
                    holding = true;
                    var was = tuned.Select(t => new KeyValuePair<ushort, Radio>(t.Key, table.On(t.Value))).Where(t => t.Value != null).ToList();
                    tx = new HashSet<ushort>(was.Where(t => t.Value.Tx).Select(t => t.Key));
                    groups = was.Where(t => t.Value.Group != 0).ToDictionary(t => t.Key, t => t.Value.Group);
                }
                Push();
            }
        }

        // All that transmit when the key is down.
        public void Transmitters(IEnumerable<ushort> ids)
        {
            var now = new HashSet<ushort>(ids);
            lock (mu)
            {
                if (!now.SetEquals(tx))
                {
                    tx = now;
                    Push();
                }
                holding = false;
            }
        }

        public void Couple(IEnumerable<CrossCoupleGroupDto> all)
        {
            var now = new Dictionary<ushort, int>();
            foreach (var g in all.Where(g => g.TransceiverIDs != null && g.TransceiverIDs.Count > 1 && g.ID < OaNative.OA_RADIOS))
                foreach (ushort id in g.TransceiverIDs)
                    now[id] = g.ID + 1;
            lock (mu)
            {
                if (now.Count == groups.Count && !now.Except(groups).Any())
                    return;
                groups = now;
                Push();
            }
        }

        private void Push()
        {
            var t = new RadioTable(table, tuned, tx, groups);
            var radios = t.ForLibrary();
            string now = string.Join(" ", radios.Select(r => r.Index + ":" + r.FreqKhz + (r.Tx ? "t" : "") + r.Group));
            table = t;
            if (now == pushed)
                return;
            if (!voice.SetRadios(radios))
            {
                log(Text.ManagedVoiceLogRadiosNotTaken(now));
                return;
            }
            pushed = now;
            if (t.Left > 0)
                log(Text.ManagedVoiceLogRadiosLeft(t.Left));
        }

        // The user's choice in the client: voices as over a radio, or clear. It wins over the openfsd client's
        // settings, which count while the user has made none: as over a radio is what the client begins with. The
        // library reads their file in any case: beside it, it sees that another program has voice for this account.
        public void Effects(bool on)
        {
            lock (mu)
            {
                if (on == (effects ?? true))
                    return;
                effects = on;
            }
            voice.Effects(on);
        }

        // At the start the file comes after whatever was told before. So the choice is told once voice is there, and
        // nothing made before that is played.
        private void Settle()
        {
            bool? choice;
            lock (mu)
                choice = effects;
            if (choice == null)
                return;
            voice.Effects(choice.Value);
            since = Environment.TickCount;
            settling = true;
        }

        // The choice lasts in the library only until that file changes, or can be read at last. So it is told again;
        // the same once more changes nothing there.
        private void Keep()
        {
            bool on;
            lock (mu)
            {
                if (effects == null || !Passed(kept, KeepMs))
                    return;
                kept = Environment.TickCount;
                on = effects.Value;
            }
            voice.Effects(on);
        }

        // The counter is negative half of the time, and starts again after 49 days.
        internal static bool Passed(int from, int ms)
        {
            return unchecked((uint)(Environment.TickCount - from)) >= (uint)ms;
        }

        // ---- sound out: a thread of its own, for as long as the client wants voice ----

        private sealed class Sender
        {
            private volatile bool left;

            public Sender(VoiceBridge b, ClientConnection c)
            {
                new Thread(() =>
                {
                    while (!left)
                    {
                        IMsgPackTypeName item;
                        bool some = c.VoiceServerTransmitQueue.TryTake(out item, WaitMs);
                        if (b.line != c)
                            continue; // a packet from after a new start is not lost to the old thread
                        try
                        {
                            if (some)
                                b.Transmit(item as RadioTxDto);
                            b.Keep();
                        }
                        catch (Exception e)
                        {
                            b.log(Text.ManagedVoiceLogSending(e.ToString()));
                        }
                    }
                }) { IsBackground = true, Name = "openfsd voice out", Priority = ThreadPriority.AboveNormal }.Start();
            }

            public void Leave()
            {
                left = true;
            }
        }

        private void Transmit(RadioTxDto t)
        {
            if (t == null || !up || failed || holding)
                return;
            uint radios = table.Mask(t.Transceivers);
            if (radios == 0)
                return;
            if (!voice.Send(radios, t.Audio, t.LastPacket) && t.LastPacket)
                voice.Send(radios, null, true); // a packet it does not take still ends there
        }

        // ---- sound in: on the library's receiving thread, which must not wait for anybody ----

        private void Sound(OaVoiceFrame f)
        {
            var c = line;
            if (c == null || !up || failed || !c.ReceiveAudio || f.Short == null || f.Heard.Length == 0)
                return;
            var r = table.At(f.Heard[0].Index);
            if (r == null || Channels.Of(r.Khz) != Channels.Of(f.Heard[0].FreqKhz))
                return; // from before it was tuned elsewhere
            if (settling)
            {
                if (!Passed(since, SettleMs))
                    return;
                settling = false;
            }
            Heard(r, f.Talkers);
            if (c.VoiceServerReceiveQueue.Count >= MostWaiting)
                return;
            var pcm = new byte[FrameBytes];
            Buffer.BlockCopy(f.Short, 0, pcm, 0, Math.Min(FrameBytes, f.Short.Length * 2));
            c.VoiceServerReceiveQueue.Add(new RadioRxDto
            {
                Callsign = Marker,
                SequenceCounter = ++seq,
                Audio = pcm,
                LastPacket = (f.Flags & OaFrameFlags.End) != 0,
                Transceivers = r.Heard,
            });
        }

        // The last one stays until the squelch has closed.
        private static void Heard(Radio r, OaTalker[] talkers)
        {
            var on = talkers.Where(t => (t.Flags & OaTalkerFlags.End) == 0).ToList();
            var now = (on.Count > 0 ? on : talkers.ToList()).Select(t => string.IsNullOrWhiteSpace(t.Callsign) ? "?" : t.Callsign).Distinct().ToArray();
            if (!now.SequenceEqual(r.Names))
                r.Names = now;
        }

        // Who is heard on a transceiver. The same array for as long as it is the same people.
        public string[] Names(ushort id)
        {
            var r = table.Of(id);
            return r == null ? Radio.None : r.Names;
        }

        // `playing` is what the engine finds there: nothing, or our one voice.
        public List<string> Names(ushort id, List<string> playing)
        {
            if (!playing.Contains(Marker))
                return playing;
            var names = Names(id);
            return names.Length > 0 ? names.ToList() : new List<string> { "?" };
        }
    }
}
