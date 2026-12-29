// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The own aircraft, at most thirty times a second, from what the simulator's plug-in sends the client. One message has
// everything of one moment. It arrives on the client's thread for the simulator and goes to the library from there.
using System;
using Openfsd.Adapters;
using Vatsim.Xpilot.Networking.XplaneAdapter.Dto;

namespace Openfsd.Adapter.XPilot
{
    internal static class Own
    {
        public const double Feet = 3.28084; // the client's own figure
        private const double Degrees = 180 / Math.PI;
        private const double Every = 1 / 30.0, Early = 0.012; // messages do not come evenly

        private static readonly object s_lock = new object();
        private static OaOwn s_own, s_waiting;
        private static bool s_have, s_pending, s_flying, s_observer, s_newPlace, s_looking;
        private static double s_lookLat, s_lookLon;
        private static double s_at = -1e9, s_next, s_noneSince, s_online, s_logged = -1e9;
        private static long s_taken, s_sent, s_dropped, s_bad;

        /// <summary>The newest place; false: none from now.</summary>
        public static bool Place(out OaOwn own)
        {
            lock (s_lock)
            {
                own = s_own;
                return s_have;
            }
        }

        /// <summary>How far the simulator's altitudes are from true ones, in feet; 0 before X-Plane 12.</summary>
        public static double TemperatureError { get; private set; }

        public static bool IsXplane12 { get; private set; } = true;

        /// <summary>A session begins: from now on others see it. The place goes out at once.</summary>
        public static void Begin(bool observer)
        {
            lock (s_lock)
            {
                s_flying = true;
                s_observer = observer;
                s_noneSince = 0;
                s_online = Adapter.Now;
                Push();
            }
        }

        public static void End()
        {
            lock (s_lock)
                s_flying = false;
        }

        /// <summary>The simulator went away: nothing from before counts, and the next flight is another one.</summary>
        public static void Lost()
        {
            lock (s_lock)
            {
                s_have = s_pending = false;
                s_newPlace = true;
            }
        }

        // The login already says where the aircraft is.
        public static void BeforeLogin(bool observer)
        {
            lock (s_lock)
            {
                s_looking = false;
                if (!s_have || Adapter.Now - s_at >= 2)
                    return;
                if (observer)
                    Look();
                else
                    Adapter.Session.SetOwn(ref s_own);
            }
        }

        public static void Take(SimDataDto d)
        {
            double now = Adapter.Now;
            IsXplane12 = d.XplaneVersionNumber >= 120000;
            TemperatureError = IsXplane12 && double.IsFinite(d.AltimeterTemperatureError) ? d.AltimeterTemperatureError : 0;
            OaOwn o = Convert(d);
            lock (s_lock)
            {
                if (!Fine(o))
                {
                    if (s_bad++ == 0)
                        Adapter.Say(Text.LogPositionWrong);
                    return;
                }
                s_taken++;
                if (s_pending)
                    s_dropped++;
                s_waiting = o;
                s_pending = true;
                Offer(now);
            }
        }

        /// <summary>The clock: what came too early goes out in its turn.</summary>
        public static void Step(double now)
        {
            bool nowhere = false;
            lock (s_lock)
            {
                Offer(now);
                if (!s_flying || s_observer || s_have && now - s_at < 2)
                    s_noneSince = 0;
                else if (s_noneSince == 0)
                    s_noneSince = now;
                else if (s_noneSince > 0 && now > s_noneSince + 8)
                {
                    s_noneSince = -1; // said once, until there was a place again
                    nowhere = true;
                }
                if (now >= s_logged + 60)
                {
                    s_logged = now;
                    Adapter.Say(Text.LogRatesClient(s_taken, s_sent, s_dropped, s_bad));
                }
            }
            if (nowhere)
                Adapter.Note(Vatsim.Xpilot.Ui.MessagesArea.MessageType.Error, Text.MessageNowhere);
        }

        private static void Offer(double now)
        {
            if (!s_pending || now < s_next - Early)
                return;
            s_pending = false;
            s_own = s_waiting;
            s_have = true;
            s_at = now;
            s_next = (s_next < now - 0.05 ? now : s_next) + Every;
            s_sent++;
            Push();
        }

        // Somebody who only looks on is no aircraft. They have a place to look from, told again after half a mile.
        private static void Look()
        {
            double lat = s_own.lat, lon = s_own.lon;
            if (s_looking && Math.Abs(lat - s_lookLat) < 0.008 && Math.Abs(lon - s_lookLon) < 0.012)
                return;
            s_looking = Adapter.Session.SetController(new OaController { RangeNm = 100, Lat = new[] { lat }, Lon = new[] { lon } });
            s_lookLat = lat;
            s_lookLon = lon;
        }

        private static void Push()
        {
            if (!s_flying || !s_have || Adapter.Now - s_at > 2)
                return;
            if (s_observer)
            {
                Look();
                return;
            }
            s_own.teleported = s_newPlace ? 1 : 0;
            if (!Adapter.Session.SetOwn(ref s_own))
                return;
            s_newPlace = false;
            if (s_online > 0)
            {
                Adapter.Say(Text.LogFirstPosition((Adapter.Now - s_online) * 1000));
                s_online = 0;
            }
        }

        private static OaOwn Convert(SimDataDto d)
        {
            var o = new OaOwn();
            double msl = d.Elevation * Feet;
            bool moves = !d.Paused;
            o.have_velocity = 1;
            o.lat = d.Latitude;
            o.lon = d.Longitude;
            o.alt_ft = msl + TemperatureError; // X-Plane 12 moves aircraft with the temperature
            o.pitch = d.Theta;
            o.bank = d.Phi;
            o.heading = d.Psi;
            if (moves)
            {
                o.vn = -d.LocalVz;
                o.ve = d.LocalVx;
                o.vu = d.LocalVy;
                o.pitch_rate = d.QRad * Degrees;
                o.yaw_rate = d.RRad * Degrees;
                o.bank_rate = d.PRad * Degrees;
            }
            // the terrain of the same moment, so that the difference is what the simulator shows
            o.ground_alt_ft = o.alt_ft - d.Agl * Feet;
            o.have_ground = d.Agl > -30 && d.Agl < 40000 ? 1 : 0; // no for a NaN too
            o.pressure_alt_ft = IsXplane12 ? d.PressureAltitude : msl + (1013.25 - d.BarometerSeaLevel) * 30;
            o.have_pressure_alt = double.IsFinite(o.pressure_alt_ft) && (IsXplane12 || d.BarometerSeaLevel >= 800) ? 1 : 0;
            if (o.have_pressure_alt == 0)
                o.pressure_alt_ft = 0;
            o.on_ground = d.OnGround ? 1 : 0;
            o.paused = d.Paused ? 1 : 0;
            o.squawk = d.TransponderCode;
            o.xpdr = d.IsTransponderIdenting ? OaXpdr.Ident : d.TransponderMode >= 2 ? OaXpdr.ModeC : OaXpdr.Standby;
            o.lights = (int)((d.NavLightsOn ? OaLights.Nav : 0) | (d.BeaconLightsOn ? OaLights.Beacon : 0) | (d.StrobeLightsOn ? OaLights.Strobe : 0) |
                             (d.LandingLightsOn ? OaLights.Landing : 0) | (d.TaxiLightsOn ? OaLights.Taxi : 0));
            int n = d.EngineCount;
            o.engines = (n > 0 && d.Engine1Running ? 1 : 0) | (n > 1 && d.Engine2Running ? 2 : 0) | (n > 2 && d.Engine3Running ? 4 : 0) |
                        (n > 3 && d.Engine4Running ? 8 : 0);
            bool reversing = n > 0 && d.Engine1ReverseThrust || n > 1 && d.Engine2ReverseThrust || n > 2 && d.Engine3ReverseThrust ||
                             n > 3 && d.Engine4ReverseThrust;
            o.config = (int)((d.GearDown ? OaAircraftConfig.GearDown : 0) | (d.SpeedbrakeRatio > 0 ? OaAircraftConfig.Spoilers : 0) |
                             (reversing ? OaAircraftConfig.Reversers : 0));
            o.flaps = d.FlapsRatio > 0 ? d.FlapsRatio >= 1 ? 100 : (int)Math.Round(d.FlapsRatio * 100) : 0;
            return o;
        }

        private static bool Within(double v, double most) => Math.Abs(v) <= most; // no for a NaN

        private static bool Fine(OaOwn o) =>
            Within(o.lat, 90) && Within(o.lon, 180.0001) && o.alt_ft > -2000 && o.alt_ft < 200000 && Within(o.pitch, 90.01) &&
            Within(o.bank, 180.01) && Within(o.heading, 720) && Within(o.vn, 1000) && Within(o.ve, 1000) && Within(o.vu, 1000) &&
            Within(o.pitch_rate, 2000) && Within(o.bank_rate, 2000) && Within(o.yaw_rate, 2000) &&
            (Math.Abs(o.lat) > 0.001 || Math.Abs(o.lon) > 0.001); // 0/0: X-Plane has no flight yet
    }
}
