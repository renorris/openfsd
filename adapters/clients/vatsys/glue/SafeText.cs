// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Text and numbers on their way between the network and vatSys. Pure.
using System;
using System.Globalization;
using System.Linq;
using System.Text;

namespace Openfsd.Vatsys
{
    internal static class SafeText
    {
        // What the client's own filter is for, without its loss of everything outside the PC's code
        // page: control and format characters go, and ':' becomes a space where asked.
        public static string ToNetwork(string s, bool colon)
        {
            if (string.IsNullOrEmpty(s))
                return "";
            var b = new StringBuilder(s.Length);
            for (int i = 0; i < s.Length; i++)
            {
                char c = s[i];
                if (char.IsHighSurrogate(c) && i + 1 < s.Length && char.IsLowSurrogate(s[i + 1]))
                {
                    if (!Other(CharUnicodeInfo.GetUnicodeCategory(s, i)))
                        b.Append(c).Append(s[i + 1]);
                    i++;
                    continue;
                }
                if (char.IsSurrogate(c) || Other(CharUnicodeInfo.GetUnicodeCategory(c)))
                    continue;
                b.Append(colon && c == ':' ? ' ' : c);
            }
            return b.ToString();
        }

        private static bool Other(UnicodeCategory c)
        {
            return c == UnicodeCategory.Control || c == UnicodeCategory.Format || c == UnicodeCategory.Surrogate ||
                   c == UnicodeCategory.PrivateUse || c == UnicodeCategory.OtherNotAssigned;
        }

        // Text for the client's message lists: one line of at most `max` characters.
        public static string Line(string s, int max = 1000)
        {
            s = ToNetwork((s ?? "").Replace('\r', ' ').Replace('\n', ' ').Replace('\t', ' '), false).Trim();
            return s.Length <= max ? s : s.Substring(0, char.IsHighSurrogate(s[max - 1]) ? max - 1 : max);
        }

        public static string[] Lines(string s)
        {
            var parts = (s ?? "").Replace("\r\n", "\n").Replace('\r', '\n').Split('\n');
            var r = new System.Collections.Generic.List<string>();
            foreach (var p in parts)
            {
                string l = Line(p);
                if (l.Length > 0)
                    r.Add(l);
            }
            return r.ToArray();
        }

        // A field the client turns into a number without checking it.
        public static string Number(string s, int max)
        {
            int n;
            return int.TryParse((s ?? "").Trim(), NumberStyles.None, CultureInfo.InvariantCulture, out n) && n >= 0 && n <= max
                ? n.ToString(CultureInfo.InvariantCulture) : "0";
        }
    }

    // The client counts a frequency without its leading 1: 122800 is 22800, and 99998 is none.
    internal static class Freq
    {
        public const int None = 99998;

        // HF is below zero: 5598 kHz is -94402.
        private static bool Hf(uint khz)
        {
            return khz >= 2000 && khz < 30000;
        }

        public static int FromKhz(uint khz)
        {
            return Hf(khz) || (khz >= 100000 && khz < 200000) ? (int)khz - 100000 : None;
        }

        // 0: none
        public static uint ToKhz(int fsd)
        {
            if (fsd < 0 && fsd > -100000)
                return Hf((uint)(fsd + 100000)) ? (uint)(fsd + 100000) : 0u;
            return fsd <= 0 || fsd >= None ? 0u : (uint)fsd + 100000u;
        }

        // hf: also those. Not for another controller's position: the client shows them as text of the wrong form.
        public static int[] FromKhz(uint[] khz, bool hf = false)
        {
            var r = new System.Collections.Generic.List<int>();
            foreach (uint k in khz ?? new uint[0])
                if (FromKhz(k) != None && (hf || !Hf(k)))
                    r.Add(FromKhz(k));
            return r.Count > 0 ? r.ToArray() : new[] { None };
        }

        // The first one is the primary, which others see: HF comes after the rest. The network lets a controller
        // speak only on the frequencies named here.
        public static uint[] ToKhz(int[] fsd)
        {
            var r = new System.Collections.Generic.List<uint>();
            foreach (int f in (fsd ?? new int[0]).OrderBy(f => f < 0))
                if (ToKhz(f) != 0 && !r.Contains(ToKhz(f)) && r.Count < 8)
                    r.Add(ToKhz(f));
            return r.ToArray();
        }
    }
}
