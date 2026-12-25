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
        private const double Flat = 10.0;                  // feet
        private const long LookMs = 3500;                  // the other's terrain can be 3 s old
        private const double SmoothMs = 1000.0, FullMs = 10000.0, FeetPerMs = 0.006;

        private struct Seen { public long At; public double Here, There; }

        private readonly Queue<Seen> seen = new Queue<Seen>();
        private long last, since, noted;
        private bool known;
        private double shift, share;

        // Feet to add to the altitude it would be shown at. height: above the ground over there, null when the
        // network does not say; here, there: the terrain below it in this scenery and in its own; now: ms.
        public double Offset(double shown, double? height, double? here, double there, bool first, long now)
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
                    seen.Enqueue(new Seen { At = now, Here = here.Value, There = there });
                    noted = now;
                }
                while (now - seen.Peek().At > LookMs)
                    seen.Dequeue();
                double miss = here.Value + height.Value - shown;
                // Over a cliff or a hill the two terrains are not of the same moment, and their difference
                // means nothing: what was found before stays.
                if (first)
                {
                    shift = miss;
                    known = true;
                }
                else if (now - since >= LookMs && IsFlat(here.Value, there))
                {
                    double more = (miss - shift) * (1 - Math.Exp(-dt / SmoothMs)), limit = FeetPerMs * dt;
                    shift = known ? shift + Math.Max(-limit, Math.Min(limit, more)) : miss;
                    known = true;
                }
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

        private bool IsFlat(double here, double there)
        {
            double lowHere = here, highHere = here, lowThere = there, highThere = there;
            foreach (var s in seen)
            {
                lowHere = Math.Min(lowHere, s.Here);
                highHere = Math.Max(highHere, s.Here);
                lowThere = Math.Min(lowThere, s.There);
                highThere = Math.Max(highThere, s.There);
            }
            return highHere - lowHere <= Flat && highThere - lowThere <= Flat;
        }
    }
}
