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
                Freed.Set();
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
