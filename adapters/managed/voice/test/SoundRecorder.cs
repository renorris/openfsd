// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY, for the clients' test modules, never in a package: writes down what the client plays and what the
// library gave it, so that the two can be compared sample by sample. Start(DIR, taps) makes there
//   lib.pcm, lib.csv      the library's finished sound, 16 bits, one block of 20 ms after the other as they
//                         came; per block: milliseconds since the start, first sample, samples, garbage collections
//                         so far (all * 10000 + full ones), kHz, flags, the largest sample, who speaks
//   who.csv               who the client is told is heard on a transceiver: milliseconds, its number, callsigns
//   stood.csv             when the whole program stood still for more than 50 ms: since when, how long, collections
//   NAME.f32, NAME.csv    for each tap what it hands on, 32 bit float; per call: the first four of lib.csv
// A tap is an object with Read(float[], int, int): the last one before the sound card, say. All of it is
// 48 kHz mono, except a tap whose client has made two channels of it.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Text;
using System.Threading;

namespace Openfsd.Adapters.VoiceClients.Test
{
    internal static class SoundRecorder
    {
        private const string Warning = "TEST BUILD, never publish this file: it can record what is heard";

        // Everything it needs is taken and touched before the start, and each track has one writer: a lock or a new
        // block of memory here would hold up the threads that play and receive, and look like a fault of theirs.
        private sealed class Track
        {
            public string Name, File;
            public byte[] Sound;
            public double[] Ms;
            public int[] First, Count, Collections;
            public string[] More;
            public int Bytes, Lines, Lost;

            public Track(int bytes, int lines)
            {
                Sound = new byte[bytes];
                Ms = new double[lines];
                First = new int[lines];
                Count = new int[lines];
                Collections = new int[lines];
                More = new string[lines];
                for (var n = 0; n < bytes; n += 4096)
                    Sound[n] = 1;
                for (var n = 0; n < lines; n++)
                    Ms[n] = First[n] = Count[n] = Collections[n] = 1;
            }

            public void Add(Array from, int offset, int bytes, int size, string more)
            {
                if (Lines == Ms.Length || Bytes + bytes > Sound.Length)
                {
                    Lost++;
                    return;
                }
                Ms[Lines] = clock.Elapsed.TotalMilliseconds;
                First[Lines] = Bytes / size;
                Count[Lines] = bytes / size;
                Collections[Lines] = GC.CollectionCount(0) * 10000 + GC.CollectionCount(2); // the full ones are in both
                More[Lines] = more;
                Buffer.BlockCopy(from, offset, Sound, Bytes, bytes);
                Bytes += bytes;
                Lines++;
            }
        }

        private const int Rate = 48000;
        private static readonly object mu = new object();
        private static readonly HashSet<MethodBase> hooked = new HashSet<MethodBase>();
        private static AdapterHost host;
        private static Stopwatch clock;
        private static volatile Track library;
        private static volatile bool running;
        private static StringBuilder who;
        private static StringBuilder stood;
        private static string where;
        private static volatile Dictionary<object, Track> tracks = new Dictionary<object, Track>();

        // engine: the glue's VoiceEngine, a class of the assembly that is tested.
        public static void Install(AdapterHost h, Type engine)
        {
            host = h;
            var bridge = engine.Assembly.GetType(engine.Namespace + ".VoiceBridge", true);
            h.Pass(bridge.GetMethod("Sound", Il.All), typeof(SoundRecorder), prefix: "Came");
            h.Pass(engine.GetMethod("Heard", Il.All), typeof(SoundRecorder), postfix: "Told");
            h.Log.Write(Warning);
        }

        public static string Start(string dir, IDictionary<string, object> taps)
        {
            Stop();
            Directory.CreateDirectory(dir);
            var now = new Dictionary<object, Track>();
            var some = taps.Where(t => t.Value != null).ToList();
            var seconds = some.Count == 1 ? 200 : 100; // these are 32-bit programs
            foreach (var t in some)
            {
                var read = t.Value.GetType().GetMethod("Read", new[] { typeof(float[]), typeof(int), typeof(int) });
                if (hooked.Add(read))
                    host.Pass(read, typeof(SoundRecorder), postfix: "Went");
                now[t.Value] = new Track(seconds * Rate * 4, seconds * 200) { Name = t.Key, File = Path.Combine(dir, t.Key + ".f32") };
            }
            var l = new Track(seconds * Rate * 2, seconds * 100) { Name = "lib", File = Path.Combine(dir, "lib.pcm") };
            lock (mu)
            {
                who = new StringBuilder("ms,transceiver,callsigns").AppendLine();
                stood = new StringBuilder("ms,stood,collections").AppendLine();
                where = dir;
                File.WriteAllText(Path.Combine(dir, "start.txt"), DateTimeOffset.UtcNow.ToUnixTimeMilliseconds().ToString(CultureInfo.InvariantCulture));
                clock = Stopwatch.StartNew();
                library = l;
                tracks = now;
                running = true;
            }
            // Does the whole program stand still, or only a thread that plays or receives? This one waits for nobody.
            new Thread(Watch) { IsBackground = true, Priority = ThreadPriority.Highest, Name = "recorder watch" }.Start();
            return "records " + string.Join(", ", now.Values.Select(t => t.Name)) + " and the library";
        }

        public static string Stop()
        {
            List<Track> all;
            string names, still;
            lock (mu)
            {
                running = false;
                all = tracks.Values.Concat(library == null ? new Track[0] : new[] { library }).ToList();
                tracks = new Dictionary<object, Track>();
                library = null;
                names = who?.ToString();
                still = stood?.ToString();
                who = stood = null;
            }
            if (all.Count == 0)
                return "nothing was recorded";
            Thread.Sleep(50); // a block that is being written
            File.WriteAllText(Path.Combine(where, "who.csv"), names);
            File.WriteAllText(Path.Combine(where, "stood.csv"), still);
            foreach (var t in all)
            {
                using (var w = new StreamWriter(Path.Combine(where, t.Name + ".csv")))
                {
                    w.WriteLine(t.Name == "lib" ? "ms,first,samples,collections,khz,flags,peak,talkers" : "ms,first,samples,collections");
                    for (var n = 0; n < t.Lines; n++)
                        w.WriteLine(Text(t.Ms[n]) + "," + t.First[n] + "," + t.Count[n] + "," + t.Collections[n] + (t.More[n] == null ? "" : "," + t.More[n]));
                }
                using (var f = File.Create(t.File))
                    f.Write(t.Sound, 0, t.Bytes);
            }
            return string.Join(", ", all.Select(t => t.Name + " " + (t.Lines == 0 ? 0 : t.First[t.Lines - 1] + t.Count[t.Lines - 1])
                + (t.Lost == 0 ? "" : " (full: " + t.Lost + " pieces are missing)")));
        }

        private static string Text(double ms)
        {
            return ms.ToString("F2", CultureInfo.InvariantCulture);
        }

        private static void Watch()
        {
            var c = clock;
            var last = c.Elapsed.TotalMilliseconds;
            while (running && c == clock)
            {
                Thread.Sleep(5);
                var now = c.Elapsed.TotalMilliseconds;
                if (now - last > 50)
                    lock (mu)
                        stood?.AppendLine(Text(last) + "," + Text(now - last) + "," + (GC.CollectionCount(0) * 10000 + GC.CollectionCount(2)));
                last = now;
            }
        }

        private static void Came(OaVoiceFrame __0)
        {
            var l = library;
            if (l == null || __0.Short == null)
                return;
            var peak = 0;
            foreach (var x in __0.Short)
                peak = Math.Max(peak, Math.Abs((int)x));
            l.Add(__0.Short, 0, __0.Short.Length * 2, 2, (__0.Heard.Length > 0 ? __0.Heard[0].FreqKhz : 0) + "," + (int)__0.Flags + "," + peak
                + "," + string.Join(" ", __0.Talkers.Select(t => t.Callsign + ((t.Flags & OaTalkerFlags.End) != 0 ? "/end" : ""))));
        }

        private static void Told(ushort __0, object __result)
        {
            var names = (IEnumerable<string>)__result.GetType().GetProperty("ReceivingCallsigns").GetValue(__result, null);
            lock (mu)
                who?.AppendLine(Text(clock.Elapsed.TotalMilliseconds) + "," + __0 + "," + string.Join(" ", names));
        }

        private static void Went(object __instance, float[] __0, int __1, int __result)
        {
            Track t;
            if (__result > 0 && tracks.TryGetValue(__instance, out t))
                t.Add(__0, __1 * 4, __result * 4, 4, null);
        }
    }
}
