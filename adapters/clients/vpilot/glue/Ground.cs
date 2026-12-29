// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// How far an aircraft near the ground is moved up or down, so that it lands on the
// runway of this scenery: from 450 ft above the ground on, more and more, and all of it below 100 ft, where
// vPilot itself takes over what is left (it would do all of it there, within two seconds, and the aircraft
// would bob up or down on short final). Nothing of vPilot's in here: tests/ground runs it without Windows.
using System;
using System.Collections.Generic;

namespace Openfsd.Adapter.Vpilot
{
    internal sealed class Ground
    {
        private const double High = 450.0, Low = 100.0;    // feet above the ground; the network says it below 500
        private const long LookMs = 4000;                  // the other's terrain can be 3 s old, and is eased in over 1 s
        private const double Apart = 500.0;                // feet: two sceneries never differ by so much, one is wrong
        private const double SmoothMs = 1000.0, FullMs = 10000.0, FeetPerMs = 0.006;

        private struct Seen { public long At; public double Here; }

        private readonly Queue<Seen> seen = new Queue<Seen>();
        private long last, since, noted;
        private bool known;
        private double shift, share;

        // Feet to add to the altitude it would be shown at. height: above the ground over there, null when the
        // network does not say; here: the terrain below it in this scenery; now: ms.
        public double Offset(double shown, double? height, double? here, bool first, long now)
        {
            double dt = Math.Max(0, now - last);
            last = now;
            if (first)
            {
                seen.Clear();
                known = false;
                share = 0;
            }
            double want = 0;
            if (height.HasValue && here.HasValue)
            {
                if (seen.Count == 0)
                    since = now;
                if (seen.Count == 0 || now - noted >= 100)
                {
                    seen.Enqueue(new Seen { At = now, Here = here.Value });
                    noted = now;
                }
                while (now - seen.Peek().At > LookMs)
                    seen.Dequeue();
                // The other's terrain is that of a moment ago, but not of which: the terrain here at that moment was
                // between the lowest and the highest of the last seconds, and so the difference is between two
                // values as well. On flat ground they are one. On a slope they are apart, but come close to the
                // difference again and again, each from its side, and what is outside of them moves in. Over a cliff
                // they are so far apart that what was found before stays.
                double low = here.Value, high = low, was = shift;
                foreach (var s in seen)
                {
                    low = Math.Min(low, s.Here);
                    high = Math.Max(high, s.Here);
                }
                double add = height.Value - shown;
                low += add;
                high += add;
                if (first)
                {
                    shift = here.Value + add;
                    known = true;
                }
                else if (now - since >= LookMs)
                {
                    double miss = Math.Max(low, Math.Min(high, known ? shift : 0));
                    double more = (miss - shift) * (1 - Math.Exp(-dt / SmoothMs)), limit = FeetPerMs * dt;
                    shift = known ? shift + Math.Max(-limit, Math.Min(limit, more)) : miss;
                    known = true;
                }
                if (Math.Abs(shift) > Apart)
                    shift = was;
                if (known)
                    want = Math.Max(0, Math.Min(1, (High - height.Value) / (High - Low)));
            }
            else
                seen.Clear();
            // Never all at once, for instance when the terrain is known late.
            double most = first ? 1 : dt / FullMs;
            share += Math.Max(-most, Math.Min(most, want - share));
            if (share == 0 && !height.HasValue)
                known = false;
            return share * shift;
        }
    }
}
