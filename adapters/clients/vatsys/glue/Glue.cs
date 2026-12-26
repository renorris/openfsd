// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// vatSys on openfsd. What is where:
//   Targets.cs   the client's members, found strictly          Swap: calls exchanged inside its methods
//   Fsd.cs       the seam: its network library's session class, taken over; the hooks
//   Outgoing.cs, Incoming.cs, SafeText.cs   its typed objects <-> openfsd messages (pure, tested)
//   Main.cs      the controller's connection                   Peers.cs: traffic, radar times
//   Atis.cs      ATIS stations, each a session of its own      Client.cs: the client's state we read
//   Voice.cs     its voice, on the session; frequencies         Settings.cs: settings of our own
//   Recordings.cs   an ATIS's sound as the network takes it (pure, tested)
//   Startup.cs   start, restart, no reports or updates         Ui.cs: its windows
//   Profiles.cs  which profile it loads                        Places.cs: which position a callsign means
using Openfsd.Adapters;
using RossCarlson.Vatsim.Network;

namespace Openfsd.Vatsys
{
    public sealed class Glue : ClientGlue
    {
        // One radar turn. See Peers.cs.
        public override uint PositionMs { get { return 5000; } }

        public override void Install(AdapterHost host)
        {
            Targets.Use(host.Client);
            // First of all: preparing a hook can run the client's static initialisers, which make a window.
            Startup.First();
            Ui.Install(host);
            Client.Install(host);
            host.Sweatbox.Use();
            host.Say = s =>
            {
                Ui.State(s);
                Client.Tell(s);
            };
            Fsd.Install(host, s => Client.IsMain(s) ? (Link)new MainLink(s) : new AtisLink(s));
            var events = new EventThread(host.Log, MainLink.Tick);
            Startup.Install(host);
            OwnSettings.Install(host);
            Profiles.Install(host);
            Voice.Install(host);
            AtisLink.Install(host, events);
            MainLink.Install(host, events);
        }

        public override void Failed()
        {
            MainLink.Failed();
            AtisLink.Failed();
        }

        public override void Stopping()
        {
            Voice.Stop();
            Fsd.WriteCounts();
        }
    }
}
