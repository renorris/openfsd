// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// P/Invoke declarations for liblink (src/link/link.h, OLINK_ABI 2). link.dll is the i686 build
// (make liblink-windows → build/liblink-win32/link.dll); vPilot runs as a 32-bit process.
using System;
using System.Runtime.InteropServices;
using System.Text;

namespace Openfsd.Vpilot.Adapter
{
    internal static class Native
    {
        private const string Dll = "link.dll";

        public const uint OLINK_ABI = 3;
        public const int P2P_UNSET = -1, P2P_OFF = 0, P2P_GROUP = 1, P2P_NEARBY = 2;
        public const int LOG_DEBUG = 0, LOG_INFO = 1, LOG_WARN = 2, LOG_ERROR = 3;

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        public delegate void ToClientFn(IntPtr ud, IntPtr data, UIntPtr len);

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        public delegate void ClientClosedFn(IntPtr ud, IntPtr reason);

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        public delegate void LogFn(IntPtr ud, int level, IntPtr line);

        // olink_config, field for field. Strings are UTF-8 (allocated by Utf8 below; liblink copies them).
        [StructLayout(LayoutKind.Sequential)]
        public struct Config
        {
            public uint abi;
            public IntPtr join_link;
            public IntPtr server;
            public IntPtr server_key;
            public IntPtr state_dir;
            public IntPtr device_name;
            public int p2p;
            public IntPtr to_client;
            public IntPtr client_closed;
            public IntPtr log;
            public int log_level;
            public IntPtr ud;
            // ABI 2
            public IntPtr resume_file;
            public int hold_s;
            // ABI 3
            public uint login_cid;
            public IntPtr login_password;
            public IntPtr login_name;
            public IntPtr p2p_group;
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct Status
        {
            public int client_connected;
            public int online;
            public int reconnecting;
            [MarshalAs(UnmanagedType.ByValArray, SizeConst = 16)]
            public byte[] callsign;
            public ulong lines_in, lines_out, positions_in, positions_out, aliases, resumes;
        }

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        public static extern void olink_config_init(ref Config cfg);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        public static extern IntPtr olink_new(ref Config cfg, byte[] err, UIntPtr errCap);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        public static extern void olink_free(IntPtr k);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        public static extern int olink_client_open(IntPtr k);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        public static extern int olink_client_write(IntPtr k, byte[] data, UIntPtr len);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        public static extern int olink_client_close(IntPtr k);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        public static extern int olink_start(IntPtr k);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        public static extern void olink_stop(IntPtr k);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        public static extern void olink_get_status(IntPtr k, ref Status st);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        public static extern IntPtr olink_version();

        // A NUL-terminated UTF-8 copy in unmanaged memory (IntPtr.Zero for null). Free with Marshal.FreeHGlobal.
        public static IntPtr Utf8(string s)
        {
            if (s == null)
                return IntPtr.Zero;
            byte[] b = Encoding.UTF8.GetBytes(s);
            IntPtr p = Marshal.AllocHGlobal(b.Length + 1);
            Marshal.Copy(b, 0, p, b.Length);
            Marshal.WriteByte(p, b.Length, 0);
            return p;
        }

        // Free a Utf8 copy that held a secret: zeroed first.
        public static void FreeSecret(IntPtr p)
        {
            if (p == IntPtr.Zero)
                return;
            int n = 0;
            while (Marshal.ReadByte(p, n) != 0)
                Marshal.WriteByte(p, n++, 0);
            Marshal.FreeHGlobal(p);
        }

        public static string FromUtf8(IntPtr p)
        {
            if (p == IntPtr.Zero)
                return null;
            int n = 0;
            while (Marshal.ReadByte(p, n) != 0)
                n++;
            byte[] b = new byte[n];
            Marshal.Copy(p, b, 0, n);
            return Encoding.UTF8.GetString(b);
        }
    }
}
