// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Thins a stream of ticks (simulator frames) to at most a rate: what the own aircraft is polled with.
using System.Diagnostics;

namespace Openfsd.Adapters
{
    public sealed class Pace
    {
        public const double OwnAircraftHz = 30;

        private readonly double interval; // ms
        private readonly Stopwatch clock = Stopwatch.StartNew();
        private double next;

        public Pace(double hz)
        {
            interval = 1000 / hz;
        }

        // Call on every frame: true on the frames to use. Over any second there are never more than the
        // rate; frames at a multiple of it (60 Hz for 30) are thinned evenly in spite of jitter, and
        // frames slower than it are all used.
        public bool Due()
        {
            return Due(clock.Elapsed.TotalMilliseconds);
        }

        public bool Due(double ms)
        {
            if (ms < next - interval / 8)
                return false;
            // The credit a late frame leaves is small: a stall is not made up for with a burst.
            next = (next > ms - interval / 4 ? next : ms - interval / 4) + interval;
            return true;
        }
    }
}
