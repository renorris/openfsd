// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// The parts in C (../native/parts.c): how an aircraft moves in the simulator, voice, the filter for the settings file.
using System;
using System.Runtime.InteropServices;
using Openfsd.Adapters;

namespace Openfsd.Adapter.XPilot
{
    [StructLayout(LayoutKind.Sequential)]
    internal struct Motion
    {
        public double Lat, Lon, AltFt, AglFt, Pitch, Heading, Bank;
        public double East, Up, North, TurnPitch, TurnHeading, TurnBank;
        public int Down, Still;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct TalkCalls
    {
        public IntPtr Client, Show, Say, Log, AskDevices;
    }

    internal static unsafe class Parts
    {
        private const string Dll = "openfsd_host";

        [DllImport(Dll)] public static extern void xp_language([MarshalAs(UnmanagedType.LPUTF8Str)] string tag);

        [DllImport(Dll)] public static extern IntPtr xp_air_new();
        [DllImport(Dll)] public static extern void xp_air_free(IntPtr a);
        [DllImport(Dll)] public static extern void xp_air_reset(IntPtr a);
        [DllImport(Dll)] public static extern int xp_air_ground(IntPtr a, double now, [MarshalAs(UnmanagedType.LPUTF8Str)] string type, OaPose* o);
        [DllImport(Dll)] public static extern void xp_air_move(IntPtr a, double now, double next, double frame, int first, OaPose* o, Motion* m);

        [DllImport(Dll)] public static extern void xp_talk_begin(IntPtr k, [MarshalAs(UnmanagedType.LPUTF8Str)] string file, TalkCalls* c);
        [DllImport(Dll)] public static extern void xp_talk_end();
        [DllImport(Dll)] public static extern void xp_talk_session(int online, int allowed, double now);
        [DllImport(Dll)] public static extern void xp_talk_page(int open, double now);
        [DllImport(Dll)] public static extern void xp_talk_tune(uint radio, uint hz);
        [DllImport(Dll)] public static extern void xp_talk_transmit(uint radio);
        [DllImport(Dll)] public static extern void xp_talk_gain(uint radio, float gain);
        [DllImport(Dll)] public static extern void xp_talk_on_headset(uint radio, int on);
        [DllImport(Dll)] public static extern void xp_talk_mic(float gain);
        [DllImport(Dll)] public static extern void xp_talk_effects(int on);
        [DllImport(Dll)] public static extern void xp_talk_squelch(int on);
        [DllImport(Dll)] public static extern void xp_talk_device(int which, [MarshalAs(UnmanagedType.LPUTF8Str)] string name);
        [DllImport(Dll)] public static extern void xp_talk_key(int down, double now);
        [DllImport(Dll)] public static extern void xp_talk_key_lost();
        [DllImport(Dll)] public static extern void xp_talk_lost();
        [DllImport(Dll)] public static extern void xp_talk_file(byte* text, UIntPtr n, double now);
        [DllImport(Dll)] public static extern void xp_talk_show_again();
        [DllImport(Dll)] public static extern void xp_talk_tick(double now);
        [DllImport(Dll)] public static extern int xp_talk_heard(uint radio);
        [DllImport(Dll)] public static extern double xp_talk_level();
        [DllImport(Dll)] public static extern void xp_talk_event(int type, double now);

        [DllImport(Dll)] public static extern IntPtr xp_devices_new();
        [DllImport(Dll)] public static extern void xp_devices_free(IntPtr l);
        [DllImport(Dll)] public static extern int xp_devices_count(IntPtr l);
        [DllImport(Dll)] public static extern OaNative.oa_audio_device* xp_devices_at(IntPtr l, int i);
        [DllImport(Dll)] public static extern void xp_talk_devices(IntPtr l, double now);

        [DllImport(Dll)] public static extern int xp_settings_take([MarshalAs(UnmanagedType.LPUTF8Str)] string from,
                                                                  [MarshalAs(UnmanagedType.LPUTF8Str)] string to);
    }
}
