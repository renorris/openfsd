// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// An ATIS as the network takes it: Opus packets of 20 ms and at most 160 bytes, a pause of at most 10 s,
// 262144 bytes in all. Pure, tested in ../tests/mapping.
using System;
using System.Collections.Generic;
using System.Linq;

namespace Openfsd.Vatsys
{
    internal static class Recordings
    {
        public const int PacketMax = 160;
        public const int BytesMax = 262144;
        private const int Best = 16000, Least = 6000; // bit/s
        private const int AudioPerSecond = 96000;     // bytes: 48 kHz, 16 bits
        private const int FrameMs = 20, PauseMaxMs = 10000;
        private const int ForSilence = 16384;         // bytes kept free

        // The encoder's rate: 16 kbit/s, less only for a recording that would not fit then. The rate varies,
        // so a tenth stays free.
        public static int Rate(int audioBytes)
        {
            double seconds = Math.Max(1.0, (double)audioBytes / AudioPerSecond);
            double room = (BytesMax - ForSilence) * 0.9 - seconds * (1000 / FrameMs); // each packet has a byte for its length
            return (int)Math.Max(Least, Math.Min(Best, room * 8 / seconds));
        }

        // The packets for the library, or null and why not. everyMs: how often the client wants it to
        // begin. What is longer than a pause may be goes behind the recording as packets without sound.
        public static List<byte[]> Of(IList<byte[]> opus, double everyMs, out uint pauseMs, out string why)
        {
            pauseMs = 0;
            why = "";
            // Without the last one: the remainder of less than 20 ms.
            var r = (opus ?? new byte[0][]).Take(Math.Max(1, (opus?.Count ?? 0) - 1)).ToList();
            if (r.Count == 0 || r.Any(p => p == null || p.Length == 0 || p.Length > PacketMax))
            {
                why = r.Count == 0 ? "The recording is empty." : "The recording has a packet the network does not take.";
                return null;
            }
            double rest = Math.Max(0, everyMs - r.Count * FrameMs);
            pauseMs = (uint)(Math.Min(rest, PauseMaxMs) / FrameMs) * FrameMs;
            int left = BytesMax - r.Sum(p => p.Length + (p.Length < 128 ? 1 : 2)) - (int)pauseMs / FrameMs * 2;
            if (left < 0)
            {
                why = "The recording is too long for the network. Make it shorter than four minutes.";
                return null;
            }
            var silence = new[] { (byte)(r[r.Count - 1][0] & 0xfc) };
            for (int n = (int)Math.Min((rest - pauseMs) / FrameMs, Math.Min(left, ForSilence) / 2); n > 0; n--)
                r.Add(silence);
            return r;
        }
    }
}
