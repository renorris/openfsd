// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: a synthetic simulator under vPilot.
//
// vPilot's own code stays as it is. What is replaced is the simulator library it calls: the constructor
// and the methods of SimConnect jump to the stubs below, which keep the definitions, answer requests,
// create objects and write down every call with a time stamp. Answers are made from the names of the
// simulator variables a definition asked for, in its order, so a definition that does not fit its struct
// gives wrong numbers here as it would in a simulator.
//
// --test-argument FILE, a text file:
//   dir DIR            where the records go: sim.log, own.csv, asks.csv, writes.csv; commands in DIR\sim.cmd
//   app MAJOR NAME     11 Microsoft Flight Simulator (default), 12 for 2024, 5 for Prepar3D v5
//   cold K NOISE       indicated altitude = true * (1 + K), with NOISE feet of noise on every frame
//   ground FT          the terrain (243)
//   coast LAT LON FT   north of LAT and east of LON it is FT: a cliff
//   earth A B          half its diameter at the equator, and from pole to pole, in metres (WGS84)
//   off                do not run until the command "run"
//   start LAT LON ALT HEADING KNOTS | seg SECONDS BANK CLIMB
//   mic FILE           a WAV file in place of the microphone (voice/test/WavMicrophone.cs), over and over; "mic off"
//
// Commands, appended to DIR\sim.cmd: mic FILE | mic off | rec DIR | rec off (what is heard, and what the library gave:
// voice/test/SoundRecorder.cs) | run | quit | crash | hang 0|1 | stall MS | lift FT | pause 0|1 | title TEXT | com 1|2 KHZ | squawk N |
// ident | fault NAME (an error of the adapter) | login CID PASSWORD SERVER (a made-up saved account) | way CALLSIGN (vPilot connects without its window) | move LAT LON ALT HEADING | flight FILE | speed KT | onground 0|1 | set NAME VALUE | seg ...
using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using HarmonyLib;
using Microsoft.FlightSimulator.SimConnect;
using Openfsd.Adapters;
using Openfsd.Adapters.VoiceClients.Test;
using RossCarlson.Vatsim.Vpilot.Simulator;

namespace Vpilot.TestSim
{
    public sealed class SyntheticSim : ITestModule
    {
        public void Install(AdapterHost host, string argument)
        {
            Mic.Install(host);
            Sim.Install(host, argument);
            host.Log.Write("synthetic simulator installed (test only)");
        }
    }

    // The microphone of vPilot's voice, by way of what the glue knows about its engine.
    internal static class Mic
    {
        private const BindingFlags Any = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance | BindingFlags.Static;

        internal static void Install(AdapterHost host)
        {
            var voice = AppDomain.CurrentDomain.GetAssemblies().Where(a => a.GetType("Openfsd.Adapter.Vpilot.Network") != null)
                .Select(a => a.GetType("Openfsd.Adapters.VoiceClients.VoiceEngine")).Single(t => t != null);
            var engine = voice.GetProperty("Engine", Any);
            var cards = engine.PropertyType.GetProperty("Soundcards");
            var input = cards.PropertyType.GetElementType().GetField("input", Any);
            var handler = engine.PropertyType.Assembly.GetType("GeoVR.Client.Input", true).GetMethod("WasapiCapture_DataAvailable", Any);
            all = () =>
            {
                object e = engine.GetValue(null, null);
                return e == null ? new object[0] : ((Array)cards.GetValue(e, null)).Cast<object>().ToArray();
            };
            WavMicrophone.Install(host, handler, () => all().Select(c => input.GetValue(c)).FirstOrDefault());
            SoundRecorder.Install(host, voice);
        }

        private static Func<object[]> all;

        // The last step before each sound card.
        internal static string Record(string dir)
        {
            return SoundRecorder.Start(dir, all().Select((c, n) => new { c, n })
                .ToDictionary(x => "card" + x.n, x => x.c.GetType().GetField("volumeSampleProvider", Any).GetValue(x.c)));
        }
    }

    // An error of the adapter, on command: "fault NAME" makes the next call of that gate (a name in the
    // glue's table of targets) throw before the glue's own code runs; "fault now" is an error
    // anywhere else in it; "fault early", in the file only, is one while it starts.
    internal static class Faults
    {
        private static readonly string[] Names = { "Connect", "SendPrivate" };
        private static readonly Dictionary<MethodBase, string> names = new Dictionary<MethodBase, string>();
        internal static volatile string Now = "";

        internal static void Install(AdapterHost host)
        {
            foreach (var n in Names)
            {
                var m = Target(n);
                names[m] = n;
                host.Pass(m, typeof(Faults), prefix: "Throw");
            }
            adapter = host;
            if (Now == "early")
                host.Fail("a fault for the test: early");
        }

        private static AdapterHost adapter;

        internal static void Set(string what)
        {
            Now = what;
            if (what == "now")
                adapter.Fail("a fault for the test: now");
        }

        private static MethodBase Target(string name)
        {
            var t = Glue("T");
            return (MethodBase)t.GetMethod("M", BindingFlags.Static | BindingFlags.Public).Invoke(null, new[] { t.GetField(name, BindingFlags.Static | BindingFlags.Public).GetValue(null) });
        }

        private static Type Glue(string name)
        {
            return AppDomain.CurrentDomain.GetAssemblies().Select(a => a.GetType("Openfsd.Adapter.Vpilot." + name)).Single(t => t != null);
        }

        // A saved account as a user of vPilot has one, made up, in memory: what vPilot would connect with
        // if the glue let it.
        internal static void Login(string cid, string password, string server)
        {
            var c = (RossCarlson.Vatsim.Vpilot.Config.VpilotConfig)Glue("Startup").GetField("config", BindingFlags.Static | BindingFlags.NonPublic).GetValue(null);
            c.NetworkLogin = cid;
            c.NetworkPassword = password;
            c.ServerName = server;
        }

        // vPilot's connect method itself, on its own thread: where its window, its plug-ins and its own
        // reconnect all end.
        internal static void Way(string callsign)
        {
            var net = Glue("Network");
            var f = BindingFlags.Static | BindingFlags.NonPublic;
            object manager = net.GetField("manager", f).GetValue(null);
            var m = Target("Connect");
            ((SynchronizationContext)net.GetField("ui", f).GetValue(null)).Post(_ =>
                m.Invoke(manager, new object[] { new RossCarlson.Vatsim.Vpilot.Networking.ConnectInfo(callsign, "A320", "", false, false), null }), null);
        }

        [HarmonyPriority(Priority.High)] // before the glue's own
        private static void Throw(MethodBase __originalMethod)
        {
            if (Now == names[__originalMethod])
                throw new InvalidOperationException("a fault for the test: " + Now);
        }
    }

    internal static class Sim
    {
        private const BindingFlags All = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance | BindingFlags.Static | BindingFlags.DeclaredOnly;
        private const int Hz = 60;

        private sealed class Variable { internal string Name, Unit; internal SIMCONNECT_DATATYPE Type; }
        private sealed class Thing { internal uint Id; internal string Callsign, Title; internal double Lat, Lon, Alt; }
        private sealed class Watch { internal uint Request, Definition, Object; internal bool Changes; internal object Last; }
        private sealed class DataWatch { internal uint Request, Area, Definition; }

        private static readonly object gate = new object();
        private static readonly Dictionary<uint, List<Variable>> definitions = new Dictionary<uint, List<Variable>>();
        private static readonly Dictionary<uint, Type> structs = new Dictionary<uint, Type>();
        private static readonly Dictionary<uint, string> events = new Dictionary<uint, string>();
        private static readonly Dictionary<string, uint> systemEvents = new Dictionary<string, uint>();
        private static readonly Dictionary<uint, Thing> things = new Dictionary<uint, Thing>();
        private static readonly List<Watch> watches = new List<Watch>();
        private static readonly List<DataWatch> dataWatches = new List<DataWatch>();
        private static readonly List<Action> asked = new List<Action>();              // answered at the next frame
        private static readonly ConcurrentQueue<Action> waiting = new ConcurrentQueue<Action>(); // for ReceiveMessage
        private static readonly ConcurrentQueue<string> log = new ConcurrentQueue<string>(), own = new ConcurrentQueue<string>(),
            asks = new ConcurrentQueue<string>(), writes = new ConcurrentQueue<string>();
        private static readonly Dictionary<string, double> values = new Dictionary<string, double>(StringComparer.OrdinalIgnoreCase);
        private static readonly HashSet<string> unknown = new HashSet<string>();
        private static readonly Random random = new Random(1);

        private static Flight flight = new Flight();
        private static string dir, title = "Airbus A320 Neo Asobo", application = "KittyHawk";
        private static uint major = 11, nextObject = 1000;
        private static double rate = 1, cold, noise, ground = 243, noiseNow, coastLat = 90, coastLon, coast;
        private static bool running = true, crashed, open, still;
        private static volatile bool hung;
        private static SimConnect client;
        private static IntPtr window;
        private static uint message;
        private static long frame, frameShown;
        private static long commandsRead;

        internal static void Install(AdapterHost host, string file)
        {
            values["LIGHT NAV"] = values["LIGHT BEACON"] = values["LIGHT STROBE"] = 1;
            values["NUMBER OF ENGINES"] = 2;
            values["GENERAL ENG COMBUSTION:1"] = values["GENERAL ENG COMBUSTION:2"] = 1;
            values["ENG N1 RPM:1"] = values["ENG N1 RPM:2"] = 80;
            values["STATIC CG TO GROUND"] = 8;
            values["ELECTRICAL MASTER BATTERY"] = values["AVIONICS MASTER SWITCH"] = 1;
            values["COM TRANSMIT:1"] = values["COM RECEIVE:1"] = values["COM RECEIVE:2"] = 1;
            values["COM ACTIVE FREQUENCY:1"] = 122800;
            values["COM ACTIVE FREQUENCY:2"] = 121800;
            values["TRANSPONDER CODE:1"] = 1200;
            values["TRANSPONDER STATE:1"] = 1;
            foreach (var line in File.ReadAllLines(file))
                Option(line);
            if (dir == null)
                throw new InvalidOperationException("the synthetic simulator needs a line: dir DIRECTORY");
            Directory.CreateDirectory(dir);
            foreach (var f in new[] { "sim.log", "own.csv", "asks.csv", "writes.csv", "sim.cmd" })
                File.Delete(Path.Combine(dir, f));
            own.Enqueue("ms,frame,lat,lon,alt,indicated,pitch,heading,bank,north,east,up");
            asks.Enqueue("ms,definition,frame");
            writes.Enqueue("ms,frame,object,callsign,lat,lon,alt,pitch,heading,bank");

            // Every call into the simulator library, in vPilot and in the glue, goes to a stub instead. The
            // library itself is left alone: it is mixed native code, which cannot be patched.
            int n = 0;
            var glue = AppDomain.CurrentDomain.GetAssemblies().Select(a => a.GetType("Openfsd.Adapter.Vpilot.Sim")).Single(t => t != null);
            foreach (var t in new[] { typeof(global::em), glue }.SelectMany(t => new[] { t }.Concat(t.GetNestedTypes(All))))
                foreach (var m in t.GetMethods(All | BindingFlags.DeclaredOnly).Where(m => !m.IsAbstract && !m.IsGenericMethodDefinition && Il.Body(m).Any(c => Swapped(c.Arg as MethodBase))))
                {
                    host.Pass(m, typeof(Sim), transpiler: "Swap");
                    n++;
                }
            Log("calls swapped in " + n + " methods");
            Faults.Install(host);
            Log("ready, " + (running ? "running" : "off"));
            new Thread(Run) { IsBackground = true, Name = "synthetic simulator", Priority = ThreadPriority.AboveNormal }.Start();
        }

        // The events' add and remove are ordinary code.
        private static bool Swapped(MethodBase m)
        {
            return m != null && m.DeclaringType == typeof(SimConnect) && !m.Name.StartsWith("add_") && !m.Name.StartsWith("remove_");
        }

        private static IEnumerable<CodeInstruction> Swap(IEnumerable<CodeInstruction> code)
        {
            foreach (var c in code)
            {
                var m = c.operand as MethodBase;
                if (Swapped(m))
                {
                    c.opcode = System.Reflection.Emit.OpCodes.Call;
                    c.operand = StubFor(m);
                }
                yield return c;
            }
        }

        private static MethodInfo StubFor(MethodBase m)
        {
            string name = m.IsConstructor ? "Construct" : m.Name;
            var stub = typeof(Stubs).GetMethods(All).Single(s => s.Name == name);
            if (m.IsGenericMethod)
                stub = stub.MakeGenericMethod(m.GetGenericArguments());
            var has = stub.GetParameters().Select(p => p.ParameterType).Skip(m.IsConstructor ? 0 : 1);
            if (!has.SequenceEqual(m.GetParameters().Select(p => p.ParameterType)))
                throw new InvalidOperationException("the stub for " + m + " is " + stub);
            return stub;
        }

        // ---- script and commands ----

        private static void Option(string line)
        {
            line = line.Trim();
            var w = line.Split(new[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
            if (w.Length == 0 || w[0].StartsWith("#"))
                return;
            string rest = line.Substring(w[0].Length).Trim();
            Func<int, double> n = i => Flight.Num(w[i]);
            lock (gate)
                switch (w[0])
                {
                    case "dir": dir = rest; break;
                    case "app": major = (uint)n(1); application = string.Join(" ", w.Skip(2)); break;
                    case "cold": cold = n(1); noise = n(2); break;
                    case "ground": ground = n(1); break;
                    case "coast": coastLat = n(1); coastLon = n(2); coast = n(3); break;
                    case "earth": flight.EarthA = n(1); flight.EarthE2 = 1 - n(2) * n(2) / (n(1) * n(1)); break;
                    case "off": running = false; break;
                    case "start": flight.Lat = n(1); flight.Lon = n(2); flight.Alt = n(3); flight.Heading = n(4); flight.Knots = n(5); break;
                    case "seg": flight.Segments.Add(new Flight.Segment { Seconds = n(1), Bank = n(2), Climb = n(3) }); break;
                    case "run": running = true; crashed = false; break;
                    case "quit": Tell(() => On<SimConnect.RecvQuitEventHandler>("OnRecvQuit")?.Invoke(client, new SIMCONNECT_RECV()));
                        // It says so first and is gone a moment later. Gone at once, vPilot's next call fails, and it says "crash".
                        System.Threading.Tasks.Task.Delay(500).ContinueWith(_ => running = false); break;
                    case "crash": crashed = true; running = false; break;
                    case "pause": flight.Paused = n(1) != 0; Event("Pause", flight.Paused ? 1u : 0u); break;
                    case "title": title = rest; break;
                    case "com": values["COM ACTIVE FREQUENCY:" + w[1]] = n(2); break;
                    case "squawk": values["TRANSPONDER CODE:1"] = n(1); break;
                    case "ident": values["TRANSPONDER IDENT:1"] = 1; break;
                    case "move": flight.Lat = n(1); flight.Lon = n(2); flight.Alt = n(3); flight.Heading = n(4); Event("PositionChanged", 0); break;
                    case "mic": Log(rest == "off" ? WavMicrophone.Stop() : WavMicrophone.Play(rest)); break;
                    case "rec": Log(rest == "off" ? SoundRecorder.Stop() : Mic.Record(rest)); break;
                    case "fault": if (client == null) Faults.Now = w[1]; else Faults.Set(w[1]); break;
                    case "way": Faults.Way(w[1]); break;
                    case "login": Faults.Login(w[1], w[2], w[3]); break;
                    case "stall": Tell(() => Thread.Sleep((int)n(1))); break;  // vPilot is busy that long, the simulator is not
                    case "lift": flight.Alt += n(1); break;                   // another height on the spot, and nobody is told
                    case "hang": // busy with a long load: takes every call, and answers when it is done
                        hung = n(1) != 0;
                        for (int i = waiting.Count; !hung && i > 0; i--)
                            PostMessage(window, message, IntPtr.Zero, IntPtr.Zero);
                        break;
                    case "still": still = n(1) != 0; break;                    // stands, but tells nobody
                    case "event": Event(w[1], w.Length > 2 ? (uint)n(2) : 0); break;
                    case "unload": // what a simulator does to other aircraft when it loads a flight
                        foreach (var t in things.Values.ToList())
                            Removed(t);
                        break;
                    case "installed": Installed(w[1], string.Join(" ", w.Skip(2))); break; // as if vPilot's scan had found it
                    case "flight":
                        Tell(() => On<SimConnect.RecvEventFilenameEventHandler>("OnRecvEventFilename")?.Invoke(client,
                            new SIMCONNECT_RECV_EVENT_FILENAME { uEventID = systemEvents["FlightLoaded"], szFileName = rest }));
                        break;
                    case "speed": flight.Knots = n(1); break;
                    case "rate": rate = n(1); break;                      // the simulation rate
                    case "aside": flight.Lat = n(1); flight.Lon = n(2); break;   // elsewhere, and nobody is told
                    case "onground": flight.OnGround = n(1) != 0; if (flight.OnGround) flight.Alt = ground + values["STATIC CG TO GROUND"]; break;
                    case "set": values[string.Join(" ", w.Skip(1).Take(w.Length - 2))] = n(w.Length - 1); break;
                    default: Log("unknown command: " + line); break;
                }
        }

        private static void Commands()
        {
            string f = Path.Combine(dir, "sim.cmd");
            if (!File.Exists(f))
                return;
            try
            {
                using (var s = new FileStream(f, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
                {
                    if (s.Length <= commandsRead)
                        return;
                    s.Position = commandsRead;
                    string text = new StreamReader(s, Encoding.UTF8).ReadToEnd();
                    int end = text.LastIndexOf('\n') + 1;
                    commandsRead += Encoding.UTF8.GetByteCount(text.Substring(0, end));
                    foreach (var line in text.Substring(0, end).Split('\n').Select(x => x.Trim('\r', ' ', '\ufeff')).Where(x => x.Length > 0))
                    {
                        Log("command: " + line);
                        try
                        {
                            Option(line);
                        }
                        catch (Exception e)
                        {
                            Log("  failed: " + e.Message);
                        }
                    }
                }
            }
            catch (IOException)
            {
            }
        }

        // ---- the simulator's thread ----

        private static void Run()
        {
            IntPtr timer = CreateWaitableTimerEx(IntPtr.Zero, null, 2, 0x1F0003); // high resolution, for this thread alone
            double last = Now(), next = last;
            int n = 0;
            while (true)
            {
                next += 1000.0 / Hz;
                double wait = next - Now();
                if (wait < -100)
                    next = Now();
                else if (wait > 0)
                {
                    long due = -(long)(wait * 10000);
                    SetWaitableTimer(timer, ref due, 0, IntPtr.Zero, IntPtr.Zero, false);
                    WaitForSingleObject(timer, 100);
                }
                double now = Now(), dt = (now - last) / 1000.0;
                last = now;
                try
                {
                    Frame(now, dt);
                    if (n++ % 6 == 0)
                        Commands();
                    if (n % 30 == 0)
                        Flush();
                }
                catch (Exception e)
                {
                    Log("simulator thread: " + e);
                }
            }
        }

        private static void Frame(double now, double dt)
        {
            lock (gate)
            {
                if (!running || hung)
                    return;
                if (!still)
                    flight.Step(dt * rate);                // twice as fast, and the speeds are still those of simulated seconds
                noiseNow = noise * (2 * random.NextDouble() - 1);
                frame++;
                own.Enqueue(Row(now, frame, flight.Lat, flight.Lon, flight.Alt, Indicated(), flight.Pitch, flight.Heading, flight.Bank, flight.North, flight.East, flight.Up));
                if (!open)
                    return;
                long f = frame;
                foreach (var a in asked)
                    a();
                asked.Clear();
                foreach (var w in watches.ToArray())
                    Look(w);
                if (systemEvents.ContainsKey("Frame"))
                    Tell(() =>
                    {
                        frameShown = f;
                        On<SimConnect.RecvEventFrameEventHandler>("OnRecvEventFrame")?.Invoke(client, new SIMCONNECT_RECV_EVENT_FRAME { fFrameRate = (float)Math.Min(1000, 1 / Math.Max(dt, 0.001)), fSimSpeed = 1 });
                    });
            }
        }

        private static void Tell(Action a)
        {
            waiting.Enqueue(a);
            PostMessage(window, message, IntPtr.Zero, IntPtr.Zero);
        }

        private static void Installed(string type, string name)
        {
            var glue = AppDomain.CurrentDomain.GetAssemblies().Select(a => a.GetType("Openfsd.Adapter.Vpilot.Startup")).Single(t => t != null);
            var scan = ((global::fg)glue.GetField("scans", All).GetValue(null)).fk(RossCarlson.Vatsim.Vpilot.ModelMatching.SimulatorType.Msfs);
            var sub = new RossCarlson.Vatsim.Vpilot.ModelMatching.ModelScanResultSubfolder();
            sub.Models.Add(new RossCarlson.Vatsim.Vpilot.ModelMatching.ModelScanResultModel { Title = name, IcaoTypeDesignator = type });
            var folder = new RossCarlson.Vatsim.Vpilot.ModelMatching.ModelScanResultFolder();
            folder.Subfolders.Add(sub);
            scan.Folders.Add(folder);
            Log("installed " + type + " " + name);
        }

        private static void Removed(Thing t)
        {
            uint id;
            things.Remove(t.Id);
            Log("unload " + t.Callsign);
            if (systemEvents.TryGetValue("ObjectRemoved", out id))
                Tell(() => On<SimConnect.RecvEventObjectAddremoveEventHandler>("OnRecvEventObjectAddremove")?.Invoke(client,
                    new SIMCONNECT_RECV_EVENT_OBJECT_ADDREMOVE { uEventID = id, dwData = t.Id }));
        }

        private static void Event(string name, uint data)
        {
            uint id;
            if (open && systemEvents.TryGetValue(name, out id))
                Tell(() => On<SimConnect.RecvEventEventHandler>("OnRecvEvent")?.Invoke(client, new SIMCONNECT_RECV_EVENT { uEventID = id, dwData = data }));
        }

        private static T On<T>(string name) where T : class
        {
            var c = client;
            return c == null ? null : typeof(SimConnect).GetField("<backing_store>" + name, All).GetValue(c) as T;
        }

        private static double Indicated()
        {
            return flight.Alt * (1 + cold) + noiseNow;
        }

        // ---- variables ----

        private static object Value(Variable v, uint thing)
        {
            const double rad = Math.PI / 180.0;
            Thing t = null;
            if (thing != 0 && !things.TryGetValue(thing, out t))
                return null;
            double d;
            switch (v.Name.ToUpperInvariant())
            {
                case "TITLE": return t == null ? title : t.Title;
                case "PLANE LONGITUDE": d = t == null ? flight.Lon : t.Lon; break;
                case "PLANE LATITUDE": d = t == null ? flight.Lat : t.Lat; break;
                case "PLANE ALTITUDE": d = t == null ? flight.Alt : t.Alt; break;
                case "PRESSURE ALTITUDE": d = Indicated() + 280; break;     // QNH 1003
                case "INDICATED ALTITUDE CALIBRATED": d = Indicated(); break;
                case "PLANE ALT ABOVE GROUND": d = flight.Alt - ground; break;
                case "GROUND ALTITUDE": d = t != null && t.Lat > coastLat && t.Lon > coastLon ? coast : ground; break;
                case "GROUND VELOCITY": d = flight.Paused ? 0 : flight.Knots; break;
                case "PLANE PITCH DEGREES": d = -flight.Pitch; break;
                case "PLANE HEADING DEGREES TRUE": d = flight.Heading; break;
                case "PLANE BANK DEGREES": d = -flight.Bank; break;
                case "VELOCITY WORLD X": d = flight.East; break;
                case "VELOCITY WORLD Y": d = flight.Up; break;
                case "VELOCITY WORLD Z": d = flight.North; break;
                case "ROTATION VELOCITY BODY X": d = -flight.Q; break;
                case "ROTATION VELOCITY BODY Y": d = flight.R; break;
                case "ROTATION VELOCITY BODY Z": d = -flight.P; break;
                case "SIM ON GROUND": d = flight.OnGround ? 1 : 0; break;
                default:
                    if (!values.TryGetValue(v.Name, out d) && unknown.Add(v.Name))
                        Log("variable without a value: " + v.Name + " [" + v.Unit + "]");
                    break;
            }
            string unit = (v.Unit ?? "").ToLowerInvariant();
            if (unit.StartsWith("radian"))
                d *= rad;
            else if (unit != "degrees" && unit != "feet" && unit != "knots" && unit != "meters per second" && unit != "bool" && unit != "number" &&
                     unit != "enum" && unit != "percent" && unit != "khz" && unknown.Add("unit " + unit))
                Log("unit not known here: " + unit + " of " + v.Name);
            return d;
        }

        // The data of a definition, as the library gives it: the registered struct, filled field by field in
        // the definition's order, or the bare 32-bit value.
        private static object Data(uint definition, uint thing)
        {
            List<Variable> all;
            if (!definitions.TryGetValue(definition, out all))
                throw new COMException("definition " + definition);
            Type type;
            if (!structs.TryGetValue(definition, out type))
            {
                object one = Value(all[0], thing);
                return one == null ? null : (object)(uint)(double)one;
            }
            var fields = type.GetFields(BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance).OrderBy(f => f.MetadataToken).ToArray();
            if (fields.Length != all.Count && unknown.Add("struct " + type.Name))
                Log("WRONG: " + type.Name + " has " + fields.Length + " fields, its definition " + all.Count);
            object box = Activator.CreateInstance(type);
            for (int i = 0; i < Math.Min(fields.Length, all.Count); i++)
            {
                object v = Value(all[i], thing);
                if (v == null)
                    return null;
                var want = fields[i].FieldType;
                bool wide = want == typeof(double), text = want == typeof(string);
                if ((wide != (all[i].Type == SIMCONNECT_DATATYPE.FLOAT64) || text != (all[i].Type == SIMCONNECT_DATATYPE.STRING256)) && unknown.Add("type " + type.Name + i))
                    Log("WRONG: " + type.Name + "." + fields[i].Name + " is not a " + all[i].Type);
                fields[i].SetValue(box, want == typeof(bool) ? (object)((double)v != 0) : want == typeof(double) || want == typeof(string) ? v
                    : want == typeof(uint) ? (object)(uint)(double)v : (int)(double)v);
            }
            return box;
        }

        private static void Look(Watch w)
        {
            object v = Data(w.Definition, w.Object);
            if (v == null || (w.Changes && v.Equals(w.Last)))
                return;
            w.Last = v;
            var r = new SIMCONNECT_RECV_SIMOBJECT_DATA { dwRequestID = w.Request, dwObjectID = w.Object == 0 ? 1 : w.Object, dwDefineID = w.Definition, dwDefineCount = 1, dwData = new[] { v } };
            Tell(() => On<SimConnect.RecvSimobjectDataEventHandler>("OnRecvSimobjectData")?.Invoke(client, r));
        }

        // ---- what vPilot calls ----

        private static uint U(Enum e)
        {
            return Convert.ToUInt32(e, CultureInfo.InvariantCulture);
        }

        private static void Alive()
        {
            if (crashed || !running)
                throw new COMException("the synthetic simulator is gone", unchecked((int)0xC000014B));
        }

#pragma warning disable 649 // filled through a pointer
        public struct Place { public double Lat, Lon, Alt, Pitch, Heading, Bank; }
#pragma warning restore 649

        private static class Stubs
        {
            private static SimConnect Construct(string name, IntPtr hwnd, uint msg, WaitHandle handle, uint index)
            {
                Alive();
                var s = (SimConnect)System.Runtime.Serialization.FormatterServices.GetUninitializedObject(typeof(SimConnect));
                GC.SuppressFinalize(s);
                lock (gate)
                {
                    definitions.Clear();
                    structs.Clear();
                    events.Clear();
                    systemEvents.Clear();
                    things.Clear();
                    watches.Clear();
                    dataWatches.Clear();
                    asked.Clear();
                    Action a;
                    while (waiting.TryDequeue(out a))
                    {
                    }
                    window = hwnd;
                    message = msg;
                    client = s;
                }
                Log("connection from " + name);
                return s;
            }

            private static void Dispose(SimConnect s)
            {
                lock (gate)
                {
                    if (client != s)
                        return;
                    client = null;
                    open = false;
                    Log("connection closed, " + things.Count + " objects left");
                }
            }

            private static void ReceiveMessage(SimConnect s)
            {
                Action a;
                while (!hung && client == s && waiting.TryDequeue(out a))
                    a();
            }

            private static void SubscribeToSystemEvent(SimConnect s, Enum id, string name)
            {
                lock (gate)
                {
                    systemEvents[name] = U(id);
                    if (open || name != "Frame")
                        return;
                    open = true;
                    var r = new SIMCONNECT_RECV_OPEN { szApplicationName = application, dwApplicationVersionMajor = major, dwApplicationBuildMajor = 282174, dwApplicationBuildMinor = 999 };
                    Tell(() => On<SimConnect.RecvOpenEventHandler>("OnRecvOpen")?.Invoke(client, r));
                }
            }

            private static void RequestSystemState(SimConnect s, Enum request, string state)
            {
                Alive();
                var r = new SIMCONNECT_RECV_SYSTEM_STATE { dwRequestID = U(request), dwInteger = state == "Sim" ? 1u : 0u, szString = state == "FlightLoaded" ? "flights\\other\\test.flt" : "" };
                lock (gate)
                    asked.Add(() => Tell(() => On<SimConnect.RecvSystemStateEventHandler>("OnRecvSystemState")?.Invoke(client, r)));
            }

            private static void AddToDataDefinition(SimConnect s, Enum id, string name, string unit, SIMCONNECT_DATATYPE type, float epsilon, uint datum)
            {
                lock (gate)
                {
                    List<Variable> all;
                    if (!definitions.TryGetValue(U(id), out all))
                        definitions[U(id)] = all = new List<Variable>();
                    all.Add(new Variable { Name = name, Unit = unit, Type = type });
                }
            }

            private static void RegisterDataDefineStruct<T>(SimConnect s, Enum id)
            {
                lock (gate)
                    structs[U(id)] = typeof(T);
            }

            private static void RequestDataOnSimObjectType(SimConnect s, Enum request, Enum definition, uint radius, SIMCONNECT_SIMOBJECT_TYPE type)
            {
                Alive();
                uint r = U(request), d = U(definition);
                double now = Now();
                lock (gate)
                    asked.Add(() =>
                    {
                        asks.Enqueue(Row(now, d, frame));
                        var a = new SIMCONNECT_RECV_SIMOBJECT_DATA_BYTYPE { dwRequestID = r, dwObjectID = 1, dwDefineID = d, dwDefineCount = 1, dwData = new[] { Data(d, 0) } };
                        Tell(() => On<SimConnect.RecvSimobjectDataBytypeEventHandler>("OnRecvSimobjectDataBytype")?.Invoke(client, a));
                    });
            }

            private static void RequestDataOnSimObject(SimConnect s, Enum request, Enum definition, uint thing, SIMCONNECT_PERIOD period, SIMCONNECT_DATA_REQUEST_FLAG flags, uint origin, uint interval, uint limit)
            {
                Alive();
                var w = new Watch { Request = U(request), Definition = U(definition), Object = thing, Changes = (flags & SIMCONNECT_DATA_REQUEST_FLAG.CHANGED) != 0 };
                lock (gate)
                {
                    watches.RemoveAll(x => x.Request == w.Request);
                    if (period == SIMCONNECT_PERIOD.ONCE)
                        asked.Add(() => Look(w));
                    else if (period != SIMCONNECT_PERIOD.NEVER)
                        watches.Add(w);
                }
            }

            private static void SetDataOnSimObject(SimConnect s, Enum definition, uint thing, SIMCONNECT_DATA_SET_FLAG flags, object data)
            {
                Alive();
                double now = Now();
                lock (gate)
                {
                    Thing t;
                    things.TryGetValue(thing, out t);
                    if (data is global::ep)
                    {
                        Place p;
                        unsafe
                        {
                            var e = (global::ep)data;   // its fields share their names with its operators
                            p = *(Place*)&e;
                        }
                        if (t != null)
                        {
                            t.Lat = p.Lat;
                            t.Lon = p.Lon;
                            t.Alt = p.Alt;
                        }
                        const double deg = 180.0 / Math.PI;
                        writes.Enqueue(Row(now, frameShown, thing, t == null ? "?" : t.Callsign, p.Lat, p.Lon, p.Alt, -p.Pitch * deg, p.Heading * deg, -p.Bank * deg));
                        return;
                    }
                    if (data is global::eq)
                        return;
                    List<Variable> all;
                    string name = definitions.TryGetValue(U(definition), out all) ? all[0].Name : U(definition).ToString();
                    string value = data.GetType().IsPrimitive ? Convert.ToString(data, CultureInfo.InvariantCulture)
                        : string.Join(" ", data.GetType().GetFields(All).Where(f => !f.IsStatic).Select(f => Convert.ToString(f.GetValue(data), CultureInfo.InvariantCulture)));
                    if (t == null)
                        values[name] = data.GetType().IsPrimitive ? Convert.ToDouble(data, CultureInfo.InvariantCulture) : 0;
                    Log("set " + (t == null ? "own aircraft" : t.Callsign) + " " + name + " = " + value);
                }
            }

            private static void MapClientEventToSimEvent(SimConnect s, Enum id, string name)
            {
                lock (gate)
                    events[U(id)] = name;
            }

            private static void TransmitClientEvent(SimConnect s, uint thing, Enum id, uint data, Enum group, SIMCONNECT_EVENT_FLAG flags)
            {
                Alive();
                lock (gate)
                {
                    string name;
                    if (!events.TryGetValue(U(id), out name))
                        name = "event " + U(id);
                    Thing t;
                    things.TryGetValue(thing, out t);
                    Log("event " + (t == null ? "own aircraft" : t.Callsign) + " " + name + " " + data);
                    if (t != null)
                        return;
                    int bcd = 0;
                    for (int shift = 28; shift >= 0; shift -= 4)
                        bcd = bcd * 10 + (int)((data >> shift) & 15);
                    switch (name)
                    {
                        case "XPNDR_SET": values["TRANSPONDER CODE:1"] = bcd; break;
                        case "COM_RADIO_SET": values["COM ACTIVE FREQUENCY:1"] = 100000 + bcd * 10; break;
                        case "COM2_RADIO_SET": values["COM ACTIVE FREQUENCY:2"] = 100000 + bcd * 10; break;
                        case "COM1_TRANSMIT_SELECT": values["COM TRANSMIT:1"] = 1; values["COM TRANSMIT:2"] = 0; break;
                        case "COM2_TRANSMIT_SELECT": values["COM TRANSMIT:1"] = 0; values["COM TRANSMIT:2"] = 1; break;
                        case "COM_RECEIVE_ALL_SET": values["COM RECIEVE ALL"] = data; break;
                    }
                }
            }

            private static void AICreateNonATCAircraft(SimConnect s, string model, string tail, SIMCONNECT_DATA_INITPOSITION at, Enum request)
            {
                Alive();
                uint r = U(request);
                lock (gate)
                {
                    var t = new Thing { Id = ++nextObject, Callsign = tail, Title = model, Lat = at.Latitude, Lon = at.Longitude, Alt = at.Altitude };
                    Log(string.Format(CultureInfo.InvariantCulture, "create {0} model \"{1}\" as object {2} at {3:0.0000} {4:0.0000}", tail, model, t.Id, t.Lat, t.Lon));
                    asked.Add(() =>
                    {
                        things[t.Id] = t;
                        Tell(() => On<SimConnect.RecvAssignedObjectIdEventHandler>("OnRecvAssignedObjectId")?.Invoke(client, new SIMCONNECT_RECV_ASSIGNED_OBJECT_ID { dwRequestID = r, dwObjectID = t.Id }));
                    });
                }
            }

            private static void AIReleaseControl(SimConnect s, uint thing, Enum request)
            {
                Alive();
            }

            private static void AIRemoveObject(SimConnect s, uint thing, Enum request)
            {
                Alive();
                lock (gate)
                {
                    Thing t;
                    Log("remove " + (things.TryGetValue(thing, out t) ? t.Callsign : "unknown object") + " object " + thing);
                    things.Remove(thing);
                    watches.RemoveAll(w => w.Object == thing);
                }
            }

            private static void Text(SimConnect s, SIMCONNECT_TEXT_TYPE type, float seconds, Enum id, object text)
            {
                Log("text on the screen: " + text);
            }

            private static void MapClientDataNameToID(SimConnect s, string name, Enum id)
            {
            }

            private static void CreateClientData(SimConnect s, Enum id, uint size, SIMCONNECT_CREATE_CLIENT_DATA_FLAG flags)
            {
            }

            private static void AddToClientDataDefinition(SimConnect s, Enum id, uint offset, uint size, float epsilon, uint datum)
            {
            }

            private static void RequestClientData(SimConnect s, Enum area, Enum request, Enum definition, SIMCONNECT_CLIENT_DATA_PERIOD period, SIMCONNECT_CLIENT_DATA_REQUEST_FLAG flags, uint origin, uint interval, uint limit)
            {
                Alive();
                var w = new DataWatch { Request = U(request), Area = U(area), Definition = U(definition) };
                lock (gate)
                    if (period == SIMCONNECT_CLIENT_DATA_PERIOD.ONCE)
                        asked.Add(() => TellData(w, 0));
                    else
                        dataWatches.Add(w);
            }

            private static void SetClientData(SimConnect s, Enum area, Enum definition, SIMCONNECT_CLIENT_DATA_SET_FLAG flags, uint reserved, object data)
            {
                Alive();
                lock (gate)
                {
                    Log("shared data " + definition + " = " + data);
                    foreach (var w in dataWatches.Where(x => x.Area == U(area) && x.Definition == U(definition)))
                    {
                        var x = w;
                        asked.Add(() => TellData(x, Convert.ToUInt32(data, CultureInfo.InvariantCulture)));
                    }
                }
            }

            private static void TellData(DataWatch w, uint value)
            {
                var r = new SIMCONNECT_RECV_CLIENT_DATA { dwRequestID = w.Request, dwDefineID = w.Definition, dwDefineCount = 1, dwData = new object[] { value } };
                Tell(() => On<SimConnect.RecvClientDataEventHandler>("OnRecvClientData")?.Invoke(client, r));
            }

            private static void AddClientEventToNotificationGroup(SimConnect s, Enum group, Enum id, bool maskable)
            {
            }

            private static void SetNotificationGroupPriority(SimConnect s, Enum group, uint priority)
            {
            }

            private static void MenuAddItem(SimConnect s, string text, Enum id, uint data)
            {
            }
        }

        // ---- records ----

        private static string Row(double ms, params object[] cells)
        {
            var b = new StringBuilder(ms.ToString("0.000", CultureInfo.InvariantCulture));
            foreach (var c in cells)
                b.Append(',').Append(c is double ? ((double)c).ToString("0.#########", CultureInfo.InvariantCulture) : Convert.ToString(c, CultureInfo.InvariantCulture));
            return b.ToString();
        }

        private static void Log(string line)
        {
            log.Enqueue(Now().ToString("0.000", CultureInfo.InvariantCulture) + " " + DateTime.Now.ToString("HH:mm:ss.fff", CultureInfo.InvariantCulture) + " " + line);
        }

        private static void Flush()
        {
            Write("sim.log", log);
            Write("own.csv", own);
            Write("asks.csv", asks);
            Write("writes.csv", writes);
        }

        private static void Write(string name, ConcurrentQueue<string> from)
        {
            if (from.IsEmpty)
                return;
            var b = new StringBuilder();
            string line;
            while (from.TryDequeue(out line))
                b.AppendLine(line);
            using (var f = new FileStream(Path.Combine(dir, name), FileMode.Append, FileAccess.Write, FileShare.ReadWrite))
            {
                var bytes = Encoding.UTF8.GetBytes(b.ToString());
                f.Write(bytes, 0, bytes.Length);
            }
        }

        // Milliseconds since 1970, from the precise clock: the same as flyer.c.
        private static double Now()
        {
            long t;
            GetSystemTimePreciseAsFileTime(out t);
            return (t - 116444736000000000L) / 10000.0;
        }

        [DllImport("kernel32.dll")]
        private static extern void GetSystemTimePreciseAsFileTime(out long time);

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
        private static extern IntPtr CreateWaitableTimerEx(IntPtr security, string name, uint flags, uint access);

        [DllImport("kernel32.dll")]
        private static extern bool SetWaitableTimer(IntPtr timer, ref long due, int period, IntPtr done, IntPtr arg, bool resume);

        [DllImport("kernel32.dll")]
        private static extern uint WaitForSingleObject(IntPtr handle, uint ms);

        [DllImport("user32.dll")]
        private static extern bool PostMessage(IntPtr window, uint message, IntPtr w, IntPtr l);
    }
}
