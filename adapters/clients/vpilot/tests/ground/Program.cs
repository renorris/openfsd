// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: glue/Ground.cs with approaches over flat ground, slopes and a cliff. The other's
// terrain arrives up to 3 s late, as the library allows.
using System;
using Openfsd.Adapter.Vpilot;

internal static class Program
{
    private static int bad;

    private static void Ok(string name, bool good, string detail)
    {
        if (!good) bad++;
        Console.WriteLine((good ? "PASS  " : "FAIL  ") + name + "  (" + detail + ")");
    }

    // here(s), there(s): the terrain below at that second; alt(s): the altitude over there.
    private static void Fly(string name, double from, double to, Func<double, double> here, Func<double, double> there, Func<double, double> alt, Func<double, double, double, string> check, double mostFps, bool firstLow = false)
    {
        var g = new Ground();
        double was = double.NaN, told = double.NaN, toldAt = -9, fastest = 0, at100 = double.NaN; string wrong = null;
        long t0 = 1000000;
        for (double s = from; s < to; s += 1 / 60.0)
        {
            double h = alt(s) - there(s);
            if (s - toldAt >= 3 || double.IsNaN(told)) { told = there(s); toldAt = s; }
            bool have = h < 500;
            double o = g.Offset(alt(s), have ? alt(s) - told : (double?)null, here(s), s == from, t0 + (long)((s - from) * 1000));
            if (!double.IsNaN(was)) fastest = Math.Max(fastest, Math.Abs(o - was) * 60);
            was = o;
            if (h < 100 && double.IsNaN(at100)) at100 = alt(s) + o - here(s) - h;
            wrong = wrong ?? check(s, h, o);
        }
        Ok(name, wrong == null && fastest <= mostFps, "moved at most " + fastest.ToString("0.0") + " ft/s; at 100 ft it is " + at100.ToString("0.0") + " ft too high" + (wrong == null ? "" : "; " + wrong));
    }

    private static int Main()
    {
        Func<double, double> down = s => Math.Max(208, 800 - s * 12.4); // 743 ft/min onto a field at 200 ft
        Func<double, double, double, string> settled(double want) => (s, h, o) => h < 100 && Math.Abs(o - want) > 1.5 ? "at " + s.ToString("0.0") + " s moved by " + o.ToString("0.0") : null;
        Fly("flat, 43 ft higher here", 0, 70, s => 243, s => 200, down, settled(43), 3);
        Fly("flat, 47 ft lower here", 0, 70, s => 153, s => 200, down, settled(-47), 3);
        Fly("flat, the same", 0, 70, s => 200, s => 200, down, settled(0), 0.01);
        Fly("first seen at 300 ft", 23, 70, s => 243, s => 200, down, settled(43), 3);
        Fly("first seen at 60 ft", 48, 70, s => 243, s => 200, down, settled(43), 0.5);
        // a coast: the sea, then a cliff of 150 ft two miles... seconds before the threshold
        Func<double, double> coast = s => s < 45 ? 0 : 200, coastHere = s => s < 45 ? 0 : 243;
        Fly("a cliff before the runway", 0, 70, coastHere, coast, down, (s, h, o) => o < -1 || o > 44 ? "at " + s.ToString("0.0") + " s moved by " + o.ToString("0.0") : null, 7);
        // rising ground, 3 %, the same in both but for 20 ft
        Fly("a slope", 0, 70, s => Math.Min(220, 220 - (45 - s) * 7), s => Math.Min(200, 200 - (45 - s) * 7), down, (s, h, o) => Math.Abs(o) > 30 ? "at " + s.ToString("0.0") + " s moved by " + o.ToString("0.0") : null, 6.1);
        // 3 % again, and 40 ft between the two: what is left of them at the touchdown (47.7 s), the later the flat ground begins
        foreach (var end in new[] { new[] { 36.0, 1 }, new[] { 42.0, 3 }, new[] { 45.0, 10 } })
            foreach (double apart in new[] { 40.0, -40 })
            {
                double flat = end[0], most = end[1];
                Func<double, double> hill = s => 200 - Math.Max(0, flat - s) * 7.2;
                Fly((apart > 0 ? "higher" : "lower") + " here, a slope until " + (47.7 - flat).ToString("0.0") + " s before the touchdown", 0, 70, s => hill(s) + apart, hill, down,
                    (s, h, o) => s > 47.7 && Math.Abs(o - apart) > most ? "at " + s.ToString("0.0") + " s off by " + (o - apart).ToString("0.0") : null, 6.6);
            }
        Fly("take-off", 0, 60, s => 243, s => 200, s => 208 + Math.Max(0, s - 10) * 40, (s, h, o) => h > 560 && s > 40 && Math.Abs(o) > 0.5 ? "still moved by " + o.ToString("0.0") : null, 5);
        Console.WriteLine(bad + " failed");
        return bad;
    }
}
