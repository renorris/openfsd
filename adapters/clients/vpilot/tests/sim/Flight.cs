// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY. The own aircraft's flight: banked, coordinated turns with a real roll rate, and
// climbs, so that every rate and velocity belongs to the same motion. The same model as flyer.c.
using System;
using System.Collections.Generic;
using System.Globalization;

namespace Vpilot.TestSim
{
    internal sealed class Flight
    {
        private const double G = 9.80665, Rad = Math.PI / 180.0, RollRate = 5.0;

        internal struct Segment { internal double Seconds, Bank, Climb; }

        internal readonly List<Segment> Segments = new List<Segment>();
        internal double Lat = 53.42, Lon = -6.10, Alt = 5000, Heading = 90, Knots = 250; // Alt: true, feet
        internal double Bank, Pitch, Vs, P, Q, R;   // degrees (right, up), ft/min, body rates in deg/s
        internal double North, East, Up;            // m/s
        internal bool Paused, OnGround;
        // The earth it flies over, WGS84 unless told otherwise; the speed is the one at the aircraft's height.
        internal double EarthA = 6378137.0, EarthE2 = 6.69437999014e-3;
        private double t;

        internal void Step(double dt)
        {
            if (Paused)
                return;
            double left = dt;
            while (left > 1e-9)
            {
                double h = Math.Min(left, 0.004);
                Small(h);
                left -= h;
            }
        }

        private void Small(double h)
        {
            t += h;
            double bank = 0, climb = 0, at = 0;
            foreach (var s in Segments)
            {
                bank = s.Bank;
                climb = s.Climb;
                at += s.Seconds;
                if (t < at)
                    break;
            }
            double v = Knots * 0.514444, roll = Math.Max(-RollRate, Math.Min(RollRate, (bank - Bank) / h));
            Bank += roll * h;
            Vs += Math.Max(-500, Math.Min(500, (climb - Vs) / h)) * h;
            double pitch = v < 1 ? 0 : Math.Atan2(Vs * 0.00508, v) / Rad + (OnGround ? 0 : 2.5);
            double pitchRate = (pitch - Pitch) / h;
            if (Math.Abs(pitchRate) > 10)
                pitchRate = 0;                      // the first step
            Pitch = pitch;
            double turn = v < 1 || OnGround ? 0 : G * Math.Tan(Bank * Rad) / v / Rad;
            Heading = (Heading + turn * h + 360) % 360;
            North = v * Math.Cos(Heading * Rad);
            East = v * Math.Sin(Heading * Rad);
            Up = Vs * 0.00508;
            double s1 = Math.Sin(Lat * Rad), w = 1 - EarthE2 * s1 * s1;
            Lat += North * h / (EarthA * (1 - EarthE2) / (w * Math.Sqrt(w)) + Alt * 0.3048) / Rad;
            Lon += East * h / ((EarthA / Math.Sqrt(w) + Alt * 0.3048) * Math.Cos(Lat * Rad)) / Rad;
            Alt += Vs / 60 * h;
            double sp = Math.Sin(Pitch * Rad), cp = Math.Cos(Pitch * Rad), sb = Math.Sin(Bank * Rad), cb = Math.Cos(Bank * Rad);
            P = roll - turn * sp;
            Q = pitchRate * cb + turn * cp * sb;
            R = -pitchRate * sb + turn * cp * cb;
        }

        internal static double Num(string s)
        {
            return double.Parse(s, NumberStyles.Float, CultureInfo.InvariantCulture);
        }
    }
}
