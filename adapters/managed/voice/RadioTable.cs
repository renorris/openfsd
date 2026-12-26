// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The client's transceivers (a number and a frequency each) and the library's radios (one for each channel).
// A client may have one channel twice, on COM1 and COM2: that is one radio of the network, or it
// would be heard twice. A table never changes; the bridge makes a new one when the client tunes.
using System.Collections.Generic;
using System.Linq;
using GeoVR.Shared;

namespace Openfsd.Adapters.VoiceClients
{
    internal static class Channels
    {
        // Hz as the client has it, and kHz as the library wants it.
        public static uint Khz(uint hz)
        {
            return (hz + 500) / 1000;
        }

        // Names of the same channel give the same number: 118.020 and 118.025, 118.005 and 118.000.
        public static uint Of(uint khz)
        {
            if (khz < 118000 || khz >= 137000)
                return khz;
            switch (khz % 50)
            {
                case 5: return khz - 5;
                case 20: return khz + 5;
                case 30: return khz - 5;
                default: return khz;
            }
        }
    }

    internal sealed class Radio
    {
        public int Index;
        public uint Khz;                      // as tuned
        public List<RxTransceiverDto> Heard;  // the client's transceivers on it, for each frame
        public bool Tx;
        public int Group;
        public volatile string[] Names = None; // who is heard; replaced when it changes, never written to

        public static readonly string[] None = new string[0];
    }

    internal sealed class RadioTable
    {
        public static readonly RadioTable Empty = new RadioTable();

        private readonly Radio[] radios = new Radio[OaNative.OA_RADIOS];
        private readonly Dictionary<ushort, Radio> byId = new Dictionary<ushort, Radio>();

        public int Left { get; private set; } // transceivers there is no radio for

        private RadioTable()
        {
        }

        // A channel keeps its radio for as long as it is tuned, so that nothing that is said there breaks
        // off when another one changes.
        public RadioTable(RadioTable before, IList<KeyValuePair<ushort, uint>> tuned, ICollection<ushort> tx, IDictionary<ushort, int> groups)
        {
            var channels = tuned.Where(t => t.Value != 0).GroupBy(t => Channels.Of(Channels.Khz(t.Value)))
                .OrderByDescending(g => g.Any(t => tx.Contains(t.Key))).ToList();
            Left = channels.Skip(radios.Length).Sum(g => g.Count());
            channels = channels.Take(radios.Length).ToList();
            var made = new List<Radio>();
            foreach (var g in channels.OrderBy(g => g.Min(t => t.Key)))
            {
                int id = 0;
                g.Any(t => groups.TryGetValue(t.Key, out id));
                var was = before.radios.FirstOrDefault(r => r != null && Channels.Of(r.Khz) == g.Key);
                var r2 = new Radio
                {
                    Index = was == null ? -1 : was.Index,
                    Khz = Channels.Khz(g.First().Value),
                    Heard = g.Select(t => new RxTransceiverDto { ID = t.Key, Frequency = t.Value, DistanceRatio = 1f }).ToList(),
                    Tx = g.Any(t => tx.Contains(t.Key)),
                    Group = id,
                    Names = was == null ? Radio.None : was.Names,
                };
                made.Add(r2);
                foreach (var t in g)
                    byId[t.Key] = r2;
                if (was != null)
                    radios[was.Index] = r2;
            }
            foreach (var r in made.Where(r => r.Index < 0))
            {
                r.Index = System.Array.IndexOf(radios, null);
                radios[r.Index] = r;
            }
        }

        public Radio At(int index)
        {
            return index >= 0 && index < radios.Length ? radios[index] : null;
        }

        public Radio Of(ushort id)
        {
            Radio r;
            return byId.TryGetValue(id, out r) ? r : null;
        }

        public Radio On(uint hz)
        {
            uint channel = Channels.Of(Channels.Khz(hz));
            return radios.FirstOrDefault(r => r != null && Channels.Of(r.Khz) == channel);
        }

        // Bit n for the radio with index n.
        public uint Mask(IEnumerable<TxTransceiverDto> on)
        {
            uint m = 0;
            foreach (var t in on ?? Enumerable.Empty<TxTransceiverDto>())
            {
                var r = Of(t.ID);
                if (r != null)
                    m |= 1u << r.Index;
            }
            return m;
        }

        public List<OaRadio> ForLibrary()
        {
            return radios.Where(r => r != null).Select(r => new OaRadio { Index = r.Index, FreqKhz = r.Khz, Rx = true, Tx = r.Tx, Group = r.Group }).ToList();
        }
    }
}
