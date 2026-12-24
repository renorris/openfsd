// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: runs every public static method without parameters of the classes named *Tests.
//   Openfsd.Adapters.Tests LAYOUT.tsv [NAME...]
//   Openfsd.Adapters.Tests --real ...   (RealLibrary.cs)
using System;
using System.Linq;
using System.Reflection;

namespace Openfsd.Adapters.Tests
{
    internal static class Program
    {
        public static string LayoutFile;

        [STAThread]
        private static int Main(string[] args)
        {
            if (args[0] == "--real")
            {
                try
                {
                    return RealLibrary.Run(args.Skip(1).ToArray());
                }
                catch (Exception e)
                {
                    Console.WriteLine("FAIL real library: " + e);
                    return 1;
                }
            }
            LayoutFile = args[0];
            var want = args.Skip(1).ToList();
            int ok = 0, bad = 0;
            foreach (var t in typeof(Program).Assembly.GetTypes().Where(x => x.Name.EndsWith("Tests", StringComparison.Ordinal)).OrderBy(x => x.Name))
                foreach (var m in t.GetMethods(BindingFlags.Public | BindingFlags.Static | BindingFlags.DeclaredOnly).Where(x => x.GetParameters().Length == 0))
                {
                    string name = t.Name + "." + m.Name;
                    if (want.Count > 0 && !want.Any(name.Contains))
                        continue;
                    try
                    {
                        m.Invoke(null, null);
                        ok++;
                    }
                    catch (TargetInvocationException e)
                    {
                        bad++;
                        Console.WriteLine("FAIL " + name + ": " + e.InnerException);
                    }
                }
            Console.WriteLine("{0} passed, {1} failed ({2}-bit, {3})", ok, bad, IntPtr.Size * 8,
                System.Runtime.InteropServices.RuntimeInformation.FrameworkDescription);
            return bad == 0 && ok > 0 ? 0 : 1;
        }
    }

    internal static class Assert
    {
        public static void Equal<T>(T want, T got, string what = "")
        {
            if (!Equals(want, got))
                throw new Exception((what.Length > 0 ? what + ": " : "") + "expected <" + want + ">, got <" + got + ">");
        }

        public static void True(bool b, string what)
        {
            if (!b)
                throw new Exception("not true: " + what);
        }

        public static T Throws<T>(Action a) where T : Exception
        {
            try
            {
                a();
            }
            catch (T e)
            {
                return e;
            }
            throw new Exception("expected " + typeof(T).Name);
        }
    }
}
