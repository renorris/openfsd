// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: stands for a client's official program. Everything in Session would reach the client's own network;
// each line that says so in its output is a failure of the test.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;

namespace Sample
{
    public interface ISession { string Who(); }
    public interface IProvider<T> { T Get(); }
    public struct Place { public double Lat, Lon; }

    public sealed class Session : ISession, IDisposable
    {
        private readonly string _host = Program.Own("a session was made");
        private readonly List<string> _names = new List<string> { "own" };

        public event EventHandler<string> Heard;

        public Session(string host, int port = 1) { _host = Program.Own("its constructor ran with " + host + port); }
        public void Send(string text) { Program.Own("sent " + text); Heard?.Invoke(this, "own"); }
        public void Send(string text, int times) { Program.Own("sent " + text + times); }
        public List<string> Names(Dictionary<string, int[]> of, ref int n) { Program.Own("names"); return _names; }
        public async Task<bool> ConnectAsync(string who, Place at) { await Task.Yield(); Program.Own("connected"); return false; }
        public double Many(int a, long b, string c, double d, float e, byte f, object g, Place h, bool i, uint j) { Program.Own("many"); return 0; }
        public static string Folder() => Program.Own("the client's own folder");
        public bool Online { get { Program.Own("online"); return false; } }
        string ISession.Who() => Program.Own("who") + _host;
        public void Dispose() { Program.Own("dispose"); }
    }

    public sealed class Provider : IProvider<ISession>
    {
        private ISession _session;
        ISession IProvider<ISession>.Get() => _session ??= new Session("own.example");
    }

    public static class Program
    {
        public static string Own(string what) { Console.WriteLine("OWN CODE: " + what); return what; }

        public static int Main(string[] args)
        {
            Console.WriteLine("client: main with " + string.Join(",", args));
            Console.WriteLine("client: settings left in the environment: " + Environment.GetEnvironmentVariables().Keys.Cast<string>()
                .Count(k => k.StartsWith("CORECLR") || k.StartsWith("OPENFSD_ADAPTER") || k.StartsWith("DOTNET_")));
            var s = new Session("host.example", 7);
            s.Heard += (o, e) => Console.WriteLine("client: heard " + e);
            s.Send("one");
            s.Send("two", 2);
            int n = 3;
            Console.WriteLine("client: names " + string.Join(",", s.Names(new Dictionary<string, int[]> { ["k"] = new[] { 5, 6 } }, ref n)) + " " + n);
            Console.WriteLine("client: connected " + s.ConnectAsync("EIDW", new Place { Lat = 53.42, Lon = -6.27 }).Result);
            Console.WriteLine("client: many " + s.Many(1, 2, "3", 4, 5, 6, "7", new Place { Lat = 8 }, true, 10));
            Console.WriteLine("client: folder " + Session.Folder());
            Console.WriteLine("client: online " + s.Online);
            Console.WriteLine("client: who " + ((ISession)s).Who());
            Console.WriteLine("client: provided " + ((IProvider<ISession>)new Provider()).Get().Who());
            s.Dispose();
            // so that these parts of .NET are here, as in the real clients: what the texts of locale/ are filled in with
            if (string.Format((IFormatProvider)null, "{0}{1}{2}{3}", new object[] { args.Length, 1, 2, 3 }) == "") "a b".Split(' ', StringSplitOptions.None);
            if (args.Contains("crash")) Environment.FailFast("as the test wants");
            if (args.Contains("wait")) System.Threading.Thread.Sleep(3000);
            return 0;
        }
    }
}
