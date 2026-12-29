// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// What runs in the place of the client's own methods: ../native/patches.c says which. Each has the arguments of the one it
// stands for, after the object it belongs to. There is no way from here to the client's own code of the same method.
using System;
using System.Collections.Generic;
using System.Threading;
using System.Threading.Tasks;
using AFV.Sdk.Net;
using AFV.Sdk.Net.Domain.Api;
using AFV.Sdk.Net.Domain.Audio;
using AFV.Sdk.Net.Domain.Radio;
using AFV.Sdk.Net.Domain.Session;
using Microsoft.Extensions.Logging;
using Openfsd.Adapters;
using Vatsim.Xpilot.Config;
using Vatsim.Xpilot.Io;
using Vatsim.Xpilot.Networking;
using Vatsim.Xpilot.Networking.Aip;
using Vatsim.Xpilot.Sounds;
using Vatsim.Xpilot.Ui.MessagesArea;
using Vatsim.Xpilot.Ui.Views;
using Vatsim.Xpilot.Updates;
using Vatsim.Xpilot.Weather;

namespace Openfsd.Adapter.XPilot
{
    public static class Hooks
    {
        public static void Start()
        {
            try
            {
                Adapter.Start();
                Host.Ready();
            }
            catch (Exception x)
            {
                Host.Fail(x.Message);
            }
        }

        // ---- services: made when the client first asks, and then always the same ones ----

        private static readonly object s_lock = new object();
        private static IXpilotConfig s_settings;
        private static IDownloader s_downloader;
        private static IAuthTokenManager s_tokens;
        private static IAppConfigurationProvider s_configuration;
        private static IMetarRepository s_weather;
        private static INetworkManager s_network;
        private static ICtafHandler s_common;
        private static IVersionChecker s_versions;
        private static IUpdateExecutor s_updates;

        private static T Once<T>(ref T it, Func<T> make) where T : class
        {
            lock (s_lock) // the same thread may come again from within
                return it ?? (it = make());
        }

        internal static T Get<T>(object services) where T : class => (T)((IServiceProvider)services).GetService(typeof(T));

        public static IXpilotConfig Settings(object self) => Once(ref s_settings, () => new Config());
        public static IDownloader Downloader(object self) => Once(ref s_downloader, () => new Downloads());
        public static IAuthTokenManager AuthTokens(object self) => Once(ref s_tokens, () => new NoTokens());
        public static IAppConfigurationProvider Configuration(object self) => Once(ref s_configuration, () => new Configuration(Get<IDownloader>(self)));
        public static IMetarRepository Weather(object self) => Once(ref s_weather, () => new Weather());
        public static ICtafHandler CommonFrequencies(object self) => Once(ref s_common, () => new NoCommonFrequencies());
        public static IVersionChecker Versions(object self) => Once(ref s_versions, () => new NoVersions());
        public static IUpdateExecutor Updates(object self) => Once(ref s_updates, () => new NoUpdates());
        public static INetworkManager Network(object self) => Once(ref s_network, () =>
            new Net(Get<IXpilotConfig>(self), Get<ISoundManager>(self), Get<IChatSessionRegistry>(self)));

        // ---- windows ----

        public static MainWindow MainWindow(object self) => MainView.Make(self);
        public static SettingsWindow SettingsWindow(object self) => SettingsView.Make();
        public static void Nothing(object self) { }
        public static string DataFolder() => Openfsd.Adapter.XPilot.Settings.Folder;

        // ---- voice ----

        public static void VoiceNew(object self, string name, ClientType type, string url, ILoggerFactory log) => Voice.New((AfvClient)self);
        public static Dictionary<uint, List<StationTransmitRecord>> VoiceHistory(object self) => new Dictionary<uint, List<StationTransmitRecord>>();
        public static string VoiceCallsign(object self) => Net.Current?.Callsign ?? "";
        public static bool VoiceConnected(object self) => Voice.IsConnected;
        public static void VoiceCredentials(object self, string id, string password) { }
        public static void VoiceText(object self, string text) { }
        public static Task VoiceTask(object self, CancellationToken stop) => Task.CompletedTask;
        public static Task<List<Station>> VoiceStations(object self, CancellationToken stop) => Task.FromResult(new List<Station>());
        public static void VoiceOutputs(object self, string radio, IReadOnlyList<PlaybackOutputConfiguration> to) => Voice.Outputs(radio, to);
        public static void VoiceSystems(object self) => Voice.Systems();
        public static bool VoiceSystem(object self, AudioBackend which)
        {
            Voice.Devices();
            return true;
        }
        public static bool VoiceMicrophone(object self, string id) => Voice.Choose(Voice.Input, id);
        public static bool VoiceHeadset(object self, string id) => Voice.Choose(Voice.Headset, id);
        public static bool VoiceSpeaker(object self, string id) => Voice.Choose(Voice.Speaker, id);
        public static void VoiceEffects(object self, bool on) => Voice.Effects(on);
        public static void VoiceSquelch(object self, bool on) => Voice.Squelch(on);
        public static void VoiceSwitch(object self, bool on) { } // our library brings voices to one level itself, and does not split them
        public static void VoiceRadio(object self, string radio, uint hz, PlaybackDeviceRoute route, PlaybackChannel channel, int? order) => Voice.Tune(radio, hz);
        public static bool VoiceRadioIsOn(object self, uint hz) => Voice.IsTuned(hz);
        public static void VoiceRadioOff(object self, string radio) => Voice.Off(radio);
        public static void VoiceReceive(object self, string radio, bool on) => Voice.Receive(radio, on);
        public static void VoiceTransmit(object self, string radio, bool on) => Voice.Transmit(radio, on);
        public static void VoiceKey(object self, bool down) => Voice.Key(down);
        public static void VoiceVolume(object self, string radio, float gain) => Voice.Volume(radio, gain);
        public static void VoiceMicrophoneVolume(object self, float gain) => Voice.MicrophoneVolume(gain);
        public static void VoicePosition(object self, double lat, double lon, double agl, double msl) { } // the network knows where we are
        public static void VoiceEnd(object self) => Voice.Offline();

        // ---- the second wall ----

        public static void NoConnection(object self, string address, int port, bool challenge) => throw new NotSupportedException();
        public static Task<string> NoLogin(object self, CancellationToken stop) => throw new NotSupportedException();
    }
}
