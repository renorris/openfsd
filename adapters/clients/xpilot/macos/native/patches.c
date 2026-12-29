/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What is replaced in xPilot 4 (glue/Hooks.cs has the other half). Three kinds:
 *
 *   services   whatever asks VATSIM is a service that the program gets from one place: it gets ours instead. The
 *              original of none of them is ever made.
 *   voice      its voice library's front, method by method. The object behind it is never set up, so it has no
 *              connection, no account and no sound device.
 *   the rest   the folder for its data, the way to VATSIM's flight plan page, and the two windows that are adapted.
 *
 * The last lines are a second wall: nothing makes these objects any more. */
#include "coreclr.h"

#define APP "xPilot.dll"
#define SERVICE(name, of, glue) {name, APP, "Vatsim.Xpilot.Container.ServiceProvider", "Jab.IServiceProvider<" of ">.GetService", 0, glue}
#define VOICE(name, method, args, glue) {name, "AFV.Sdk.Net.dll", "AFV.Sdk.Net.AfvClient", method, args, glue}

static const ocr_patch PATCHES[] = {
    SERVICE("settings", "Vatsim.Xpilot.Config.IXpilotConfig", "Settings"),
    SERVICE("downloads", "Vatsim.Xpilot.Io.IDownloader", "Downloader"),
    SERVICE("login", "Vatsim.Xpilot.Networking.IAuthTokenManager", "AuthTokens"),
    SERVICE("configuration", "Vatsim.Xpilot.Config.IAppConfigurationProvider", "Configuration"),
    SERVICE("weather", "Vatsim.Xpilot.Weather.IMetarRepository", "Weather"),
    SERVICE("network", "Vatsim.Xpilot.Networking.INetworkManager", "Network"),
    SERVICE("common frequencies", "Vatsim.Xpilot.Networking.Aip.ICtafHandler", "CommonFrequencies"),
    SERVICE("version check", "Vatsim.Xpilot.Updates.IVersionChecker", "Versions"),
    SERVICE("updates", "Vatsim.Xpilot.Updates.IUpdateExecutor", "Updates"),
    SERVICE("main window", "Vatsim.Xpilot.Ui.Views.MainWindow", "MainWindow"),
    {"settings window", APP, "Vatsim.Xpilot.Container.Factory.WindowFactory", "CreateSettingsWindow", 0, "SettingsWindow"},
    {"data folder", APP, "Vatsim.Xpilot.Io.PathProvider", "GetDefaultAppDataPath", 0, "DataFolder"},
    {"flight plan page", APP, "Vatsim.Xpilot.Ui.ViewModels.MainWindowViewModel", "OpenFlightPlanWebsite", 0, "Nothing"},

    VOICE("voice", ".ctor", 4, "VoiceNew"),
    VOICE("voice: history", "get_StationTransmitHistory", 0, "VoiceHistory"),
    VOICE("voice: callsign", "get_Callsign", 0, "VoiceCallsign"),
    VOICE("voice: logged in", "get_IsApiConnected", 0, "VoiceConnected"),
    VOICE("voice: connected", "get_IsVoiceConnected", 0, "VoiceConnected"),
    VOICE("voice: account", "SetCredentials", 2, "VoiceCredentials"),
    VOICE("voice: set callsign", "SetCallsign", 1, "VoiceText"),
    VOICE("voice: connect", "ConnectAsync", 1, "VoiceTask"),
    VOICE("voice: disconnect", "DisconnectAsync", 1, "VoiceTask"),
    VOICE("voice: stations", "GetStationAliasesAsync", 1, "VoiceStations"),
    VOICE("voice: outputs", "SetPlaybackOutputs", 2, "VoiceOutputs"),
    VOICE("voice: sound systems", "EnumerateAudioBackends", 0, "VoiceSystems"),
    VOICE("voice: sound system", "SetAudioBackend", 1, "VoiceSystem"),
    VOICE("voice: microphone", "SetCaptureDevice", 1, "VoiceMicrophone"),
    VOICE("voice: headset", "SetHeadsetDevice", 1, "VoiceHeadset"),
    VOICE("voice: speaker", "SetSpeakerDevice", 1, "VoiceSpeaker"),
    VOICE("voice: radio effects", "SetEnableRadioEffects", 1, "VoiceEffects"),
    VOICE("voice: receiver gain", "SetEnableIncomingAgc", 1, "VoiceSwitch"),
    VOICE("voice: HF squelch", "SetEnableHfSquelch", 1, "VoiceSquelch"),
    VOICE("voice: split channels", "SetSplitAudioChannels", 1, "VoiceSwitch"),
    VOICE("voice: radio on", "AddFrequency", 5, "VoiceRadio"),
    VOICE("voice: radio is on", "IsFrequencyActive", 1, "VoiceRadioIsOn"),
    VOICE("voice: radio off", "RemoveFrequency", 1, "VoiceRadioOff"),
    VOICE("voice: receive", "SetRx", 2, "VoiceReceive"),
    VOICE("voice: transmit", "SetTx", 2, "VoiceTransmit"),
    VOICE("voice: key", "SetPtt", 1, "VoiceKey"),
    VOICE("voice: radio volume", "SetRadioGain", 2, "VoiceVolume"),
    VOICE("voice: microphone volume", "SetInputGain", 1, "VoiceMicrophoneVolume"),
    VOICE("voice: position", "SetClientPosition", 4, "VoicePosition"),
    VOICE("voice: end", "Dispose", 0, "VoiceEnd"),

    {"second wall: network", "Vatsim.Network.dll", "Vatsim.Network.FsdSession", "Connect", 3, "NoConnection"},
    {"second wall: login", APP, "Vatsim.Xpilot.Networking.AuthTokenManager", "GetAuthToken", 1, "NoLogin"},
};
const ocr_client ocr_client_patches = {
    APP, "Vatsim.Xpilot.Program", "Main", "Openfsd.Adapter.xpilot", "Openfsd.Adapter.XPilot.Hooks", "Start",
    PATCHES, sizeof PATCHES / sizeof PATCHES[0]
};
