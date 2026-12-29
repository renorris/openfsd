// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The library that brought the glue into the client (prof.c, coreclr.h): the settings from the launcher, and what
// the launcher is told.
using System;
using System.Runtime.InteropServices;

namespace Openfsd.Adapters
{
    public static unsafe class Host
    {
        private const string Dll = "openfsd_host";

        [DllImport(Dll)] private static extern byte* ocr_text(int which);
        [DllImport(Dll)] private static extern uint ocr_number(int which);
        [DllImport(Dll)] private static extern void ocr_forget_password();
        [DllImport(Dll)] private static extern void ocr_ready();
        [DllImport(Dll)] private static extern void ocr_status(void* status, void* voice, int connected);
        [DllImport(Dll)] private static extern void ocr_disabled(byte* why);
        [DllImport(Dll)] private static extern void ocr_fail(byte* why);

        private static string Text(int which) => Marshal.PtrToStringUTF8((IntPtr)ocr_text(which)) ?? "";

        public static string Join => Text(0);
        public static string ClientDir => Text(1);
        public static string StateDir => Text(2);
        /// <summary>The client's version, as the launcher found it.</summary>
        public static string Version => Text(3);
        public static string Name => Text(4);
        /// <summary>The network's name for people, or "".</summary>
        public static string Network => Text(5);
        public static string P2pGroup => Text(6);
        /// <summary>Only until <see cref="ForgetPassword"/>.</summary>
        public static string Password => Text(7);
        public static string VoiceFile => Text(8);
        public static string Language => Text(9);
        public static string OwnDir => Text(10);

        public static int P2p => (int)ocr_number(0);
        public static int HoldSeconds => (int)ocr_number(1);
        public static uint Cid => ocr_number(2);
        public static bool LanguageChosen => ocr_number(3) != 0;

        public static void ForgetPassword() => ocr_forget_password();

        /// <summary>The glue runs: from now on the launcher counts the client as started.</summary>
        public static void Ready() => ocr_ready();

        public static void Status(void* status, void* voice, bool connected) => ocr_status(status, voice, connected ? 1 : 0);

        /// <summary>The adapter turned itself off. The client goes on, without a network.</summary>
        public static void Disabled(string why)
        {
            fixed (byte* p = Bytes(why)) ocr_disabled(p);
        }

        /// <summary>Ends the client at once: the adapter cannot do its work in it.</summary>
        public static void Fail(string why)
        {
            fixed (byte* p = Bytes(why)) ocr_fail(p);
        }

        private static byte[] Bytes(string s)
        {
            byte[] b = System.Text.Encoding.UTF8.GetBytes(s ?? "");
            byte[] z = new byte[b.Length + 1];
            Array.Copy(b, z, b.Length);
            return z;
        }
    }
}
