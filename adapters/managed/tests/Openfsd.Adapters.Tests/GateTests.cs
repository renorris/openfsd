// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY, on Windows with .NET Framework (what the clients run on): run-windows.ps1. A client's own
// ways to a network stay shut, whatever the glue does.
using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Threading.Tasks;
using System.Windows.Forms;

namespace Openfsd.Adapters.Tests
{
    // A client's ways to its network. Each says when its own code runs.
    internal sealed class Ways
    {
        public static readonly List<string> Ran = new List<string>();

        [MethodImpl(MethodImplOptions.NoInlining)]
        public void Connect(string server) { Ran.Add("Connect " + server); }

        [MethodImpl(MethodImplOptions.NoInlining)]
        public bool Login() { Ran.Add("Login"); return true; }

        [MethodImpl(MethodImplOptions.NoInlining)]
        public string Server() { Ran.Add("Server"); return "theirs"; }

        [MethodImpl(MethodImplOptions.NoInlining)]
        public Task Open() { Ran.Add("Open"); return Task.FromResult(1); }

        [MethodImpl(MethodImplOptions.NoInlining)]
        public Task<string> Token() { Ran.Add("Token"); return Task.FromResult("theirs"); }

        [MethodImpl(MethodImplOptions.NoInlining)]
        public bool Ready() { Ran.Add("Ready"); return false; }

        [MethodImpl(MethodImplOptions.NoInlining)]
        public List<string> Servers() { Ran.Add("Servers"); return new List<string> { "theirs" }; }

        [MethodImpl(MethodImplOptions.NoInlining)]
        public string[] Lines() { Ran.Add("Lines"); return new[] { "theirs" }; }

        [MethodImpl(MethodImplOptions.NoInlining)]
        public int Paint(int n) { Ran.Add("Paint"); return n; }

        [MethodImpl(MethodImplOptions.NoInlining)]
        public string News() { Ran.Add("News"); return "theirs"; }

        [MethodImpl(MethodImplOptions.NoInlining)]
        public void ShowLogin() { Ran.Add("ShowLogin"); }
    }

    internal abstract class NoBody
    {
        public abstract void Connect();
    }

    internal static class WayHooks
    {
        public static bool Throw, True;
        public static readonly List<string> Ran = new List<string>();

        private static bool Do(string s)
        {
            Ran.Add(s);
            if (Throw)
                throw new InvalidOperationException("a fault of the glue");
            return True;
        }

        private static bool Connect(string __0) { return Do("Connect " + __0); }
        private static bool Login(ref bool __result) { __result = true; return Do("Login"); }
        private static bool Server(ref string __result) { __result = "ours"; return Do("Server"); }
        private static bool Open(ref Task __result) { __result = Task.FromResult(2); return Do("Open"); }
        private static bool Token(ref Task<string> __result) { __result = Task.FromResult("ours"); return Do("Token"); }
        private static bool Ready(ref bool __result) { __result = true; return False("Ready"); }
        private static bool Servers(ref List<string> __result) { __result = new List<string> { "ours" }; return False("Servers"); }
        private static bool Lines(ref string[] __result) { __result = new[] { "ours" }; return False("Lines"); }
        private static bool False(string s) { return false; }

        private static IEnumerable<HarmonyLib.CodeInstruction> Inside(IEnumerable<HarmonyLib.CodeInstruction> code)
        {
            yield return new HarmonyLib.CodeInstruction(System.Reflection.Emit.OpCodes.Ldstr, "inside");
            yield return new HarmonyLib.CodeInstruction(System.Reflection.Emit.OpCodes.Ret);
        }
        private static void NoAnswer() { }
        private static bool Paint(ref int __0) { __0++; return true; }
    }

    public static class GateTests
    {
        private static AdapterHost Host(out string dir, List<string> said)
        {
            dir = Path.Combine(Path.GetTempPath(), "openfsd-gates-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(dir);
            var h = new AdapterHost
            {
                Harmony = new HarmonyLib.Harmony("org.openfsd.test"),
                Log = new Log(Path.Combine(dir, "adapter.log")),
                ClientName = "Sample",
            };
            h.Say = said.Add;
            return h;
        }

        private static MethodBase Way(string name)
        {
            return typeof(Ways).GetMethod(name);
        }

        public static void ShutForGood()
        {
            string dir;
            var said = new List<string>();
            var h = Host(out dir, said);
            try
            {
                foreach (var name in new[] { "Connect", "Login", "Server", "Open", "Token" })
                    h.Gate(Way(name), typeof(WayHooks), name, byUser: name == "Connect");
                h.Gate(Way("Ready"), typeof(WayHooks), "Ready", byUser: false, refused: true);
                h.Gate(Way("Servers"), typeof(WayHooks), "Servers", byUser: false);
                h.Gate(Way("Lines"), typeof(WayHooks), "Lines", byUser: false);
                h.Pass(Way("Paint"), typeof(WayHooks), prefix: "Paint");
                Assert.True(h.OpenGate == null, "every gate is placed");
                var w = new Ways();

                Assert.Equal("ours", w.Servers()[0] + "");
                Assert.Equal("ours", w.Lines()[0]);

                // The glue works, and says by mistake that the client's code may run.
                foreach (bool answer in new[] { false, true })
                {
                    WayHooks.True = answer;
                    w.Connect("a");
                    Assert.True(w.Login(), "the glue's result");
                    Assert.Equal("ours", w.Server());
                    Assert.Equal(2, ((Task<int>)w.Open()).Result);
                    Assert.Equal("ours", w.Token().Result);
                }
                Assert.Equal(0, Ways.Ran.Count, "the client's own code");
                Assert.Equal(10, WayHooks.Ran.Count, "the glue's code");
                Assert.Equal(6, w.Paint(5));
                Assert.Equal("Paint", string.Join(",", Ways.Ran), "a pass lets the client's code run");

                // An exception in a gate itself: this call is refused already.
                bool told = false;
                h.Failing = () => { told = true; throw new InvalidOperationException("the glue, told of it"); };
                WayHooks.Throw = true;
                Assert.True(!w.Login(), "a refused login says no, though the glue had said yes");
                Assert.True(h.HasFailed && told, "the adapter has failed");
                Assert.Equal(0, said.Count, "nobody clicked");
                WayHooks.Ran.Clear();

                // For good, also when the glue would work again; and the glue's code is not asked.
                foreach (bool broken in new[] { true, false })
                {
                    WayHooks.Throw = broken;
                    w.Connect("b");
                    Assert.True(!w.Login(), "no login");
                    Assert.Equal("", w.Server());
                    Assert.True(w.Open().IsCompleted, "a task that is done");
                    Assert.Equal("", w.Token().Result);
                    Assert.True(w.Ready(), "a gate with an answer of its own for a refusal");
                    Assert.Equal(0, w.Servers().Count);
                    Assert.Equal(0, w.Lines().Length);
                }
                Assert.Equal(0, WayHooks.Ran.Count, "the glue's code after the failure");
                Assert.Equal("Paint", string.Join(",", Ways.Ran), "the client's own code after the failure");
                Assert.Equal(2, said.Count, "one sentence for each click");
                Assert.Equal("openfsd has stopped working in this window. Close it and start Sample again from the openfsd app.", said[0]);
                Assert.Equal(8, w.Paint(7));

                // While the client ends: refused as well, and nothing is shown.
                h.Ending = true;
                w.Connect("c");
                Assert.True(!w.Login(), "no login");
                Assert.Equal(2, said.Count, "no sentence");
                Assert.Equal(0, WayHooks.Ran.Count, "the glue's code while the client ends");
                Assert.Equal("Paint,Paint", string.Join(",", Ways.Ran), "the client's own code while it ends");
            }
            finally
            {
                h.Log.Flush();
                Directory.Delete(dir, true);
            }
        }

        // Windows in which the user could type an account: open while the adapter works, then never again.
        public static void Windows()
        {
            string dir;
            var said = new List<string>();
            var h = Host(out dir, said);
            Ways.Ran.Clear();
            try
            {
                h.GateWindow(Way("ShowLogin"));
                var w = new Ways();
                w.ShowLogin();
                Assert.Equal("ShowLogin", string.Join(",", Ways.Ran), "it opens while the adapter works");
                using (var open = new Form { ShowInTaskbar = false })
                using (var late = new Form { ShowInTaskbar = false })
                {
                    bool closed = false, drawn = false;
                    open.FormClosed += (o, e) => closed = true;
                    late.Shown += (o, e) => drawn = true;
                    h.AccountWindow(open);
                    h.AccountWindow(late);
                    open.Show();
                    Assert.True(open.Visible, "the window is there");
                    h.Fail("for the test");
                    for (int i = 0; i < 100 && !closed; i++)
                    {
                        Application.DoEvents();
                        System.Threading.Thread.Sleep(10);
                    }
                    Assert.True(closed, "a window that is open closes");
                    Assert.Equal(1, said.Count, "with the sentence");
                    if (SystemInformation.UserInteractive)
                    {
                        late.Shown += (o, e) => late.Close();
                        late.ShowDialog();
                    }
                    else
                    {
                        late.Show();
                        Application.DoEvents();
                        Assert.True(late.IsDisposed, "it is gone");
                    }
                    Assert.True(!drawn, "one made before the failure does not open after it");
                }
                w.ShowLogin();
                Assert.Equal("ShowLogin", string.Join(",", Ways.Ran), "it does not open any more");
                Assert.Equal(2, said.Count, "the sentence instead");
            }
            finally
            {
                h.Log.Flush();
                Directory.Delete(dir, true);
            }
        }

        // Another user of Harmony in the process takes all patches away, ours included.
        public static void HooksTakenAway()
        {
            string dir;
            var h = Host(out dir, new List<string>());
            Ways.Ran.Clear();
            WayHooks.Throw = WayHooks.True = false;
            try
            {
                h.Gate(Way("Connect"), typeof(WayHooks), "Connect", byUser: true);
                h.Gate(Way("Login"), typeof(WayHooks), "Login", byUser: false);
                h.GateWindow(Way("ShowLogin"));
                h.GateInside(Way("News"), typeof(WayHooks), "Inside");
                Assert.True(Gates.Lost() == null, "all there: " + Gates.Lost());
                var w = new Ways();
                var other = new HarmonyLib.Harmony("a plug-in");

                other.UnpatchAll("a plug-in");
                Assert.True(Gates.Lost() == null, "its own only");
                h.Harmony.Unpatch(Way("Login"), HarmonyLib.HarmonyPatchType.Finalizer, h.Harmony.Id);
                Assert.Equal(typeof(Ways) + ".Login", Gates.Lost(), "one hook of one gate");
                Gates.PutBack();
                Assert.True(Gates.Lost() == null, "put back");

                other.UnpatchAll();
                Assert.True(Gates.Lost() != null, "all of them");
                w.Connect("a");
                Assert.Equal("Connect a", string.Join(",", Ways.Ran), "the client's own code can run now");
                Gates.PutBack();
                Assert.True(Gates.Lost() == null, "all back");
                h.Fail("for the test");
                w.Connect("b");
                w.ShowLogin();
                Assert.True(!w.Login(), "no login");
                Assert.Equal("inside", w.News(), "the client's own call is out again");
                Assert.Equal("Connect a", string.Join(",", Ways.Ran), "and now it cannot");
            }
            finally
            {
                h.Log.Flush();
                Directory.Delete(dir, true);
            }
        }

        public static void AGateThatCannotBePlaced()
        {
            string dir;
            var h = Host(out dir, new List<string>());
            try
            {
                Assert.Throws<Exception>(() => h.Gate(typeof(NoBody).GetMethod("Connect"), typeof(WayHooks), "Connect", byUser: true));
                Assert.True(h.OpenGate != null && h.OpenGate.Contains("NoBody.Connect"), "" + h.OpenGate);
                foreach (var hook in new[] { "NoAnswer", "NotThere" })
                {
                    h.OpenGate = null;
                    Assert.Throws<HookException>(() => h.Gate(Way("Paint"), typeof(WayHooks), hook, byUser: true));
                    Assert.True(h.OpenGate != null, hook);
                }
                h.OpenGate = null;
                Assert.Throws<HookException>(() => h.Gate(Way("Login"), typeof(WayHooks), "Login", byUser: true, refused: "yes"));
                Assert.True(h.OpenGate != null, "an answer of the wrong type");
                h.OpenGate = null;
                Assert.Throws<Exception>(() => h.Gate(null, typeof(WayHooks), "Connect", byUser: true));
                Assert.True(h.OpenGate != null, "a target that was not found");
            }
            finally
            {
                h.Log.Flush();
                Directory.Delete(dir, true);
            }
        }
    }
}
