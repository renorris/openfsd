// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// adapter.log in the state directory: one line per event, from any thread. Never a password.
//
// Nobody who writes a line waits for the disk: the library's network thread and the client's audio thread do,
// too. A thread of its own puts the lines into the file. While the disk hangs they wait here, up to a limit;
// beyond it they are counted, and the file says how many are missing. Flush before the process ends.
//
// Whatever goes wrong here, nobody else hears of it: an exception that leaves the thread would end the client.
using System;
using System.IO;
using System.Text;
using System.Threading;

namespace Openfsd.Adapters
{
    public sealed class Log
    {
        private const long KeepBytes = 4 * 1024 * 1024;
        internal const int MostWaiting = 1024 * 1024; // characters
        private const int Tries = 20, BetweenMs = 25; // somebody else has the file open

        private readonly Action<string> append;
        private readonly object mu = new object();   // the lines that wait; never held while the disk works
        private readonly object disk = new object(); // held while it does
        private StringBuilder waiting = new StringBuilder();
        private int lines;
        private int missing; // lost after those that wait
        private int before;  // lost before them: the file did not take them
        private Thread writer;

        public Log(string path)
            : this(text => File.AppendAllText(path, text))
        {
            try
            {
                var f = new FileInfo(path);
                if (f.Exists && f.Length > KeepBytes)
                {
                    File.Delete(path + ".1");
                    File.Move(path, path + ".1");
                }
            }
            catch (Exception)
            {
            }
        }

        internal Log(Action<string> append)
        {
            this.append = append;
        }

        public void Write(string line)
        {
            line = Stamp() + line + Environment.NewLine;
            lock (mu)
            {
                if (waiting.Length + line.Length > MostWaiting)
                {
                    missing++;
                    return;
                }
                waiting.Append(line);
                lines++;
                if (writer != null)
                {
                    Monitor.Pulse(mu);
                    return;
                }
                try
                {
                    var t = new Thread(Run) { Name = "adapter log", IsBackground = true };
                    t.Start();
                    writer = t;
                }
                catch (Exception)
                {
                    // the next line tries again
                }
            }
        }

        public void Library(int level, string line)
        {
            Write("openfsd " + (level <= 0 ? "debug" : level == 1 ? "info" : level == 2 ? "warn" : "error") + ": " + line);
        }

        // Every line written before is in the file then. False: the disk has hung for that long.
        public bool Flush(int patienceMs = 2000)
        {
            if (!Monitor.TryEnter(disk, patienceMs))
                return false;
            try
            {
                Put();
                return true;
            }
            finally
            {
                Monitor.Exit(disk);
            }
        }

        private void Run()
        {
            while (true)
            {
                lock (mu)
                    while (lines == 0)
                        Monitor.Wait(mu);
                try
                {
                    Flush(Timeout.Infinite);
                }
                catch (Exception)
                {
                    Thread.Sleep(BetweenMs); // no memory: the lines are still there, or lost
                }
            }
        }

        private void Put()
        {
            StringBuilder text;
            int n;
            lock (mu)
            {
                if (lines == 0)
                    return;
                if (before > 0)
                    waiting.Insert(0, Missing(before));
                if (missing > 0)
                    waiting.Append(Missing(missing));
                n = before + lines + missing;
                text = waiting;
                waiting = new StringBuilder();
                before = lines = missing = 0;
            }
            for (int i = 0; i < Tries; i++)
            {
                try
                {
                    append(text.ToString());
                    return;
                }
                catch (Exception)
                {
                }
                Thread.Sleep(BetweenMs);
            }
            lock (mu)
                before = n;
        }

        private static string Missing(int n)
        {
            return Stamp() + n + " lines are missing here: the disk did not keep up" + Environment.NewLine;
        }

        private static string Stamp()
        {
            return DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss.fff ");
        }
    }
}
