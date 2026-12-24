// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Text for the client's own windows: what comes from the network made safe to show, and the
// connection's state in plain words, the same in every client.
using System;
using System.Globalization;
using System.Text;

namespace Openfsd.Adapters
{
    public static class NetText
    {
        public const int NameLength = 48;      // a network's or a person's name, where a window shows it
        public const int SentenceLength = 240; // a reason given by the server
        public const int MessageLength = 2048; // any other text
        public const int DataLength = 16384;   // a message's arguments, which may be data

        public const string AccountHint = "Change in the openfsd app";

        // Every text that comes from outside goes through this: the launcher's --network and --name, and
        // whatever the network sends (OaSession does it before an event reaches the glue). The result is
        // one line of plain text of at most `max` characters: a line break, tab or other control
        // character becomes a space; formatting characters (which can reverse or hide text), private-use
        // characters and halves of characters are dropped; what is cut ends in "...".
        public static string Clean(string s, int max)
        {
            if (string.IsNullOrEmpty(s))
                return "";
            int i = 0;
            while (i < s.Length && s[i] >= ' ' && s[i] < 0x7f)
                i++;
            if (i == s.Length && i <= max)
                return s;
            var b = new StringBuilder(Math.Min(s.Length, max));
            for (i = 0; i < s.Length; i++)
            {
                char c = s[i];
                int n = 1;
                if (char.IsHighSurrogate(c) && i + 1 < s.Length && char.IsLowSurrogate(s[i + 1]))
                    n = 2;
                else if (char.IsSurrogate(c))
                    continue;
                var cat = CharUnicodeInfo.GetUnicodeCategory(s, i);
                if (cat == UnicodeCategory.Format || cat == UnicodeCategory.PrivateUse || cat == UnicodeCategory.OtherNotAssigned ||
                    c == '\r' && i + 1 < s.Length && s[i + 1] == '\n')
                {
                    i += n - 1;
                    continue;
                }
                bool space = cat == UnicodeCategory.Control || cat == UnicodeCategory.LineSeparator || cat == UnicodeCategory.ParagraphSeparator;
                if (b.Length + n > max)
                {
                    const string end = "...";
                    int keep = Math.Max(0, max - end.Length);
                    if (keep > 0 && char.IsHighSurrogate(b[keep - 1]))
                        keep--;
                    b.Length = Math.Min(b.Length, keep);
                    return b.Append(end, 0, Math.Min(end.Length, max)).ToString();
                }
                if (space)
                    b.Append(' ');
                else
                    b.Append(s, i, n);
                i += n - 1;
            }
            return b.ToString();
        }

        // The read-only line of a connect window: "<network> · <name> (<CID>)".
        public static string Account(LaunchOptions o)
        {
            string name = Clean(o.RealName, NameLength).Trim();
            string who = name.Length == 0 ? "CID " + o.Cid : name + " (" + o.Cid + ")";
            return o.NetworkName + " · " + who;
        }

        // One word for where the client shows its state.
        public static string State(OaState s)
        {
            switch (s)
            {
                case OaState.Connecting: return "Connecting";
                case OaState.Online: return "Online";
                case OaState.Reconnecting: return "Reconnecting";
                default: return "Offline";
            }
        }

        public static string Connecting(string network, string callsign)
        {
            return "Connecting to " + network + " as " + callsign + "...";
        }

        public static string Online(string network, string callsign)
        {
            return "Online on " + network + " as " + callsign + ".";
        }

        public static string Reconnecting(string network)
        {
            return "Reconnecting to " + network + ". Your session is kept.";
        }

        public static string Back(string network)
        {
            return "Back online on " + network + ".";
        }

        // After AdapterHost.Fail: no way back but a new start.
        public static string Stopped(string client)
        {
            return "openfsd has stopped working in this window. Close it and start " + client + " again from the openfsd app.";
        }

        // Something else in the client's process took the adapter's hooks away.
        public static string TakenOut(string client)
        {
            return "openfsd had to close " + client + ": a plug-in in it switched openfsd off. Start " + client + " again from the openfsd app.";
        }

        // Why the session ended and what to do, from an Offline event.
        public static string Offline(OaEvent e, string network)
        {
            string why = Clean(e.Text, SentenceLength).Trim();
            switch (e.Code)
            {
                case OaOffline.Requested:
                    return "Disconnected from " + network + ".";
                case OaOffline.Refused:
                    return Refused(e.Error, why, network);
                case OaOffline.Killed:
                    return why.Length > 0 ? "You were removed from " + network + ": " + why : "You were removed from " + network + ".";
                case OaOffline.Unreachable:
                    return "Could not reach " + network + ". Check your internet connection, then connect again.";
                default:
                    return "The connection to " + network + " ended" + (why.Length > 0 ? ": " + why : ". Connect again.");
            }
        }

        // The login's error codes are the v2 protocol's (docs/protocol-v2.md).
        private static string Refused(int code, string why, string network)
        {
            switch (code)
            {
                case 1: return "This callsign is in use on " + network + ". Choose another one, then connect again.";
                case 2: return network + " does not accept this callsign. Choose another one, then connect again.";
                case 3: return "Your account is online on " + network + " already. Disconnect there, then connect again.";
                case 6: return network + " does not know this CID and password. Change them in the openfsd app, then connect again.";
                case 10: case 16: return "This adapter does not work with " + network + ". Update the openfsd app, then connect again.";
                case 11: return "Your account's rating is not high enough for this on " + network + ".";
                case 12: return network + " is full. Try again in a few minutes.";
                case 13: return "Your account is suspended on " + network + ". Ask the network's staff.";
                case 14: return "Your account may not do this on " + network + ".";
                case 15: return "Your account may not take this position on " + network + ". Choose another one, then connect again.";
                case 17: return network + " did not answer the login in time. Connect again.";
                case 32: return "Too many attempts. Wait a minute, then connect again.";
                case 37: case 41: return network + " has a problem at the moment. Try again in a few minutes.";
                default: return network + " refused the login" + (why.Length > 0 ? ": " + why : ".");
            }
        }
    }
}
