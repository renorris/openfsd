// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Joins vPilot's own logic to openfsd: vPilot's network manager keeps its place in
// the program, and every call into it and every event out of it goes to and comes from the session here.
// None of its packets are ever built, and its socket cannot be opened.
//
//   Network.cs   what vPilot asks and tells its network manager; the session's life; its voice, which
//                adapters/managed/voice/ puts on the session
//   Traffic.cs   aircraft and controllers: from peers to vPilot's events
//   Sim.cs       motion: the own aircraft out of, and the others into, vPilot's simulator link
//   Startup.cs   settings, files, outside addresses
//   Ui.cs        windows
using System;
using Openfsd.Adapters;

namespace Openfsd.Adapter.Vpilot
{
    public sealed class VpilotGlue : ClientGlue
    {
        public override void Install(AdapterHost host)
        {
            T.Bind();
            Startup.Install(host);
            Network.Install(host);
            Sim.Install(host);
            Ui.Install(host);
            host.Log.Write("vPilot: hooks installed");
        }

        public override void Failed()
        {
            Network.Failed();
        }

        public override void Stopping()
        {
            Network.Stopping();
        }
    }
}
