// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// check CLIENT_DIR STANDIN_DIR VOICE_DIR: do the hooks in the voice engine fit this client's? Reads metadata
// only; runs none of its code. For a new version of vPilot or vatSys, beside the client's own check.
//   1. every "Type::Member" string in voice/*.cs names exactly one member
//   2. the stand-ins' public surface is the real one, and the fields the hooks name are there
//   3. what the hooks rely on inside the methods they are in
//   4. the encoders' settings
//   5. every way out is behind a gate: who makes a socket, and who asks the server without CheckExpiry
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using Mono.Cecil;
using Mono.Cecil.Cil;

int bad = 0, good = 0;
void Check(bool ok, string what) { if (ok) good++; else { bad++; Console.WriteLine("FAIL  " + what); } }

string[] names = { "GeoVR.Shared", "GeoVR.Connection", "GeoVR.Client" };
var real = names.ToDictionary(n => n, n => ModuleDefinition.ReadModule(Path.Combine(args[0], n + ".dll")));
TypeDefinition TypeOf(string name) => real[names.First(n => name.StartsWith(n + "."))].GetTypes().FirstOrDefault(t => t.FullName == name);
string Sig(MethodReference m) => m.Name + "(" + string.Join(",", m.Parameters.Select(p => p.ParameterType.FullName)) + ")";
MethodDefinition Method(string type, string sig) => TypeOf(type).Methods.Single(m => Sig(m) == sig);

string text = string.Concat(Directory.GetFiles(args[2], "*.cs").Select(File.ReadAllText));
const string capture = "WasapiCapture_DataAvailable(System.Object,NAudio.Wave.WaveInEventArgs)"; // vPilot's test module
var specs = Regex.Matches(text, "\"(GeoVR[A-Za-z0-9_.]*)::([^\"]+)\"").ToList();
Check(specs.Count > 20, "the members' names were not read");
foreach (var m in specs)
{
    string type = m.Groups[1].Value, member = m.Groups[2].Value;
    var t = TypeOf(type);
    int n = t == null ? 0 : member.Contains('(') ? t.Methods.Count(x => Sig(x) == member) : t.Fields.Count(x => x.Name == member);
    Check(n == 1, m.Value + " found " + n);
}
foreach (Match m in Regex.Matches(text, "\\(Field\\(\"(\\w+)\"\\)")) // VoiceBridge.cs
    Check(TypeOf("GeoVR.Connection.ClientConnection").Fields.Any(f => f.Name == m.Groups[1].Value && !f.IsStatic), "ClientConnection has no field " + m.Groups[1].Value);

foreach (string n in names)
    using (var standin = ModuleDefinition.ReadModule(Path.Combine(args[1], n + ".dll")))
    {
        Check(real[n].Assembly.Name.Version >= standin.Assembly.Name.Version, "the stand-in is " + standin.Assembly.Name + ", the client's " + real[n].Assembly.Name);
        foreach (var t in standin.GetTypes().Where(t => t.IsPublic))
        {
            var r = TypeOf(t.FullName);
            Check(r != null && r.IsPublic && r.IsInterface == t.IsInterface, "stand-in type " + t.FullName + " is not in the client");
            if (r == null)
                continue;
            Check(t.BaseType?.FullName == r.BaseType?.FullName, t.FullName + ": base " + t.BaseType?.FullName + ", the client's " + r.BaseType?.FullName);
            foreach (var i in t.Interfaces)
                Check(r.Interfaces.Any(x => x.InterfaceType.FullName == i.InterfaceType.FullName), t.FullName + " is no " + i.InterfaceType.Name);
            foreach (var m in t.Methods.Where(m => !m.IsAssembly && !m.IsPrivate && !(m.IsConstructor && m.Parameters.Count == 0)))
                Check(r.Methods.Any(x => x.IsPublic == m.IsPublic && x.IsStatic == m.IsStatic && Sig(x) == Sig(m) && x.ReturnType.FullName == m.ReturnType.FullName), t.FullName + "::" + Sig(m) + " is not in the client");
            foreach (var m in t.Methods.Where(m => m.IsConstructor && m.IsPublic && m.Parameters.Count == 0 && !t.IsAbstract && t.Name.EndsWith("Dto")))
                Check(r.Methods.Any(x => x.IsConstructor && x.IsPublic && x.Parameters.Count == 0), t.FullName + " cannot be made");
        }
    }

IEnumerable<MethodDefinition> With(MethodDefinition m) // and the bodies the compiler has moved into classes of their own
{
    var a = m.CustomAttributes.FirstOrDefault(x => x.AttributeType.Name == "AsyncStateMachineAttribute");
    return a == null ? new[] { m } : new[] { m }.Concat(((TypeReference)a.ConstructorArguments[0].Value).Resolve().Methods);
}
IEnumerable<Instruction> Body(MethodDefinition m) => With(m).Where(x => x.HasBody).SelectMany(x => x.Body.Instructions);
int Count(MethodDefinition m, Func<Instruction, bool> f) => Body(m).Count(f);
bool Uses(Instruction i, string type, string name) => i.Operand is MethodReference r && r.DeclaringType.Name == type && r.Name == name;
bool Reads(Instruction i, string field) => i.Operand is FieldReference f && f.Name == field;

const string callsign = "GeoVR.Client.CallsignSampleProvider", receiver = "GeoVR.Client.ReceiverSampleProvider";
var read = Method(receiver, "Read(System.Single[],System.Int32,System.Int32)");
Check(Count(read, i => i.OpCode == OpCodes.Newobj && Uses(i, "TransceiverReceivingCallsignsChangedEventArgs", ".ctor")) == 1, "Read makes the event in one place");
Check(TypeOf(receiver).Fields.Single(f => f.Name == "lastNumberOfInUseInputs").FieldType.FullName == "System.Int32", "the number of voices is an int");
var decode = Method(callsign, "DecodeOpus(System.Byte[])");
Check(Count(decode, i => Reads(i, "decoderByteBuffer")) > 0 && Count(decode, i => Reads(i, "audioInput")) == 0, "DecodeOpus only fills the buffer");
Check(TypeOf(callsign).Fields.Single(f => f.Name == "decoderByteBuffer").FieldType.FullName == "System.Byte[]", "the buffer is bytes");
Check(TypeOf(callsign).Methods.Where(m => m.HasBody).Count(m => m.Body.Instructions.Any(i => i.Operand is MethodReference r && r.Name == "Decode")) == 1, "Opus is decoded in one place");
foreach (string s in new[] { "get_BufferedBytes", "ClearBuffer" })
    Check(TypeOf(callsign).Methods.Where(m => m.HasBody).Any(m => m.Body.Instructions.Any(i => i.Operand is MethodReference r && r.Name == s && r.DeclaringType.FullName == TypeOf(callsign).Fields.Single(f => f.Name == "audioInput").FieldType.FullName)), "the waiting samples have " + s);

var c = TypeOf("GeoVR.Connection.ClientConnection");
var top = real["GeoVR.Connection"].Types.SelectMany(t => t.Methods).Where(m => m.HasBody).ToList();
var gates = Regex.Matches(text, "Gate\\(\"([^:\"]+)::([^\"]+)\"").Select(m => m.Groups[1].Value + "::" + m.Groups[2].Value).ToHashSet();
bool Gated(MethodDefinition m) => gates.Contains(m.DeclaringType.FullName + "::" + Sig(m));
foreach (var m in top.Where(m => Body(m).Any(i => i.OpCode == OpCodes.Newobj && Uses(i, "UdpClient", ".ctor"))))
    Check(Gated(m), "a socket without a gate: " + m.FullName);
const string open = "ApiServerConnectionPublic"; // asks without an account; no client uses it
foreach (string f in Directory.GetFiles(args[0], "*.exe"))
    using (var p = ModuleDefinition.ReadModule(f))
        Check(!p.GetTypeReferences().Any(t => t.Name == open), Path.GetFileName(f) + " uses " + open);
foreach (var m in top.Where(m => m.DeclaringType.Name != open && Body(m).Any(i => i.OpCode == OpCodes.Newobj && Uses(i, "RestClient", ".ctor"))))
    Check(Gated(m) || Body(m).Any(i => Uses(i, "ApiServerConnection", "CheckExpiry")), "a request without a gate: " + m.FullName);
Check(top.Any(m => Body(m).Any(i => Uses(i, "UdpClient", ".ctor"))) && top.Any(m => Body(m).Any(i => Uses(i, "RestClient", ".ctor"))), "how it opens connections has changed");
foreach (string other in new[] { "HttpClient", "WebClient", "TcpClient", "Socket", "ClientWebSocket", "HttpWebRequest" })
    foreach (string n in names)
        Check(!real[n].GetTypes().SelectMany(t => t.Methods).Where(m => m.HasBody).Any(m => m.Body.Instructions.Any(i => i.OpCode == OpCodes.Newobj && Uses(i, other, ".ctor"))), n + " makes a " + other);

// The microphone is opened in one place, and that is called where Microphone.cs expects it.
var client = real["GeoVR.Client"].GetTypes().SelectMany(t => t.Methods).Where(m => m.HasBody).ToList();
Check(string.Join(" ", client.Where(m => Count(m, i => i.OpCode == OpCodes.Newobj && Uses(i, "ResamplingWasapiCapture", ".ctor")) > 0).Select(m => m.DeclaringType.Name + "." + Sig(m))) == "Input.Start()", "only Input.Start makes a capture");
Check(string.Join(" ", client.Where(m => Count(m, i => Uses(i, "Input", "Start") && ((MethodReference)i.Operand).Parameters.Count == 0) == 1).Select(m => m.DeclaringType.Name).OrderBy(x => x)) == "Input Soundcard", "who starts the microphone");
Check(TypeOf("GeoVR.Client.Input").Methods.Count(m => Sig(m) == capture) == 1, "Input has no " + capture);
Check(TypeOf("GeoVR.Client.SampleInput").Methods.Count(m => m.IsPublic && Sig(m) == "AddSamples(System.Byte[],System.Int32,System.Int32)") == 1, "SampleInput has no AddSamples");
Check(TypeOf("GeoVR.Client.Input").Properties.Single(p => p.Name == "Started").SetMethod != null, "Input.Started can be set");
Check(Count(Method("GeoVR.Client.Input", "Stop()"), i => i.OpCode == OpCodes.Ldfld && Reads(i, "wasapiCapture")) > 0, "Input.Stop closes the capture");

// The encoders of the microphone: voice, 16 kbit/s.
foreach (string t in new[] { "Input", "SampleInput" })
{
    var made = TypeOf("GeoVR.Client." + t).Methods.Where(m => m.HasBody).SelectMany(m => m.Body.Instructions).ToList();
    var rate = made.Where(i => i.Operand is MethodReference r && r.Name == "set_Bitrate").Select(i => i.Previous.Operand as int? ?? 0).ToList();
    var kind = made.Where(i => i.Operand is MethodReference r && r.DeclaringType.Name == "OpusEncoder" && (r.Name == "Create" || r.Name == ".ctor")).Select(i => i.Previous.Operand as int? ?? 0).ToList();
    Check(rate.Count > 0 && rate.All(x => x >= 16000 && x <= 16384), t + ": encodes at " + string.Join(", ", rate));
    Check(kind.Count > 0 && kind.All(x => x == 2048), t + ": not for voice: " + string.Join(", ", kind));
}

Console.WriteLine(bad == 0 ? "ok: " + good + " checks" : bad + " of " + (good + bad) + " checks failed");
return bad == 0 ? 0 : 1;
