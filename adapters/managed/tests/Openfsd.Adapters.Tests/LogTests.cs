// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;

namespace Openfsd.Adapters.Tests
{
    public static class LogTests
    {
        private static string[] Lines(string text)
        {
            return text.Split(new[] { Environment.NewLine }, StringSplitOptions.RemoveEmptyEntries).Select(l => l.Substring(24)).ToArray();
        }

        // A disk that hangs: whoever writes goes on at once, what is too much is counted, and the rest comes in order.
        public static void NobodyWaitsForTheDisk()
        {
            const int all = 30000;
            var text = new StringBuilder();
            using (var hangs = new ManualResetEvent(false))
            using (var there = new ManualResetEvent(false))
            {
                var log = new Log(s => { there.Set(); hangs.WaitOne(); text.Append(s); });
                log.Write("the first");
                Assert.True(there.WaitOne(10000), "written by another thread");
                for (int i = 0; i < all; i++) // comes back only if no line waits
                    log.Write("line " + i.ToString("00000") + new string('.', 50));
                Assert.True(!log.Flush(50), "says that the disk hangs");
                hangs.Set();
                Assert.True(log.Flush(10000), "written");
                log.Write("the last");
                Assert.True(log.Flush(10000), "written");
            }
            var got = Lines(text.ToString());
            int kept = got.Count(l => l.StartsWith("line ", StringComparison.Ordinal));
            Assert.True(kept > 1000 && kept < all && text.Length < Log.MostWaiting + 1000, kept + " lines, " + text.Length + " characters");
            Assert.Equal("the first", got[0]);
            Assert.True(got.Skip(1).Take(kept).Select(l => int.Parse(l.Substring(5, 5))).SequenceEqual(Enumerable.Range(0, kept)), "in order");
            Assert.Equal((all - kept) + " lines are missing here: the disk did not keep up", got[kept + 1]);
            Assert.Equal("the last", got[kept + 2]);
            Assert.Equal(kept + 3, got.Length);
        }

        // Somebody else has the file open for a moment, and then for good.
        public static void AFileThatIsTaken()
        {
            var text = new StringBuilder();
            int tries = 0;
            bool never = false;
            var log = new Log(s =>
            {
                if (never || tries++ < 3)
                    throw new IOException("taken");
                text.Append(s);
            });
            log.Write("one");
            Assert.True(log.Flush(10000), "written");
            Assert.Equal("one", string.Join("|", Lines(text.ToString())), "tried again");
            never = true;
            log.Write("two");
            log.Write("three");
            log.Flush(10000);
            never = false;
            log.Write("four");
            log.Flush(10000);
            Assert.Equal("one|2 lines are missing here: the disk did not keep up|four", string.Join("|", Lines(text.ToString())), "given up");
        }

        // Whatever the disk or the path has to say: the thread that writes lives on, and the client with it.
        public static void NoExceptionLeavesIt()
        {
            foreach (var e in new Exception[] { new NotSupportedException("x"), new System.Security.SecurityException("x"), new ArgumentException("x"), new OutOfMemoryException("x") })
            {
                var text = new StringBuilder();
                bool bad = true;
                using (var tried = new ManualResetEvent(false))
                {
                    var log = new Log(s =>
                    {
                        tried.Set();
                        if (bad)
                            throw e;
                        lock (text)
                            text.Append(s);
                    });
                    log.Write("lost");
                    Assert.True(tried.WaitOne(10000), "tried");
                    Assert.True(log.Flush(10000), "given up"); // throws when an exception gets through
                    bad = false;
                    log.Write("kept");
                    string got = "";
                    for (int i = 0; i < 400 && !got.EndsWith("kept", StringComparison.Ordinal); i++)
                    {
                        Thread.Sleep(25); // no Flush: its own thread has to do it
                        lock (text)
                            got = string.Join("|", Lines(text.ToString()));
                    }
                    Assert.True(got.EndsWith("kept", StringComparison.Ordinal), e.GetType().Name + ": " + got);
                }
            }
            new Log("\0:\0").Write("a path that is none");
        }

        public static void EveryLineIsInTheFile()
        {
            string file = Path.Combine(Path.GetTempPath(), "openfsd-log-" + Guid.NewGuid().ToString("N") + ".log");
            try
            {
                var log = new Log(file);
                var threads = Enumerable.Range(0, 4).Select(t => new Thread(() =>
                {
                    for (int i = 0; i < 500; i++)
                        log.Write(t + " " + i);
                })).ToList();
                threads.ForEach(t => t.Start());
                threads.ForEach(t => t.Join());
                Assert.True(log.Flush(10000), "written");
                var got = Lines(File.ReadAllText(file)).Select(l => l.Split(' ')).ToList();
                Assert.Equal(2000, got.Count);
                for (int t = 0; t < 4; t++)
                    Assert.True(got.Where(l => l[0] == t.ToString()).Select(l => int.Parse(l[1])).SequenceEqual(Enumerable.Range(0, 500)), "each thread's in order");
            }
            finally
            {
                File.Delete(file);
            }
        }
    }
}
