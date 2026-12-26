// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The parts of vatSys's own state the connection has to read or call.
using System;
using System.Collections;
using System.Collections.Generic;
using System.Linq;
using System.Windows.Forms;
using System.Threading;
using Openfsd.Adapters;
using RossCarlson.Vatsim.Network;

namespace Openfsd.Vatsys
{
    internal static class Client
    {
        private static Func<object, object> network, mainSession, atisList, atisSession;
        private static Func<object, string> callsign, atisCallsign;
        private static Func<object, int> rating, facility;
        private static Action<object, bool> statusChanging;
        private static Action<object, bool> sendPosition;
        private static Func<object, object> centres, atisPosition;
        private static Func<object, double> latitude, longitude;
        private static Action<Exception, string> addError;
        private static Func<object> openPosition, positions;
        private static Func<object, string> positionName, sectorCallsign;
        private static Func<object, int> positionType;
        private static Func<object, object> positionSectors, positionCentre, mainWindow;
        private static Action<object, object> setPosition, centreOn;
        private static Func<object> plans;
        private static Func<object, string> planCallsign, controllerCallsign, pilotCallsign;
        private static Func<object, bool> planMine;
        private static Func<object, int> planState;
        private static int handover;
        private static Func<object, object> planTracking, planOfferedTo;
        private static Action<object> cancelHandoff;
        private static Func<object, object> pilots, controllers;
        private static Action<object, DateTime> pilotSeen, controllerSeen;

        public static void Install(AdapterHost host)
        {
            network = Fast.Get<object>(Targets.Field("vatsys.Network::Instance"));
            mainSession = Fast.Get<object>(Targets.Field("vatsys.Network::VATSIM"));
            atisList = Fast.Get<object>(Targets.Field("vatsys.Network::Atis"));
            atisSession = Fast.Get<object>(Targets.Field("vatsys.AtisConnection::session"));
            atisCallsign = Fast.Get<string>(Targets.Field("vatsys.AtisConnection::callsign"));
            atisPosition = Fast.Get<object>(Targets.Field("vatsys.AtisConnection::position"));
            callsign = Fast.Get<string>(Targets.Field("vatsys.Network::callsign"));
            rating = Fast.Get<int>(Targets.Field("vatsys.Network::rating"));
            facility = Fast.Get<int>(Targets.Field("vatsys.Network::facility"));
            statusChanging = Fast.Set<bool>(Targets.Field("vatsys.Network::connectionStatusChanging"));
            sendPosition = Fast.Call<Action<object, bool>>(Targets.Method("vatsys.Network::SendPosition(System.Boolean)"));
            centres = Fast.Call<Func<object, object>>(Targets.Method("vatsys.Network::get_VisibilityCenters()"));
            latitude = Fast.Call<Func<object, double>>(Targets.Method("vatsys.Coordinate::get_Latitude()"));
            longitude = Fast.Call<Func<object, double>>(Targets.Method("vatsys.Coordinate::get_Longitude()"));
            addError = Fast.Call<Action<Exception, string>>(Targets.Method("vatsys.Errors::Add(System.Exception,System.String)"));

            message = Fast.Call<Func<string, string, int, int>>(Targets.Method("vatsys.GenericConfirmationWindow::Show(System.String,System.String,vatsys.GenericConfirmationWindow/WindowButtons)"));
            openPosition = Fast.Call<Func<object>>(Targets.Method("vatsys.MMI::get_PrimePosition()"));
            positions = Fast.Call<Func<object>>(Targets.Method("vatsys.LogicalPositions::get_Positions()"));
            positionName = Fast.Get<string>(Targets.Field("vatsys.LogicalPositions/Position::Name"));
            positionType = Fast.Get<int>(Targets.Field("vatsys.LogicalPositions/Position::Type"));
            positionSectors = Fast.Get<object>(Targets.Field("vatsys.LogicalPositions/Position::Sectors"));
            positionCentre = Fast.Get<object>(Targets.Field("vatsys.LogicalPositions/Position::DefaultCenter"));
            sectorCallsign = Fast.Get<string>(Targets.Field("vatsys.SectorsVolumes/Sector::Callsign"));
            mainWindow = Fast.Get<object>(Targets.Field("vatsys.MMI::MainForm"));
            setPosition = Fast.Call<Action<object, object>>(Targets.Method("vatsys.MainForm::SetPosition(vatsys.LogicalPositions/Position)"));
            centreOn = Fast.Call<Action<object, object>>(Targets.Method("vatsys.Network::AutoSetVisibilityCenters(vatsys.Coordinate)"));

            plans = Fast.Call<Func<object>>(Targets.Method("vatsys.FDP2::get_FDRs()"));
            planCallsign = Fast.Call<Func<object, string>>(Targets.Method("vatsys.FDP2/FDR::get_Callsign()"));
            planMine = Fast.Call<Func<object, bool>>(Targets.Method("vatsys.FDP2/FDR::get_IsTrackedByMe()"));
            planState = Fast.Call<Func<object, int>>(Targets.Method("vatsys.FDP2/FDR::get_State()"));
            planTracking = Fast.Call<Func<object, object>>(Targets.Method("vatsys.FDP2/FDR::get_ControllerTracking()"));
            planOfferedTo = Fast.Call<Func<object, object>>(Targets.Method("vatsys.FDP2/FDR::get_HandoffSector()"));
            cancelHandoff = Fast.Call<Action<object>>(Targets.Method("vatsys.FDP2::CancelHandoff(vatsys.FDP2/FDR)"));
            handover = Convert.ToInt32(Targets.Field("vatsys.FDP2/FDR/FDRStates::STATE_HANDOVER").GetRawConstantValue());

            pilots = Fast.Call<Func<object, object>>(Targets.Method("vatsys.Network::get_OnlinePilots()"));
            controllers = Fast.Call<Func<object, object>>(Targets.Method("vatsys.Network::get_OnlineATC()"));
            pilotCallsign = Fast.Get<string>(Targets.Field("vatsys.NetworkPilot::Callsign"));
            controllerCallsign = Fast.Get<string>(Targets.Field("vatsys.NetworkATC::Callsign"));
            pilotSeen = Fast.Set<DateTime>(Targets.Field("vatsys.NetworkPilot::LastUpdate"));
            controllerSeen = Fast.Set<DateTime>(Targets.Field("vatsys.NetworkATC::LastPositionUpdate"));
        }

        public static object Network { get { return network(null); } }
        public static string Callsign { get { return callsign(null) ?? ""; } }
        public static int Rating { get { return rating(null); } }
        public static int Facility { get { return facility(null); } }

        public static bool IsMain(FSDSession s)
        {
            return ReferenceEquals(mainSession(Network), s);
        }

        // The client's ATIS connection that owns this session.
        public static object AtisOf(FSDSession s)
        {
            return ((IEnumerable)atisList(Network)).Cast<object>().FirstOrDefault(a => a != null && ReferenceEquals(atisSession(a), s));
        }

        public static string AtisCallsign(object atis)
        {
            return atis == null ? "" : atisCallsign(atis) ?? "";
        }

        public static bool AtisHasPosition(object atis)
        {
            return atis != null && atisPosition(atis) != null;
        }

        public static void SendPosition()
        {
            sendPosition(Network, false);
        }

        // The end of the connection is explained already: no second message from the client.
        public static void ExpectDisconnect()
        {
            statusChanging(Network, true);
        }

        public static void Error(string text)
        {
            addError(new Exception(text), "Network");
        }

        // In vatSys's own message window, in front of the others: its error list can lie hidden behind them.
        // Any thread; does not wait. Throws while there is no main window.
        public static void Tell(string text)
        {
            var main = mainWindow(null) as Form;
            if (main == null || main.IsDisposed || !main.IsHandleCreated)
                throw new InvalidOperationException("no main window");
            Error(text);
            if (Interlocked.Exchange(ref telling, 1) != 0)
                return;
            main.BeginInvoke((MethodInvoker)(() =>
            {
                try
                {
                    message("openfsd", text, 1); // with one button
                }
                finally
                {
                    telling = 0;
                }
            }));
        }

        // On the UI thread, some time; not at all when there is no main window.
        public static void OnWindow(Action a)
        {
            var main = mainWindow(null) as Form;
            if (main != null && !main.IsDisposed && main.IsHandleCreated)
                main.BeginInvoke(a);
        }

        private static int telling;
        private static Func<string, string, int, int> message;

        public static void Centres(out double[] lat, out double[] lon)
        {
            var c = ((IEnumerable)centres(Network)).Cast<object>().Where(x => x != null).ToList();
            lat = c.Select(x => latitude(x)).ToArray();
            lon = c.Select(x => longitude(x)).ToArray();
        }

        // ---- where the controller is ----

        // The client reports 0,0 until a position's map is open. So the one that belongs to the callsign is
        // opened as its menu item does it. On the UI thread, before the connection: later the client
        // changes neither the place nor the sectors.
        public static void OpenPositionFor(string callsign, Log log)
        {
            if (openPosition() != null)
                return;
            var all = ((IEnumerable)positions()).Cast<object>().Where(p => positionType(p) == 0 && HasPlace(positionCentre(p))).ToList();
            var name = Places.PositionFor(callsign, all.Select(p => new KeyValuePair<string, string[]>(positionName(p),
                ((IEnumerable)positionSectors(p)).Cast<object>().Where(s => s != null).Select(sectorCallsign).ToArray())).ToList());
            if (name < 0)
            {
                log.Write("no position is open, and none of the profile's belongs to " + callsign);
                return;
            }
            log.Write("no position was open: " + positionName(all[name]) + " for " + callsign);
            setPosition(mainWindow(null), all[name]);
        }

        private static bool HasPlace(object coordinate)
        {
            return coordinate != null && (latitude(coordinate) != 0 || longitude(coordinate) != 0);
        }

        // A position was opened while online: only then does it have to become the place as well.
        public static void GoToOpenPosition()
        {
            var p = openPosition();
            if (p != null && HasPlace(positionCentre(p)))
                centreOn(Network, positionCentre(p));
        }

        private static object Plan(string acid)
        {
            return ((IEnumerable)plans()).Cast<object>().FirstOrDefault(f => string.Equals(planCallsign(f), acid, StringComparison.OrdinalIgnoreCase));
        }

        public static bool TrackedByMe(string acid)
        {
            var f = Plan(acid);
            return f != null && planMine(f);
        }

        // An offer to me that its sender took back: the client's own notification looks only at offers
        // it made itself, so the offered flight would keep flashing.
        public static bool WithdrawOffer(string acid, string from)
        {
            var f = Plan(acid);
            if (f == null || planMine(f) || planState(f) != handover || planOfferedTo(f) == null)
                return false;
            var who = planTracking(f);
            if (who == null || !string.Equals(controllerCallsign(who), from, StringComparison.OrdinalIgnoreCase))
                return false;
            cancelHandoff(f);
            return true;
        }

        // The client forgets who has sent no position for 30 s (aircraft) or 60 s (controllers). Here the
        // network says when someone leaves; who it still has was seen just now.
        public static void Seen(ICollection<string> there)
        {
            var now = DateTime.UtcNow;
            foreach (var p in (IEnumerable)pilots(Network))
                if (there.Contains(pilotCallsign(p)))
                    pilotSeen(p, now);
            foreach (var c in (IEnumerable)controllers(Network))
                if (there.Contains(controllerCallsign(c)))
                    controllerSeen(c, now);
        }
    }
}
