// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// check VATSYS_BIN STANDIN_DLL GLUE_DIR: does the glue fit this vatSys? Reads metadata only; runs none of
// the client's code. For a new version of vatSys this is the first thing to run.
//   1. every "Type::Member" string in the glue names exactly one member of the client
//   2. every exchanged call (Swap.Call, Swap.Gate) and text (Swap.Text) is in the client
//   3. every setting in the copy list exists, and none of the forbidden ones is in it
//   4. the stand-in's public surface is the real network library's
//   5. every PDU class the client creates is known to Outgoing.cs, every one it takes to Incoming.cs
//   6. what Voice.cs relies on: the reason that is not shown, the recording's encoder, who opens a microphone
// The voice engine's own hooks: adapters/managed/voice/check.sh.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using Mono.Cecil;
using Mono.Cecil.Cil;

int bad = 0, good = 0;
void Check(bool ok, string what) { if (ok) good++; else { bad++; Console.WriteLine("FAIL  " + what); } }

string bin = args[0];
var exe = ModuleDefinition.ReadModule(Path.Combine(bin, "vatSys.exe"));
var net = ModuleDefinition.ReadModule(Path.Combine(bin, "RossCarlson.Vatsim.Network.dll"));
var standin = ModuleDefinition.ReadModule(args[1]);
var voice = ModuleDefinition.ReadModule(Path.Combine(bin, "GeoVR.Connection.dll"));
var recorder = ModuleDefinition.ReadModule(Path.Combine(bin, "GeoVR.Connection.BotHelper2.dll"));
var sources = Directory.GetFiles(args[2], "*.cs").ToDictionary(f => Path.GetFileName(f), File.ReadAllText);

IEnumerable<TypeDefinition> Types(ModuleDefinition m) => m.GetTypes();
TypeDefinition TypeOf(string name) => Types(name.StartsWith("RossCarlson.") ? net : name == "GeoVR.Connection.BotHelper2" ? recorder : name.StartsWith("GeoVR.Connection.") ? voice : exe)
    .FirstOrDefault(t => t.FullName == name);
string Sig(MethodReference m) => m.Name + "(" + string.Join(",", m.Parameters.Select(p => p.ParameterType.FullName)) + ")";

foreach (var (file, text) in sources)
    foreach (Match m in Regex.Matches(text, "\"([A-Za-z][A-Za-z0-9_.`/]*)::([^\"]+)\""))
    {
        string type = m.Groups[1].Value, member = m.Groups[2].Value;
        var t = TypeOf(type);
        int n = t == null ? 0 : member.Contains('(') ? t.Methods.Count(x => Sig(x) == member) : t.Fields.Count(x => x.Name == member);
        Check(n == 1, file + ": " + m.Value + " found " + n);
    }

var bodies = Types(exe).SelectMany(t => t.Methods).Where(m => m.HasBody).ToList();
foreach (var (file, text) in sources)
{
    foreach (Match m in Regex.Matches(text, "Swap\\.(?:Call|Gate)\\((?:[^;]*?), \"([A-Za-z.]+)\", \"([A-Za-z_]+)\", typeof", RegexOptions.Singleline))
        Check(bodies.Any(b => b.Body.Instructions.Any(i => i.Operand is MethodReference r && r.Name == m.Groups[2].Value && r.DeclaringType.FullName == m.Groups[1].Value)),
            file + ": no call of " + m.Groups[1].Value + "." + m.Groups[2].Value);
    foreach (Match m in Regex.Matches(text, "const string LeaveNetwork = \"([^\"]+)\""))
        Check(bodies.Any(b => b.Body.Instructions.Any(i => i.OpCode == OpCodes.Ldstr && (string)i.Operand == m.Groups[1].Value)), file + ": no text " + m.Groups[1].Value);
}

var settings = TypeOf("vatsys.Properties.Settings").Properties.Select(p => p.Name).ToHashSet();
var copied = Regex.Matches(Regex.Match(sources["Settings.cs"], "Copied =\\s*\\{(.*?)\\};", RegexOptions.Singleline).Groups[1].Value, "\"([A-Za-z0-9]+)\"").Select(m => m.Groups[1].Value).ToList();
Check(copied.Count > 30, "the copy list was not read");
foreach (string s in copied)
    Check(settings.Contains(s), "Settings.cs: no setting " + s);
string[] never = { "Callsign", "RealName", "VATSIMID", "Password", "Server", "ControllerInfo", "Rating", "Facility", "Range", "Position", "NavigraphRefreshToken", "NavigraphUpdateURLs",
    "UpdateApp", "UpdateAppURL", "UpdateProf", "UpdateProfURL", "UpgradeRequired" };
foreach (string s in never)
    Check(!copied.Contains(s), "Settings.cs copies " + s);
foreach (string s in settings.Where(s => s != "Default" && !copied.Contains(s) && !never.Contains(s)))
    Check(false, "the client has a setting nobody decided on: " + s);

Check(standin.Assembly.Name.Name == net.Assembly.Name.Name && standin.Assembly.Name.Version == net.Assembly.Name.Version,
    "the stand-in is " + standin.Assembly.Name + ", the client's " + net.Assembly.Name);
foreach (var t in Types(standin).Where(t => t.IsPublic))
{
    var real = TypeOf(t.FullName);
    Check(real != null && real.IsPublic, "stand-in type " + t.FullName + " is not in the client");
    if (real == null)
        continue;
    Check(t.BaseType?.FullName == real.BaseType?.FullName, t.FullName + ": base " + t.BaseType?.FullName + ", the client's " + real.BaseType?.FullName);
    foreach (var m in t.Methods.Where(m => m.IsPublic && !(m.IsConstructor && m.Parameters.Count == 0)))
        Check(real.Methods.Any(r => r.IsPublic && Sig(r) == Sig(m) && r.ReturnType.FullName == m.ReturnType.FullName), t.FullName + "::" + Sig(m) + " is not in the client");
    if (t.IsEnum && t.Fields.Count > 2)
        foreach (var f in real.Fields.Where(f => f.HasConstant))
            Check(t.Fields.Any(x => x.Name == f.Name && Convert.ToInt64(x.Constant) == Convert.ToInt64(f.Constant)), t.FullName + "." + f.Name + " differs");
}

string outgoing = sources["Outgoing.cs"], incoming = sources["Incoming.cs"];
var mine = Types(exe).Where(t => t.FullName.StartsWith("vatsys.Network") || t.FullName.StartsWith("vatsys.AtisConnection") || t.FullName.StartsWith("vatsys.Audio") || true).ToList();
var created = mine.SelectMany(t => t.Methods).Where(m => m.HasBody).SelectMany(m => m.Body.Instructions)
    .Where(i => i.OpCode == OpCodes.Newobj && ((MethodReference)i.Operand).DeclaringType.FullName.StartsWith("RossCarlson.Vatsim.Network.PDU.")).Select(i => ((MethodReference)i.Operand).DeclaringType.Name).Distinct().OrderBy(x => x).ToList();
Console.WriteLine("the client creates: " + string.Join(" ", created));
foreach (string s in created.Where(x => x != "PDUPlaneInfoResponse")) // that one is for a tower view on this PC, never the network
    Check(Regex.IsMatch(outgoing, "case " + s + "\\b"), "Outgoing.cs does not know " + s);
var taken = mine.SelectMany(t => t.Methods).Where(m => m.HasBody).SelectMany(m => m.Body.Instructions)
    .Where(i => i.Operand is MethodReference r && r.Name.StartsWith("add_") && r.DeclaringType.FullName == "RossCarlson.Vatsim.Network.FSDSession").Select(i => ((MethodReference)i.Operand).Name.Substring(4)).Distinct().OrderBy(x => x).ToList();
Console.WriteLine("the client takes: " + string.Join(" ", taken));
var events = TypeOf("RossCarlson.Vatsim.Network.FSDSession").Events.ToDictionary(e => e.Name, e => ((e.EventType as GenericInstanceType)?.GenericArguments[0] as GenericInstanceType)?.GenericArguments[0].Name);
var given = Regex.Matches(Regex.Match(incoming, "Types =\\s*\\{(.*?)\\};", RegexOptions.Singleline).Groups[1].Value, "typeof\\((\\w+)\\)").Select(m => m.Groups[1].Value).ToHashSet();
foreach (string s in given)
    Check(taken.Any(e => events[e] == s), "Incoming.cs gives " + s + ", which the client does not take");
Console.WriteLine("taken but never given: " + string.Join(" ", taken.Where(e => events[e] == null || !given.Contains(events[e]))));

string reason = Regex.Match(sources["Voice.cs"], "const string Silently = \"([^\"]+)\"").Groups[1].Value;
Check(reason != "" && Types(exe).Single(t => t.FullName == "vatsys.AFV").Methods.Single(m => m.Name == "Client_Disconnected").Body.Instructions.Any(i => i.Operand as string == reason),
    "a disconnect with the reason \"" + reason + "\" would be shown");
var encode = TypeOf("GeoVR.Connection.BotHelper2").Methods.Single(m => m.Name == "AddBotRequest").Body.Instructions;
Check(encode.Count(i => i.Operand is int x && x == 8192) == 1 && encode.Single(i => i.Operand is int x && x == 8192).Next.Operand is MethodReference set && set.Name == "set_Bitrate", "the recording's rate is set in one place");
Check(TypeOf("GeoVR.Connection.BotHelper2").Methods.SelectMany(m => m.HasBody ? m.Body.Instructions.ToArray() : new Instruction[0]).Count(i => i.Operand is MethodReference r && r.Name == "Encode") == 2 &&
    encode.Where(i => i.Operand is MethodReference r && r.Name == "Encode").All(i => i.Previous.OpCode == OpCodes.Conv_I4 && i.Previous.Previous.OpCode == OpCodes.Ldlen && i.Previous.Previous.Previous.Operand is FieldReference f && f.Name == "encodedBuffer"),
    "the encoder's limit is the buffer's length");
Check(!TypeOf("GeoVR.Connection.BotHelper2").Fields.Single(f => f.Name == "encodedBuffer").IsInitOnly, "the buffer can be exchanged");
var opens = bodies.Where(b => b.Body.Instructions.Any(i => i.Operand is MethodReference r && r.Name == "Start" && r.DeclaringType.FullName == "vatsys.Input")).Select(b => b.DeclaringType.FullName + "::" + Sig(b)).ToList();
foreach (string s in opens)
    Check(sources["Voice.cs"].Contains("\"" + s + "\""), "opens a microphone, and Voice.cs does not know it: " + s);
Check(opens.Count > 0, "nobody opens a microphone");

Console.WriteLine(bad == 0 ? "ok: " + good + " checks" : bad + " of " + (good + bad) + " checks failed");
return bad == 0 ? 0 : 1;
