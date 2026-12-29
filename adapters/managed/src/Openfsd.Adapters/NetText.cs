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

        public static string AccountHint
        {
            get { return Text.AccountChange; }
        }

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
#if OPENFSD_CORECLR // the client has only this one
                var cat = CharUnicodeInfo.GetUnicodeCategory(n == 2 ? char.ConvertToUtf32(c, s[i + 1]) : c);
#else
                var cat = CharUnicodeInfo.GetUnicodeCategory(s, i);
#endif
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

#if !OPENFSD_CORECLR
        // The read-only line of a connect window: "<network> · <name> (<CID>)".
        public static string Account(LaunchOptions o)
        {
            string name = Clean(o.RealName, NameLength).Trim();
            return name.Length == 0 ? Text.ManagedAccountNoName(o.NetworkName, o.Cid) : Text.ManagedAccountLine(o.NetworkName, name, o.Cid);
        }
#endif

        // One word for where the client shows its state.
        public static string State(OaState s)
        {
            switch (s)
            {
                case OaState.Connecting: return Text.ManagedSessionWordConnecting;
                case OaState.Online: return Text.ManagedSessionWordOnline;
                case OaState.Reconnecting: return Text.ManagedSessionWordReconnecting;
                default: return Text.ManagedSessionWordOffline;
            }
        }

        public static string Connecting(string network, string callsign)
        {
            return Text.ManagedSessionConnecting(network, callsign);
        }

        public static string Online(string network, string callsign)
        {
            return Text.ManagedSessionOnline(network, callsign);
        }

        public static string Reconnecting(string network)
        {
            return Text.ManagedSessionReconnecting(network);
        }

        public static string Back(string network)
        {
            return Text.ManagedSessionBack(network);
        }

        // After AdapterHost.Fail: no way back but a new start.
        public static string Stopped(string client)
        {
            return Text.StatusRefusal(client);
        }

        // Something else in the client's process took the adapter's hooks away.
        public static string TakenOut(string client)
        {
            return Text.ManagedStatusClosedPartLost(client);
        }

        // Why the session ended and what to do, from an Offline event.
        public static string Offline(OaEvent e, string network)
        {
            string why = Clean(e.Text, SentenceLength).Trim();
            switch (e.Code)
            {
                case OaOffline.Requested:
                    return Text.ManagedSessionEndedDisconnected(network);
                case OaOffline.Refused:
                    return Refused(e.Error, why, network);
                case OaOffline.Killed:
                    return why.Length > 0 ? Text.ManagedSessionEndedRemovedBecause(network, why) : Text.ManagedSessionEndedRemoved(network);
                case OaOffline.Unreachable:
                    return Text.ManagedSessionEndedUnreachable(network);
                default:
                    return why.Length > 0 ? Text.ManagedSessionEndedOtherBecause(network, why) : Text.ManagedSessionEndedOther(network);
            }
        }

        // The login's error codes are the v2 protocol's (docs/protocol-v2.md).
        private static string Refused(int code, string why, string network)
        {
            switch (code)
            {
                case 1: return Text.ManagedSessionRefusedCallsignInUse(network);
                case 2: return Text.ManagedSessionRefusedCallsignInvalid(network);
                case 3: return Text.ManagedSessionRefusedOnlineAlready(network);
                case 6: return Text.ManagedSessionRefusedPassword(network);
                case 10: case 16: return Text.ManagedSessionRefusedVersion(network);
                case 11: return Text.ManagedSessionRefusedRating(network);
                case 12: return Text.ManagedSessionRefusedFull(network);
                case 13: return Text.ManagedSessionRefusedSuspended(network);
                case 14: return Text.ManagedSessionRefusedNotAllowed(network);
                case 15: return Text.ManagedSessionRefusedPosition(network);
                case 17: return Text.ManagedSessionRefusedTimeout(network);
                case 32: return Text.ManagedSessionRefusedTooOften;
                case 37: case 41: return Text.ManagedSessionRefusedServer(network);
                default: return why.Length > 0 ? Text.ManagedSessionRefusedOtherBecause(network, why) : Text.ManagedSessionRefusedOther(network);
            }
        }
    }
}
