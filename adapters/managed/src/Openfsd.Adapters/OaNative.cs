// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// src/adapter/adapter.h for .NET: the same names, the same layout, for x86 and x64. Use OaSession, not
// this. Every struct is blittable, so nothing is converted on a call. Layouts are held against the
// header by abi/layout.py (what the C compilers say) and the tests (what .NET makes of these structs).
using System;
using System.Runtime.InteropServices;
using System.Text;

namespace Openfsd.Adapters
{
    public static unsafe class OaNative
    {
        public const string Dll = "openfsd_adapter.dll";
        public const uint OA_ABI = 2;

        public const int OA_PILOT = 1, OA_ATC = 2, OA_OBSERVER = 3;
        public const int OA_P2P_UNSET = -1, OA_P2P_OFF = 0, OA_P2P_GROUP = 1, OA_P2P_NEARBY = 2;
        public const int OA_LOG_DEBUG = 0, OA_LOG_INFO = 1, OA_LOG_WARN = 2, OA_LOG_ERROR = 3;

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        internal delegate void WakeFn(IntPtr ud);

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        internal delegate void LogFn(IntPtr ud, int level, IntPtr line);

        [StructLayout(LayoutKind.Sequential)]
        internal struct oa_config
        {
            public uint size;
            public uint abi;
            public IntPtr join_link;
            public IntPtr state_dir;
            public IntPtr client_name;
            public IntPtr p2p_group;
            public int p2p;
            public int hold_s;
            public uint position_ms;
            public int log_level;
            public IntPtr wake;
            public IntPtr log;
            public IntPtr ud;
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct oa_login
        {
            public uint size;
            public int role;
            public IntPtr callsign;
            public IntPtr password;
            public IntPtr real_name;
            public uint cid;
            public int rating;
            public uint sim_type;
            public uint reserved;
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct oa_peer
        {
            public ulong session;
            public uint cid;
            public uint sim_type;
            public int kind;
            public int rating;
            public int verified;
            public int reserved;
            public fixed byte callsign[16];
            public fixed byte label[16];
            public fixed byte aircraft[24];
            public fixed byte real_name[128];
            public fixed int reserved2[8];
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct oa_controller
        {
            public uint size;
            public int facility;
            public uint range_nm;
            public uint nfreq;
            public fixed uint freq_khz[8];
            public uint ncentres;
            public uint reserved;
            public fixed double lat[4];
            public fixed double lon[4];
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct oa_plan
        {
            public IntPtr rules, aircraft, tas, dep, dep_time, act_dep_time, alt, dest;
            public IntPtr hrs_enroute, min_enroute, hrs_fuel, min_fuel, alternate, remarks, route;
        }

        // const char *argv[32]: a fixed buffer cannot hold pointers.
        [StructLayout(LayoutKind.Sequential)]
        internal struct argv32
        {
            public IntPtr a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15;
            public IntPtr a16, a17, a18, a19, a20, a21, a22, a23, a24, a25, a26, a27, a28, a29, a30, a31;
        }

        public const int MaxArgs = 32;

        [StructLayout(LayoutKind.Sequential)]
        internal struct oa_msg
        {
            public uint size;
            public int type;
            public ulong from, to, target;
            public int op;
            public int dest;
            public int code;
            public int flags;
            public int facility;
            public uint range_nm;
            public uint revision;
            public uint nfreq;
            public fixed uint freq_khz[8];
            public IntPtr from_name, to_name, target_name;
            public IntPtr name;
            public IntPtr text;
            public IntPtr plan;
            public uint argc;
            public uint reserved;
            public argv32 argv;
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct oa_event
        {
            public uint size;
            public int type;
            public int code, error, flags;
            public int reserved;
            public ulong session;
            public oa_peer peer;
            public OaPose pose;
            public IntPtr text;
            public oa_msg msg;
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct oa_status
        {
            public uint size;
            public int state;
            public int holding;
            public int device_login;
            public uint peers, peers_direct;
            public uint rtt_ms;
            public float demand_hz;
            public ulong events, messages_in, messages_out, states_in, states_out, reconnects, resumes;
            public fixed byte callsign[16];
        }

        // ---- the sweatbox ----

        public const int OA_SBX_LINE_MAX = 1024, OA_SBX_NAME_MAX = 48, OA_SBX_FILE_MAX = 1024 * 1024, OA_SBX_C_AIRCRAFT = 1;

        [StructLayout(LayoutKind.Sequential)]
        internal struct oa_sbx_status
        {
            public uint size;
            public int state;
            public int enabled, forced;
            public int may_operate, may_admin;
            public int min_rating;
            public uint max_sessions, max_aircraft;
            public uint session;
            public uint sessions, aircraft, files;
            public uint gen, gen_sessions, gen_aircraft, gen_files;
            public uint reserved;
            public ulong last_line;
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct oa_sbx_session
        {
            public uint id;
            public uint owner_cid;
            public int mine;
            public int paused;
            public int delete_parked, spacing, reports;
            public uint elapsed_s;
            public uint rewind_s;
            public uint arrivals, departures;
            public uint aircraft, waiting;
            public uint next_s;
            public uint freq_khz;
            public uint reserved;
            public fixed byte name[40];
            public fixed byte icao[8];
            public fixed byte airport[56];
            public fixed byte owner[16];
            public fixed byte operators[160];
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct oa_sbx_aircraft
        {
            public ulong session;
            public double lat, lon;
            public int alt_ft, vs_fpm, gs_kt;
            public int hdg, track;
            public int on_ground;
            public int squawk, xpdr;
            public int st;
            public int want_hdg, want_alt, want_kt;
            public int landing;
            public int cleared_takeoff;
            public int traffic;
            public int helo;
            public int cruise_ft;
            public int reserved;
            public fixed byte engine[4];
            public fixed byte weight[4];
            public fixed byte rules[4];
            public fixed byte callsign[16];
            public fixed byte type[20];
            public fixed byte dep[8];
            public fixed byte arr[8];
            public fixed byte status[64];
            public fixed byte todo[96];
            public fixed byte runway[16];
            public fixed byte hold_short[16];
            public fixed byte on[16];
            public fixed byte route[256];
            public fixed byte remarks[128];
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct oa_sbx_file
        {
            public int kind;
            public int mine;
            public uint bytes;
            public uint aircraft;
            public uint owner_cid;
            public uint reserved;
            public long changed;
            public fixed byte name[56];
            public fixed byte icao[8];
            public fixed byte owner[40];
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct oa_sbx_line
        {
            public ulong seq;
            public ulong aircraft;
            public long at;
            public uint cmd;
            public int kind;
            public fixed byte callsign[16];
            public fixed byte text[1032];
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct oa_sbx_progress
        {
            public uint size;
            public int state;
            public uint done, all;
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct oa_sbx_command
        {
            public IntPtr name, aliases, @params, help, example;
            public IntPtr group_name;
            public int group;
            public int flags;
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct oa_sbx_action
        {
            public int more;
            public int danger;
            public fixed byte label[24];
            public fixed byte line[72];
            public fixed byte tip[128];
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct oa_sbx_completion
        {
            public uint at;
            public int kind;
            public fixed byte text[64];
            public fixed byte hint[200];
        }

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void oa_sweatbox_enable(Handle k, int on);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void oa_sweatbox_status(Handle k, oa_sbx_status* st);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern UIntPtr oa_sweatbox_sessions(Handle k, oa_sbx_session* o, UIntPtr item, UIntPtr cap);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern UIntPtr oa_sweatbox_aircraft(Handle k, oa_sbx_aircraft* o, UIntPtr item, UIntPtr cap);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern UIntPtr oa_sweatbox_files(Handle k, oa_sbx_file* o, UIntPtr item, UIntPtr cap);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern UIntPtr oa_sweatbox_lines(Handle k, ulong after, oa_sbx_line* o, UIntPtr item, UIntPtr cap);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern uint oa_sweatbox_command(Handle k, ulong aircraft, byte* line);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern uint oa_sweatbox_upload(Handle k, int kind, byte* name, byte* data, UIntPtr n);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern uint oa_sweatbox_download(Handle k, int kind, byte* name);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void oa_sweatbox_cancel(Handle k, uint cmd);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void oa_sweatbox_progress(Handle k, uint cmd, oa_sbx_progress* p);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern int oa_sweatbox_take(Handle k, uint cmd, byte* buf, UIntPtr cap, UIntPtr* n);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern int oa_sweatbox_help(UIntPtr i, oa_sbx_command* o, UIntPtr item);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern UIntPtr oa_sweatbox_actions(oa_sbx_aircraft* ac, UIntPtr acSize, oa_sbx_action* o, UIntPtr item, UIntPtr cap);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern UIntPtr oa_sweatbox_complete(Handle k, ulong aircraft, byte* line, UIntPtr cursor,
            oa_sbx_completion* o, UIntPtr item, UIntPtr cap);

        // The library's session. Every call holds a reference, so oa_free runs when the last one
        // returns, however the threads interleave.
        internal sealed class Handle : SafeHandle
        {
            // Set once the session has logged off and is freed. Dispose alone does not say that: it returns at
            // once while another thread disposes, or is still in a call.
            public readonly System.Threading.ManualResetEvent Freed = new System.Threading.ManualResetEvent(false);

            public Handle() : base(IntPtr.Zero, true)
            {
            }

            public override bool IsInvalid
            {
                get { return handle == IntPtr.Zero; }
            }

            protected override bool ReleaseHandle()
            {
                oa_free(handle);
                try
                {
                    Freed.Set();
                }
                catch (ObjectDisposedException)
                {
                    // The process ends, and the finalizers come in any order: nobody waits any more. Thrown from here
                    // it would end as a crash.
                }
                return true;
            }
        }

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void oa_config_init(oa_config* cfg);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern Handle oa_new(oa_config* cfg, byte* err, UIntPtr errCap);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void oa_free(IntPtr k);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern int oa_connect(Handle k, oa_login* l);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void oa_disconnect(Handle k);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void oa_abandon(Handle k);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern int oa_next(Handle k, oa_event* e);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern int oa_set_own(Handle k, OaOwn* own);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern int oa_set_controller(Handle k, oa_controller* c);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern int oa_send(Handle k, oa_msg* m);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern int oa_pose_now(Handle k, ulong session, OaPose* pose);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern UIntPtr oa_peers(Handle k, oa_peer* peers, UIntPtr cap);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern int oa_find(Handle k, byte* callsign, oa_peer* peer);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void oa_get_status(Handle k, oa_status* st);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        internal static extern IntPtr oa_version();

        // Defaults, with this binding's own size and ABI, as the macro in adapter.h does it: oa_new
        // refuses an adapter that does not belong to the library it finds, and says so.
        internal static oa_config Defaults()
        {
            var cfg = new oa_config();
            oa_config_init(&cfg);
            cfg.size = (uint)sizeof(oa_config);
            cfg.abi = OA_ABI;
            return cfg;
        }

        internal static string Str(IntPtr p)
        {
            if (p == IntPtr.Zero)
                return "";
            byte* b = (byte*)p;
            int n = 0;
            while (b[n] != 0)
                n++;
            return n == 0 ? "" : Encoding.UTF8.GetString(b, n);
        }

        internal static string Str(byte* b, int cap)
        {
            int n = 0;
            while (n < cap && b[n] != 0)
                n++;
            return n == 0 ? "" : Encoding.UTF8.GetString(b, n);
        }

        // Unmanaged UTF-8 copies of strings, for the length of one call.
        internal sealed class Strings : IDisposable
        {
            private readonly System.Collections.Generic.List<IntPtr> all = new System.Collections.Generic.List<IntPtr>();
            private readonly System.Collections.Generic.List<int> sizes = new System.Collections.Generic.List<int>();

            // IntPtr.Zero for null.
            public IntPtr Add(string s)
            {
                if (s == null)
                    return IntPtr.Zero;
                byte[] b = Encoding.UTF8.GetBytes(s);
                IntPtr p = Marshal.AllocHGlobal(b.Length + 1);
                Marshal.Copy(b, 0, p, b.Length);
                Marshal.WriteByte(p, b.Length, 0);
                Array.Clear(b, 0, b.Length);
                all.Add(p);
                sizes.Add(b.Length);
                return p;
            }

            // Zeroed before they are freed: one may be a password.
            public void Dispose()
            {
                for (int i = 0; i < all.Count; i++)
                {
                    for (int j = 0; j < sizes[i]; j++)
                        Marshal.WriteByte(all[i], j, 0);
                    Marshal.FreeHGlobal(all[i]);
                }
                all.Clear();
                sizes.Clear();
            }
        }
    }
}
