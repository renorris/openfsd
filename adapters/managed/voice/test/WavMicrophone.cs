// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY, for the clients' test modules, never in a package: a WAV file in place of the microphone, on a
// computer that has none or whose microphone does not open. Its sound goes in where the capture's would, 20 ms
// at a time, over and over until Stop, whether or not the push-to-talk key is down. What a real microphone
// says meanwhile is dropped. The file: PCM of 16 bits, any rate, any number of channels.
using System;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Threading;

namespace Openfsd.Adapters.VoiceClients.Test
{
    internal static class WavMicrophone
    {
        private const int Rate = 48000, Block = 960; // samples
        private const string Warning = "TEST BUILD, never publish this file: a WAV file can take the place of the microphone";

        private static Type type;                                // the client's class of an open microphone
        private static Action<object, object, object> available; // its handler of the capture's event
        private static Func<byte[], int, object> newEvent;
        private static Func<object> current;
        private static Action<string> log = s => { };
        private static volatile byte[] sound;

        // handler(object sender, WaveInEventArgs e) takes the capture's samples. input: the microphone in
        // use, or null while there is none; one of another class than the handler's takes AddSamples.
        public static void Install(AdapterHost host, MethodInfo handler, Func<object> input)
        {
            type = handler.DeclaringType;
            current = input;
            available = Fast.Call<Action<object, object, object>>(handler);
            newEvent = Fast.New<Func<byte[], int, object>>(handler.GetParameters()[1].ParameterType.GetConstructor(new[] { typeof(byte[]), typeof(int) }));
            if (host != null)
            {
                host.Pass(handler, typeof(WavMicrophone), prefix: "Ours");
                log = host.Log.Write;
            }
            log(Warning);
            try
            {
                timeBeginPeriod(1);
            }
            catch (DllNotFoundException)
            {
            }
            new Thread(Run) { IsBackground = true, Name = "test microphone", Priority = ThreadPriority.AboveNormal }.Start();
        }

        public static string Play(string file)
        {
            var s = Read(File.ReadAllBytes(file));
            sound = s;
            return "speaks " + s.Length / 2 / (Rate / 1000) + " ms of " + Path.GetFileName(file) + ", over and over";
        }

        public static string Stop()
        {
            sound = null;
            return "the WAV file is off";
        }

        private static bool Ours(object __0)
        {
            return sound == null || __0 == null;
        }

        private static void Run()
        {
            var clock = System.Diagnostics.Stopwatch.StartNew();
            byte[] now = null;
            int at = 0;
            string failed = null;
            for (double next = 0; ; next += 20)
            {
                while (clock.Elapsed.TotalMilliseconds < next)
                    Thread.Sleep(1);
                if (clock.Elapsed.TotalMilliseconds > next + 500)
                    next = clock.Elapsed.TotalMilliseconds; // the computer slept
                var s = sound;
                if (s != now)
                {
                    now = s;
                    at = 0;
                }
                if (s == null)
                    continue;
                try
                {
                    var i = current();
                    if (i == null)
                        continue;
                    var block = new byte[Block * 2];
                    Buffer.BlockCopy(s, at, block, 0, block.Length);
                    at = (at + block.Length) % s.Length;
                    Speak(i, block);
                    failed = null;
                }
                catch (Exception e)
                {
                    if (failed != e.Message)
                        log("test microphone: " + e);
                    failed = e.Message;
                }
            }
        }

        internal static void Speak(object input, byte[] block)
        {
            if (!type.IsInstanceOfType(input))
            {
                input.GetType().GetMethod("AddSamples").Invoke(input, new object[] { block, 0, block.Length });
                return;
            }
            // One that never opened has not made the arguments of its own events.
            foreach (var f in Il.Fields(type).Where(f => f.Name.EndsWith("Args", StringComparison.Ordinal) && f.GetValue(input) == null))
                f.SetValue(input, Activator.CreateInstance(f.FieldType));
            available(input, null, newEvent(block, block.Length));
        }

        // Mono at 48 kHz, whole blocks.
        internal static byte[] Read(byte[] file)
        {
            if (file.Length < 12 || Text(file, 0) != "RIFF" || Text(file, 8) != "WAVE")
                throw new InvalidDataException("not a WAV file");
            int channels = 0, rate = 0;
            for (long at = 12; at + 8 <= file.Length;)
            {
                string what = Text(file, (int)at);
                long size = BitConverter.ToUInt32(file, (int)at + 4);
                int body = (int)at + 8;
                size = Math.Min(size, file.Length - body); // some programs never fill it in
                if (what == "fmt " && size >= 16)
                {
                    int kind = BitConverter.ToUInt16(file, body);
                    if (kind == 0xFFFE && size >= 26)
                        kind = BitConverter.ToUInt16(file, body + 24);
                    channels = BitConverter.ToUInt16(file, body + 2);
                    rate = BitConverter.ToInt32(file, body + 4);
                    if (kind != 1 || BitConverter.ToUInt16(file, body + 14) != 16 || channels == 0 || rate <= 0)
                        throw new InvalidDataException("not PCM of 16 bits");
                }
                else if (what == "data" && channels > 0)
                    return Mono(file, body, (int)(size / 2 / channels), channels, rate);
                at = body + size + (size & 1);
            }
            throw new InvalidDataException("no sound in it");
        }

        private static byte[] Mono(byte[] file, int body, int frames, int channels, int rate)
        {
            if (frames == 0)
                throw new InvalidDataException("no sound in it");
            Func<long, double> frame = n =>
            {
                double sum = 0;
                for (int c = 0; n < frames && c < channels; c++)
                    sum += BitConverter.ToInt16(file, body + 2 * ((int)n * channels + c));
                return sum / channels;
            };
            long count = ((long)frames * Rate + rate - 1) / rate;
            var to = new byte[(count + Block - 1) / Block * Block * 2];
            for (long i = 0; i < count; i++)
            {
                long n = i * rate / Rate;
                double part = (double)(i * rate % Rate) / Rate;
                short v = (short)Math.Round(frame(n) * (1 - part) + (part > 0 ? frame(n + 1) * part : 0));
                to[2 * i] = (byte)v;
                to[2 * i + 1] = (byte)(v >> 8);
            }
            return to;
        }

        private static string Text(byte[] b, int at)
        {
            return System.Text.Encoding.ASCII.GetString(b, at, 4);
        }

        [DllImport("winmm.dll")]
        private static extern uint timeBeginPeriod(uint ms);
    }
}
