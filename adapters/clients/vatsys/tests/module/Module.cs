// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// TEST ONLY: --test-module with --test-argument DIR. Reads one command at a time from DIR\cmd.txt (written
// under another name, then renamed), runs it in vatSys's process and writes the answer to DIR\out.txt.
//
//   state                          JSON: what vatSys itself holds about the network
//   ui                             every open window with its controls, one per line
//   click WINDOW CONTROL           press a button or menu item (field name in that window's class)
//   type WINDOW CONTROL TEXT       a field's text          pick WINDOW CONTROL TEXT   a list's choice
//   get EXPR                       the value of an expression      set EXPR = EXPR
//   ui-get EXPR | ui-set ...       the same on the window thread
//   mic FILE | mic off             a WAV file in place of the microphone (voice/test/WavMicrophone.cs), over and over
//   rec DIR | rec off              what is heard, and what the library gave (voice/test/SoundRecorder.cs)
//   crash                          the process ends at once, without any clean-up
//   fail connect | fail library | fail window    from now on the adapter's connect hook throws | its session
//                                  is gone | the next connect window cannot be changed
//   fail now                       the adapter fails, as after any error. The file fail-early.txt: before the client runs
//
// EXPR: TYPE::MEMBER, literals 'text' 12 1.5 true null, then any of .MEMBER .METHOD(EXPR, ...) [N]
// [MEMBER=VALUE] (the first element whose member prints as VALUE). A click never waits for the window it opens.
using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Text;
using System.Threading;
using System.Windows.Forms;
using Openfsd.Adapters;
using Openfsd.Adapters.VoiceClients.Test;

namespace Openfsd.Vatsys.Test
{
    public sealed class Module : ITestModule
    {
        private const BindingFlags All = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static | BindingFlags.Instance | BindingFlags.FlattenHierarchy;
        private AdapterHost host;
        private Assembly client;
        private string dir;

        public void Install(AdapterHost host, string argument)
        {
            this.host = host;
            client = host.Client;
            dir = argument;
            Directory.CreateDirectory(dir);
            File.Delete(Path.Combine(dir, "cmd.txt"));
            if (File.Exists(Path.Combine(dir, "fail-early.txt")))
            {
                File.Delete(Path.Combine(dir, "fail-early.txt"));
                host.Fail("forced by the test, before the client runs");
            }
            var handler = client.GetType("vatsys.Input", true).GetMethod("WasapiInput_DataAvailable", All);
            WavMicrophone.Install(host, handler, Microphone);
            SoundRecorder.Install(host, AppDomain.CurrentDomain.GetAssemblies().Select(a => a.GetType("Openfsd.Adapters.VoiceClients.VoiceEngine")).Single(t => t != null));
            new Thread(Loop) { IsBackground = true, Name = "test commands" }.Start();
        }

        // The main one, once vatSys has started its sound.
        private object Microphone()
        {
            var t = client.GetType("vatsys.AFV", true);
            object voice = t.GetField("instance", All).GetValue(null);
            object mix = voice == null ? null : t.GetField("inputMix", All).GetValue(voice);
            return mix?.GetType().GetProperty("MainInput", All).GetValue(mix, null);
        }

        // What the voice engine hands to vatSys, and the last step before each sound card.
        private Dictionary<string, object> Taps()
        {
            var t = client.GetType("vatsys.AFV", true);
            object voice = t.GetField("instance", All).GetValue(null), engine = t.GetField("Client", All).GetValue(voice);
            object card = ((Array)engine.GetType().GetProperty("Soundcards").GetValue(engine, null)).GetValue(0);
            object outputs = t.GetField("outputDevices", All).GetValue(voice), all = Field(outputs, "masterOutputProvider");
            var taps = new Dictionary<string, object> { { "engine", Field(card, "volumeSampleProvider") }, { "main", Field(outputs, "masterOutputVolumeProvider") } };
            int n = 0;
            foreach (var s in (Array)all.GetType().GetProperty("SlaveProviders").GetValue(all, null))
                taps["other" + n++] = s;
            return taps;
        }

        private static object Field(object of, string name)
        {
            return of.GetType().GetField(name, All).GetValue(of);
        }

        private void Loop()
        {
            string cmd = Path.Combine(dir, "cmd.txt"), tmp = Path.Combine(dir, "out.tmp"), done = Path.Combine(dir, "out.txt");
            CultureInfo.CurrentCulture = CultureInfo.InvariantCulture;
            for (; ; Thread.Sleep(20))
            {
                if (!File.Exists(cmd))
                    continue;
                string line, answer;
                try
                {
                    line = File.ReadAllText(cmd).Trim();
                    File.Delete(cmd);
                }
                catch (IOException)
                {
                    continue; // still being put there
                }
                try
                {
                    answer = Run(line);
                }
                catch (Exception e)
                {
                    while (e is TargetInvocationException && e.InnerException != null)
                        e = e.InnerException;
                    answer = "ERROR " + e.GetType().Name + ": " + e.Message;
                }
                for (int i = 0; ; i++)
                    try
                    {
                        File.WriteAllText(tmp, answer);
                        File.Delete(done);
                        File.Move(tmp, done);
                        break;
                    }
                    catch (IOException) when (i < 50)
                    {
                        Thread.Sleep(20);
                    }
            }
        }

        private string Run(string line)
        {
            int sp = line.IndexOf(' ');
            string verb = sp < 0 ? line : line.Substring(0, sp), rest = sp < 0 ? "" : line.Substring(sp + 1).Trim();
            switch (verb)
            {
                case "state": return Json(State());
                case "ui": return OnUi(Windows);
                case "click": return OnUi(() => Click(rest.Split(new[] { ' ' }, 2)));
                case "type": return OnUi(() => { var p = rest.Split(new[] { ' ' }, 3); Control(p).Text = p.Length > 2 ? p[2] : ""; return "ok"; });
                case "pick": return OnUi(() => Pick(rest.Split(new[] { ' ' }, 3)));
                case "get": return Show(new Expr(this, rest).Whole());
                case "ui-get": return OnUi(() => Show(new Expr(this, rest).Whole()));
                case "set": return new Expr(this, rest).Assign();
                case "ui-set": return OnUi(() => new Expr(this, rest).Assign());
                case "fail": return Fail(rest);
                case "assemblies": return string.Join("\n", AppDomain.CurrentDomain.GetAssemblies().Where(x => !x.IsDynamic && System.Text.RegularExpressions.Regex.IsMatch(x.GetName().Name, rest)).Select(x => x.GetName().Name + " " + x.GetName().Version + " " + x.Location));
                case "shared": return Shared();
                case "hold": return OnUi(() => Hold(rest));
                case "mic": return rest == "off" ? WavMicrophone.Stop() : WavMicrophone.Play(rest);
                case "rec": return rest == "off" ? SoundRecorder.Stop() : SoundRecorder.Start(rest, Taps());
                case "crash": System.Diagnostics.Process.GetCurrentProcess().Kill(); return "";
            }
            throw new ArgumentException("unknown command " + verb);
        }

        // "Hold" in the menu of a point of the route: hold CALLSIGN POINT
        private string Hold(string what)
        {
            string[] w = what.Split(' ');
            object fdr = new Expr(this, "vatsys.FDP2::GetFDRs[Callsign=" + w[0] + "]").Whole();
            var points = ((IEnumerable)fdr.GetType().GetProperty("ParsedRoute", All).GetValue(fdr, null)).Cast<object>();
            object at = points.First(p => { object x = p.GetType().GetField("Intersection", All)?.GetValue(p); return x != null && Equals(x.GetType().GetProperty("Name", All)?.GetValue(x, null) ?? x.GetType().GetField("Name", All)?.GetValue(x), w[1]); });
            var a = new[] { fdr, at, TimeSpan.FromMinutes(10), null };
            return fdr.GetType().DeclaringType.GetMethod("Hold", All).Invoke(null, a).ToString();
        }

        // Methods that somebody else hooks as well, with everybody's hooks in the order in which they run.
        private static string Shared()
        {
            var lines = new List<string>();
            foreach (var m in HarmonyLib.Harmony.GetAllPatchedMethods())
            {
                var i = HarmonyLib.Harmony.GetPatchInfo(m);
                if (i.Owners.Count < 2)
                    continue;
                Func<IEnumerable<HarmonyLib.Patch>, string> order = l => string.Join(", ", l.OrderByDescending(x => x.priority).ThenBy(x => x.index).Select(x => x.owner));
                lines.Add(m.DeclaringType + "::" + m.Name + " prefixes " + order(i.Prefixes) + " postfixes " + order(i.Postfixes) + " transpilers " + order(i.Transpilers));
            }
            return string.Join("\n", lines);
        }

        // Forced errors: vatSys must then refuse to connect and never use a way of its own.
        private string Fail(string what)
        {
            if (what == "library")
            {
                host.Session.Dispose();
                return "ok";
            }
            if (what == "window")
            {
                AppDomain.CurrentDomain.GetAssemblies().First(a => a.GetName().Name == "Openfsd.Adapter.vatsys").GetType("Openfsd.Vatsys.Ui", true)
                    .GetField("account", All).SetValue(null, new[] { "vatsys.ConnectWindow::forced" });
                return "ok";
            }
            if (what == "now")
            {
                host.Fail("forced by the test");
                return "ok";
            }
            var f = AppDomain.CurrentDomain.GetAssemblies().First(a => a.GetName().Name == "Openfsd.Adapter.vatsys").GetType("Openfsd.Vatsys.Fsd", true)
                .GetField("create", All);
            var p = System.Linq.Expressions.Expression.Parameter(f.FieldType.GetGenericArguments()[0]);
            var bad = System.Linq.Expressions.Expression.New(typeof(InvalidOperationException).GetConstructor(new[] { typeof(string) }), System.Linq.Expressions.Expression.Constant("forced by the test"));
            f.SetValue(null, System.Linq.Expressions.Expression.Lambda(f.FieldType, System.Linq.Expressions.Expression.Throw(bad, f.FieldType.GetGenericArguments()[1]), p).Compile());
            return "ok";
        }

        // ---- windows ----

        private static Form[] Forms()
        {
            for (int i = 0; ; i++)
                try { return Application.OpenForms.Cast<Form>().ToArray(); }
                catch (InvalidOperationException) when (i < 20) { Thread.Sleep(5); }
        }

        private static string OnUi(Func<string> f)
        {
            var w = Forms().FirstOrDefault(x => x.IsHandleCreated && x.GetType().Name == "MainForm") ?? Forms().First(x => x.IsHandleCreated);
            string answer = null;
            Exception bad = null;
            var done = new ManualResetEvent(false);
            w.BeginInvoke((MethodInvoker)(() =>
            {
                try { answer = f(); }
                catch (Exception e) { bad = e; }
                done.Set();
            }));
            if (!done.WaitOne(15000))
                return "BUSY: the window thread did not answer in 15 s";
            if (bad != null)
                throw new TargetInvocationException(bad);
            return answer;
        }

        private static string Windows()
        {
            var b = new StringBuilder();
            foreach (var f in Forms())
            {
                b.AppendLine("== " + f.GetType().Name + " \"" + f.Text + "\" visible=" + f.Visible + " bounds=" + f.Bounds + " modal=" + f.Modal);
                List(f, f, b, 1);
            }
            return b.ToString();
        }

        private static void List(Form f, Control parent, StringBuilder b, int depth)
        {
            foreach (Control c in parent.Controls)
            {
                string name = f.GetType().GetFields(All).Where(x => typeof(Control).IsAssignableFrom(x.FieldType) && ReferenceEquals(x.GetValue(f), c)).Select(x => x.Name).FirstOrDefault() ?? c.Name;
                b.AppendLine(new string(' ', depth * 2) + name + " " + c.GetType().Name + " \"" + c.Text + "\" visible=" + c.Visible + " enabled=" + c.Enabled + " tab=" + c.TabIndex + (c.TabStop ? "" : "-") + " " + c.Bounds + (c.Focused ? " FOCUS" : ""));
                List(f, c, b, depth + 1);
            }
        }

        private static Form Window(string type)
        {
            return Forms().LastOrDefault(f => f.GetType().Name == type && !f.IsDisposed) ?? throw new ArgumentException("no window " + type + "; open: " + string.Join(" ", Forms().Select(f => f.GetType().Name)));
        }

        private static object Part(string[] p)
        {
            var w = Window(p[0]);
            var field = w.GetType().GetField(p[1], All);
            return field != null ? field.GetValue(w) : w.Controls.Find(p[1], true).FirstOrDefault() ?? throw new ArgumentException("no " + p[1] + " in " + p[0]);
        }

        private static Control Control(string[] p)
        {
            var c = (Control)Part(p);
            if (!c.Visible || !c.Enabled)
                throw new InvalidOperationException(p[1] + " cannot be used now: visible=" + c.Visible + " enabled=" + c.Enabled);
            return c;
        }

        private static string Click(string[] p)
        {
            var o = Part(p);
            if (o is ToolStripItem m)
            {
                if (!m.Enabled)
                    throw new InvalidOperationException(p[1] + " is disabled");
                Window(p[0]).BeginInvoke((MethodInvoker)m.PerformClick);
                return "ok";
            }
            var c = Control(p);
            c.BeginInvoke((MethodInvoker)(() =>
            {
                if (c is IButtonControl b)
                    b.PerformClick();
                else if (c is CheckBox k)
                    k.Checked = !k.Checked;
                else
                    typeof(Control).GetMethod("OnClick", All).Invoke(c, new object[] { EventArgs.Empty });
            }));
            return "ok";
        }

        private static string Pick(string[] p)
        {
            var c = Control(p);
            var items = ((IEnumerable)c.GetType().GetProperty("Items").GetValue(c, null)).Cast<object>().Select(x => x.ToString()).ToList();
            int i = items.IndexOf(p[2]);
            if (i < 0)
                throw new ArgumentException(p[1] + " has no \"" + p[2] + "\" but " + string.Join(" | ", items));
            c.GetType().GetProperty("SelectedIndex").SetValue(c, i, null);
            return "ok";
        }

        // ---- what the client holds ----

        private object Eval(string text)
        {
            return new Expr(this, text).Whole();
        }

        private object[] Items(string text)
        {
            for (int i = 0; ; i++)
                try { return ((Eval(text) as IEnumerable) ?? new object[0]).Cast<object>().ToArray(); }
                catch (InvalidOperationException) when (i < 20) { Thread.Sleep(5); }
        }

        private Dictionary<string, object> Pull(object o, params string[] names)
        {
            var d = new Dictionary<string, object>();
            foreach (string n in names)
            {
                var kv = n.Split('=');
                object v = o;
                foreach (string part in kv[1].Split('.'))
                    v = v == null ? null : Member(v, part);
                d[kv[0]] = v is Enum ? v.ToString() : v;
            }
            return d;
        }

        private Dictionary<string, object> State()
        {
            var now = DateTime.UtcNow;
            var s = new Dictionary<string, object>
            {
                ["connected"] = Eval("vatsys.Network::IsConnected"),
                ["valid"] = Eval("vatsys.Network::IsValidATC"),
                ["callsign"] = Eval("vatsys.Network::Callsign"),
                ["realname"] = Eval("vatsys.Network::RealName"),
                ["tx"] = Items("vatsys.Network::TransmittingFrequencies"),
                ["rx"] = Items("vatsys.Network::ReceivingFrequencies"),
                ["pilots"] = Items("vatsys.Network::GetOnlinePilots").Select(p =>
                {
                    var d = Pull(p, "cs=Callsign", "lat=Position.Latitude", "lon=Position.Longitude", "alt=TrueAltitude", "palt=PressureAltitude", "gs=GroundSpeed", "hdg=Heading", "code=TransponderCode", "modec=TransponderModeC", "ident=TransponderIdent", "name=RealName", "type=AircraftType");
                    d["age"] = Math.Round((now - (DateTime)Member(p, "LastUpdate")).TotalSeconds, 1);
                    return d;
                }).ToArray(),
                ["atcs"] = Items("vatsys.Network::GetOnlineATCs").Select(a => Pull(a, "cs=Callsign", "name=RealName", "freqs=Frequencies", "facility=Facility", "rating=Rating", "valid=ValidATC", "real=IsRealATC", "atis=ATIS", "lat=Position.Latitude", "lon=Position.Longitude", "break=RequestingBreak", "est=Estimates")).ToArray(),
                ["tracks"] = Items("vatsys.RDP::RadarTracks").Select(t =>
                {
                    var d = Pull(t, "cs=ActualAircraft.Callsign", "lat=LatLong.Latitude", "lon=LatLong.Longitude", "alt=CorrectedAltitude", "gs=GroundSpeed", "hdg=Heading", "coasting=Coasting", "cancelled=Cancelled", "ground=OnGround", "types=RadarTypes", "fdr=CoupledFDR.Callsign");
                    d["age"] = Math.Round((now - (DateTime)Member(t, "Timestamp")).TotalSeconds, 1);
                    return d;
                }).ToArray(),
                ["fdrs"] = Items("vatsys.FDP2::GetFDRs").Select(f => Pull(f, "cs=Callsign", "state=State", "rules=FlightRules", "dep=DepAirport", "des=DesAirport", "alt=AltAirport", "route=Route", "remarks=Remarks", "type=AircraftType", "equip=AircraftEquip",
                    "rfl=RFL", "cfl=CFLString", "code=AssignedSSRCode", "label=LabelOpData", "global=GlobalOpData", "sector=ControllingSector.Name", "tracking=ControllerTracking.Callsign", "handoff=HandoffSector.Name", "offeredto=HandoffController.Callsign",
                    "mine=IsTrackedByMe", "tracked=IsTracked", "ishandoff=IsHandoff", "permission=HavePermission", "tas=TAS")).ToArray(),
                ["pm"] = Messages("vatsys.Network::Instance.PrivateMessages"),
                ["atc"] = Messages("vatsys.Network::Instance.ATCMessages"),
                ["system"] = Messages("vatsys.Network::Instance.SystemMessages"),
                ["radio"] = Messages("vatsys.Network::Instance.RadioMessages"),
                ["errors"] = Items("vatsys.Errors::Current").Select(e => ((Exception)e).Source + ": " + ((Exception)e).Message + (((Exception)e).InnerException == null ? "" : " / " + ((Exception)e).InnerException.Message)).ToArray(),
                ["windows"] = Forms().Where(f => f.Visible).Select(f => f.GetType().Name + "|" + f.Text).ToArray(),
            };
            return s;
        }

        private object[] Messages(string list)
        {
            return Items(list).Select(m => (Member(m, "Sent").Equals(true) ? "to " : "from ") + Member(m, "Address") + ": " + Member(m, "Message")).ToArray();
        }

        private static string Json(object v)
        {
            switch (v)
            {
                case null: return "null";
                case bool b: return b ? "true" : "false";
                case string s:
                    var q = new StringBuilder("\"");
                    foreach (char c in s)
                        q.Append(c == '"' || c == '\\' ? "\\" + c : c < 32 || c > 126 ? "\\u" + ((int)c).ToString("x4") : c.ToString());
                    return q.Append('"').ToString();
                case double d: return double.IsNaN(d) || double.IsInfinity(d) ? "null" : d.ToString("R", CultureInfo.InvariantCulture);
                case IDictionary<string, object> m: return "{" + string.Join(",", m.Select(kv => Json(kv.Key) + ":" + Json(kv.Value))) + "}";
                case IEnumerable l: return "[" + string.Join(",", l.Cast<object>().Select(Json)) + "]";
                case IConvertible n when !(v is Enum) && !(v is char) && !(v is DateTime): return n.ToString(CultureInfo.InvariantCulture);
            }
            return Json(v.ToString());
        }

        private static string Show(object v)
        {
            if (v is IEnumerable l && !(v is string))
                return "[" + string.Join(", ", l.Cast<object>().Select(Show)) + "]";
            return v == null ? "null" : Convert.ToString(v, CultureInfo.InvariantCulture);
        }

        // ---- expressions ----

        private static object Member(object o, string name)
        {
            return Member(o.GetType(), o, name);
        }

        private static object Member(Type t, object o, string name)
        {
            for (var x = t; x != null; x = x.BaseType)
            {
                var p = x.GetProperty(name, All | BindingFlags.DeclaredOnly);
                if (p != null)
                    return p.GetValue(o, null);
                var f = x.GetField(name, All | BindingFlags.DeclaredOnly);
                if (f != null)
                    return f.GetValue(o);
            }
            throw new MissingMemberException(t.FullName, name);
        }

        private sealed class Expr
        {
            private readonly Module m;
            private readonly string s;
            private int i;

            public Expr(Module m, string s)
            {
                this.m = m;
                this.s = s;
            }

            public object Whole()
            {
                object v = Next(out _, out _);
                Space();
                if (i != s.Length)
                    throw new FormatException("left over: " + s.Substring(i));
                return v;
            }

            public string Assign()
            {
                Next(out object owner, out MemberInfo member);
                Space();
                if (member == null || i >= s.Length || s[i++] != '=')
                    throw new FormatException("set EXPR = EXPR");
                object v = Next(out _, out _);
                if (member is PropertyInfo p)
                    p.SetValue(owner, To(v, p.PropertyType), null);
                else
                    ((FieldInfo)member).SetValue(owner, To(v, ((FieldInfo)member).FieldType));
                return "ok";
            }

            private void Space()
            {
                while (i < s.Length && s[i] == ' ')
                    i++;
            }

            private string While(Func<char, bool> f)
            {
                int a = i;
                while (i < s.Length && f(s[i]))
                    i++;
                return s.Substring(a, i - a);
            }

            private static bool Id(char c)
            {
                return char.IsLetterOrDigit(c) || c == '_';
            }

            private object Next(out object owner, out MemberInfo member)
            {
                owner = null;
                member = null;
                Space();
                object v;
                if (i < s.Length && s[i] == '\'')
                {
                    i++;
                    v = While(c => c != '\'');
                    i++;
                }
                else
                {
                    string word = While(c => Id(c) || c == '.' || c == '-' || c == '+' || c == '`');
                    if (i + 1 < s.Length && s[i] == ':' && s[i + 1] == ':')
                    {
                        i += 2;
                        var t = m.client.GetType(word) ?? AppDomain.CurrentDomain.GetAssemblies().Select(a => a.GetType(word)).FirstOrDefault(x => x != null) ?? throw new TypeLoadException("no type " + word);
                        v = Step(t, null, out owner, out member);
                    }
                    else if (word == "true" || word == "false")
                        v = word == "true";
                    else if (word == "null")
                        v = null;
                    else if (int.TryParse(word, NumberStyles.Integer, CultureInfo.InvariantCulture, out int n))
                        v = n;
                    else
                        v = double.Parse(word, CultureInfo.InvariantCulture);
                }
                while (i < s.Length && (s[i] == '.' || s[i] == '['))
                {
                    if (v == null)
                        throw new NullReferenceException("null before " + s.Substring(i));
                    if (s[i++] == '.')
                    {
                        v = Step(v.GetType(), v, out owner, out member);
                        continue;
                    }
                    string key = While(c => c != ']');
                    i++;
                    int eq = key.IndexOf('=');
                    var list = ((IEnumerable)v).Cast<object>().ToArray();
                    v = eq < 0 ? list[int.Parse(key)] : list.FirstOrDefault(x => Show(Member(x, key.Substring(0, eq))) == key.Substring(eq + 1)) ?? throw new KeyNotFoundException("no element with " + key);
                }
                return v;
            }

            private object Step(Type t, object o, out object owner, out MemberInfo member)
            {
                string name = While(Id);
                owner = o;
                member = null;
                if (i < s.Length && s[i] == '(')
                {
                    i++;
                    var args = new List<object>();
                    for (; ; )
                    {
                        Space();
                        if (s[i] == ')')
                            break;
                        args.Add(Next(out _, out _));
                        Space();
                        if (s[i] == ',')
                            i++;
                    }
                    i++;
                    if (name == "new")
                        return Activator.CreateInstance(t, All, null, args.ToArray(), null);
                    for (var x = t; x != null; x = x.BaseType)
                        foreach (var c in x.GetMethods(All | BindingFlags.DeclaredOnly).Where(c => c.Name == name && c.GetParameters().Length >= args.Count).OrderBy(c => c.GetParameters().Length))
                        {
                            var ps = c.GetParameters();
                            if (ps.Skip(args.Count).Any(p => !p.IsOptional))
                                continue;
                            object[] real;
                            try { real = ps.Select((p, k) => k < args.Count ? To(args[k], p.ParameterType) : p.DefaultValue).ToArray(); }
                            catch (InvalidCastException) { continue; }
                            return c.Invoke(o, real);
                        }
                    throw new MissingMethodException(t.FullName, name + " with " + args.Count + " arguments");
                }
                for (var x = t; x != null && member == null; x = x.BaseType)
                    member = (MemberInfo)x.GetProperty(name, All | BindingFlags.DeclaredOnly) ?? x.GetField(name, All | BindingFlags.DeclaredOnly);
                return Member(t, o, name);
            }

            private static object To(object v, Type t)
            {
                if (v == null)
                    return t.IsValueType && Nullable.GetUnderlyingType(t) == null ? throw new InvalidCastException() : (object)null;
                if (t.IsInstanceOfType(v))
                    return v;
                t = Nullable.GetUnderlyingType(t) ?? t;
                try
                {
                    if (t.IsEnum)
                        return v is string e ? Enum.Parse(t, e) : Enum.ToObject(t, v);
                    if (v is IConvertible && typeof(IConvertible).IsAssignableFrom(t))
                        return Convert.ChangeType(v, t, CultureInfo.InvariantCulture);
                }
                catch (Exception e) when (e is FormatException || e is ArgumentException || e is OverflowException)
                {
                }
                throw new InvalidCastException(v.GetType() + " to " + t);
            }
        }
    }
}
