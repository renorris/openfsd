// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The thread the client gets its network events on. vatSys expects them on a thread that is not its UI
// thread, one at a time and in order: its handlers wait for the UI thread, so nothing on the UI thread
// may ever wait for this one. Only Post.
using System;
using System.Collections.Concurrent;
using System.Diagnostics;
using System.Globalization;
using System.Threading;
using Openfsd.Adapters;

namespace Openfsd.Vatsys
{
    internal sealed class EventThread : SynchronizationContext
    {
        private const int TickMs = 50;

        private readonly BlockingCollection<Action> queue = new BlockingCollection<Action>();
        private readonly Log log;
        private readonly Action tick;
        private readonly Thread thread;

        public EventThread(Log log, Action tick)
        {
            this.log = log;
            this.tick = tick;
            thread = new Thread(Run) { IsBackground = true, Name = "openfsd events" };
            thread.CurrentCulture = thread.CurrentUICulture = CultureInfo.InvariantCulture; // as the client sets for all of its own
            thread.Start();
        }

        public override void Post(SendOrPostCallback d, object state)
        {
            queue.Add(() => d(state));
        }

        public void Post(Action a)
        {
            queue.Add(a);
        }

        public override void Send(SendOrPostCallback d, object state)
        {
            throw new NotSupportedException("nothing may wait for the event thread");
        }

        private void Run()
        {
            var clock = Stopwatch.StartNew();
            long next = 0;
            for (;;)
            {
                Action a;
                if (queue.TryTake(out a, (int)Math.Max(0, Math.Min(TickMs, next - clock.ElapsedMilliseconds))))
                    Safely(a);
                if (clock.ElapsedMilliseconds < next)
                    continue;
                next = clock.ElapsedMilliseconds + TickMs;
                Safely(tick);
            }
        }

        private void Safely(Action a)
        {
            try
            {
                a();
            }
            catch (Exception e)
            {
                log.Write("events: " + e);
            }
        }
    }
}
