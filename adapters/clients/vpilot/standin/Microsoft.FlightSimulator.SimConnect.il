// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

// Declarations to compile the glue against, without code: written by tools/refgen (declare). Never shipped.

.assembly extern mscorlib { .publickeytoken = (B7 7A 5C 56 19 34 E0 89) .ver 2:0:0:0 }
.assembly 'Microsoft.FlightSimulator.SimConnect' { .publickey = (00 24 00 00 04 80 00 00 94 00 00 00 06 02 00 00 00 24 00 00 52 53 41 31 00 04 00 00 01 00 01 00 B5 FC 90 E7 02 7F 67 87 1E 77 3A 8F DE 89 38 C8 1D D4 02 BA 65 B9 20 1D 60 59 3E 96 C4 92 65 1E 88 9C C1 3F 14 15 EB B5 3F AC 11 31 AE 0B D3 33 C5 EE 60 21 67 2D 97 18 EA 31 A8 AE BD 0D A0 07 2F 25 D8 7D BA 6F C9 0F FD 59 8E D4 DA 35 E4 4C 39 8C 45 43 07 E8 E3 3B 84 26 14 3D AE C9 F5 96 83 6F 97 C8 F7 47 50 E5 97 5C 64 E2 18 9F 45 DE F4 6B 2A 2B 12 47 AD C3 65 2B F5 C3 08 05 5D A9) .ver 10:0:61259:0 }
.module 'Microsoft.FlightSimulator.SimConnect.dll'

.class public Microsoft.FlightSimulator.SimConnect.'SimConnect' extends [mscorlib]System.'Object'
{
    .field public static uint32 modopt([mscorlib]System.Runtime.CompilerServices.'IsLong') modopt([mscorlib]System.Runtime.CompilerServices.'IsConst') 'SIMCONNECT_UNUSED'
    .method public hidebysig instance void 'RegisterDataDefineStruct'<T>(class [mscorlib]System.'Enum') { ldnull throw }
    .method public hidebysig instance void 'AddToDataDefinition'(class [mscorlib]System.'Enum', string modopt([mscorlib]System.Runtime.CompilerServices.'IsConst'), string modopt([mscorlib]System.Runtime.CompilerServices.'IsConst'), valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE', float32, uint32 modopt([mscorlib]System.Runtime.CompilerServices.'IsLong')) { ldnull throw }
    .method public hidebysig instance void 'RequestDataOnSimObjectType'(class [mscorlib]System.'Enum', class [mscorlib]System.'Enum', uint32 modopt([mscorlib]System.Runtime.CompilerServices.'IsLong'), valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_SIMOBJECT_TYPE') { ldnull throw }
    .class nested public sealed 'RecvOpenEventHandler' extends [mscorlib]System.'MulticastDelegate'
    {
        .method public hidebysig newslot final virtual instance void 'Invoke'(class Microsoft.FlightSimulator.SimConnect.'SimConnect', class Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_OPEN') { ldnull throw }
    }
    .class nested public sealed 'RecvQuitEventHandler' extends [mscorlib]System.'MulticastDelegate'
    {
        .method public hidebysig newslot final virtual instance void 'Invoke'(class Microsoft.FlightSimulator.SimConnect.'SimConnect', class Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV') { ldnull throw }
    }
    .class nested public sealed 'RecvEventEventHandler' extends [mscorlib]System.'MulticastDelegate'
    {
        .method public hidebysig newslot final virtual instance void 'Invoke'(class Microsoft.FlightSimulator.SimConnect.'SimConnect', class Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_EVENT') { ldnull throw }
    }
    .class nested public sealed 'RecvEventObjectAddremoveEventHandler' extends [mscorlib]System.'MulticastDelegate'
    {
        .method public hidebysig newslot final virtual instance void 'Invoke'(class Microsoft.FlightSimulator.SimConnect.'SimConnect', class Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_EVENT_OBJECT_ADDREMOVE') { ldnull throw }
    }
    .class nested public sealed 'RecvEventFilenameEventHandler' extends [mscorlib]System.'MulticastDelegate'
    {
        .method public hidebysig newslot final virtual instance void 'Invoke'(class Microsoft.FlightSimulator.SimConnect.'SimConnect', class Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_EVENT_FILENAME') { ldnull throw }
    }
    .class nested public sealed 'RecvEventFrameEventHandler' extends [mscorlib]System.'MulticastDelegate'
    {
        .method public hidebysig newslot final virtual instance void 'Invoke'(class Microsoft.FlightSimulator.SimConnect.'SimConnect', class Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_EVENT_FRAME') { ldnull throw }
    }
    .class nested public sealed 'RecvSimobjectDataEventHandler' extends [mscorlib]System.'MulticastDelegate'
    {
        .method public hidebysig newslot final virtual instance void 'Invoke'(class Microsoft.FlightSimulator.SimConnect.'SimConnect', class Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_SIMOBJECT_DATA') { ldnull throw }
    }
    .class nested public sealed 'RecvSimobjectDataBytypeEventHandler' extends [mscorlib]System.'MulticastDelegate'
    {
        .method public hidebysig newslot final virtual instance void 'Invoke'(class Microsoft.FlightSimulator.SimConnect.'SimConnect', class Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_SIMOBJECT_DATA_BYTYPE') { ldnull throw }
    }
    .class nested public sealed 'RecvAssignedObjectIdEventHandler' extends [mscorlib]System.'MulticastDelegate'
    {
        .method public hidebysig newslot final virtual instance void 'Invoke'(class Microsoft.FlightSimulator.SimConnect.'SimConnect', class Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_ASSIGNED_OBJECT_ID') { ldnull throw }
    }
    .class nested public sealed 'RecvSystemStateEventHandler' extends [mscorlib]System.'MulticastDelegate'
    {
        .method public hidebysig newslot final virtual instance void 'Invoke'(class Microsoft.FlightSimulator.SimConnect.'SimConnect', class Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_SYSTEM_STATE') { ldnull throw }
    }
    .class nested public sealed 'RecvClientDataEventHandler' extends [mscorlib]System.'MulticastDelegate'
    {
        .method public hidebysig newslot final virtual instance void 'Invoke'(class Microsoft.FlightSimulator.SimConnect.'SimConnect', class Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_CLIENT_DATA') { ldnull throw }
    }
}

.class public Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV' extends [mscorlib]System.'Object'
{
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
}

.class public sealed Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_PERIOD' extends [mscorlib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_PERIOD' 'SECOND' = int32(4)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_PERIOD' 'SIM_FRAME' = int32(3)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_PERIOD' 'VISUAL_FRAME' = int32(2)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_PERIOD' 'ONCE' = int32(1)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_PERIOD' 'NEVER' = int32(0)
}

.class public sealed Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE' extends [mscorlib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE' 'MAX' = int32(17)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE' 'XYZ' = int32(16)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE' 'LATLONALT' = int32(15)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE' 'WAYPOINT' = int32(14)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE' 'MARKERSTATE' = int32(13)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE' 'INITPOSITION' = int32(12)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE' 'STRINGV' = int32(11)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE' 'STRING260' = int32(10)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE' 'STRING256' = int32(9)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE' 'STRING128' = int32(8)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE' 'STRING64' = int32(7)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE' 'STRING32' = int32(6)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE' 'STRING8' = int32(5)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE' 'FLOAT64' = int32(4)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE' 'FLOAT32' = int32(3)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE' 'INT64' = int32(2)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE' 'INT32' = int32(1)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATATYPE' 'INVALID' = int32(0)
}

.class public Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_OPEN' extends Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV'
{
    .field public string 'szApplicationName'
    .field public uint32 modopt([mscorlib]System.Runtime.CompilerServices.'IsLong') 'dwApplicationVersionMajor'
    .field public uint32 modopt([mscorlib]System.Runtime.CompilerServices.'IsLong') 'dwApplicationBuildMajor'
    .field public uint32 modopt([mscorlib]System.Runtime.CompilerServices.'IsLong') 'dwApplicationBuildMinor'
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
}

.class public sealed Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_TEXT_TYPE' extends [mscorlib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_TEXT_TYPE' 'MENU' = int32(512)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_TEXT_TYPE' 'PRINT_CYAN' = int32(263)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_TEXT_TYPE' 'PRINT_MAGENTA' = int32(262)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_TEXT_TYPE' 'PRINT_YELLOW' = int32(261)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_TEXT_TYPE' 'PRINT_BLUE' = int32(260)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_TEXT_TYPE' 'PRINT_GREEN' = int32(259)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_TEXT_TYPE' 'PRINT_RED' = int32(258)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_TEXT_TYPE' 'PRINT_WHITE' = int32(257)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_TEXT_TYPE' 'PRINT_BLACK' = int32(256)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_TEXT_TYPE' 'SCROLL_CYAN' = int32(7)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_TEXT_TYPE' 'SCROLL_MAGENTA' = int32(6)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_TEXT_TYPE' 'SCROLL_YELLOW' = int32(5)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_TEXT_TYPE' 'SCROLL_BLUE' = int32(4)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_TEXT_TYPE' 'SCROLL_GREEN' = int32(3)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_TEXT_TYPE' 'SCROLL_RED' = int32(2)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_TEXT_TYPE' 'SCROLL_WHITE' = int32(1)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_TEXT_TYPE' 'SCROLL_BLACK' = int32(0)
}

.class public sealed Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_EVENT_FLAG' extends [mscorlib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_EVENT_FLAG' 'GROUPID_IS_PRIORITY' = int32(16)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_EVENT_FLAG' 'SLOW_REPEAT_TIMER' = int32(2)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_EVENT_FLAG' 'FAST_REPEAT_TIMER' = int32(1)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_EVENT_FLAG' 'DEFAULT' = int32(0)
}

.class public Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_EVENT' extends Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV'
{
    .field public uint32 modopt([mscorlib]System.Runtime.CompilerServices.'IsLong') 'uEventID'
    .field public uint32 modopt([mscorlib]System.Runtime.CompilerServices.'IsLong') 'dwData'
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
}

.class public sealed Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATA_SET_FLAG' extends [mscorlib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATA_SET_FLAG' 'TAGGED' = int32(1)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATA_SET_FLAG' 'DEFAULT' = int32(0)
}

.class public sealed Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_SIMOBJECT_TYPE' extends [mscorlib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_SIMOBJECT_TYPE' 'GROUND' = int32(5)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_SIMOBJECT_TYPE' 'BOAT' = int32(4)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_SIMOBJECT_TYPE' 'HELICOPTER' = int32(3)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_SIMOBJECT_TYPE' 'AIRCRAFT' = int32(2)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_SIMOBJECT_TYPE' 'ALL' = int32(1)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_SIMOBJECT_TYPE' 'USER' = int32(0)
}

.class public Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_CLIENT_DATA' extends Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_SIMOBJECT_DATA'
{
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
}

.class public Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_EVENT_FRAME' extends Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_EVENT'
{
    .field public float32 'fFrameRate'
    .field public float32 'fSimSpeed'
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
}

.class public sealed Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATA_INITPOSITION' extends [mscorlib]System.'ValueType'
{
    .field public float64 'Latitude'
    .field public float64 'Longitude'
    .field public float64 'Altitude'
}

.class public sealed Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATA_REQUEST_FLAG' extends [mscorlib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATA_REQUEST_FLAG' 'TAGGED' = int32(2)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATA_REQUEST_FLAG' 'CHANGED' = int32(1)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_DATA_REQUEST_FLAG' 'DEFAULT' = int32(0)
}

.class public Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_SYSTEM_STATE' extends Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV'
{
    .field public uint32 modopt([mscorlib]System.Runtime.CompilerServices.'IsLong') 'dwRequestID'
    .field public uint32 modopt([mscorlib]System.Runtime.CompilerServices.'IsLong') 'dwInteger'
    .field public string 'szString'
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
}

.class public sealed Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_CLIENT_DATA_PERIOD' extends [mscorlib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_CLIENT_DATA_PERIOD' 'SECOND' = int32(4)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_CLIENT_DATA_PERIOD' 'ON_SET' = int32(3)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_CLIENT_DATA_PERIOD' 'VISUAL_FRAME' = int32(2)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_CLIENT_DATA_PERIOD' 'ONCE' = int32(1)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_CLIENT_DATA_PERIOD' 'NEVER' = int32(0)
}

.class public Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_EVENT_FILENAME' extends Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_EVENT'
{
    .field public string 'szFileName'
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
}

.class public Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_SIMOBJECT_DATA' extends Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV'
{
    .field public uint32 modopt([mscorlib]System.Runtime.CompilerServices.'IsLong') 'dwRequestID'
    .field public uint32 modopt([mscorlib]System.Runtime.CompilerServices.'IsLong') 'dwObjectID'
    .field public uint32 modopt([mscorlib]System.Runtime.CompilerServices.'IsLong') 'dwDefineID'
    .field public uint32 modopt([mscorlib]System.Runtime.CompilerServices.'IsLong') 'dwDefineCount'
    .field public object[] 'dwData'
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
}

.class public sealed Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_CLIENT_DATA_SET_FLAG' extends [mscorlib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_CLIENT_DATA_SET_FLAG' 'TAGGED' = int32(1)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_CLIENT_DATA_SET_FLAG' 'DEFAULT' = int32(0)
}

.class public sealed Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_CREATE_CLIENT_DATA_FLAG' extends [mscorlib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_CREATE_CLIENT_DATA_FLAG' 'READ_ONLY' = int32(1)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_CREATE_CLIENT_DATA_FLAG' 'DEFAULT' = int32(0)
}

.class public Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_ASSIGNED_OBJECT_ID' extends Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV'
{
    .field public uint32 modopt([mscorlib]System.Runtime.CompilerServices.'IsLong') 'dwRequestID'
    .field public uint32 modopt([mscorlib]System.Runtime.CompilerServices.'IsLong') 'dwObjectID'
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
}

.class public sealed Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_CLIENT_DATA_REQUEST_FLAG' extends [mscorlib]System.'Enum'
{
    .field public specialname rtspecialname int32 value__
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_CLIENT_DATA_REQUEST_FLAG' 'TAGGED' = int32(2)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_CLIENT_DATA_REQUEST_FLAG' 'CHANGED' = int32(1)
    .field public static literal valuetype Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_CLIENT_DATA_REQUEST_FLAG' 'DEFAULT' = int32(0)
}

.class public Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_SIMOBJECT_DATA_BYTYPE' extends Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_SIMOBJECT_DATA'
{
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
}

.class public Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_EVENT_OBJECT_ADDREMOVE' extends Microsoft.FlightSimulator.SimConnect.'SIMCONNECT_RECV_EVENT'
{
    .method public hidebysig specialname rtspecialname instance void .ctor() { ldnull throw }
}
