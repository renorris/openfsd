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
        public const int NameLength = 48;      // a network's or a person's name
        public const int SentenceLength = 240; // a reason given by the server

        public const string AccountHint = "Change in the openfsd app";

        // One line of plain text: no control or formatting characters (a line break becomes a space),
        // no lone surrogates, runs of spaces made one, at most `max` characters.
        public static string Clean(string s, int max)
        {
            var b = new StringBuilder();
            bool space = false;
            s = s ?? "";
            for (int i = 0; i < s.Length; i++)
            {
                char c = s[i];
                int n = 1;
                if (char.IsHighSurrogate(c) && i + 1 < s.Length && char.IsLowSurrogate(s[i + 1]))
                    n = 2;
                else if (char.IsSurrogate(c))
                    continue;
                var cat = CharUnicodeInfo.GetUnicodeCategory(s, i);
                if (char.IsWhiteSpace(c) || cat == UnicodeCategory.Control)
                {
                    space = b.Length > 0;
                    continue;
                }
                if (cat == UnicodeCategory.Format || cat == UnicodeCategory.PrivateUse || cat == UnicodeCategory.OtherNotAssigned)
                {
                    i += n - 1;
                    continue;
                }
                int need = n + (space ? 1 : 0);
                if (b.Length + need > max)
                {
                    // room for the ellipsis, not in the middle of a character
                    if (b.Length + 1 > max && b.Length > 0)
                        b.Length -= b.Length > 1 && char.IsLowSurrogate(b[b.Length - 1]) ? 2 : 1;
                    return b.Append('…').ToString();
                }
                if (space)
                    b.Append(' ');
                space = false;
                b.Append(s, i, n);
                i += n - 1;
            }
            return b.ToString();
        }

        // The read-only line of a connect window: "<network> · <name> (<CID>)".
        public static string Account(LaunchOptions o)
        {
            string name = Clean(o.RealName, NameLength);
            string who = name.Length == 0 ? "CID " + o.Cid : name + " (" + o.Cid + ")";
            return Network(o) + " · " + who;
        }

        public static string Network(LaunchOptions o)
        {
            string n = Clean(o.NetworkName, NameLength);
            return n.Length > 0 ? n : "openfsd";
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

        // Why the session ended and what to do, from an Offline event.
        public static string Offline(OaEvent e, string network)
        {
            string why = Clean(e.Text, SentenceLength);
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
