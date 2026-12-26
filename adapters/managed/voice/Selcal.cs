// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The tones of a SELCAL. The engine makes them step by step on a timer, which begins the next step also when
// the last one is not done. The first one is slow, and two at once spoil the encoder for good: no tone would
// ever go out. So a step that finds another one at work is left out; the next one comes 10 ms later.
using System;
using System.Threading;
using System.Timers;

namespace Openfsd.Adapters.VoiceClients
{
    public static class Selcal
    {
        private static Action<object, object, ElapsedEventArgs> step;
        private static int busy;
        [ThreadStatic]
        private static bool mine;

        public static void Install(AdapterHost h)
        {
            var m = VoiceEngine.Method("GeoVR.Client.SelcalInput::PlaybackTimer_Elapsed(System.Object,System.Timers.ElapsedEventArgs)");
            step = Fast.Call<Action<object, object, ElapsedEventArgs>>(m);
            h.Pass(m, typeof(Selcal), prefix: "Step");
        }

        private static bool Step(object __instance, object __0, ElapsedEventArgs __1)
        {
            if (mine)
                return true; // called from below
            if (Interlocked.Exchange(ref busy, 1) != 0)
                return false;
            mine = true;
            try
            {
                step(__instance, __0, __1);
            }
            finally
            {
                mine = false;
                Interlocked.Exchange(ref busy, 0);
            }
            return false;
        }
    }
}
