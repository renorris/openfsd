// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: a scripted FSD client, connected to `openfsd link` on the loopback address, so it
// joins the same v2 network as the injected vPilot. Every line in and out is logged with its time.
//
// Script (one command per line, {cs} is the own callsign):
//   login pilot|atc CALLSIGN CID PASSWORD REAL NAME
//   pos LAT LON ALT_FT HDG GS_KT        position; moves with HDG/GS; sent every 5 s (@ or %)
//   freq FSDFREQ                        a controller's frequency (22800 = 122.800)
//   sleep SECONDS
//   send LINE
//   wait SECONDS TEXT                   until a received line contains TEXT
//   waitfile SECONDS PATH               until PATH exists (the test script's cue)
//   quit                                #DP/#DA, close
using System;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Net.Sockets;
using System.Text;
using System.Threading;

namespace Openfsd.Vpilot.TestDriver
{
    internal sealed class FsdProbe
    {
        private readonly int port;
        private readonly string[] script;
        private readonly StreamWriter log;
        private readonly object mu = new object();
        private NetworkStream net;
        private string cs = "", kind = "pilot";
        private double lat, lon, alt, hdg, gs;
        private DateTime posAt = DateTime.UtcNow;
        private int freq = 99998;
        private bool positions;
        private readonly AutoResetEvent got = new AutoResetEvent(false);
        private readonly System.Collections.Generic.List<string> received = new System.Collections.Generic.List<string>();

        public FsdProbe(int port, string scriptPath, string logPath)
        {
            this.port = port;
            script = File.ReadAllLines(scriptPath);
            log = new StreamWriter(logPath, false, Encoding.UTF8) { AutoFlush = true };
        }

        private static long Now()
        {
            return (long)(DateTime.UtcNow - new DateTime(1970, 1, 1)).TotalMilliseconds;
        }

        private void Log(string dir, string line)
        {
            lock (log)
                log.WriteLine(Now() + " " + dir + " " + line);
        }

        private void Send(string line)
        {
            line = line.Replace("{cs}", cs);
            byte[] b = Encoding.ASCII.GetBytes(line + "\r\n");
            lock (mu)
                net.Write(b, 0, b.Length);
            Log(">", line);
        }

        public int Run()
        {
            var tcp = new TcpClient();
            tcp.Connect("127.0.0.1", port);
            net = tcp.GetStream();
            new Thread(Reader) { IsBackground = true }.Start();
            new Thread(Positions) { IsBackground = true }.Start();
            foreach (string raw in script)
            {
                string line = raw.Trim();
                if (line.Length == 0 || line.StartsWith("#", StringComparison.Ordinal) && !line.StartsWith("#TM") && !line.StartsWith("#DP"))
                    continue;
                string[] w = line.Split(new[] { ' ' }, StringSplitOptions.RemoveEmptyEntries);
                switch (w[0])
                {
                    case "login": Login(w); break;
                    case "pos":
                        lock (mu)
                        {
                            lat = D(w[1]); lon = D(w[2]); alt = D(w[3]); hdg = D(w[4]); gs = D(w[5]);
                            posAt = DateTime.UtcNow;
                        }
                        SendPosition();
                        break;
                    case "freq": freq = int.Parse(w[1]); break;
                    case "sleep": Thread.Sleep((int)(D(w[1]) * 1000)); break;
                    case "send": Send(line.Substring(5)); break;
                    case "wait": Wait(D(w[1]), line.Substring(line.IndexOf(w[2], 5 + w[1].Length, StringComparison.Ordinal))); break;
                    case "waitfile":
                        {
                            var until = DateTime.UtcNow.AddSeconds(D(w[1]));
                            while (!File.Exists(w[2]) && DateTime.UtcNow < until)
                                Thread.Sleep(250);
                            Log("#", File.Exists(w[2]) ? "cue " + w[2] : "WAITFILE TIMEOUT " + w[2]);
                            break;
                        }
                    case "quit":
                        positions = false;
                        Send(kind == "atc" ? "#DA{cs}:SERVER" : "#DP{cs}:SERVER");
                        Thread.Sleep(500);
                        tcp.Close();
                        Log("#", "quit");
                        return 0;
                    default: throw new ArgumentException("bad script line: " + line);
                }
            }
            tcp.Close();
            return 0;
        }

        private static double D(string s)
        {
            return double.Parse(s, CultureInfo.InvariantCulture);
        }

        private void Login(string[] w)
        {
            kind = w[1];
            cs = w[2];
            string cid = w[3], pw = w[4], name = string.Join(" ", w.Skip(5));
            Wait(10, "$DISERVER");
            Send("$ID{cs}:SERVER:8888:openfsd-probe:1:0:" + cid + ":1234567");
            if (kind == "atc")
                Send("#AA{cs}:SERVER:" + name + ":" + cid + ":" + pw + ":5:100");
            else
                Send("#AP{cs}:SERVER:" + cid + ":" + pw + ":1:100:1:" + name);
            positions = true;
        }

        private void Wait(double seconds, string text)
        {
            var until = DateTime.UtcNow.AddSeconds(seconds);
            while (DateTime.UtcNow < until)
            {
                lock (received)
                    if (received.Any(l => l.Contains(text)))
                    {
                        Log("#", "seen: " + text);
                        return;
                    }
                got.WaitOne(200);
            }
            Log("#", "WAIT TIMEOUT: " + text);
        }

        private void Reader()
        {
            var r = new StreamReader(net, Encoding.ASCII);
            try
            {
                string line;
                while ((line = r.ReadLine()) != null)
                {
                    Log("<", line);
                    lock (received)
                        received.Add(line);
                    got.Set();
                    if (line.StartsWith("$PI", StringComparison.Ordinal))
                    {
                        var f = line.Substring(3).Split(':');
                        if (f.Length >= 3)
                            Send("$PO{cs}:" + f[0] + ":" + f[2]);
                    }
                }
            }
            catch (IOException)
            {
            }
            catch (ObjectDisposedException)
            {
            }
            Log("#", "connection closed");
        }

        private void Positions()
        {
            while (true)
            {
                Thread.Sleep(5000);
                if (positions)
                {
                    try
                    {
                        SendPosition();
                    }
                    catch (Exception)
                    {
                        return;
                    }
                }
            }
        }

        private void SendPosition()
        {
            if (!positions)
                return;
            double la, lo, al, hd, g;
            lock (mu)
            {
                double t = (DateTime.UtcNow - posAt).TotalSeconds;
                double m = gs * 0.514444 * t, h = hdg * Math.PI / 180;
                la = lat + m * Math.Cos(h) / 111320.0;
                lo = lon + m * Math.Sin(h) / (111320.0 * Math.Cos(lat * Math.PI / 180));
                al = alt; hd = hdg; g = gs;
            }
            var c = CultureInfo.InvariantCulture;
            if (kind == "atc")
            {
                Send(string.Format(c, "%{0}:{1}:5:150:5:{2:0.00000}:{3:0.00000}:0", cs, freq, la, lo));
                return;
            }
            uint pbh = ((uint)(hd / 360.0 * 1024) & 0x3FF) << 2;
            Send(string.Format(c, "@N:{0}:1200:1:{1:0.000000}:{2:0.000000}:{3:0}:{4:0}:{5}:0", cs, la, lo, al, g, pbh));
        }
    }
}
