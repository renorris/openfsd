// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// status.json: what the openfsd client's launcher shows while the client runs. Written every second,
// and once more with "stopped": true at the end. The first line of fields is the launch contract's,
// the same for every adapter; readers ignore fields they do not know.
using System;
using System.Globalization;
using System.IO;
using System.Text;

namespace Openfsd.Adapters
{
    [Serializable]
    public sealed class AdapterStatus
    {
        public bool Attached;        // the client asked to be online
        public bool ClientConnected; // and is signing in or online
        public bool Online, Reconnecting, Stopped;
        public string Callsign = "";
        public ulong MessagesIn, MessagesOut, StatesIn, StatesOut, Resumes, Reconnects;
        public uint Peers, PeersDirect, RttMs;
        public string Error = "";    // one plain sentence for the user
        public OaVoiceState Voice;   // Stopped also when the user runs the client without voice
        public string VoiceError = ""; // what is wrong with the sound devices, one sentence

        // v: null when there is no session. What the state means needs no sentence from here.
        public static AdapterStatus From(OaStatus s, OaVoiceStatus v)
        {
            return new AdapterStatus
            {
                Voice = v?.State ?? OaVoiceState.Stopped,
                VoiceError = v != null && v.Problems != 0 ? v.Text : "",
                Attached = s.State != OaState.Offline,
                ClientConnected = s.State != OaState.Offline,
                Online = s.State == OaState.Online,
                Reconnecting = s.State == OaState.Reconnecting,
                Callsign = s.Callsign,
                MessagesIn = s.MessagesIn,
                MessagesOut = s.MessagesOut,
                StatesIn = s.StatesIn,
                StatesOut = s.StatesOut,
                Resumes = s.Resumes,
                Reconnects = s.Reconnects,
                Peers = s.Peers,
                PeersDirect = s.PeersDirect,
                RttMs = s.RttMs,
            };
        }

        public string ToJson()
        {
            var b = new StringBuilder("{");
            Add(b, "attached", Attached);
            Add(b, "client_connected", ClientConnected);
            Add(b, "online", Online);
            Add(b, "reconnecting", Reconnecting);
            Add(b, "callsign", Callsign);
            Add(b, "lines_in", MessagesIn);
            Add(b, "lines_out", MessagesOut);
            Add(b, "positions_in", StatesIn);
            Add(b, "positions_out", StatesOut);
            Add(b, "aliases", 0ul);
            Add(b, "resumes", Resumes);
            Add(b, "stopped", Stopped);
            Add(b, "error", Error);
            Add(b, "peers", Peers);
            Add(b, "peers_direct", PeersDirect);
            Add(b, "rtt_ms", RttMs);
            Add(b, "reconnects", Reconnects);
            Add(b, "voice", VoiceName(Voice));
            Add(b, "voice_error", VoiceError);
            return b.Append('}').ToString();
        }

        // The contract's words, the same as in adapters/native/wire.c.
        public static string VoiceName(OaVoiceState v)
        {
            switch (v)
            {
                case OaVoiceState.Offline: return "offline";
                case OaVoiceState.None: return "none";
                case OaVoiceState.Elsewhere: return "elsewhere";
                case OaVoiceState.ListenOnly: return "listen";
                case OaVoiceState.Ready: return "ready";
                case OaVoiceState.Muted: return "muted";
                case OaVoiceState.Cut: return "cut";
                default: return "off";
            }
        }

        private static StringBuilder Key(StringBuilder b, string key)
        {
            return b.Append(b.Length > 1 ? ",\"" : "\"").Append(key).Append("\":");
        }

        private static void Add(StringBuilder b, string key, bool v)
        {
            Key(b, key).Append(v ? "true" : "false");
        }

        private static void Add(StringBuilder b, string key, ulong v)
        {
            Key(b, key).Append(v.ToString(CultureInfo.InvariantCulture));
        }

        private static void Add(StringBuilder b, string key, string v)
        {
            Key(b, key).Append('"').Append(Esc(v)).Append('"');
        }

        // A JSON string's contents.
        public static string Esc(string s)
        {
            var b = new StringBuilder();
            foreach (char c in s ?? "")
            {
                if (c == '"' || c == '\\')
                    b.Append('\\').Append(c);
                else if (c < ' ')
                    b.AppendFormat(CultureInfo.InvariantCulture, "\\u{0:x4}", (int)c);
                else
                    b.Append(c);
            }
            return b.ToString();
        }

        // Never throws: a reader may have the file open for a moment, and the next second writes again.
        public void Write(string stateDir)
        {
            string path = Path.Combine(stateDir, "status.json");
            try
            {
                File.WriteAllText(path + ".tmp", ToJson(), new UTF8Encoding(false));
                if (File.Exists(path))
                    File.Replace(path + ".tmp", path, null);
                else
                    File.Move(path + ".tmp", path);
            }
            catch (IOException)
            {
                // Replace needs the reader to have closed the file; writing in place does not.
                try
                {
                    File.WriteAllText(path, ToJson(), new UTF8Encoding(false));
                }
                catch (IOException)
                {
                }
                catch (UnauthorizedAccessException)
                {
                }
            }
            catch (UnauthorizedAccessException)
            {
            }
        }
    }
}
