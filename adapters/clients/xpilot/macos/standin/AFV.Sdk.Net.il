// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Declarations to compile the glue against, without code: written by tools/refgen (declare). Never shipped.

.assembly extern System.Private.CoreLib { .publickeytoken = (7C EC 85 D7 BE A7 79 8E) .ver 10:0:0:0 }
.assembly 'AFV.Sdk.Net' { .ver 4:0:0:0 }
.module 'AFV.Sdk.Net.dll'

.class public AFV.Sdk.Net.'AfvClient' extends [System.Private.CoreLib]System.'Object'
{
}

.class public sealed AFV.Sdk.Net.Domain.Api.'Station' extends [System.Private.CoreLib]System.'Object'
{
}

.class public sealed AFV.Sdk.Net.Domain.Audio.'AudioBackend' extends [System.Private.CoreLib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'AudioBackend' 'None' = int32(0)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'AudioBackend' 'Wasapi' = int32(1)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'AudioBackend' 'DirectSound' = int32(2)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'AudioBackend' 'WinMM' = int32(3)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'AudioBackend' 'CoreAudio' = int32(4)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'AudioBackend' 'Sndio' = int32(5)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'AudioBackend' 'Audio4' = int32(6)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'AudioBackend' 'OSS' = int32(7)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'AudioBackend' 'PulseAudio' = int32(8)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'AudioBackend' 'Alsa' = int32(9)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'AudioBackend' 'Jack' = int32(10)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'AudioBackend' 'AAudio' = int32(11)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'AudioBackend' 'OpenSl' = int32(12)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'AudioBackend' 'WebAudio' = int32(13)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'AudioBackend' 'Custom' = int32(14)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'AudioBackend' 'Null' = int32(15)
}

.class public sealed AFV.Sdk.Net.Domain.Audio.'AudioDeviceInfo' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string 'Id', string 'Name', bool 'IsDefault', valuetype AFV.Sdk.Net.Domain.Audio.'AudioDeviceType' 'DeviceType') { ldnull throw }
}

.class public sealed AFV.Sdk.Net.Domain.Audio.'AudioDeviceType' extends [System.Private.CoreLib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'AudioDeviceType' 'Playback' = int32(0)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'AudioDeviceType' 'Capture' = int32(1)
}

.class public sealed AFV.Sdk.Net.Domain.Audio.'PlaybackChannel' extends [System.Private.CoreLib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'PlaybackChannel' 'Both' = int32(0)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'PlaybackChannel' 'Left' = int32(1)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'PlaybackChannel' 'Right' = int32(2)
}

.class public sealed AFV.Sdk.Net.Domain.Audio.'PlaybackDeviceRoute' extends [System.Private.CoreLib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'PlaybackDeviceRoute' 'Speaker' = int32(0)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'PlaybackDeviceRoute' 'Headset' = int32(1)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Audio.'PlaybackDeviceRoute' 'Both' = int32(2)
}

.class public sealed AFV.Sdk.Net.Domain.Audio.'PlaybackOutputConfiguration' extends [System.Private.CoreLib]System.'Object'
{
    .method public hidebysig specialname instance valuetype AFV.Sdk.Net.Domain.Audio.'PlaybackDeviceRoute' 'get_PlaybackDeviceRoute'() { ldnull throw }
    .method public hidebysig specialname instance float32 'get_Gain'() { ldnull throw }
    .property instance valuetype AFV.Sdk.Net.Domain.Audio.'PlaybackDeviceRoute' 'PlaybackDeviceRoute'() { .get instance valuetype AFV.Sdk.Net.Domain.Audio.'PlaybackDeviceRoute' AFV.Sdk.Net.Domain.Audio.'PlaybackOutputConfiguration'::'get_PlaybackDeviceRoute'() }
    .property instance float32 'Gain'() { .get instance float32 AFV.Sdk.Net.Domain.Audio.'PlaybackOutputConfiguration'::'get_Gain'() }
}

.class public abstract AFV.Sdk.Net.Domain.Events.'AfvClientEventArgs' extends [System.Private.CoreLib]System.'EventArgs'
{
}

.class public sealed AFV.Sdk.Net.Domain.Events.'StationRxEventArgs' extends [System.Private.CoreLib]System.'EventArgs'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(uint32 'frequency', string 'callsign', class [System.Private.CoreLib]System.Collections.Generic.'List`1'<uint32> 'transceivers') { ldnull throw }
}

.class public sealed AFV.Sdk.Net.Domain.Events.'FrequencyRxEventArgs' extends [System.Private.CoreLib]System.'EventArgs'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(uint32 'frequency') { ldnull throw }
}

.class public sealed AFV.Sdk.Net.Domain.Events.'AudioBackendsChangedEventArgs' extends AFV.Sdk.Net.Domain.Events.'AfvClientEventArgs'
{
    .method public hidebysig specialname instance void modreq([System.Private.CoreLib]System.Runtime.CompilerServices.'IsExternalInit') 'set_Backends'(class [System.Private.CoreLib]System.Collections.Generic.'IReadOnlyDictionary`2'<valuetype AFV.Sdk.Net.Domain.Audio.'AudioBackend', string> 'value') { ldnull throw }
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
    .property instance class [System.Private.CoreLib]System.Collections.Generic.'IReadOnlyDictionary`2'<valuetype AFV.Sdk.Net.Domain.Audio.'AudioBackend', string> 'Backends'() { .set instance void modreq([System.Private.CoreLib]System.Runtime.CompilerServices.'IsExternalInit') AFV.Sdk.Net.Domain.Events.'AudioBackendsChangedEventArgs'::'set_Backends'(class [System.Private.CoreLib]System.Collections.Generic.'IReadOnlyDictionary`2'<valuetype AFV.Sdk.Net.Domain.Audio.'AudioBackend', string>) }
}

.class public sealed AFV.Sdk.Net.Domain.Events.'VoiceServerConnectedEventArgs' extends AFV.Sdk.Net.Domain.Events.'AfvClientEventArgs'
{
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
}

.class public sealed AFV.Sdk.Net.Domain.Events.'CaptureDevicesChangedEventArgs' extends AFV.Sdk.Net.Domain.Events.'AfvClientEventArgs'
{
    .method public hidebysig specialname instance void modreq([System.Private.CoreLib]System.Runtime.CompilerServices.'IsExternalInit') 'set_Devices'(class [System.Private.CoreLib]System.Collections.Generic.'IReadOnlyList`1'<class AFV.Sdk.Net.Domain.Audio.'AudioDeviceInfo'> 'value') { ldnull throw }
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
    .property instance class [System.Private.CoreLib]System.Collections.Generic.'IReadOnlyList`1'<class AFV.Sdk.Net.Domain.Audio.'AudioDeviceInfo'> 'Devices'() { .set instance void modreq([System.Private.CoreLib]System.Runtime.CompilerServices.'IsExternalInit') AFV.Sdk.Net.Domain.Events.'CaptureDevicesChangedEventArgs'::'set_Devices'(class [System.Private.CoreLib]System.Collections.Generic.'IReadOnlyList`1'<class AFV.Sdk.Net.Domain.Audio.'AudioDeviceInfo'>) }
}

.class public sealed AFV.Sdk.Net.Domain.Events.'PlaybackDevicesChangedEventArgs' extends AFV.Sdk.Net.Domain.Events.'AfvClientEventArgs'
{
    .method public hidebysig specialname instance void modreq([System.Private.CoreLib]System.Runtime.CompilerServices.'IsExternalInit') 'set_Devices'(class [System.Private.CoreLib]System.Collections.Generic.'IReadOnlyList`1'<class AFV.Sdk.Net.Domain.Audio.'AudioDeviceInfo'> 'value') { ldnull throw }
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
    .property instance class [System.Private.CoreLib]System.Collections.Generic.'IReadOnlyList`1'<class AFV.Sdk.Net.Domain.Audio.'AudioDeviceInfo'> 'Devices'() { .set instance void modreq([System.Private.CoreLib]System.Runtime.CompilerServices.'IsExternalInit') AFV.Sdk.Net.Domain.Events.'PlaybackDevicesChangedEventArgs'::'set_Devices'(class [System.Private.CoreLib]System.Collections.Generic.'IReadOnlyList`1'<class AFV.Sdk.Net.Domain.Audio.'AudioDeviceInfo'>) }
}

.class public sealed AFV.Sdk.Net.Domain.Events.'VoiceServerDisconnectedEventArgs' extends AFV.Sdk.Net.Domain.Events.'AfvClientEventArgs'
{
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
}

.class public sealed AFV.Sdk.Net.Domain.Radio.'StationTransmitRecord' extends [System.Private.CoreLib]System.'Object'
{
}

.class public sealed AFV.Sdk.Net.Domain.Session.'ClientType' extends [System.Private.CoreLib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype AFV.Sdk.Net.Domain.Session.'ClientType' 'Pilot' = int32(0)
    .field public static literal valuetype AFV.Sdk.Net.Domain.Session.'ClientType' 'Atc' = int32(1)
}
