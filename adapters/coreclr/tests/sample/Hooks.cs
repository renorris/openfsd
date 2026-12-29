// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: takes the place of the sample client's methods and says what arrived.
using System;
using System.Collections.Generic;
using System.Reflection;
using System.Threading.Tasks;
using Openfsd.Adapters;
using Sample;

namespace Openfsd.Adapter.Sample
{
    public static class Hooks
    {
        private static void Say(string s) => Console.WriteLine("glue: " + s);

        public static void Start()
        {
            Say("start: " + Host.Network + ", " + Host.Name + ", " + Host.Cid + ", password " + Host.Password.Length + ", hold " + Host.HoldSeconds +
                ", version " + Host.Version);
            Host.ForgetPassword();
            Say("password now " + Host.Password.Length);
            Host.Ready();
        }

        public static void Session(object self, string host, int port) => Say("session " + host + " " + port);

        public static void Send(object self, string text)
        {
            Say("send " + text);
            // an event is a field of the same name: how the glue raises the client's own
            var f = typeof(Session).GetField("Heard", BindingFlags.Instance | BindingFlags.NonPublic);
            ((EventHandler<string>)f.GetValue(self))?.Invoke(self, "openfsd");
        }

        public static void SendTimes(object self, string text, int times) => Say("send " + text + " " + times);

        public static List<string> Names(object self, Dictionary<string, int[]> of, ref int n)
        {
            n += of["k"][1];
            return new List<string> { "EIDW", "EGLL" };
        }

        public static Task<bool> ConnectAsync(object self, string who, Place at)
        {
            Say("connect " + who + " " + (int)(at.Lat * 100) + " " + (int)(at.Lon * 100));
            return Task.FromResult(true);
        }

        public static double Many(object self, int a, long b, string c, double d, float e, byte f, object g, Place h, bool i, uint j) =>
            a + b + (c[0] - '0') + d + e + f + (((string)g)[0] - '0') + h.Lat + (i ? 9 : 0) + j;

        public static string Folder() => "openfsd's";
        public static bool Online(object self) => true;
        public static string Who(object self) => "the network";
        public static void Dispose(object self) => Say("dispose");
        public static ISession Provide(object self) => new Ours();
    }

    internal sealed class Ours : ISession
    {
        public string Who() => "a class of the glue's";
    }
}
