// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The sweatbox part of the library (src/adapter/adapter.h, "the sweatbox"): training aircraft that the
// server flies, steered from the client. Everything is polled and copied, and may be called from any
// thread; SweatboxWindow is what shows it. Text from the server is cleaned here, as OaSession does.
using System;
using System.Text;

namespace Openfsd.Adapters
{
    public enum OaSbxState { Unknown = 0, Unsupported = 1, Off = 2, Forbidden = 3, Ready = 4 }

    public enum OaSbxKind { Airport = 1, Scenario = 2, Saved = 3 }

    public enum OaSbxLineKind { Sent = 0, Text = 1, Ok = 2, Error = 3, Report = 4, Notice = 5, Other = 6 }

    public enum OaSbxEnd { Unknown = 0, Running = 1, Done = 2, Refused = 3 }

    public sealed class OaSbxStatus
    {
        public OaSbxState State;
        public bool Enabled, Forced;     // on there; by the server's own settings, so that nobody can switch it
        public bool MayOperate, MayAdmin;
        public int MinRating;
        public uint MaxSessions, MaxAircraft;
        public uint Session;             // the one joined, 0: none
        public uint Sessions;            // how many there are
        public uint Gen, GenSessions, GenAircraft, GenFiles; // another number when something changed there
        public ulong LastLine;
    }

    public sealed class OaSbxSession
    {
        public uint Id, OwnerCid;
        public bool Mine, Paused, DeleteParked, Spacing, Reports;
        public uint ElapsedS, RewindS, Arrivals, Departures, Aircraft, Waiting, NextS, FreqKhz;
        public string Name = "", Icao = "", Airport = "", Owner = "", Operators = "";
    }

    public sealed class OaSbxAircraft
    {
        public ulong Session;            // as OaPeer.Session
        public double Lat, Lon;
        public int AltFt, VsFpm, GsKt, Hdg, Track;
        public bool OnGround, Helo;
        public int Squawk, Xpdr;
        public int St;                   // OA_SBX_ST_*
        public string Callsign = "", Type = "", Rules = "", Dep = "", Arr = "";
        public string Status = "", Todo = "", Runway = "", HoldShort = "", On = "", Route = "", Remarks = "";
        internal OaNative.oa_sbx_aircraft Raw; // as it came, for SweatboxActions
    }

    public sealed class OaSbxFile
    {
        public OaSbxKind Kind;
        public bool Mine;                // this account may replace and delete it
        public uint Bytes, Aircraft, OwnerCid;
        public long Changed;             // Unix time
        public string Name = "", Icao = "", Owner = "";
    }

    public sealed class OaSbxLine
    {
        public ulong Seq, Aircraft;
        public long At;                  // Unix time
        public uint Cmd;
        public OaSbxLineKind Kind;
        public string Callsign = "", Text = "";
    }

    public struct OaSbxProgress
    {
        public OaSbxEnd State;
        public uint Done, All;
    }

    public sealed class OaSbxCommand
    {
        public string Name, Aliases, Params, Help, Example, Group;
        public int Flags;                // OA_SBX_C_*
    }

    // A button for an aircraft: the line it sends, or begins (More).
    public sealed class OaSbxAction
    {
        public bool More, Danger;
        public string Label, Line, Tip;
    }

    public sealed class OaSbxCompletion
    {
        public int At;                   // Text goes in place of the line from this character to the cursor
        public int Kind;                 // 5: nothing to put in, Hint says what is expected
        public string Text, Hint;
    }

    public sealed unsafe partial class OaSession
    {
        // Once, before Connect: only then does the server learn that this client has a window for it.
        public void SweatboxEnable(bool on)
        {
            Call(() => { OaNative.oa_sweatbox_enable(k, on ? 1 : 0); return 0; });
        }

        public OaSbxStatus SweatboxStatus()
        {
            var s = new OaNative.oa_sbx_status { size = (uint)sizeof(OaNative.oa_sbx_status) };
            var a = &s;
            Call(() => { OaNative.oa_sweatbox_status(k, a); return 0; });
            return new OaSbxStatus
            {
                State = (OaSbxState)s.state,
                Enabled = s.enabled != 0,
                Forced = s.forced != 0,
                MayOperate = s.may_operate != 0,
                MayAdmin = s.may_admin != 0,
                MinRating = s.min_rating,
                MaxSessions = s.max_sessions,
                MaxAircraft = s.max_aircraft,
                Session = s.session,
                Sessions = s.sessions,
                Gen = s.gen,
                GenSessions = s.gen_sessions,
                GenAircraft = s.gen_aircraft,
                GenFiles = s.gen_files,
                LastLine = s.last_line,
            };
        }

        public OaSbxSession[] SweatboxSessions()
        {
            for (int cap = 16; ; cap *= 2)
            {
                var a = new OaNative.oa_sbx_session[cap];
                fixed (OaNative.oa_sbx_session* p = a)
                {
                    var q = p;
                    int n = Math.Max(0, Call(() => (int)OaNative.oa_sweatbox_sessions(k, q, (UIntPtr)sizeof(OaNative.oa_sbx_session), (UIntPtr)cap)));
                    if (n > cap)
                        continue;
                    var r = new OaSbxSession[n];
                    for (int i = 0; i < n; i++, q++)
                        r[i] = new OaSbxSession
                        {
                            Id = q->id,
                            OwnerCid = q->owner_cid,
                            Mine = q->mine != 0,
                            Paused = q->paused != 0,
                            DeleteParked = q->delete_parked != 0,
                            Spacing = q->spacing != 0,
                            Reports = q->reports != 0,
                            ElapsedS = q->elapsed_s,
                            RewindS = q->rewind_s,
                            Arrivals = q->arrivals,
                            Departures = q->departures,
                            Aircraft = q->aircraft,
                            Waiting = q->waiting,
                            NextS = q->next_s,
                            FreqKhz = q->freq_khz,
                            Name = Sbx(q->name, 40),
                            Icao = Sbx(q->icao, 8),
                            Airport = Sbx(q->airport, 56),
                            Owner = Sbx(q->owner, 16),
                            Operators = Sbx(q->operators, 160),
                        };
                    return r;
                }
            }
        }

        public OaSbxAircraft[] SweatboxAircraft()
        {
            for (int cap = 64; ; cap *= 2)
            {
                var a = new OaNative.oa_sbx_aircraft[cap];
                fixed (OaNative.oa_sbx_aircraft* p = a)
                {
                    var q = p;
                    int n = Math.Max(0, Call(() => (int)OaNative.oa_sweatbox_aircraft(k, q, (UIntPtr)sizeof(OaNative.oa_sbx_aircraft), (UIntPtr)cap)));
                    if (n > cap)
                        continue;
                    var r = new OaSbxAircraft[n];
                    for (int i = 0; i < n; i++, q++)
                        r[i] = new OaSbxAircraft
                        {
                            Raw = *q,
                            Session = q->session,
                            Lat = q->lat,
                            Lon = q->lon,
                            AltFt = q->alt_ft,
                            VsFpm = q->vs_fpm,
                            GsKt = q->gs_kt,
                            Hdg = q->hdg,
                            Track = q->track,
                            OnGround = q->on_ground != 0,
                            Helo = q->helo != 0,
                            Squawk = q->squawk,
                            Xpdr = q->xpdr,
                            St = q->st,
                            Callsign = Sbx(q->callsign, 16),
                            Type = Sbx(q->type, 20),
                            Rules = Sbx(q->rules, 4),
                            Dep = Sbx(q->dep, 8),
                            Arr = Sbx(q->arr, 8),
                            Status = Sbx(q->status, 64),
                            Todo = Sbx(q->todo, 96),
                            Runway = Sbx(q->runway, 16),
                            HoldShort = Sbx(q->hold_short, 16),
                            On = Sbx(q->on, 16),
                            Route = Sbx(q->route, 256),
                            Remarks = Sbx(q->remarks, 128),
                        };
                    return r;
                }
            }
        }

        public OaSbxFile[] SweatboxFiles()
        {
            for (int cap = 64; ; cap *= 2)
            {
                var a = new OaNative.oa_sbx_file[cap];
                fixed (OaNative.oa_sbx_file* p = a)
                {
                    var q = p;
                    int n = Math.Max(0, Call(() => (int)OaNative.oa_sweatbox_files(k, q, (UIntPtr)sizeof(OaNative.oa_sbx_file), (UIntPtr)cap)));
                    if (n > cap)
                        continue;
                    var r = new OaSbxFile[n];
                    for (int i = 0; i < n; i++, q++)
                        r[i] = new OaSbxFile
                        {
                            Kind = (OaSbxKind)q->kind,
                            Mine = q->mine != 0,
                            Bytes = q->bytes,
                            Aircraft = q->aircraft,
                            OwnerCid = q->owner_cid,
                            Changed = q->changed,
                            Name = Sbx(q->name, 56),
                            Icao = Sbx(q->icao, 8),
                            Owner = Sbx(q->owner, 40),
                        };
                    return r;
                }
            }
        }

        // The oldest lines after that Seq, a few dozen at most: ask again until there are none.
        public OaSbxLine[] SweatboxLines(ulong after)
        {
            const int cap = 32;
            var a = new OaNative.oa_sbx_line[cap];
            fixed (OaNative.oa_sbx_line* p = a)
            {
                var q = p;
                int n = Math.Max(0, Call(() => (int)OaNative.oa_sweatbox_lines(k, after, q, (UIntPtr)sizeof(OaNative.oa_sbx_line), (UIntPtr)cap)));
                var r = new OaSbxLine[n];
                for (int i = 0; i < n; i++, q++)
                    r[i] = new OaSbxLine
                    {
                        Seq = q->seq,
                        Aircraft = q->aircraft,
                        At = q->at,
                        Cmd = q->cmd,
                        Kind = (OaSbxLineKind)q->kind,
                        Callsign = Sbx(q->callsign, 16),
                        Text = Sbx(q->text, 1032),
                    };
                return r;
            }
        }

        // The number of the lines about it, or 0: not sent. aircraft 0: for none.
        public uint SweatboxCommand(ulong aircraft, string line)
        {
            using (var str = new OaNative.Strings())
            {
                byte* l = (byte*)str.Add(line ?? "");
                return (uint)Math.Max(0, Call(() => (int)OaNative.oa_sweatbox_command(k, aircraft, l)));
            }
        }

        public uint SweatboxUpload(OaSbxKind kind, string name, byte[] data)
        {
            if (data == null || data.Length == 0)
                return 0;
            using (var str = new OaNative.Strings())
            {
                byte* n = (byte*)str.Add(name ?? "");
                fixed (byte* p = data)
                {
                    var d = p;
                    return (uint)Math.Max(0, Call(() => (int)OaNative.oa_sweatbox_upload(k, (int)kind, n, d, (UIntPtr)data.Length)));
                }
            }
        }

        public uint SweatboxDownload(OaSbxKind kind, string name)
        {
            using (var str = new OaNative.Strings())
            {
                byte* n = (byte*)str.Add(name ?? "");
                return (uint)Math.Max(0, Call(() => (int)OaNative.oa_sweatbox_download(k, (int)kind, n)));
            }
        }

        public void SweatboxCancel(uint cmd)
        {
            Call(() => { OaNative.oa_sweatbox_cancel(k, cmd); return 0; });
        }

        public OaSbxProgress SweatboxProgress(uint cmd)
        {
            var s = new OaNative.oa_sbx_progress { size = (uint)sizeof(OaNative.oa_sbx_progress) };
            var a = &s;
            Call(() => { OaNative.oa_sweatbox_progress(k, cmd, a); return 0; });
            return new OaSbxProgress { State = (OaSbxEnd)s.state, Done = s.done, All = s.all };
        }

        // A file that was fetched, once its progress is Done; null: it is not there. It is given out once.
        public byte[] SweatboxTake(uint cmd)
        {
            UIntPtr n;
            byte none;
            var pn = &n;
            var b = &none;
            int r = Call(() => OaNative.oa_sweatbox_take(k, cmd, b, UIntPtr.Zero, pn) == -1 ? 1 : 0);
            if (r != 1 || (ulong)n > OaNative.OA_SBX_FILE_MAX)
                return null;
            var data = new byte[(int)n];
            fixed (byte* p = data)
            {
                var d = p;
                r = Call(() => OaNative.oa_sweatbox_take(k, cmd, d, (UIntPtr)data.Length, pn));
                return r == 1 ? data : null;
            }
        }

        public static OaSbxCommand[] SweatboxHelp()
        {
            var all = new System.Collections.Generic.List<OaSbxCommand>();
            OaNative.oa_sbx_command c;
            for (uint i = 0; OaNative.oa_sweatbox_help((UIntPtr)i, &c, (UIntPtr)sizeof(OaNative.oa_sbx_command)) == 0; i++)
                all.Add(new OaSbxCommand
                {
                    Name = OaNative.Str(c.name),
                    Aliases = OaNative.Str(c.aliases),
                    Params = OaNative.Str(c.@params),
                    Help = OaNative.Str(c.help),
                    Example = OaNative.Str(c.example),
                    Group = OaNative.Str(c.group_name),
                    Flags = c.flags,
                });
            return all.ToArray();
        }

        // What an instructor is likely to tell this aircraft now, the likeliest first.
        public static OaSbxAction[] SweatboxActions(OaSbxAircraft ac)
        {
            const int cap = 16;
            var a = stackalloc OaNative.oa_sbx_action[cap];
            var raw = ac.Raw;
            int n = Math.Min(cap, (int)OaNative.oa_sweatbox_actions(&raw, (UIntPtr)sizeof(OaNative.oa_sbx_aircraft), a,
                (UIntPtr)sizeof(OaNative.oa_sbx_action), (UIntPtr)cap));
            var r = new OaSbxAction[n];
            for (int i = 0; i < n; i++)
                r[i] = new OaSbxAction
                {
                    More = a[i].more != 0,
                    Danger = a[i].danger != 0,
                    Label = Sbx(a[i].label, 24),
                    Line = OaNative.Str(a[i].line, 72),
                    Tip = Sbx(a[i].tip, 128),
                };
            return r;
        }

        // Ways to go on with a line at the cursor, a character's index.
        public OaSbxCompletion[] SweatboxComplete(ulong aircraft, string line, int cursor)
        {
            const int cap = 12;
            line = line ?? "";
            cursor = Math.Max(0, Math.Min(cursor, line.Length));
            using (var str = new OaNative.Strings())
            {
                byte* l = (byte*)str.Add(line);
                int bytes = Encoding.UTF8.GetByteCount(line.Substring(0, cursor));
                var a = new OaNative.oa_sbx_completion[cap];
                fixed (OaNative.oa_sbx_completion* p = a)
                {
                    var q = p;
                    int n = Math.Max(0, Call(() => (int)OaNative.oa_sweatbox_complete(k, aircraft, l, (UIntPtr)bytes, q,
                        (UIntPtr)sizeof(OaNative.oa_sbx_completion), (UIntPtr)cap)));
                    var r = new OaSbxCompletion[n];
                    for (int i = 0; i < n; i++, q++)
                        r[i] = new OaSbxCompletion
                        {
                            At = Encoding.UTF8.GetCharCount(l, (int)Math.Min(q->at, (uint)bytes)),
                            Kind = q->kind,
                            Text = Sbx(q->text, 64),
                            Hint = Sbx(q->hint, 200),
                        };
                    return r;
                }
            }
        }

        private static string Sbx(byte* s, int cap)
        {
            return NetText.Clean(OaNative.Str(s, cap), cap);
        }
    }
}
