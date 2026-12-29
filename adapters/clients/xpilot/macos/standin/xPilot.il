// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Declarations to compile the glue against, without code: written by tools/refgen (declare). Never shipped.

.assembly extern Avalonia.Controls { .publickeytoken = (C8 D4 84 A7 01 2F 9A 8B) .ver 11:3:22:0 }
.assembly extern CommunityToolkit.Mvvm { .publickeytoken = (4A FF 67 A1 05 54 8E E2) .ver 8:4:0:0 }
.assembly extern System.Net.Http { .publickeytoken = (B0 3F 5F 7F 11 D5 0A 3A) .ver 10:0:0:0 }
.assembly extern System.ObjectModel { .publickeytoken = (B0 3F 5F 7F 11 D5 0A 3A) .ver 10:0:0:0 }
.assembly extern System.Private.CoreLib { .publickeytoken = (7C EC 85 D7 BE A7 79 8E) .ver 10:0:0:0 }
.assembly extern System.Text.Json { .publickeytoken = (CC 7B 13 FF CD 2D DD 51) .ver 10:0:0:0 }
.assembly 'xPilot' { .ver 4:0:0:0 }
.module 'xPilot.dll'

.class public Vatsim.Xpilot.'SourceGenerationContext' extends [System.Text.Json]System.Text.Json.Serialization.'JsonSerializerContext'
{
    .method public hidebysig static specialname class Vatsim.Xpilot.'SourceGenerationContext' 'get_NewDefault'() { ldnull throw }
    .method public hidebysig specialname instance class [System.Text.Json]System.Text.Json.Serialization.Metadata.'JsonTypeInfo`1'<class Vatsim.Xpilot.Config.'AppConfiguration'> 'get_AppConfiguration'() { ldnull throw }
    .property class Vatsim.Xpilot.'SourceGenerationContext' 'NewDefault'() { .get class Vatsim.Xpilot.'SourceGenerationContext' Vatsim.Xpilot.'SourceGenerationContext'::'get_NewDefault'() }
    .property instance class [System.Text.Json]System.Text.Json.Serialization.Metadata.'JsonTypeInfo`1'<class Vatsim.Xpilot.Config.'AppConfiguration'> 'AppConfiguration'() { .get instance class [System.Text.Json]System.Text.Json.Serialization.Metadata.'JsonTypeInfo`1'<class Vatsim.Xpilot.Config.'AppConfiguration'> Vatsim.Xpilot.'SourceGenerationContext'::'get_AppConfiguration'() }
}

.class public Vatsim.Xpilot.Config.'XpilotConfig' extends [System.Private.CoreLib]System.'Object' implements Vatsim.Xpilot.Config.'IXpilotConfig'
{
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
}

.class public interface abstract Vatsim.Xpilot.Config.'IXpilotConfig'
{
    .method public hidebysig newslot abstract virtual specialname instance string 'get_Name'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_Name'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_NameWithAirport'() { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_UserId'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_UserId'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_Password'() { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_PasswordDecrypted'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_PasswordDecrypted'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_HomeAirport'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_HomeAirport'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance class Vatsim.Xpilot.Networking.'ConnectInfo' 'get_RecentConnection'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_RecentConnection'(class Vatsim.Xpilot.Networking.'ConnectInfo' 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_NotificationSoundsAudioDeviceId'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_NotificationSoundsAudioDeviceId'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance bool 'get_AlertPrivateMessage'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_AlertPrivateMessage'(bool 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance bool 'get_AlertRadioMessage'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_AlertRadioMessage'(bool 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance bool 'get_AlertDirectRadioMessage'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_AlertDirectRadioMessage'(bool 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance bool 'get_AlertNetworkBroadcast'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_AlertNetworkBroadcast'(bool 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance bool 'get_AlertSelcalNotification'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_AlertSelcalNotification'(bool 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance bool 'get_AlertDisconnected'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_AlertDisconnected'(bool 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance bool 'get_AutomaticModeC'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_AutomaticModeC'(bool 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance bool 'get_KeepVisible'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_KeepVisible'(bool 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance class Vatsim.Xpilot.Config.'WindowPosition' 'get_MainWindowPosition'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_MainWindowPosition'(class Vatsim.Xpilot.Config.'WindowPosition' 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_AudioBackend'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_AudioBackend'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_CaptureDeviceId'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_CaptureDeviceId'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_HeadsetDeviceId'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_HeadsetDeviceId'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_SpeakerDeviceId'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_SpeakerDeviceId'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance bool 'get_SplitAudioChannels'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_SplitAudioChannels'(bool 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance bool 'get_HfSquelchEnabled'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_HfSquelchEnabled'(bool 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance bool 'get_DisableAudioEffects'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_DisableAudioEffects'(bool 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance bool 'get_IncomingAgcEnabled'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_IncomingAgcEnabled'(bool 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance bool 'get_Com1OnHeadset'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_Com1OnHeadset'(bool 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance bool 'get_Com2OnHeadset'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_Com2OnHeadset'(bool 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance int32 'get_Com1Volume'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_Com1Volume'(int32 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance int32 'get_Com2Volume'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_Com2Volume'(int32 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance int32 'get_MicrophoneGain'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_MicrophoneGain'(int32 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_XplaneAddress'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_XplaneAddress'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance int32 'get_PortNumber'() { }
    .method public hidebysig newslot abstract virtual specialname instance class [System.Private.CoreLib]System.Collections.Generic.'List`1'<string> 'get_VisualMachines'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_VisualMachines'(class [System.Private.CoreLib]System.Collections.Generic.'List`1'<string> 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_MessagesFontFamily'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_MessagesFontFamily'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance float64 'get_MessagesFontSize'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_MessagesFontSize'(float64 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_ControllerListFontFamily'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_ControllerListFontFamily'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance float64 'get_ControllerListFontSize'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_ControllerListFontSize'(float64 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_ServerMessageColor'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_ServerMessageColor'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_IncomingPrivateMessageColor'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_IncomingPrivateMessageColor'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_OutgoingPrivateMessageColor'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_OutgoingPrivateMessageColor'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_IncomingRadioPrimaryMessageColor'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_IncomingRadioPrimaryMessageColor'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_IncomingRadioSecondaryMessageColor'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_IncomingRadioSecondaryMessageColor'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_OutgoingRadioMessageColor'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_OutgoingRadioMessageColor'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_BroadcastMessageColor'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_BroadcastMessageColor'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_WallopMessageColor'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_WallopMessageColor'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_InfoMessageColor'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_InfoMessageColor'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_NotesMessageColor'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_NotesMessageColor'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_WarningMessageColor'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_WarningMessageColor'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_ErrorMessageColor'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_ErrorMessageColor'(string 'value') { }
    .method public hidebysig newslot abstract virtual specialname instance bool 'get_IsConfigRequired'() { }
    .method public hidebysig newslot abstract virtual specialname instance valuetype Vatsim.Xpilot.Updates.'UpdateChannel' 'get_ReleaseChannel'() { }
    .method public hidebysig newslot abstract virtual specialname instance void 'set_ReleaseChannel'(valuetype Vatsim.Xpilot.Updates.'UpdateChannel' 'value') { }
    .method public hidebysig newslot abstract virtual instance void 'LoadConfig'() { }
    .method public hidebysig newslot abstract virtual instance void 'SaveConfig'() { }
    .property instance string 'Name'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_Name'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_Name'(string) }
    .property instance string 'NameWithAirport'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_NameWithAirport'() }
    .property instance string 'UserId'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_UserId'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_UserId'(string) }
    .property instance string 'Password'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_Password'() }
    .property instance string 'PasswordDecrypted'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_PasswordDecrypted'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_PasswordDecrypted'(string) }
    .property instance string 'HomeAirport'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_HomeAirport'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_HomeAirport'(string) }
    .property instance class Vatsim.Xpilot.Networking.'ConnectInfo' 'RecentConnection'() { .get instance class Vatsim.Xpilot.Networking.'ConnectInfo' Vatsim.Xpilot.Config.'IXpilotConfig'::'get_RecentConnection'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_RecentConnection'(class Vatsim.Xpilot.Networking.'ConnectInfo') }
    .property instance string 'NotificationSoundsAudioDeviceId'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_NotificationSoundsAudioDeviceId'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_NotificationSoundsAudioDeviceId'(string) }
    .property instance bool 'AlertPrivateMessage'() { .get instance bool Vatsim.Xpilot.Config.'IXpilotConfig'::'get_AlertPrivateMessage'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_AlertPrivateMessage'(bool) }
    .property instance bool 'AlertRadioMessage'() { .get instance bool Vatsim.Xpilot.Config.'IXpilotConfig'::'get_AlertRadioMessage'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_AlertRadioMessage'(bool) }
    .property instance bool 'AlertDirectRadioMessage'() { .get instance bool Vatsim.Xpilot.Config.'IXpilotConfig'::'get_AlertDirectRadioMessage'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_AlertDirectRadioMessage'(bool) }
    .property instance bool 'AlertNetworkBroadcast'() { .get instance bool Vatsim.Xpilot.Config.'IXpilotConfig'::'get_AlertNetworkBroadcast'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_AlertNetworkBroadcast'(bool) }
    .property instance bool 'AlertSelcalNotification'() { .get instance bool Vatsim.Xpilot.Config.'IXpilotConfig'::'get_AlertSelcalNotification'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_AlertSelcalNotification'(bool) }
    .property instance bool 'AlertDisconnected'() { .get instance bool Vatsim.Xpilot.Config.'IXpilotConfig'::'get_AlertDisconnected'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_AlertDisconnected'(bool) }
    .property instance bool 'AutomaticModeC'() { .get instance bool Vatsim.Xpilot.Config.'IXpilotConfig'::'get_AutomaticModeC'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_AutomaticModeC'(bool) }
    .property instance bool 'KeepVisible'() { .get instance bool Vatsim.Xpilot.Config.'IXpilotConfig'::'get_KeepVisible'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_KeepVisible'(bool) }
    .property instance class Vatsim.Xpilot.Config.'WindowPosition' 'MainWindowPosition'() { .get instance class Vatsim.Xpilot.Config.'WindowPosition' Vatsim.Xpilot.Config.'IXpilotConfig'::'get_MainWindowPosition'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_MainWindowPosition'(class Vatsim.Xpilot.Config.'WindowPosition') }
    .property instance string 'AudioBackend'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_AudioBackend'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_AudioBackend'(string) }
    .property instance string 'CaptureDeviceId'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_CaptureDeviceId'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_CaptureDeviceId'(string) }
    .property instance string 'HeadsetDeviceId'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_HeadsetDeviceId'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_HeadsetDeviceId'(string) }
    .property instance string 'SpeakerDeviceId'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_SpeakerDeviceId'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_SpeakerDeviceId'(string) }
    .property instance bool 'SplitAudioChannels'() { .get instance bool Vatsim.Xpilot.Config.'IXpilotConfig'::'get_SplitAudioChannels'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_SplitAudioChannels'(bool) }
    .property instance bool 'HfSquelchEnabled'() { .get instance bool Vatsim.Xpilot.Config.'IXpilotConfig'::'get_HfSquelchEnabled'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_HfSquelchEnabled'(bool) }
    .property instance bool 'DisableAudioEffects'() { .get instance bool Vatsim.Xpilot.Config.'IXpilotConfig'::'get_DisableAudioEffects'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_DisableAudioEffects'(bool) }
    .property instance bool 'IncomingAgcEnabled'() { .get instance bool Vatsim.Xpilot.Config.'IXpilotConfig'::'get_IncomingAgcEnabled'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_IncomingAgcEnabled'(bool) }
    .property instance bool 'Com1OnHeadset'() { .get instance bool Vatsim.Xpilot.Config.'IXpilotConfig'::'get_Com1OnHeadset'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_Com1OnHeadset'(bool) }
    .property instance bool 'Com2OnHeadset'() { .get instance bool Vatsim.Xpilot.Config.'IXpilotConfig'::'get_Com2OnHeadset'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_Com2OnHeadset'(bool) }
    .property instance int32 'Com1Volume'() { .get instance int32 Vatsim.Xpilot.Config.'IXpilotConfig'::'get_Com1Volume'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_Com1Volume'(int32) }
    .property instance int32 'Com2Volume'() { .get instance int32 Vatsim.Xpilot.Config.'IXpilotConfig'::'get_Com2Volume'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_Com2Volume'(int32) }
    .property instance int32 'MicrophoneGain'() { .get instance int32 Vatsim.Xpilot.Config.'IXpilotConfig'::'get_MicrophoneGain'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_MicrophoneGain'(int32) }
    .property instance string 'XplaneAddress'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_XplaneAddress'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_XplaneAddress'(string) }
    .property instance int32 'PortNumber'() { .get instance int32 Vatsim.Xpilot.Config.'IXpilotConfig'::'get_PortNumber'() }
    .property instance class [System.Private.CoreLib]System.Collections.Generic.'List`1'<string> 'VisualMachines'() { .get instance class [System.Private.CoreLib]System.Collections.Generic.'List`1'<string> Vatsim.Xpilot.Config.'IXpilotConfig'::'get_VisualMachines'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_VisualMachines'(class [System.Private.CoreLib]System.Collections.Generic.'List`1'<string>) }
    .property instance string 'MessagesFontFamily'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_MessagesFontFamily'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_MessagesFontFamily'(string) }
    .property instance float64 'MessagesFontSize'() { .get instance float64 Vatsim.Xpilot.Config.'IXpilotConfig'::'get_MessagesFontSize'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_MessagesFontSize'(float64) }
    .property instance string 'ControllerListFontFamily'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_ControllerListFontFamily'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_ControllerListFontFamily'(string) }
    .property instance float64 'ControllerListFontSize'() { .get instance float64 Vatsim.Xpilot.Config.'IXpilotConfig'::'get_ControllerListFontSize'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_ControllerListFontSize'(float64) }
    .property instance string 'ServerMessageColor'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_ServerMessageColor'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_ServerMessageColor'(string) }
    .property instance string 'IncomingPrivateMessageColor'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_IncomingPrivateMessageColor'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_IncomingPrivateMessageColor'(string) }
    .property instance string 'OutgoingPrivateMessageColor'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_OutgoingPrivateMessageColor'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_OutgoingPrivateMessageColor'(string) }
    .property instance string 'IncomingRadioPrimaryMessageColor'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_IncomingRadioPrimaryMessageColor'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_IncomingRadioPrimaryMessageColor'(string) }
    .property instance string 'IncomingRadioSecondaryMessageColor'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_IncomingRadioSecondaryMessageColor'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_IncomingRadioSecondaryMessageColor'(string) }
    .property instance string 'OutgoingRadioMessageColor'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_OutgoingRadioMessageColor'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_OutgoingRadioMessageColor'(string) }
    .property instance string 'BroadcastMessageColor'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_BroadcastMessageColor'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_BroadcastMessageColor'(string) }
    .property instance string 'WallopMessageColor'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_WallopMessageColor'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_WallopMessageColor'(string) }
    .property instance string 'InfoMessageColor'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_InfoMessageColor'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_InfoMessageColor'(string) }
    .property instance string 'NotesMessageColor'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_NotesMessageColor'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_NotesMessageColor'(string) }
    .property instance string 'WarningMessageColor'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_WarningMessageColor'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_WarningMessageColor'(string) }
    .property instance string 'ErrorMessageColor'() { .get instance string Vatsim.Xpilot.Config.'IXpilotConfig'::'get_ErrorMessageColor'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_ErrorMessageColor'(string) }
    .property instance bool 'IsConfigRequired'() { .get instance bool Vatsim.Xpilot.Config.'IXpilotConfig'::'get_IsConfigRequired'() }
    .property instance valuetype Vatsim.Xpilot.Updates.'UpdateChannel' 'ReleaseChannel'() { .get instance valuetype Vatsim.Xpilot.Updates.'UpdateChannel' Vatsim.Xpilot.Config.'IXpilotConfig'::'get_ReleaseChannel'() .set instance void Vatsim.Xpilot.Config.'IXpilotConfig'::'set_ReleaseChannel'(valuetype Vatsim.Xpilot.Updates.'UpdateChannel') }
}

.class public Vatsim.Xpilot.Config.'WindowPosition' extends [System.Private.CoreLib]System.'Object'
{
}

.class public Vatsim.Xpilot.Config.'AppConfiguration' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname instance string 'get_AircraftTypesUrl'() { ldnull throw }
    .method public hidebysig specialname instance int32 'get_AircraftTypesSerial'() { ldnull throw }
    .method public hidebysig static specialname bool 'op_Inequality'(class Vatsim.Xpilot.Config.'AppConfiguration' 'left', class Vatsim.Xpilot.Config.'AppConfiguration' 'right') { ldnull throw }
    .property instance string 'AircraftTypesUrl'() { .get instance string Vatsim.Xpilot.Config.'AppConfiguration'::'get_AircraftTypesUrl'() }
    .property instance int32 'AircraftTypesSerial'() { .get instance int32 Vatsim.Xpilot.Config.'AppConfiguration'::'get_AircraftTypesSerial'() }
}

.class public interface abstract Vatsim.Xpilot.Config.'IAppConfigurationProvider'
{
    .method public hidebysig newslot abstract virtual specialname instance string 'get_ConfigurationUrl'() { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_VersionUrl'() { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_MetarUrl'() { }
    .method public hidebysig newslot abstract virtual specialname instance string 'get_AircraftTypesUrl'() { }
    .method public hidebysig newslot abstract virtual specialname instance int32 'get_AircraftTypesSerial'() { }
    .method public hidebysig newslot abstract virtual instance class [System.Private.CoreLib]System.Threading.Tasks.'Task' 'Initialize'() { }
    .property instance string 'ConfigurationUrl'() { .get instance string Vatsim.Xpilot.Config.'IAppConfigurationProvider'::'get_ConfigurationUrl'() }
    .property instance string 'VersionUrl'() { .get instance string Vatsim.Xpilot.Config.'IAppConfigurationProvider'::'get_VersionUrl'() }
    .property instance string 'MetarUrl'() { .get instance string Vatsim.Xpilot.Config.'IAppConfigurationProvider'::'get_MetarUrl'() }
    .property instance string 'AircraftTypesUrl'() { .get instance string Vatsim.Xpilot.Config.'IAppConfigurationProvider'::'get_AircraftTypesUrl'() }
    .property instance int32 'AircraftTypesSerial'() { .get instance int32 Vatsim.Xpilot.Config.'IAppConfigurationProvider'::'get_AircraftTypesSerial'() }
}

.class public Vatsim.Xpilot.Events.'PlaneDeleted' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string 'Callsign') { ldnull throw }
}

.class public Vatsim.Xpilot.Events.'MessagePosted' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string 'Message', [opt] valuetype Vatsim.Xpilot.Ui.MessagesArea.'MessageType' 'Type', [opt] bool 'PublishToXplane') { .param [2] = int32(8) .param [3] = bool(false) ldnull throw }
}

.class public Vatsim.Xpilot.Events.'MetarReceived' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string 'Metar') { ldnull throw }
}

.class public Vatsim.Xpilot.Events.'SimDataChanged' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname instance class Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto' 'get_Data'() { ldnull throw }
    .property instance class Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto' 'Data'() { .get instance class Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto' Vatsim.Xpilot.Events.'SimDataChanged'::'get_Data'() }
}

.class public Vatsim.Xpilot.Events.'ForceDisconnect' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname instance string 'get_Reason'() { ldnull throw }
    .property instance string 'Reason'() { .get instance string Vatsim.Xpilot.Events.'ForceDisconnect'::'get_Reason'() }
}

.class public Vatsim.Xpilot.Events.'RequestRealName' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname instance string 'get_Callsign'() { ldnull throw }
    .property instance string 'Callsign'() { .get instance string Vatsim.Xpilot.Events.'RequestRealName'::'get_Callsign'() }
}

.class public Vatsim.Xpilot.Events.'NetworkConnected' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string 'Callsign', bool 'IsObserver', bool 'IsTowerView', string 'Selcal') { ldnull throw }
}

.class public Vatsim.Xpilot.Events.'RadioMessageSent' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname instance string 'get_Message'() { ldnull throw }
    .property instance string 'Message'() { .get instance string Vatsim.Xpilot.Events.'RadioMessageSent'::'get_Message'() }
}

.class public Vatsim.Xpilot.Events.'RealNameReceived' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string 'From', string 'Name') { ldnull throw }
}

.class public Vatsim.Xpilot.Events.'StartChatSession' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string 'To') { ldnull throw }
}

.class public Vatsim.Xpilot.Events.'DeleteAtcReceived' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string 'From') { ldnull throw }
}

.class public Vatsim.Xpilot.Events.'PrivateMessageSent' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname instance string 'get_To'() { ldnull throw }
    .method public hidebysig specialname instance string 'get_Message'() { ldnull throw }
    .property instance string 'To'() { .get instance string Vatsim.Xpilot.Events.'PrivateMessageSent'::'get_To'() }
    .property instance string 'Message'() { .get instance string Vatsim.Xpilot.Events.'PrivateMessageSent'::'get_Message'() }
}

.class public Vatsim.Xpilot.Events.'AtcPositionReceived' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string 'From', int32 'Frequency', float64 'Lat', float64 'Lon') { ldnull throw }
}

.class public Vatsim.Xpilot.Events.'NetworkDisconnected' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
}

.class public Vatsim.Xpilot.Events.'SelcalAlertReceived' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string 'From', class [System.Private.CoreLib]System.Collections.Generic.'List`1'<int32> 'Frequencies') { ldnull throw }
}

.class public Vatsim.Xpilot.Events.'AircraftInfoReceived' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string 'From', string 'TypeCode', string 'Airline') { ldnull throw }
}

.class public Vatsim.Xpilot.Events.'ServerMessageReceived' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string 'Message') { ldnull throw }
}

.class public Vatsim.Xpilot.Events.'ControllerAtisReceived' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string 'From', class [System.Private.CoreLib]System.Collections.Generic.'List`1'<string> 'Lines') { ldnull throw }
}

.class public Vatsim.Xpilot.Events.'PrivateMessageReceived' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string 'From', string 'Message') { ldnull throw }
}

.class public Vatsim.Xpilot.Events.'RadioStackStateChanged' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname instance class Vatsim.Xpilot.Networking.Aircraft.'RadioStackState' 'get_RadioStack'() { ldnull throw }
    .property instance class Vatsim.Xpilot.Networking.Aircraft.'RadioStackState' 'RadioStack'() { .get instance class Vatsim.Xpilot.Networking.Aircraft.'RadioStackState' Vatsim.Xpilot.Events.'RadioStackStateChanged'::'get_RadioStack'() }
}

.class public Vatsim.Xpilot.Events.'BroadcastMessageReceived' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string 'From', string 'Message') { ldnull throw }
}

.class public Vatsim.Xpilot.Events.'SimConnectionStateChanged' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname instance bool 'get_Connected'() { ldnull throw }
    .property instance bool 'Connected'() { .get instance bool Vatsim.Xpilot.Events.'SimConnectionStateChanged'::'get_Connected'() }
}

.class public Vatsim.Xpilot.Events.'FastPositionUpdateReceived' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string 'From', class Vatsim.Xpilot.Networking.Aircraft.'AircraftVisualState' 'VisualState', valuetype Vatsim.Xpilot.Networking.Aircraft.'VelocityVector' 'PositionalVelocityVector', valuetype Vatsim.Xpilot.Networking.Aircraft.'VelocityVector' 'RotationalVectorVelocity') { ldnull throw }
}

.class public Vatsim.Xpilot.Events.'SlowPositionUpdateReceived' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string 'From', class Vatsim.Xpilot.Networking.Aircraft.'AircraftVisualState' 'VisualState', float64 'GroundSpeed') { ldnull throw }
}

.class public Vatsim.Xpilot.Events.'IncomingRadioMessageReceived' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(int32[] 'Frequencies', string 'From', string 'Message') { ldnull throw }
}

.class public Vatsim.Xpilot.Events.'NetworkConnectionStateChanged' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(valuetype Vatsim.Xpilot.Networking.'NetworkConnectionStatus' 'Status') { ldnull throw }
}

.class public Vatsim.Xpilot.Events.'AircraftConfigurationInfoReceived' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string 'From', string 'Configuration') { ldnull throw }
}

.class public Vatsim.Xpilot.Events.'ClientCapabilitiesResponseReceived' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string 'From', string 'Data') { ldnull throw }
}

.class public Vatsim.Xpilot.Events.EventBus.'EventBus' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig static specialname class Vatsim.Xpilot.Events.EventBus.'EventBus' 'get_Instance'() { ldnull throw }
    .method public hidebysig newslot final virtual instance class [System.Private.CoreLib]System.'IDisposable' 'Subscribe'(class [System.Private.CoreLib]System.'Type' 'messageType', class [System.Private.CoreLib]System.'Action`1'<object> 'handler') { ldnull throw }
    .method public hidebysig newslot final virtual instance void 'Publish'(object 'message') { ldnull throw }
    .method public hidebysig instance void 'Notify'(string 'notification', [opt] valuetype Vatsim.Xpilot.Ui.MessagesArea.'MessageType' 'type', [opt] bool 'publishToXplane') { .param [2] = int32(8) .param [3] = bool(false) ldnull throw }
    .property class Vatsim.Xpilot.Events.EventBus.'EventBus' 'Instance'() { .get class Vatsim.Xpilot.Events.EventBus.'EventBus' Vatsim.Xpilot.Events.EventBus.'EventBus'::'get_Instance'() }
}

.class public Vatsim.Xpilot.Io.'Downloader' extends [System.Private.CoreLib]System.'Object' implements Vatsim.Xpilot.Io.'IDownloader'
{
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
    .method public hidebysig newslot final virtual instance class [System.Private.CoreLib]System.Threading.Tasks.'Task`1'<string> 'DownloadStringAsync'(string 'url') { ldnull throw }
}

.class public interface abstract Vatsim.Xpilot.Io.'IDownloader'
{
    .method public hidebysig newslot abstract virtual instance class [System.Private.CoreLib]System.Threading.Tasks.'Task`1'<string> 'DownloadStringAsync'(string 'url') { }
    .method public hidebysig newslot abstract virtual instance class [System.Private.CoreLib]System.Threading.Tasks.'Task' 'DownloadFileAsync'(string 'url', string 'path', class [System.Private.CoreLib]System.'IProgress`1'<int32> 'progress') { }
    .method public hidebysig newslot abstract virtual instance class [System.Private.CoreLib]System.Threading.Tasks.'Task`1'<class [System.Net.Http]System.Net.Http.'HttpResponseMessage'> 'PostJsonResponse'(string 'url', string 'jsonContent', [opt] string 'jwtToken', [opt] valuetype [System.Private.CoreLib]System.'Nullable`1'<valuetype [System.Private.CoreLib]System.Threading.'CancellationToken'> 'cancellationToken') { .param [3] = nullref .param [4] = nullref }
}

.class public abstract sealed Vatsim.Xpilot.Io.'PathProvider' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig static specialname string 'get_TypeCodesSerialPath'() { ldnull throw }
    .property string 'TypeCodesSerialPath'() { .get string Vatsim.Xpilot.Io.'PathProvider'::'get_TypeCodesSerialPath'() }
}

.class public abstract sealed Vatsim.Xpilot.Networking.'SelcalCode' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig static string 'Normalize'(string 'code') { ldnull throw }
    .method public hidebysig static bool 'TryParseMessage'(string 'message', [out] string& 'code') { ldnull throw }
}

.class public Vatsim.Xpilot.Networking.'ConnectInfo' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
    .method public hidebysig specialname instance string 'get_Callsign'() { ldnull throw }
    .method public hidebysig specialname instance void 'set_Callsign'(string 'value') { ldnull throw }
    .method public hidebysig specialname instance string 'get_TypeCode'() { ldnull throw }
    .method public hidebysig specialname instance void 'set_TypeCode'(string 'value') { ldnull throw }
    .method public hidebysig specialname instance string 'get_SelCalCode'() { ldnull throw }
    .method public hidebysig specialname instance void 'set_SelCalCode'(string 'value') { ldnull throw }
    .method public hidebysig specialname instance bool 'get_ObserverMode'() { ldnull throw }
    .method public hidebysig specialname instance void 'set_ObserverMode'(bool 'value') { ldnull throw }
    .method public hidebysig specialname instance bool 'get_TowerViewMode'() { ldnull throw }
    .method public hidebysig specialname instance void 'set_TowerViewMode'(bool 'value') { ldnull throw }
    .property instance string 'Callsign'() { .get instance string Vatsim.Xpilot.Networking.'ConnectInfo'::'get_Callsign'() .set instance void Vatsim.Xpilot.Networking.'ConnectInfo'::'set_Callsign'(string) }
    .property instance string 'TypeCode'() { .get instance string Vatsim.Xpilot.Networking.'ConnectInfo'::'get_TypeCode'() .set instance void Vatsim.Xpilot.Networking.'ConnectInfo'::'set_TypeCode'(string) }
    .property instance string 'SelCalCode'() { .get instance string Vatsim.Xpilot.Networking.'ConnectInfo'::'get_SelCalCode'() .set instance void Vatsim.Xpilot.Networking.'ConnectInfo'::'set_SelCalCode'(string) }
    .property instance bool 'ObserverMode'() { .get instance bool Vatsim.Xpilot.Networking.'ConnectInfo'::'get_ObserverMode'() .set instance void Vatsim.Xpilot.Networking.'ConnectInfo'::'set_ObserverMode'(bool) }
    .property instance bool 'TowerViewMode'() { .get instance bool Vatsim.Xpilot.Networking.'ConnectInfo'::'get_TowerViewMode'() .set instance void Vatsim.Xpilot.Networking.'ConnectInfo'::'set_TowerViewMode'(bool) }
}

.class public interface abstract Vatsim.Xpilot.Networking.'INetworkManager'
{
    .method public hidebysig newslot abstract virtual specialname instance string 'get_Callsign'() { }
    .method public hidebysig newslot abstract virtual specialname instance bool 'get_IsConnected'() { }
    .method public hidebysig newslot abstract virtual specialname instance bool 'get_IsTowerViewMode'() { }
    .method public hidebysig newslot abstract virtual instance class [System.Private.CoreLib]System.Threading.Tasks.'Task' 'Connect'(string 'callsign', string 'typeCode', string 'selcal', [opt] bool 'observer') { .param [4] = bool(false) }
    .method public hidebysig newslot abstract virtual instance class [System.Private.CoreLib]System.Threading.Tasks.'Task' 'ConnectTowerView'() { }
    .method public hidebysig newslot abstract virtual instance void 'Disconnect'() { }
    .method public hidebysig newslot abstract virtual instance void 'SendAircraftInfoRequest'(string 'callsign') { }
    .method public hidebysig newslot abstract virtual instance void 'RequestClientCapabilities'(string 'callsign') { }
    .method public hidebysig newslot abstract virtual instance void 'SendOurCapabilities'(string 'callsign') { }
    .method public hidebysig newslot abstract virtual instance void 'SendAircraftConfigRequest'(string 'callsign') { }
    .method public hidebysig newslot abstract virtual instance void 'SendAcconfigUpdate'(class Vatsim.Xpilot.Networking.Aircraft.Configuration.'AircraftConfiguration' 'config') { }
    .method public hidebysig newslot abstract virtual instance void 'SendAcconfigUpdate'(string 'to', class Vatsim.Xpilot.Networking.Aircraft.Configuration.'AircraftConfiguration' 'config') { }
    .method public hidebysig newslot abstract virtual instance void 'RequestRealName'(string 'callsign') { }
    .method public hidebysig newslot abstract virtual instance void 'RequestAtis'(string 'callsign') { }
    .method public hidebysig newslot abstract virtual instance void 'SendWallop'(string 'message') { }
    .property instance string 'Callsign'() { .get instance string Vatsim.Xpilot.Networking.'INetworkManager'::'get_Callsign'() }
    .property instance bool 'IsConnected'() { .get instance bool Vatsim.Xpilot.Networking.'INetworkManager'::'get_IsConnected'() }
    .property instance bool 'IsTowerViewMode'() { .get instance bool Vatsim.Xpilot.Networking.'INetworkManager'::'get_IsTowerViewMode'() }
}

.class public interface abstract Vatsim.Xpilot.Networking.'IAuthTokenManager'
{
    .method public hidebysig newslot abstract virtual specialname instance string 'get_AuthToken'() { }
    .method public hidebysig newslot abstract virtual instance class [System.Private.CoreLib]System.Threading.Tasks.'Task`1'<string> 'GetAuthToken'([opt] valuetype [System.Private.CoreLib]System.Threading.'CancellationToken' 'cancellationToken') { .param [1] = nullref }
    .property instance string 'AuthToken'() { .get instance string Vatsim.Xpilot.Networking.'IAuthTokenManager'::'get_AuthToken'() }
}

.class public sealed Vatsim.Xpilot.Networking.'NetworkConnectionStatus' extends [System.Private.CoreLib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype Vatsim.Xpilot.Networking.'NetworkConnectionStatus' 'Disconnected' = int32(0)
    .field public static literal valuetype Vatsim.Xpilot.Networking.'NetworkConnectionStatus' 'Connecting' = int32(1)
    .field public static literal valuetype Vatsim.Xpilot.Networking.'NetworkConnectionStatus' 'Connected' = int32(2)
}

.class public interface abstract Vatsim.Xpilot.Networking.Aip.'ICtafHandler'
{
    .method public hidebysig newslot abstract virtual instance class [System.Private.CoreLib]System.Threading.Tasks.'Task' 'GetCtafAsync'(string 'airportId') { }
}

.class public sealed Vatsim.Xpilot.Networking.Aircraft.'VelocityVector' extends [System.Private.CoreLib]System.'ValueType'
{
    .field public float64 'X'
    .field public float64 'Y'
    .field public float64 'Z'
}

.class public Vatsim.Xpilot.Networking.Aircraft.'RadioStackState' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname instance bool 'get_AvionicsPowerOn'() { ldnull throw }
    .method public hidebysig specialname instance int32 'get_Com1Frequency'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_Com1TxEnabled'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_Com1RxEnabled'() { ldnull throw }
    .method public hidebysig specialname instance int32 'get_Com2Frequency'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_Com2TxEnabled'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_Com2RxEnabled'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_SelcalMuteOverride'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_OverrideRadioPower'() { ldnull throw }
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
    .property instance bool 'AvionicsPowerOn'() { .get instance bool Vatsim.Xpilot.Networking.Aircraft.'RadioStackState'::'get_AvionicsPowerOn'() }
    .property instance int32 'Com1Frequency'() { .get instance int32 Vatsim.Xpilot.Networking.Aircraft.'RadioStackState'::'get_Com1Frequency'() }
    .property instance bool 'Com1TxEnabled'() { .get instance bool Vatsim.Xpilot.Networking.Aircraft.'RadioStackState'::'get_Com1TxEnabled'() }
    .property instance bool 'Com1RxEnabled'() { .get instance bool Vatsim.Xpilot.Networking.Aircraft.'RadioStackState'::'get_Com1RxEnabled'() }
    .property instance int32 'Com2Frequency'() { .get instance int32 Vatsim.Xpilot.Networking.Aircraft.'RadioStackState'::'get_Com2Frequency'() }
    .property instance bool 'Com2TxEnabled'() { .get instance bool Vatsim.Xpilot.Networking.Aircraft.'RadioStackState'::'get_Com2TxEnabled'() }
    .property instance bool 'Com2RxEnabled'() { .get instance bool Vatsim.Xpilot.Networking.Aircraft.'RadioStackState'::'get_Com2RxEnabled'() }
    .property instance bool 'SelcalMuteOverride'() { .get instance bool Vatsim.Xpilot.Networking.Aircraft.'RadioStackState'::'get_SelcalMuteOverride'() }
    .property instance bool 'OverrideRadioPower'() { .get instance bool Vatsim.Xpilot.Networking.Aircraft.'RadioStackState'::'get_OverrideRadioPower'() }
}

.class public Vatsim.Xpilot.Networking.Aircraft.'AircraftVisualState' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname instance void 'set_Latitude'(float64 'value') { ldnull throw }
    .method public hidebysig specialname instance void 'set_Longitude'(float64 'value') { ldnull throw }
    .method public hidebysig specialname instance void 'set_Altitude'(float64 'value') { ldnull throw }
    .method public hidebysig specialname instance void 'set_AltitudeAgl'(float64 'value') { ldnull throw }
    .method public hidebysig specialname instance void 'set_Pitch'(float64 'value') { ldnull throw }
    .method public hidebysig specialname instance void 'set_Heading'(float64 'value') { ldnull throw }
    .method public hidebysig specialname instance void 'set_Bank'(float64 'value') { ldnull throw }
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
    .property instance float64 'Latitude'() { .set instance void Vatsim.Xpilot.Networking.Aircraft.'AircraftVisualState'::'set_Latitude'(float64) }
    .property instance float64 'Longitude'() { .set instance void Vatsim.Xpilot.Networking.Aircraft.'AircraftVisualState'::'set_Longitude'(float64) }
    .property instance float64 'Altitude'() { .set instance void Vatsim.Xpilot.Networking.Aircraft.'AircraftVisualState'::'set_Altitude'(float64) }
    .property instance float64 'AltitudeAgl'() { .set instance void Vatsim.Xpilot.Networking.Aircraft.'AircraftVisualState'::'set_AltitudeAgl'(float64) }
    .property instance float64 'Pitch'() { .set instance void Vatsim.Xpilot.Networking.Aircraft.'AircraftVisualState'::'set_Pitch'(float64) }
    .property instance float64 'Heading'() { .set instance void Vatsim.Xpilot.Networking.Aircraft.'AircraftVisualState'::'set_Heading'(float64) }
    .property instance float64 'Bank'() { .set instance void Vatsim.Xpilot.Networking.Aircraft.'AircraftVisualState'::'set_Bank'(float64) }
}

.class public Vatsim.Xpilot.Networking.Aircraft.Configuration.'AircraftConfiguration' extends [System.Private.CoreLib]System.'Object'
{
}

.class public Vatsim.Xpilot.Networking.Aircraft.Configuration.'AircraftConfigurationInfo' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
    .method public hidebysig specialname instance void 'set_Request'(string 'value') { ldnull throw }
    .method public hidebysig specialname instance void 'set_Config'(class Vatsim.Xpilot.Networking.Aircraft.Configuration.'AircraftConfiguration' 'value') { ldnull throw }
    .method public hidebysig instance string 'ToJson'() { ldnull throw }
    .property instance string 'Request'() { .set instance void Vatsim.Xpilot.Networking.Aircraft.Configuration.'AircraftConfigurationInfo'::'set_Request'(string) }
    .property instance class Vatsim.Xpilot.Networking.Aircraft.Configuration.'AircraftConfiguration' 'Config'() { .set instance void Vatsim.Xpilot.Networking.Aircraft.Configuration.'AircraftConfigurationInfo'::'set_Config'(class Vatsim.Xpilot.Networking.Aircraft.Configuration.'AircraftConfiguration') }
}

.class public Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname instance int32 'get_TransponderMode'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_IsTransponderIdenting'() { ldnull throw }
    .method public hidebysig specialname instance int32 'get_TransponderCode'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_BeaconLightsOn'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_LandingLightsOn'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_TaxiLightsOn'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_NavLightsOn'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_StrobeLightsOn'() { ldnull throw }
    .method public hidebysig specialname instance float64 'get_Latitude'() { ldnull throw }
    .method public hidebysig specialname instance float64 'get_Longitude'() { ldnull throw }
    .method public hidebysig specialname instance float64 'get_Elevation'() { ldnull throw }
    .method public hidebysig specialname instance float64 'get_Agl'() { ldnull throw }
    .method public hidebysig specialname instance float64 'get_PressureAltitude'() { ldnull throw }
    .method public hidebysig specialname instance float64 'get_BarometerSeaLevel'() { ldnull throw }
    .method public hidebysig specialname instance float64 'get_AltimeterTemperatureError'() { ldnull throw }
    .method public hidebysig specialname instance float64 'get_Theta'() { ldnull throw }
    .method public hidebysig specialname instance float64 'get_Psi'() { ldnull throw }
    .method public hidebysig specialname instance float64 'get_Phi'() { ldnull throw }
    .method public hidebysig specialname instance float64 'get_LocalVx'() { ldnull throw }
    .method public hidebysig specialname instance float64 'get_LocalVy'() { ldnull throw }
    .method public hidebysig specialname instance float64 'get_LocalVz'() { ldnull throw }
    .method public hidebysig specialname instance float64 'get_QRad'() { ldnull throw }
    .method public hidebysig specialname instance float64 'get_RRad'() { ldnull throw }
    .method public hidebysig specialname instance float64 'get_PRad'() { ldnull throw }
    .method public hidebysig specialname instance int32 'get_EngineCount'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_Engine1Running'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_Engine2Running'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_Engine3Running'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_Engine4Running'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_Engine1ReverseThrust'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_Engine2ReverseThrust'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_Engine3ReverseThrust'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_Engine4ReverseThrust'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_OnGround'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_GearDown'() { ldnull throw }
    .method public hidebysig specialname instance float64 'get_FlapsRatio'() { ldnull throw }
    .method public hidebysig specialname instance float64 'get_SpeedbrakeRatio'() { ldnull throw }
    .method public hidebysig specialname instance bool 'get_Paused'() { ldnull throw }
    .method public hidebysig specialname instance int32 'get_XplaneVersionNumber'() { ldnull throw }
    .property instance int32 'TransponderMode'() { .get instance int32 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_TransponderMode'() }
    .property instance bool 'IsTransponderIdenting'() { .get instance bool Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_IsTransponderIdenting'() }
    .property instance int32 'TransponderCode'() { .get instance int32 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_TransponderCode'() }
    .property instance bool 'BeaconLightsOn'() { .get instance bool Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_BeaconLightsOn'() }
    .property instance bool 'LandingLightsOn'() { .get instance bool Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_LandingLightsOn'() }
    .property instance bool 'TaxiLightsOn'() { .get instance bool Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_TaxiLightsOn'() }
    .property instance bool 'NavLightsOn'() { .get instance bool Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_NavLightsOn'() }
    .property instance bool 'StrobeLightsOn'() { .get instance bool Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_StrobeLightsOn'() }
    .property instance float64 'Latitude'() { .get instance float64 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_Latitude'() }
    .property instance float64 'Longitude'() { .get instance float64 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_Longitude'() }
    .property instance float64 'Elevation'() { .get instance float64 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_Elevation'() }
    .property instance float64 'Agl'() { .get instance float64 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_Agl'() }
    .property instance float64 'PressureAltitude'() { .get instance float64 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_PressureAltitude'() }
    .property instance float64 'BarometerSeaLevel'() { .get instance float64 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_BarometerSeaLevel'() }
    .property instance float64 'AltimeterTemperatureError'() { .get instance float64 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_AltimeterTemperatureError'() }
    .property instance float64 'Theta'() { .get instance float64 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_Theta'() }
    .property instance float64 'Psi'() { .get instance float64 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_Psi'() }
    .property instance float64 'Phi'() { .get instance float64 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_Phi'() }
    .property instance float64 'LocalVx'() { .get instance float64 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_LocalVx'() }
    .property instance float64 'LocalVy'() { .get instance float64 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_LocalVy'() }
    .property instance float64 'LocalVz'() { .get instance float64 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_LocalVz'() }
    .property instance float64 'QRad'() { .get instance float64 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_QRad'() }
    .property instance float64 'RRad'() { .get instance float64 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_RRad'() }
    .property instance float64 'PRad'() { .get instance float64 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_PRad'() }
    .property instance int32 'EngineCount'() { .get instance int32 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_EngineCount'() }
    .property instance bool 'Engine1Running'() { .get instance bool Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_Engine1Running'() }
    .property instance bool 'Engine2Running'() { .get instance bool Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_Engine2Running'() }
    .property instance bool 'Engine3Running'() { .get instance bool Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_Engine3Running'() }
    .property instance bool 'Engine4Running'() { .get instance bool Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_Engine4Running'() }
    .property instance bool 'Engine1ReverseThrust'() { .get instance bool Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_Engine1ReverseThrust'() }
    .property instance bool 'Engine2ReverseThrust'() { .get instance bool Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_Engine2ReverseThrust'() }
    .property instance bool 'Engine3ReverseThrust'() { .get instance bool Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_Engine3ReverseThrust'() }
    .property instance bool 'Engine4ReverseThrust'() { .get instance bool Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_Engine4ReverseThrust'() }
    .property instance bool 'OnGround'() { .get instance bool Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_OnGround'() }
    .property instance bool 'GearDown'() { .get instance bool Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_GearDown'() }
    .property instance float64 'FlapsRatio'() { .get instance float64 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_FlapsRatio'() }
    .property instance float64 'SpeedbrakeRatio'() { .get instance float64 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_SpeedbrakeRatio'() }
    .property instance bool 'Paused'() { .get instance bool Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_Paused'() }
    .property instance int32 'XplaneVersionNumber'() { .get instance int32 Vatsim.Xpilot.Networking.XplaneAdapter.Dto.'SimDataDto'::'get_XplaneVersionNumber'() }
}

.class public sealed Vatsim.Xpilot.Networking.XplaneAdapter.Types.'PluginReloadCapability' extends [System.Private.CoreLib]System.'Object'
{
}

.class public sealed Vatsim.Xpilot.Sounds.'SoundEvent' extends [System.Private.CoreLib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype Vatsim.Xpilot.Sounds.'SoundEvent' 'Alert' = int32(0)
    .field public static literal valuetype Vatsim.Xpilot.Sounds.'SoundEvent' 'Broadcast' = int32(1)
    .field public static literal valuetype Vatsim.Xpilot.Sounds.'SoundEvent' 'DirectRadioMessage' = int32(2)
    .field public static literal valuetype Vatsim.Xpilot.Sounds.'SoundEvent' 'Error' = int32(3)
    .field public static literal valuetype Vatsim.Xpilot.Sounds.'SoundEvent' 'NewMessage' = int32(4)
    .field public static literal valuetype Vatsim.Xpilot.Sounds.'SoundEvent' 'PrivateMessage' = int32(5)
    .field public static literal valuetype Vatsim.Xpilot.Sounds.'SoundEvent' 'RadioMessage' = int32(6)
    .field public static literal valuetype Vatsim.Xpilot.Sounds.'SoundEvent' 'Selcal' = int32(7)
}

.class public interface abstract Vatsim.Xpilot.Sounds.'ISoundManager'
{
    .method public hidebysig newslot abstract virtual instance void 'Play'(valuetype Vatsim.Xpilot.Sounds.'SoundEvent' 'sound') { }
}

.class public abstract Vatsim.Xpilot.Ui.'ObservableViewModelBase' extends [CommunityToolkit.Mvvm]CommunityToolkit.Mvvm.ComponentModel.'ObservableObject'
{
}

.class public Vatsim.Xpilot.Ui.Connect.'ConnectDialog' extends [Avalonia.Controls]Avalonia.Controls.'UserControl'
{
}

.class public Vatsim.Xpilot.Ui.ControllerList.'ControllerListView' extends [Avalonia.Controls]Avalonia.Controls.'UserControl'
{
}

.class public Vatsim.Xpilot.Ui.Controls.'CommandLineTextBox' extends [Avalonia.Controls]Avalonia.Controls.'TextBox'
{
}

.class public sealed Vatsim.Xpilot.Ui.MessagesArea.'MessageType' extends [System.Private.CoreLib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype Vatsim.Xpilot.Ui.MessagesArea.'MessageType' 'Server' = int32(0)
    .field public static literal valuetype Vatsim.Xpilot.Ui.MessagesArea.'MessageType' 'IncomingPrivate' = int32(1)
    .field public static literal valuetype Vatsim.Xpilot.Ui.MessagesArea.'MessageType' 'OutgoingPrivate' = int32(2)
    .field public static literal valuetype Vatsim.Xpilot.Ui.MessagesArea.'MessageType' 'IncomingRadioPrimary' = int32(3)
    .field public static literal valuetype Vatsim.Xpilot.Ui.MessagesArea.'MessageType' 'IncomingRadioSecondary' = int32(4)
    .field public static literal valuetype Vatsim.Xpilot.Ui.MessagesArea.'MessageType' 'OutgoingRadio' = int32(5)
    .field public static literal valuetype Vatsim.Xpilot.Ui.MessagesArea.'MessageType' 'Broadcast' = int32(6)
    .field public static literal valuetype Vatsim.Xpilot.Ui.MessagesArea.'MessageType' 'Wallop' = int32(7)
    .field public static literal valuetype Vatsim.Xpilot.Ui.MessagesArea.'MessageType' 'Info' = int32(8)
    .field public static literal valuetype Vatsim.Xpilot.Ui.MessagesArea.'MessageType' 'Notes' = int32(9)
    .field public static literal valuetype Vatsim.Xpilot.Ui.MessagesArea.'MessageType' 'Warning' = int32(10)
    .field public static literal valuetype Vatsim.Xpilot.Ui.MessagesArea.'MessageType' 'Error' = int32(11)
}

.class public Vatsim.Xpilot.Ui.MessagesArea.'MessagesAreaContent' extends [Avalonia.Controls]Avalonia.Controls.'UserControl'
{
}

.class public interface abstract Vatsim.Xpilot.Ui.MessagesArea.'IChatSessionRegistry'
{
    .method public hidebysig newslot abstract virtual instance bool 'Contains'(string 'callsign') { }
}

.class public Vatsim.Xpilot.Ui.RadioPanel.'RadioPanel' extends [Avalonia.Controls]Avalonia.Controls.'UserControl'
{
}

.class public Vatsim.Xpilot.Ui.Settings.'TabViewModel' extends Vatsim.Xpilot.Ui.'ObservableViewModelBase'
{
    .method public hidebysig specialname instance object 'get_ViewModel'() { ldnull throw }
    .method public hidebysig specialname instance void 'set_ViewModel'(object 'value') { ldnull throw }
    .property instance object 'ViewModel'() { .get instance object Vatsim.Xpilot.Ui.Settings.'TabViewModel'::'get_ViewModel'() .set instance void Vatsim.Xpilot.Ui.Settings.'TabViewModel'::'set_ViewModel'(object) }
}

.class public Vatsim.Xpilot.Ui.Settings.'AudioSettingsViewModel' extends [CommunityToolkit.Mvvm]CommunityToolkit.Mvvm.ComponentModel.'ObservableObject'
{
}

.class public Vatsim.Xpilot.Ui.Settings.'NetworkSettingsViewModel' extends [CommunityToolkit.Mvvm]CommunityToolkit.Mvvm.ComponentModel.'ObservableObject'
{
}

.class public Vatsim.Xpilot.Ui.ViewModels.'MainWindowViewModel' extends Vatsim.Xpilot.Ui.'ObservableViewModelBase'
{
    .method public hidebysig specialname instance void 'set_IsNetworkConnecting'(bool 'value') { ldnull throw }
    .method public hidebysig specialname instance void 'set_ConnectButtonText'(string 'value') { ldnull throw }
    .method public hidebysig specialname instance class [CommunityToolkit.Mvvm]CommunityToolkit.Mvvm.Input.'IRelayCommand' 'get_ConnectToNetworkCommand'() { ldnull throw }
    .method public hidebysig specialname instance class [CommunityToolkit.Mvvm]CommunityToolkit.Mvvm.Input.'IRelayCommand' 'get_OpenFlightPlanWebsiteCommand'() { ldnull throw }
    .property instance bool 'IsNetworkConnecting'() { .set instance void Vatsim.Xpilot.Ui.ViewModels.'MainWindowViewModel'::'set_IsNetworkConnecting'(bool) }
    .property instance string 'ConnectButtonText'() { .set instance void Vatsim.Xpilot.Ui.ViewModels.'MainWindowViewModel'::'set_ConnectButtonText'(string) }
    .property instance class [CommunityToolkit.Mvvm]CommunityToolkit.Mvvm.Input.'IRelayCommand' 'ConnectToNetworkCommand'() { .get instance class [CommunityToolkit.Mvvm]CommunityToolkit.Mvvm.Input.'IRelayCommand' Vatsim.Xpilot.Ui.ViewModels.'MainWindowViewModel'::'get_ConnectToNetworkCommand'() }
    .property instance class [CommunityToolkit.Mvvm]CommunityToolkit.Mvvm.Input.'IRelayCommand' 'OpenFlightPlanWebsiteCommand'() { .get instance class [CommunityToolkit.Mvvm]CommunityToolkit.Mvvm.Input.'IRelayCommand' Vatsim.Xpilot.Ui.ViewModels.'MainWindowViewModel'::'get_OpenFlightPlanWebsiteCommand'() }
}

.class public Vatsim.Xpilot.Ui.ViewModels.'SettingsWindowViewModel' extends [CommunityToolkit.Mvvm]CommunityToolkit.Mvvm.ComponentModel.'ObservableObject'
{
    .method public hidebysig specialname instance class [System.ObjectModel]System.Collections.ObjectModel.'ObservableCollection`1'<class Vatsim.Xpilot.Ui.Settings.'TabViewModel'> 'get_Tabs'() { ldnull throw }
    .method public hidebysig specialname instance class Vatsim.Xpilot.Ui.Settings.'TabViewModel' 'get_SelectedTab'() { ldnull throw }
    .property instance class [System.ObjectModel]System.Collections.ObjectModel.'ObservableCollection`1'<class Vatsim.Xpilot.Ui.Settings.'TabViewModel'> 'Tabs'() { .get instance class [System.ObjectModel]System.Collections.ObjectModel.'ObservableCollection`1'<class Vatsim.Xpilot.Ui.Settings.'TabViewModel'> Vatsim.Xpilot.Ui.ViewModels.'SettingsWindowViewModel'::'get_Tabs'() }
    .property instance class Vatsim.Xpilot.Ui.Settings.'TabViewModel' 'SelectedTab'() { .get instance class Vatsim.Xpilot.Ui.Settings.'TabViewModel' Vatsim.Xpilot.Ui.ViewModels.'SettingsWindowViewModel'::'get_SelectedTab'() }
}

.class public Vatsim.Xpilot.Ui.Views.'MainWindow' extends [Avalonia.Controls]Avalonia.Controls.'Window'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(class Vatsim.Xpilot.Ui.ViewModels.'MainWindowViewModel' 'viewModel', class Vatsim.Xpilot.Ui.ControllerList.'ControllerListView' 'controllerListView', class Vatsim.Xpilot.Ui.MessagesArea.'MessagesAreaContent' 'messagesAreaControl', class Vatsim.Xpilot.Ui.RadioPanel.'RadioPanel' 'radioPanelControl') { ldnull throw }
}

.class public Vatsim.Xpilot.Ui.Views.'SettingsWindow' extends [Avalonia.Controls]Avalonia.Controls.'Window'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(class Vatsim.Xpilot.Ui.ViewModels.'SettingsWindowViewModel' 'viewModel') { ldnull throw }
}

.class public sealed Vatsim.Xpilot.Updates.'UpdateStatus' extends [System.Private.CoreLib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype Vatsim.Xpilot.Updates.'UpdateStatus' 'NoUpdate' = int32(0)
    .field public static literal valuetype Vatsim.Xpilot.Updates.'UpdateStatus' 'UpdateAvailable' = int32(1)
    .field public static literal valuetype Vatsim.Xpilot.Updates.'UpdateStatus' 'MandatoryUpdate' = int32(2)
}

.class public sealed Vatsim.Xpilot.Updates.'UpdateChannel' extends [System.Private.CoreLib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype Vatsim.Xpilot.Updates.'UpdateChannel' 'Stable' = int32(0)
    .field public static literal valuetype Vatsim.Xpilot.Updates.'UpdateChannel' 'Beta' = int32(1)
}

.class public interface abstract Vatsim.Xpilot.Updates.'IUpdateExecutor'
{
    .method public hidebysig newslot abstract virtual instance class [System.Private.CoreLib]System.Threading.Tasks.'Task' 'DownloadAndLaunchAsync'(class Vatsim.Xpilot.Updates.'ChannelVersionInfo' 'channelInfo', [opt] class Vatsim.Xpilot.Networking.XplaneAdapter.Types.'PluginReloadCapability' 'pluginReload') { .param [2] = nullref }
    .method public hidebysig newslot abstract virtual instance class [System.Private.CoreLib]System.Threading.Tasks.'Task' 'DownloadAndLaunchCslAsync'(class Vatsim.Xpilot.Updates.'ChannelVersionInfo' 'channelInfo') { }
}

.class public interface abstract Vatsim.Xpilot.Updates.'IVersionChecker'
{
    .method public hidebysig newslot abstract virtual instance class [System.Private.CoreLib]System.Threading.Tasks.'Task`1'<class Vatsim.Xpilot.Updates.'UpdateCheckResult'> 'CheckForUpdatesAsync'() { }
}

.class public Vatsim.Xpilot.Updates.'UpdateCheckResult' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(valuetype Vatsim.Xpilot.Updates.'UpdateStatus' 'Status', class Vatsim.Xpilot.Updates.'ChannelVersionInfo' 'ChannelInfo') { ldnull throw }
}

.class public Vatsim.Xpilot.Updates.'ChannelVersionInfo' extends [System.Private.CoreLib]System.'Object'
{
}

.class public interface abstract Vatsim.Xpilot.Weather.'IMetarRepository'
{
    .method public hidebysig newslot abstract virtual instance class [System.Private.CoreLib]System.Threading.Tasks.'Task`1'<string> 'RequestMetar'(string 'station') { }
}
