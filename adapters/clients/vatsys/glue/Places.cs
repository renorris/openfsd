// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Which position of the profile a callsign belongs to. Pure: tested without the client (../tests).
using System;
using System.Collections.Generic;
using System.Linq;

namespace Openfsd.Vatsys
{
    internal static class Places
    {
        // Which of the profile's positions a callsign means: the one of that name, else the one whose first
        // sector has it, else any that has the sector; -1: none.
        public static int PositionFor(string callsign, IList<KeyValuePair<string, string[]>> all)
        {
            Func<string, bool> same = s => callsign.Length > 0 && string.Equals((s ?? "").Trim(), callsign, StringComparison.OrdinalIgnoreCase);
            foreach (var test in new Func<KeyValuePair<string, string[]>, bool>[]
                     { p => same(p.Key), p => p.Value.Length > 0 && same(p.Value[0]), p => p.Value.Any(same) })
                for (int i = 0; i < all.Count; i++)
                    if (test(all[i]))
                        return i;
            return -1;
        }
    }
}
