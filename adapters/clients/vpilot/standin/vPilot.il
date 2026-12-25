// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Declarations to compile the glue against, without code: written by tools/refgen (declare). Never shipped.

.assembly extern System.Windows.Forms { .publickeytoken = (B7 7A 5C 56 19 34 E0 89) .ver 4:0:0:0 }
.assembly extern abacus { .ver 0:0:0:0 }
.assembly extern mscorlib { .publickeytoken = (B7 7A 5C 56 19 34 E0 89) .ver 4:0:0:0 }
.assembly 'vPilot' { .ver 3:12:1:0 }
.module 'vPilot.dll'

.class public 'v' extends [mscorlib]System.'Object'
{
    .method public hidebysig specialname instance void 'd'(string) { ldnull throw }
    .method public hidebysig specialname instance void 'c'(string) { ldnull throw }
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
    .property instance string 'Name'() { .set instance void 'v'::'d'(string) }
    .property instance string 'Address'() { .set instance void 'v'::'c'(string) }
}

.class public interface abstract 'bx'
{
    .method public hidebysig newslot abstract virtual specialname instance int64 'v'() { }
}

.class public 'ca' extends [System.Windows.Forms]System.Windows.Forms.'Form'
{
}

.class public 'ce' extends [System.Windows.Forms]System.Windows.Forms.'Form'
{
}

.class public 'cf' extends [System.Windows.Forms]System.Windows.Forms.'Form'
{
}

.class public abstract sealed 'd5' extends [mscorlib]System.'Object'
{
    .method public hidebysig static uint32 'd'(uint32) { ldnull throw }
    .method public hidebysig static string 'c'(uint32) { ldnull throw }
}

.class public 'de' extends [mscorlib]System.'Object'
{
    .method public hidebysig static class 'de' 'a'() { ldnull throw }
}

.class public 'dq' extends [mscorlib]System.'Object'
{
    .method public hidebysig newslot final virtual specialname instance class [mscorlib]System.Collections.Generic.'List`1'<class 'v'> 'ab'() { ldnull throw }
}

.class public interface abstract 'dz'
{
    .method public hidebysig newslot abstract virtual specialname instance bool 'cc'() { }
    .method public hidebysig newslot abstract virtual specialname instance valuetype [mscorlib]System.'Nullable`1'<float64> 'dx'() { }
    .method public hidebysig newslot abstract virtual specialname instance valuetype [mscorlib]System.'Nullable`1'<float64> 'dz'() { }
    .method public hidebysig newslot abstract virtual specialname instance valuetype [mscorlib]System.'Nullable`1'<float64> 'd1'() { }
    .method public hidebysig newslot abstract virtual specialname instance valuetype [mscorlib]System.'Nullable`1'<float64> 'd3'() { }
    .method public hidebysig newslot abstract virtual specialname instance valuetype [mscorlib]System.'Nullable`1'<float64> 'd5'() { }
    .method public hidebysig newslot abstract virtual specialname instance valuetype [mscorlib]System.'Nullable`1'<float64> 'd7'() { }
}

.class public 'eh' extends [mscorlib]System.'Object'
{
    .method public hidebysig specialname instance int64 'd'() { ldnull throw }
    .property instance int64 'TimeStamp'() { .get instance int64 'eh'::'d'() }
}

.class public 'ej' extends [mscorlib]System.'Object'
{
    .method public hidebysig specialname instance class 'hm' 'x'() { ldnull throw }
    .method public hidebysig specialname instance void 'a'(class 'hf') { ldnull throw }
    .method public hidebysig specialname instance void 'b'(int64) { ldnull throw }
    .method public hidebysig specialname instance valuetype [mscorlib]System.'Nullable`1'<float64> 'k'() { ldnull throw }
    .method public hidebysig specialname instance bool 'f'() { ldnull throw }
    .method public hidebysig specialname instance class [mscorlib]System.Collections.Generic.'List`1'<class 'eh'> 'e'() { ldnull throw }
    .method public hidebysig specialname instance void 'b'(valuetype [abacus]Abacus.DoublePrecision.'Vector3') { ldnull throw }
    .method public hidebysig specialname instance void 'a'(valuetype [abacus]Abacus.DoublePrecision.'Vector3') { ldnull throw }
    .method public hidebysig specialname instance void 'a'(int64) { ldnull throw }
    .property instance class 'hm' 'Aircraft'() { .get instance class 'hm' 'ej'::'x'() }
    .property instance class 'hf' 'PredictedVisualState'() { .set instance void 'ej'::'a'(class 'hf') }
    .property instance int64 'LastVelocityUpdate'() { .set instance void 'ej'::'b'(int64) }
    .property instance valuetype [mscorlib]System.'Nullable`1'<float64> 'LocalTerrainElevation'() { .get instance valuetype [mscorlib]System.'Nullable`1'<float64> 'ej'::'k'() }
    .property instance bool 'IsFirstRenderPending'() { .get instance bool 'ej'::'f'() }
    .property instance class [mscorlib]System.Collections.Generic.'List`1'<class 'eh'> 'TerrainElevationHistory'() { .get instance class [mscorlib]System.Collections.Generic.'List`1'<class 'eh'> 'ej'::'e'() }
    .property instance valuetype [abacus]Abacus.DoublePrecision.'Vector3' 'PositionalErrorVelocities'() { .set instance void 'ej'::'b'(valuetype [abacus]Abacus.DoublePrecision.'Vector3') }
    .property instance valuetype [abacus]Abacus.DoublePrecision.'Vector3' 'RotationalErrorVelocities'() { .set instance void 'ej'::'a'(valuetype [abacus]Abacus.DoublePrecision.'Vector3') }
    .property instance int64 'ApplyErrorVelocitiesUntil'() { .set instance void 'ej'::'a'(int64) }
}

.class public 'em' extends [System.Windows.Forms]System.Windows.Forms.'NativeWindow'
{
    .method public hidebysig newslot final virtual specialname instance bool 'eu'() { ldnull throw }
    .method public hidebysig newslot final virtual specialname instance bool 'ev'() { ldnull throw }
}

.class public sealed 'ep' extends [mscorlib]System.'ValueType'
{
}

.class public sealed 'eq' extends [mscorlib]System.'ValueType'
{
}

.class public 'f0' extends RossCarlson.Vatsim.Vpilot.Events.Arguments.'NetworkDataReceivedEventArgs'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string, class 'hf', valuetype [abacus]Abacus.DoublePrecision.'Vector3', valuetype [abacus]Abacus.DoublePrecision.'Vector3') { ldnull throw }
}

.class public 'f1' extends RossCarlson.Vatsim.Vpilot.Events.Arguments.'NetworkDataReceivedEventArgs'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string, class 'hf', float64, float64) { ldnull throw }
}

.class public 'fg' extends [mscorlib]System.'Object'
{
    .method public hidebysig newslot final virtual instance class RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResult' 'fk'(valuetype RossCarlson.Vatsim.Vpilot.ModelMatching.'SimulatorType') { ldnull throw }
}

.class public 'fh' extends [mscorlib]System.'Object'
{
}

.class public 'gl' extends [mscorlib]System.'Object'
{
}

.class public 'hf' extends [mscorlib]System.'Object'
{
    .method public hidebysig specialname instance valuetype [mscorlib]System.'Nullable`1'<float64> 'f'() { ldnull throw }
    .method public hidebysig specialname rtspecialname instance void .ctor(valuetype RossCarlson.Vatsim.Common.'WorldPoint', float64, valuetype [mscorlib]System.'Nullable`1'<float64>, float64, float64, float64) { ldnull throw }
    .method public hidebysig instance class 'hf' 'a'() { ldnull throw }
}

.class public 'hm' extends [mscorlib]System.'Object'
{
    .method public hidebysig specialname instance string 'o'() { ldnull throw }
    .method public hidebysig specialname instance void 'a'(valuetype [mscorlib]System.'DateTime') { ldnull throw }
    .method public hidebysig specialname instance void 'a'(class 'hf') { ldnull throw }
    .method public hidebysig specialname instance void 'b'(valuetype [abacus]Abacus.DoublePrecision.'Vector3') { ldnull throw }
    .method public hidebysig specialname instance void 'a'(valuetype [abacus]Abacus.DoublePrecision.'Vector3') { ldnull throw }
    .method public hidebysig specialname instance void 'a'(bool) { ldnull throw }
    .property instance string 'Callsign'() { .get instance string 'hm'::'o'() }
    .property instance valuetype [mscorlib]System.'DateTime' 'LastUpdated'() { .set instance void 'hm'::'a'(valuetype [mscorlib]System.'DateTime') }
    .property instance class 'hf' 'VisualState'() { .set instance void 'hm'::'a'(class 'hf') }
    .property instance valuetype [abacus]Abacus.DoublePrecision.'Vector3' 'PositionalVelocities'() { .set instance void 'hm'::'b'(valuetype [abacus]Abacus.DoublePrecision.'Vector3') }
    .property instance valuetype [abacus]Abacus.DoublePrecision.'Vector3' 'RotationalVelocities'() { .set instance void 'hm'::'a'(valuetype [abacus]Abacus.DoublePrecision.'Vector3') }
    .property instance bool 'HaveVelocities'() { .set instance void 'hm'::'a'(bool) }
}

.class public sealed RossCarlson.Vatsim.Common.'WorldPoint' extends [mscorlib]System.'ValueType'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(float64, float64) { ldnull throw }
}

.class public sealed RossCarlson.Vatsim.Vpilot.Aircrafts.'RadioStackState' extends [mscorlib]System.'ValueType'
{
    .field public uint32 'Com1ActiveFrequency'
    .field public bool 'Com1ReceiveEnabled'
    .field public uint32 'Com2ActiveFrequency'
    .field public bool 'Com2ReceiveEnabled'
    .field public uint16 'TransponderCode'
    .field public bool 'SquawkingIdent'
}

.class public RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfiguration' extends [mscorlib]System.'Object'
{
    .method public hidebysig specialname instance void 'd'(valuetype [mscorlib]System.'Nullable`1'<bool>) { ldnull throw }
    .method public hidebysig specialname instance void 'a'(class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationLights') { ldnull throw }
    .method public hidebysig specialname instance void 'a'(class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngines') { ldnull throw }
    .method public hidebysig specialname instance void 'c'(valuetype [mscorlib]System.'Nullable`1'<bool>) { ldnull throw }
    .method public hidebysig specialname instance void 'a'(valuetype [mscorlib]System.'Nullable`1'<int32>) { ldnull throw }
    .method public hidebysig specialname instance void 'b'(valuetype [mscorlib]System.'Nullable`1'<bool>) { ldnull throw }
    .method public hidebysig specialname instance void 'a'(valuetype [mscorlib]System.'Nullable`1'<bool>) { ldnull throw }
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
    .property instance valuetype [mscorlib]System.'Nullable`1'<bool> 'IsFullData'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfiguration'::'d'(valuetype [mscorlib]System.'Nullable`1'<bool>) }
    .property instance class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationLights' 'Lights'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfiguration'::'a'(class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationLights') }
    .property instance class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngines' 'Engines'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfiguration'::'a'(class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngines') }
    .property instance valuetype [mscorlib]System.'Nullable`1'<bool> 'GearDown'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfiguration'::'c'(valuetype [mscorlib]System.'Nullable`1'<bool>) }
    .property instance valuetype [mscorlib]System.'Nullable`1'<int32> 'FlapsPercent'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfiguration'::'a'(valuetype [mscorlib]System.'Nullable`1'<int32>) }
    .property instance valuetype [mscorlib]System.'Nullable`1'<bool> 'SpoilersDeployed'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfiguration'::'b'(valuetype [mscorlib]System.'Nullable`1'<bool>) }
    .property instance valuetype [mscorlib]System.'Nullable`1'<bool> 'OnGround'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfiguration'::'a'(valuetype [mscorlib]System.'Nullable`1'<bool>) }
}

.class public RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationInfo' extends [mscorlib]System.'Object'
{
    .method public hidebysig specialname instance void 'a'(valuetype [mscorlib]System.'Nullable`1'<valuetype RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationInfo'/'RequestType'>) { ldnull throw }
    .method public hidebysig specialname instance void 'a'(class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfiguration') { ldnull throw }
    .method public hidebysig specialname instance bool 'b'() { ldnull throw }
    .method public hidebysig instance string 'a'() { ldnull throw }
    .method public hidebysig static class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationInfo' 'a'(string) { ldnull throw }
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
    .property instance valuetype [mscorlib]System.'Nullable`1'<valuetype RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationInfo'/'RequestType'> 'Request'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationInfo'::'a'(valuetype [mscorlib]System.'Nullable`1'<valuetype RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationInfo'/'RequestType'>) }
    .property instance class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfiguration' 'Config'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationInfo'::'a'(class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfiguration') }
    .property instance bool 'HasConfig'() { .get instance bool RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationInfo'::'b'() }
    .class nested public sealed 'RequestType' extends [mscorlib]System.'Enum'
    {
        .field public specialname rtspecialname int32 value__
        .field public static literal valuetype RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationInfo'/'RequestType' 'Full' = int32(0)
    }
}

.class public RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngine' extends [mscorlib]System.'Object'
{
    .method public hidebysig specialname instance void 'b'(valuetype [mscorlib]System.'Nullable`1'<bool>) { ldnull throw }
    .method public hidebysig specialname instance void 'a'(valuetype [mscorlib]System.'Nullable`1'<bool>) { ldnull throw }
    .method public hidebysig specialname instance void 'a'(valuetype [mscorlib]System.'Nullable`1'<int32>) { ldnull throw }
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
    .property instance valuetype [mscorlib]System.'Nullable`1'<bool> 'Running'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngine'::'b'(valuetype [mscorlib]System.'Nullable`1'<bool>) }
    .property instance valuetype [mscorlib]System.'Nullable`1'<bool> 'IsReversing'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngine'::'a'(valuetype [mscorlib]System.'Nullable`1'<bool>) }
    .property instance valuetype [mscorlib]System.'Nullable`1'<int32> 'RpmPercent'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngine'::'a'(valuetype [mscorlib]System.'Nullable`1'<int32>) }
}

.class public RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationLights' extends [mscorlib]System.'Object'
{
    .method public hidebysig specialname instance void 'f'(valuetype [mscorlib]System.'Nullable`1'<bool>) { ldnull throw }
    .method public hidebysig specialname instance void 'e'(valuetype [mscorlib]System.'Nullable`1'<bool>) { ldnull throw }
    .method public hidebysig specialname instance void 'd'(valuetype [mscorlib]System.'Nullable`1'<bool>) { ldnull throw }
    .method public hidebysig specialname instance void 'c'(valuetype [mscorlib]System.'Nullable`1'<bool>) { ldnull throw }
    .method public hidebysig specialname instance void 'b'(valuetype [mscorlib]System.'Nullable`1'<bool>) { ldnull throw }
    .method public hidebysig specialname instance void 'a'(valuetype [mscorlib]System.'Nullable`1'<bool>) { ldnull throw }
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
    .property instance valuetype [mscorlib]System.'Nullable`1'<bool> 'StrobesOn'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationLights'::'f'(valuetype [mscorlib]System.'Nullable`1'<bool>) }
    .property instance valuetype [mscorlib]System.'Nullable`1'<bool> 'LandingOn'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationLights'::'e'(valuetype [mscorlib]System.'Nullable`1'<bool>) }
    .property instance valuetype [mscorlib]System.'Nullable`1'<bool> 'TaxiOn'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationLights'::'d'(valuetype [mscorlib]System.'Nullable`1'<bool>) }
    .property instance valuetype [mscorlib]System.'Nullable`1'<bool> 'BeaconOn'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationLights'::'c'(valuetype [mscorlib]System.'Nullable`1'<bool>) }
    .property instance valuetype [mscorlib]System.'Nullable`1'<bool> 'NavOn'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationLights'::'b'(valuetype [mscorlib]System.'Nullable`1'<bool>) }
    .property instance valuetype [mscorlib]System.'Nullable`1'<bool> 'LogoOn'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationLights'::'a'(valuetype [mscorlib]System.'Nullable`1'<bool>) }
}

.class public RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngines' extends [mscorlib]System.'Object'
{
    .method public hidebysig specialname instance void 'd'(class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngine') { ldnull throw }
    .method public hidebysig specialname instance void 'c'(class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngine') { ldnull throw }
    .method public hidebysig specialname instance void 'b'(class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngine') { ldnull throw }
    .method public hidebysig specialname instance void 'a'(class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngine') { ldnull throw }
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
    .property instance class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngine' 'Engine1'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngines'::'d'(class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngine') }
    .property instance class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngine' 'Engine2'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngines'::'c'(class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngine') }
    .property instance class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngine' 'Engine3'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngines'::'b'(class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngine') }
    .property instance class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngine' 'Engine4'() { .set instance void RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngines'::'a'(class RossCarlson.Vatsim.Vpilot.Aircrafts.'AircraftConfigurationEngine') }
}

.class public RossCarlson.Vatsim.Vpilot.Config.'VpilotConfig' extends [mscorlib]System.'Object'
{
    .method public hidebysig newslot final virtual specialname instance string 'a6'() { ldnull throw }
    .method public hidebysig newslot final virtual specialname instance void 'bf'(string) { ldnull throw }
    .method public hidebysig newslot final virtual specialname instance void 'bh'(string) { ldnull throw }
    .method public hidebysig newslot final virtual specialname instance void 'bj'(string) { ldnull throw }
    .method public hidebysig newslot final virtual specialname instance int32 'b8'() { ldnull throw }
    .property instance string 'NetworkStatusURL'() { .get instance string RossCarlson.Vatsim.Vpilot.Config.'VpilotConfig'::'a6'() }
    .property instance string 'ServerName'() { .set instance void RossCarlson.Vatsim.Vpilot.Config.'VpilotConfig'::'bf'(string) }
    .property instance string 'NetworkLogin'() { .set instance void RossCarlson.Vatsim.Vpilot.Config.'VpilotConfig'::'bh'(string) }
    .property instance string 'NetworkPassword'() { .set instance void RossCarlson.Vatsim.Vpilot.Config.'VpilotConfig'::'bj'(string) }
    .property instance int32 'AircraftVisualRange'() { .get instance int32 RossCarlson.Vatsim.Vpilot.Config.'VpilotConfig'::'b8'() }
}

.class public RossCarlson.Vatsim.Vpilot.Events.Arguments.'VpilotEventArgs' extends [mscorlib]System.'EventArgs'
{
    .field public static initonly class RossCarlson.Vatsim.Vpilot.Events.Arguments.'VpilotEventArgs' 'Empty'
}

.class public sealed RossCarlson.Vatsim.Vpilot.Events.Arguments.'NotificationType' extends [mscorlib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype RossCarlson.Vatsim.Vpilot.Events.Arguments.'NotificationType' 'Info' = int32(0)
    .field public static literal valuetype RossCarlson.Vatsim.Vpilot.Events.Arguments.'NotificationType' 'Warning' = int32(1)
    .field public static literal valuetype RossCarlson.Vatsim.Vpilot.Events.Arguments.'NotificationType' 'Error' = int32(2)
}

.class public RossCarlson.Vatsim.Vpilot.Events.Arguments.'NetworkConnectedEventArgs' extends RossCarlson.Vatsim.Vpilot.Events.Arguments.'VpilotEventArgs'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(class RossCarlson.Vatsim.Vpilot.Networking.'ConnectInfo') { ldnull throw }
}

.class public RossCarlson.Vatsim.Vpilot.Events.Arguments.'IsValidAtcReceivedEventArgs' extends RossCarlson.Vatsim.Vpilot.Events.Arguments.'NetworkDataReceivedEventArgs'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string, bool) { ldnull throw }
}

.class public RossCarlson.Vatsim.Vpilot.Events.Arguments.'NotificationPostedEventArgs' extends RossCarlson.Vatsim.Vpilot.Events.Arguments.'VpilotEventArgs'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(valuetype RossCarlson.Vatsim.Vpilot.Events.Arguments.'NotificationType', string, object[]) { .param [3] .custom instance void [mscorlib]System.'ParamArrayAttribute'::.ctor() = (01 00 00 00) ldnull throw }
}

.class public RossCarlson.Vatsim.Vpilot.Events.Arguments.'NetworkDataReceivedEventArgs' extends RossCarlson.Vatsim.Vpilot.Events.Arguments.'VpilotEventArgs'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string, string) { ldnull throw }
    .method public hidebysig specialname rtspecialname instance void .ctor(string) { ldnull throw }
}

.class public RossCarlson.Vatsim.Vpilot.Events.Arguments.'NetworkDisconnectedEventArgs' extends RossCarlson.Vatsim.Vpilot.Events.Arguments.'VpilotEventArgs'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(class RossCarlson.Vatsim.Vpilot.Networking.'DisconnectInfo') { ldnull throw }
}

.class public RossCarlson.Vatsim.Vpilot.Events.Arguments.'SelcalAlertReceivedEventArgs' extends RossCarlson.Vatsim.Vpilot.Events.Arguments.'NetworkDataReceivedEventArgs'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string, uint32[], bool) { ldnull throw }
}

.class public RossCarlson.Vatsim.Vpilot.Events.Arguments.'RadioMessageReceivedEventArgs' extends RossCarlson.Vatsim.Vpilot.Events.Arguments.'NetworkDataReceivedEventArgs'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string, uint32[], string, bool) { ldnull throw }
}

.class public RossCarlson.Vatsim.Vpilot.Events.Arguments.'ControllerUpdateReceivedEventArgs' extends RossCarlson.Vatsim.Vpilot.Events.Arguments.'NetworkDataReceivedEventArgs'
{
    .method public hidebysig specialname rtspecialname instance void .ctor(string, uint32[], valuetype RossCarlson.Vatsim.Common.'WorldPoint') { ldnull throw }
}

.class public sealed RossCarlson.Vatsim.Vpilot.ModelMatching.'SimulatorType' extends [mscorlib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype RossCarlson.Vatsim.Vpilot.ModelMatching.'SimulatorType' 'None' = int32(0)
    .field public static literal valuetype RossCarlson.Vatsim.Vpilot.ModelMatching.'SimulatorType' 'Fsx' = int32(1)
    .field public static literal valuetype RossCarlson.Vatsim.Vpilot.ModelMatching.'SimulatorType' 'FsxSe' = int32(2)
    .field public static literal valuetype RossCarlson.Vatsim.Vpilot.ModelMatching.'SimulatorType' 'Prepar3d' = int32(3)
    .field public static literal valuetype RossCarlson.Vatsim.Vpilot.ModelMatching.'SimulatorType' 'Prepar3dV2' = int32(4)
    .field public static literal valuetype RossCarlson.Vatsim.Vpilot.ModelMatching.'SimulatorType' 'Prepar3dV3' = int32(5)
    .field public static literal valuetype RossCarlson.Vatsim.Vpilot.ModelMatching.'SimulatorType' 'Prepar3dV4' = int32(6)
    .field public static literal valuetype RossCarlson.Vatsim.Vpilot.ModelMatching.'SimulatorType' 'Prepar3dV5' = int32(7)
    .field public static literal valuetype RossCarlson.Vatsim.Vpilot.ModelMatching.'SimulatorType' 'Prepar3dV6' = int32(8)
    .field public static literal valuetype RossCarlson.Vatsim.Vpilot.ModelMatching.'SimulatorType' 'Msfs' = int32(9)
    .field public static literal valuetype RossCarlson.Vatsim.Vpilot.ModelMatching.'SimulatorType' 'Msfs2024' = int32(10)
}

.class public RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResult' extends [mscorlib]System.'Object'
{
    .method public hidebysig specialname instance class [mscorlib]System.Collections.Generic.'List`1'<class RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResultFolder'> 'd'() { ldnull throw }
    .property instance class [mscorlib]System.Collections.Generic.'List`1'<class RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResultFolder'> 'Folders'() { .get instance class [mscorlib]System.Collections.Generic.'List`1'<class RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResultFolder'> RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResult'::'d'() }
}

.class public RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResultModel' extends [mscorlib]System.'Object'
{
    .method public hidebysig specialname instance string 'v'() { ldnull throw }
    .method public hidebysig specialname instance void 't'(string) { ldnull throw }
    .method public hidebysig specialname instance string 'o'() { ldnull throw }
    .method public hidebysig specialname instance void 'm'(string) { ldnull throw }
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
    .property instance string 'Title'() { .get instance string RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResultModel'::'v'() .set instance void RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResultModel'::'t'(string) }
    .property instance string 'IcaoTypeDesignator'() { .get instance string RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResultModel'::'o'() .set instance void RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResultModel'::'m'(string) }
}

.class public RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResultFolder' extends [mscorlib]System.'Object'
{
    .method public hidebysig specialname instance class [mscorlib]System.Collections.Generic.'List`1'<class RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResultSubfolder'> 'c'() { ldnull throw }
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
    .property instance class [mscorlib]System.Collections.Generic.'List`1'<class RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResultSubfolder'> 'Subfolders'() { .get instance class [mscorlib]System.Collections.Generic.'List`1'<class RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResultSubfolder'> RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResultFolder'::'c'() }
}

.class public RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResultSubfolder' extends [mscorlib]System.'Object'
{
    .method public hidebysig specialname instance class [mscorlib]System.Collections.Generic.'List`1'<class RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResultModel'> 'c'() { ldnull throw }
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
    .property instance class [mscorlib]System.Collections.Generic.'List`1'<class RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResultModel'> 'Models'() { .get instance class [mscorlib]System.Collections.Generic.'List`1'<class RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResultModel'> RossCarlson.Vatsim.Vpilot.ModelMatching.'ModelScanResultSubfolder'::'c'() }
}

.class public RossCarlson.Vatsim.Vpilot.Networking.'ConnectInfo' extends [mscorlib]System.'Object'
{
    .method public hidebysig specialname instance string 'e'() { ldnull throw }
    .method public hidebysig specialname instance string 'd'() { ldnull throw }
    .method public hidebysig specialname instance string 'c'() { ldnull throw }
    .method public hidebysig specialname instance bool 'b'() { ldnull throw }
    .method public hidebysig specialname instance bool 'a'() { ldnull throw }
    .method public hidebysig specialname rtspecialname instance void .ctor(string, string, string, bool, bool) { ldnull throw }
    .property instance string 'Callsign'() { .get instance string RossCarlson.Vatsim.Vpilot.Networking.'ConnectInfo'::'e'() }
    .property instance string 'TypeCode'() { .get instance string RossCarlson.Vatsim.Vpilot.Networking.'ConnectInfo'::'d'() }
    .property instance string 'SelCalCode'() { .get instance string RossCarlson.Vatsim.Vpilot.Networking.'ConnectInfo'::'c'() }
    .property instance bool 'ObserverMode'() { .get instance bool RossCarlson.Vatsim.Vpilot.Networking.'ConnectInfo'::'b'() }
    .property instance bool 'TowerViewMode'() { .get instance bool RossCarlson.Vatsim.Vpilot.Networking.'ConnectInfo'::'a'() }
}

.class public RossCarlson.Vatsim.Vpilot.Networking.'DisconnectInfo' extends [mscorlib]System.'Object'
{
    .method public hidebysig specialname instance void 'a'(valuetype RossCarlson.Vatsim.Vpilot.Networking.'DisconnectType') { ldnull throw }
    .method public hidebysig specialname instance void 'a'(string) { ldnull throw }
    .method public hidebysig specialname instance void 'a'(bool) { ldnull throw }
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
    .property instance valuetype RossCarlson.Vatsim.Vpilot.Networking.'DisconnectType' 'Type'() { .set instance void RossCarlson.Vatsim.Vpilot.Networking.'DisconnectInfo'::'a'(valuetype RossCarlson.Vatsim.Vpilot.Networking.'DisconnectType') }
    .property instance string 'ForcibleReason'() { .set instance void RossCarlson.Vatsim.Vpilot.Networking.'DisconnectInfo'::'a'(string) }
    .property instance bool 'WillReconnect'() { .set instance void RossCarlson.Vatsim.Vpilot.Networking.'DisconnectInfo'::'a'(bool) }
}

.class public sealed RossCarlson.Vatsim.Vpilot.Networking.'DisconnectType' extends [mscorlib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype RossCarlson.Vatsim.Vpilot.Networking.'DisconnectType' 'Intentional' = int32(0)
    .field public static literal valuetype RossCarlson.Vatsim.Vpilot.Networking.'DisconnectType' 'Forcible' = int32(1)
    .field public static literal valuetype RossCarlson.Vatsim.Vpilot.Networking.'DisconnectType' 'Other' = int32(2)
}

.class public sealed RossCarlson.Vatsim.Vpilot.Simulator.'UserAircraftData' extends [mscorlib]System.'ValueType'
{
    .field public float64 'Longitude'
    .field public float64 'Latitude'
    .field public string 'Title'
}

.class public sealed RossCarlson.Vatsim.Vpilot.Simulator.'UserAircraftConfigData' extends [mscorlib]System.'ValueType'
{
    .field public bool 'StrobesOn'
    .field public bool 'LandingLightsOn'
    .field public bool 'TaxiLightsOn'
    .field public bool 'BeaconOn'
    .field public bool 'NavLightsOn'
    .field public bool 'LogoLightsOn'
    .field public bool 'Engine1Running'
    .field public int32 'Engine1ReversePercent'
    .field public bool 'Engine2Running'
    .field public int32 'Engine2ReversePercent'
    .field public bool 'Engine3Running'
    .field public int32 'Engine3ReversePercent'
    .field public bool 'Engine4Running'
    .field public int32 'Engine4ReversePercent'
    .field public int32 'GearPosition'
    .field public int32 'FlapsPercent'
    .field public int32 'SpoilersPercent'
}
