/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The part of macOS' frameworks that the openfsd client uses (GLFW's Cocoa
 * files, miniaudio, src/gui/platform.c and backend_glfw.c), declared in our own
 * words, so that the client can be built on a computer without Apple's SDK
 * (tools/macos/build.sh). It is not a copy of Apple's headers and has nothing
 * that the client does not use. The headers beside it, with the names the code
 * includes, all come here.
 *
 * tools/macos/check.sh compares it with the real SDK, on a Mac: the code that
 * uses it has to compile to the same instructions with either. Run it after
 * every change here and after an update of GLFW or miniaudio. */
#ifndef OPENFSD_APPLE_H
#define OPENFSD_APPLE_H

/* the C library's, which come along with the frameworks' */
#include <AvailabilityMacros.h>
#include <assert.h>
#include <mach/mach.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif

#if defined(__cplusplus)
#error "C and Objective-C only"
#endif

/* ---- base types ---- */

typedef unsigned char Boolean;
typedef unsigned char UInt8;
typedef unsigned short UInt16;
typedef short SInt16;
typedef unsigned int UInt32;
typedef int SInt32;
typedef SInt16 OSErr;
typedef SInt32 OSStatus;
typedef UInt32 FourCharCode;
typedef FourCharCode DescType;
typedef FourCharCode AEKeyword, AEEventClass, AEEventID;
typedef UInt32 OptionBits;
typedef long Size;
typedef void *SRefCon;
typedef UInt16 UniChar;
typedef unsigned long UniCharCount;
typedef double CGFloat;

enum { noErr = 0, errAECoercionFail = -1700 };

/* ---- CoreFoundation ---- */

typedef unsigned long CFTypeID, CFOptionFlags, CFHashCode;
typedef long CFIndex;
typedef double CFTimeInterval;
typedef const void *CFTypeRef;
typedef const struct __CFAllocator *CFAllocatorRef;
typedef const struct __CFString *CFStringRef;
typedef const struct __CFArray *CFArrayRef;
typedef struct __CFArray *CFMutableArrayRef;
typedef const struct __CFDictionary *CFDictionaryRef;
typedef struct __CFDictionary *CFMutableDictionaryRef;
typedef const struct __CFData *CFDataRef;
typedef const struct __CFNumber *CFNumberRef;
typedef const struct __CFBoolean *CFBooleanRef;
typedef const struct __CFURL *CFURLRef;
typedef struct __CFBundle *CFBundleRef;
typedef struct __CFRunLoop *CFRunLoopRef;
typedef CFStringRef CFRunLoopMode;
typedef UInt32 CFStringEncoding;
typedef CFIndex CFNumberType;
typedef CFIndex CFComparisonResult;
typedef CFOptionFlags CFStringCompareFlags;
typedef SInt32 CFRunLoopRunResult;
typedef CFComparisonResult (*CFComparatorFunction)(const void *a, const void *b, void *context);

typedef struct {
    CFIndex location, length;
} CFRange;

static __inline__ __attribute__((always_inline)) CFRange CFRangeMake(CFIndex loc, CFIndex len)
{
    CFRange r;
    r.location = loc;
    r.length = len;
    return r;
}

typedef struct {
    CFIndex version;
    const void *(*retain)(CFAllocatorRef a, const void *v);
    void (*release)(CFAllocatorRef a, const void *v);
    CFStringRef (*copyDescription)(const void *v);
    Boolean (*equal)(const void *a, const void *b);
} CFArrayCallBacks;
typedef struct {
    CFIndex version;
    const void *(*retain)(CFAllocatorRef a, const void *v);
    void (*release)(CFAllocatorRef a, const void *v);
    CFStringRef (*copyDescription)(const void *v);
    Boolean (*equal)(const void *a, const void *b);
    CFHashCode (*hash)(const void *v);
} CFDictionaryKeyCallBacks;
typedef struct {
    CFIndex version;
    const void *(*retain)(CFAllocatorRef a, const void *v);
    void (*release)(CFAllocatorRef a, const void *v);
    CFStringRef (*copyDescription)(const void *v);
    Boolean (*equal)(const void *a, const void *b);
} CFDictionaryValueCallBacks;

enum { kCFCompareLessThan = -1, kCFCompareEqualTo = 0, kCFCompareGreaterThan = 1 };
enum { kCFNumberSInt32Type = 3, kCFNumberIntType = 9, kCFNumberLongType = 10 };
enum { kCFStringEncodingASCII = 0x0600, kCFStringEncodingUTF8 = 0x08000100 };

extern const CFAllocatorRef kCFAllocatorDefault, kCFAllocatorNull;
extern const CFArrayCallBacks kCFTypeArrayCallBacks;
extern const CFDictionaryKeyCallBacks kCFTypeDictionaryKeyCallBacks;
extern const CFDictionaryValueCallBacks kCFTypeDictionaryValueCallBacks;
extern const CFBooleanRef kCFBooleanTrue;
extern const CFRunLoopMode kCFRunLoopDefaultMode;

#define CFSTR(z) ((CFStringRef)__builtin___CFStringMakeConstantString("" z ""))

void CFRelease(CFTypeRef o);
CFTypeID CFGetTypeID(CFTypeRef o);
CFTypeID CFStringGetTypeID(void);
CFMutableArrayRef CFArrayCreateMutable(CFAllocatorRef a, CFIndex capacity, const CFArrayCallBacks *cb);
void CFArrayAppendValue(CFMutableArrayRef a, const void *v);
CFIndex CFArrayGetCount(CFArrayRef a);
const void *CFArrayGetValueAtIndex(CFArrayRef a, CFIndex i);
void CFArraySortValues(CFMutableArrayRef a, CFRange r, CFComparatorFunction f, void *context);
CFMutableDictionaryRef CFDictionaryCreateMutable(CFAllocatorRef a, CFIndex capacity, const CFDictionaryKeyCallBacks *k,
                                                 const CFDictionaryValueCallBacks *v);
const void *CFDictionaryGetValue(CFDictionaryRef d, const void *key);
Boolean CFDictionaryGetValueIfPresent(CFDictionaryRef d, const void *key, const void **v);
void CFDictionarySetValue(CFMutableDictionaryRef d, const void *key, const void *v);
CFDataRef CFDataCreate(CFAllocatorRef a, const UInt8 *p, CFIndex n);
const UInt8 *CFDataGetBytePtr(CFDataRef d);
CFIndex CFDataGetLength(CFDataRef d);
CFTypeID CFDataGetTypeID(void);
CFNumberRef CFNumberCreate(CFAllocatorRef a, CFNumberType t, const void *v);
Boolean CFNumberGetValue(CFNumberRef n, CFNumberType t, void *v);
CFStringRef CFStringCreateWithCString(CFAllocatorRef a, const char *z, CFStringEncoding e);
CFStringRef CFStringCreateWithCharactersNoCopy(CFAllocatorRef a, const UniChar *p, CFIndex n, CFAllocatorRef free_with);
Boolean CFStringGetCString(CFStringRef s, char *out, CFIndex cap, CFStringEncoding e);
CFIndex CFStringGetLength(CFStringRef s);
CFIndex CFStringGetMaximumSizeForEncoding(CFIndex n, CFStringEncoding e);
CFComparisonResult CFStringCompare(CFStringRef a, CFStringRef b, CFStringCompareFlags f);
CFArrayRef CFLocaleCopyPreferredLanguages(void);
CFBundleRef CFBundleGetMainBundle(void);
CFDictionaryRef CFBundleCopyInfoDictionaryInDirectory(CFURLRef u);
CFBundleRef CFBundleGetBundleWithIdentifier(CFStringRef id_);
void *CFBundleGetFunctionPointerForName(CFBundleRef b, CFStringRef name);
void *CFBundleGetDataPointerForName(CFBundleRef b, CFStringRef name);
CFURLRef CFBundleCopyResourcesDirectoryURL(CFBundleRef b);
CFURLRef CFBundleCopyPrivateFrameworksURL(CFBundleRef b);
CFStringRef CFURLCopyLastPathComponent(CFURLRef u);
CFURLRef CFURLCreateCopyAppendingPathComponent(CFAllocatorRef a, CFURLRef u, CFStringRef leaf, Boolean dir);
CFURLRef CFURLCreateFromFileSystemRepresentation(CFAllocatorRef a, const UInt8 *path, CFIndex n, Boolean dir);
Boolean CFURLGetFileSystemRepresentation(CFURLRef u, Boolean against_base, UInt8 *out, CFIndex cap);
CFRunLoopRef CFRunLoopGetMain(void);
CFRunLoopRunResult CFRunLoopRunInMode(CFRunLoopMode m, CFTimeInterval s, Boolean return_after_one);

/* ---- Security: the Keychain ---- */

enum { errSecSuccess = 0, errSecItemNotFound = -25300 };
extern const CFStringRef kSecClass, kSecClassGenericPassword, kSecAttrService, kSecAttrAccount, kSecAttrLabel;
extern const CFStringRef kSecValueData, kSecReturnData, kSecMatchLimit, kSecMatchLimitOne;
OSStatus SecItemAdd(CFDictionaryRef attributes, CFTypeRef *result);
OSStatus SecItemCopyMatching(CFDictionaryRef query, CFTypeRef *result);
OSStatus SecItemDelete(CFDictionaryRef query);

/* ---- Apple events (a join link that is opened), keyboard layouts ---- */

#pragma pack(push, 2)
typedef struct AEDesc {
    DescType descriptorType;
    struct OpaqueAEDataStorageType **dataHandle;
} AEDesc;
#pragma pack(pop)
typedef AEDesc AppleEvent;
typedef OSErr (*AEEventHandlerProcPtr)(const AppleEvent *ev, AppleEvent *reply, SRefCon ref);
typedef AEEventHandlerProcPtr AEEventHandlerUPP;
#define NewAEEventHandlerUPP(f) (f)
enum { keyDirectObject = 0x2d2d2d2d /* '----' */, typeUTF8Text = 0x75746638 /* 'utf8' */ };
OSErr AEGetParamPtr(const AppleEvent *ev, AEKeyword key, DescType want, DescType *is, void *out, Size cap, Size *n);
OSErr AEInstallEventHandler(AEEventClass c, AEEventID id_, AEEventHandlerUPP f, SRefCon ref, Boolean system);

typedef struct UCKeyboardLayout UCKeyboardLayout;
typedef struct __TISInputSource *TISInputSourceRef;
enum { kUCKeyActionDisplay = 3, kUCKeyTranslateNoDeadKeysBit = 0 };
OSStatus UCKeyTranslate(const UCKeyboardLayout *l, UInt16 key, UInt16 action, UInt32 modifiers, UInt32 kind,
                        OptionBits options, UInt32 *dead, UniCharCount cap, UniCharCount *n, UniChar *out);

/* ---- CoreGraphics ---- */

typedef struct CGPoint {
    CGFloat x, y;
} CGPoint;
typedef struct CGSize {
    CGFloat width, height;
} CGSize;
typedef struct CGRect {
    CGPoint origin;
    CGSize size;
} CGRect;

static __inline__ CGPoint CGPointMake(CGFloat x, CGFloat y)
{
    CGPoint p;
    p.x = x;
    p.y = y;
    return p;
}

typedef SInt32 CGError;
typedef uint32_t CGDirectDisplayID, CGOpenGLDisplayMask, CGDisplayFadeReservationToken;
typedef float CGGammaValue, CGDisplayFadeInterval, CGDisplayBlendFraction, CGDisplayReservationInterval;
typedef struct CGDisplayMode *CGDisplayModeRef;
typedef struct __CGEventSource *CGEventSourceRef;
typedef int32_t CGEventSourceStateID;

enum { kCGLPFASupportsAutomaticGraphicsSwitching = 101 }; /* OpenGL.framework */
enum { kCGErrorSuccess = 0, kCGEventSourceStateHIDSystemState = 1 };
#define kCGNullDirectDisplay ((CGDirectDisplayID)0)
#define kCGDisplayFadeReservationInvalidToken (0)
#define kCGDisplayBlendNormal (0.0)
#define kCGDisplayBlendSolidColor (1.0)

CGDirectDisplayID CGMainDisplayID(void);
CGError CGGetOnlineDisplayList(uint32_t cap, CGDirectDisplayID *out, uint32_t *n);
CGDirectDisplayID CGOpenGLDisplayMaskToDisplayID(CGOpenGLDisplayMask m);
boolean_t CGDisplayIsAsleep(CGDirectDisplayID d);
CGRect CGDisplayBounds(CGDirectDisplayID d);
CGSize CGDisplayScreenSize(CGDirectDisplayID d);
uint32_t CGDisplayUnitNumber(CGDirectDisplayID d);
uint32_t CGDisplayVendorNumber(CGDirectDisplayID d);
uint32_t CGDisplayModelNumber(CGDirectDisplayID d);
CFArrayRef CGDisplayCopyAllDisplayModes(CGDirectDisplayID d, CFDictionaryRef options);
CGDisplayModeRef CGDisplayCopyDisplayMode(CGDirectDisplayID d);
CGError CGDisplaySetDisplayMode(CGDirectDisplayID d, CGDisplayModeRef m, CFDictionaryRef options);
size_t CGDisplayModeGetWidth(CGDisplayModeRef m);
size_t CGDisplayModeGetHeight(CGDisplayModeRef m);
double CGDisplayModeGetRefreshRate(CGDisplayModeRef m);
uint32_t CGDisplayModeGetIOFlags(CGDisplayModeRef m);
void CGDisplayModeRelease(CGDisplayModeRef m);
uint32_t CGDisplayGammaTableCapacity(CGDirectDisplayID d);
CGError CGGetDisplayTransferByTable(CGDirectDisplayID d, uint32_t cap, CGGammaValue *r, CGGammaValue *g,
                                    CGGammaValue *b, uint32_t *n);
CGError CGSetDisplayTransferByTable(CGDirectDisplayID d, uint32_t n, const CGGammaValue *r, const CGGammaValue *g,
                                    const CGGammaValue *b);
CGError CGAcquireDisplayFadeReservation(CGDisplayReservationInterval s, CGDisplayFadeReservationToken *t);
CGError CGReleaseDisplayFadeReservation(CGDisplayFadeReservationToken t);
CGError CGDisplayFade(CGDisplayFadeReservationToken t, CGDisplayFadeInterval s, CGDisplayBlendFraction from,
                      CGDisplayBlendFraction to, float r, float g, float b, boolean_t wait);
CGError CGDisplayMoveCursorToPoint(CGDirectDisplayID d, CGPoint p);
CGError CGWarpMouseCursorPosition(CGPoint p);
CGError CGAssociateMouseAndMouseCursorPosition(boolean_t on);
CGEventSourceRef CGEventSourceCreate(CGEventSourceStateID s);
void CGEventSourceSetLocalEventsSuppressionInterval(CGEventSourceRef s, CFTimeInterval t);

/* ---- IOKit: displays' names, joysticks ---- */

typedef mach_port_t io_object_t, io_iterator_t, io_service_t, io_registry_entry_t;
typedef int IOReturn;
typedef UInt32 IOOptionBits;
enum { kIOReturnSuccess = 0, kNilOptions = 0 };
enum { kDisplayModeValidFlag = 1, kDisplayModeSafeFlag = 2, kDisplayModeInterlacedFlag = 0x40, kDisplayModeStretchedFlag = 0x800 };
enum { kIODisplayOnlyPreferredName = 0x200 };
#define kDisplayVendorID "DisplayVendorID"
#define kDisplayProductID "DisplayProductID"
#define kDisplayProductName "DisplayProductName"
io_object_t IOIteratorNext(io_iterator_t i);
int IOObjectRelease(io_object_t o);
CFMutableDictionaryRef IOServiceMatching(const char *name);
int IOServiceGetMatchingServices(mach_port_t master, CFDictionaryRef matching, io_iterator_t *i);
CFTypeRef IORegistryEntryCreateCFProperty(io_registry_entry_t e, CFStringRef key, CFAllocatorRef a, IOOptionBits o);
CFDictionaryRef IODisplayCreateInfoDictionary(io_service_t s, IOOptionBits o);

typedef struct __IOHIDManager *IOHIDManagerRef;
typedef struct __IOHIDDevice *IOHIDDeviceRef;
typedef struct __IOHIDElement *IOHIDElementRef;
typedef struct __IOHIDValue *IOHIDValueRef;
typedef uint32_t IOHIDElementType;
typedef void (*IOHIDDeviceCallback)(void *context, IOReturn r, void *sender, IOHIDDeviceRef d);
enum { kIOHIDOptionsTypeNone = 0 };
enum { kIOHIDElementTypeInput_Misc = 1, kIOHIDElementTypeInput_Button = 2, kIOHIDElementTypeInput_Axis = 3 };
#define kIOHIDVendorIDKey "VendorID"
#define kIOHIDProductIDKey "ProductID"
#define kIOHIDVersionNumberKey "VersionNumber"
#define kIOHIDProductKey "Product"
#define kIOHIDDeviceUsageKey "DeviceUsage"
#define kIOHIDDeviceUsagePageKey "DeviceUsagePage"
IOHIDManagerRef IOHIDManagerCreate(CFAllocatorRef a, IOOptionBits o);
IOReturn IOHIDManagerOpen(IOHIDManagerRef m, IOOptionBits o);
void IOHIDManagerSetDeviceMatchingMultiple(IOHIDManagerRef m, CFArrayRef what);
void IOHIDManagerRegisterDeviceMatchingCallback(IOHIDManagerRef m, IOHIDDeviceCallback f, void *context);
void IOHIDManagerRegisterDeviceRemovalCallback(IOHIDManagerRef m, IOHIDDeviceCallback f, void *context);
void IOHIDManagerScheduleWithRunLoop(IOHIDManagerRef m, CFRunLoopRef l, CFStringRef mode);
CFTypeRef IOHIDDeviceGetProperty(IOHIDDeviceRef d, CFStringRef key);
CFArrayRef IOHIDDeviceCopyMatchingElements(IOHIDDeviceRef d, CFDictionaryRef what, IOOptionBits o);
IOReturn IOHIDDeviceGetValue(IOHIDDeviceRef d, IOHIDElementRef e, IOHIDValueRef *v);
CFTypeID IOHIDElementGetTypeID(void);
IOHIDElementType IOHIDElementGetType(IOHIDElementRef e);
uint32_t IOHIDElementGetUsage(IOHIDElementRef e);
uint32_t IOHIDElementGetUsagePage(IOHIDElementRef e);
CFIndex IOHIDElementGetLogicalMin(IOHIDElementRef e);
CFIndex IOHIDElementGetLogicalMax(IOHIDElementRef e);
CFIndex IOHIDValueGetIntegerValue(IOHIDValueRef v);

/* USB's own numbers (HID Usage Tables) */
enum { kHIDPage_GenericDesktop = 1, kHIDPage_Simulation = 2, kHIDPage_Button = 9, kHIDPage_Consumer = 12 };
enum {
    kHIDUsage_GD_Joystick = 0x04, kHIDUsage_GD_GamePad = 0x05, kHIDUsage_GD_MultiAxisController = 0x08,
    kHIDUsage_GD_X = 0x30, kHIDUsage_GD_Y = 0x31, kHIDUsage_GD_Z = 0x32,
    kHIDUsage_GD_Rx = 0x33, kHIDUsage_GD_Ry = 0x34, kHIDUsage_GD_Rz = 0x35,
    kHIDUsage_GD_Slider = 0x36, kHIDUsage_GD_Dial = 0x37, kHIDUsage_GD_Wheel = 0x38, kHIDUsage_GD_Hatswitch = 0x39,
    kHIDUsage_GD_Start = 0x3d, kHIDUsage_GD_Select = 0x3e, kHIDUsage_GD_SystemMainMenu = 0x85,
    kHIDUsage_GD_DPadUp = 0x90, kHIDUsage_GD_DPadDown = 0x91, kHIDUsage_GD_DPadRight = 0x92, kHIDUsage_GD_DPadLeft = 0x93
};
enum {
    kHIDUsage_Sim_Rudder = 0xba, kHIDUsage_Sim_Throttle = 0xbb, kHIDUsage_Sim_Accelerator = 0xc4,
    kHIDUsage_Sim_Brake = 0xc5, kHIDUsage_Sim_Steering = 0xc8
};

/* ---- CoreAudio, AudioToolbox: sound (third_party/miniaudio) ----
 * Types and numbers only: miniaudio finds the functions at run time. */

typedef float Float32;
typedef double Float64;
typedef UInt32 AudioObjectID, AudioObjectPropertySelector, AudioObjectPropertyScope, AudioObjectPropertyElement;
typedef struct AudioObjectPropertyAddress {
    AudioObjectPropertySelector mSelector;
    AudioObjectPropertyScope mScope;
    AudioObjectPropertyElement mElement;
} AudioObjectPropertyAddress;
typedef OSStatus (*AudioObjectPropertyListenerProc)(AudioObjectID o, UInt32 n, const AudioObjectPropertyAddress *changed,
                                                    void *ref);
enum { kAudioObjectSystemObject = 1, kAudioObjectPropertyElementMain = 0 };
enum {
    kAudioObjectPropertyScopeGlobal = 0x676c6f62, /* 'glob' */
    kAudioObjectPropertyScopeInput = 0x696e7074, /* 'inpt' */
    kAudioObjectPropertyScopeOutput = 0x6f757470 /* 'outp' */
};
enum {
    kAudioHardwarePropertyDevices = 0x64657623, /* 'dev#' */
    kAudioHardwarePropertyDefaultInputDevice = 0x64496e20, /* 'dIn ' */
    kAudioHardwarePropertyDefaultOutputDevice = 0x644f7574, /* 'dOut' */
    kAudioDevicePropertyDeviceUID = 0x75696420, /* 'uid ' */
    kAudioDevicePropertyDeviceNameCFString = 0x6c6e616d, /* 'lnam' */
    kAudioDevicePropertyStreamConfiguration = 0x736c6179, /* 'slay' */
    kAudioDevicePropertyPreferredChannelLayout = 0x73726e64, /* 'srnd' */
    kAudioDevicePropertyNominalSampleRate = 0x6e737274, /* 'nsrt' */
    kAudioDevicePropertyAvailableNominalSampleRates = 0x6e737223, /* 'nsr#' */
    kAudioDevicePropertyBufferFrameSize = 0x6673697a, /* 'fsiz' */
    kAudioDevicePropertyBufferFrameSizeRange = 0x66737a23, /* 'fsz#' */
    kAudioStreamPropertyAvailableVirtualFormats = 0x73666d61 /* 'sfma' */
};
enum {
    kAudioHardwareNotRunningError = 0x73746f70, /* 'stop' */
    kAudioHardwareUnspecifiedError = 0x77686174, /* 'what' */
    kAudioHardwareUnknownPropertyError = 0x77686f3f, /* 'who?' */
    kAudioHardwareBadPropertySizeError = 0x2173697a, /* '!siz' */
    kAudioHardwareIllegalOperationError = 0x6e6f7065, /* 'nope' */
    kAudioHardwareBadObjectError = 0x216f626a, /* '!obj' */
    kAudioHardwareBadDeviceError = 0x21646576, /* '!dev' */
    kAudioHardwareBadStreamError = 0x21737472, /* '!str' */
    kAudioHardwareUnsupportedOperationError = 0x756e6f70, /* 'unop' */
    kAudioDeviceUnsupportedFormatError = 0x21646174, /* '!dat' */
    kAudioDevicePermissionsError = 0x21686f67 /* '!hog' */
};

typedef struct AudioValueRange {
    Float64 mMinimum, mMaximum;
} AudioValueRange;
typedef struct AudioStreamBasicDescription {
    Float64 mSampleRate;
    UInt32 mFormatID, mFormatFlags, mBytesPerPacket, mFramesPerPacket, mBytesPerFrame, mChannelsPerFrame;
    UInt32 mBitsPerChannel, mReserved;
} AudioStreamBasicDescription;
typedef struct AudioStreamRangedDescription {
    AudioStreamBasicDescription mFormat;
    AudioValueRange mSampleRateRange;
} AudioStreamRangedDescription;
enum { kAudioFormatLinearPCM = 0x6c70636d /* 'lpcm' */ };
enum {
    kLinearPCMFormatFlagIsFloat = 1, kAudioFormatFlagIsBigEndian = 2, kLinearPCMFormatFlagIsSignedInteger = 4,
    kLinearPCMFormatFlagIsAlignedHigh = 0x10, kAudioFormatFlagIsNonInterleaved = 0x20
};
typedef struct AudioBuffer {
    UInt32 mNumberChannels, mDataByteSize;
    void *mData;
} AudioBuffer;
typedef struct AudioBufferList {
    UInt32 mNumberBuffers;
    AudioBuffer mBuffers[1]; /* as many as it says */
} AudioBufferList;

typedef UInt32 AudioChannelLabel, AudioChannelLayoutTag;
typedef struct AudioChannelDescription {
    AudioChannelLabel mChannelLabel;
    UInt32 mChannelFlags;
    Float32 mCoordinates[3];
} AudioChannelDescription;
typedef struct AudioChannelLayout {
    AudioChannelLayoutTag mChannelLayoutTag;
    UInt32 mChannelBitmap, mNumberChannelDescriptions;
    AudioChannelDescription mChannelDescriptions[1]; /* as many as it says */
} AudioChannelLayout;
#define AudioChannelLayoutTag_GetNumberOfChannels(tag) ((UInt32)(tag) & 0xffffu)
enum {
    kAudioChannelLayoutTag_UseChannelDescriptions = 0x0, kAudioChannelLayoutTag_UseChannelBitmap = 0x10000,
    kAudioChannelLayoutTag_Mono = 0x640001, kAudioChannelLayoutTag_Stereo = 0x650002,
    kAudioChannelLayoutTag_StereoHeadphones = 0x660002, kAudioChannelLayoutTag_MatrixStereo = 0x670002,
    kAudioChannelLayoutTag_MidSide = 0x680002, kAudioChannelLayoutTag_XY = 0x690002,
    kAudioChannelLayoutTag_Binaural = 0x6a0002, kAudioChannelLayoutTag_Ambisonic_B_Format = 0x6b0004,
    kAudioChannelLayoutTag_Quadraphonic = 0x6c0004, kAudioChannelLayoutTag_Pentagonal = 0x6d0005,
    kAudioChannelLayoutTag_Hexagonal = 0x6e0006, kAudioChannelLayoutTag_Octagonal = 0x6f0008
};
enum {
    kAudioChannelLabel_Unknown = 0xffffffff, kAudioChannelLabel_Unused = 0, kAudioChannelLabel_UseCoordinates = 100,
    kAudioChannelLabel_Left = 1, kAudioChannelLabel_Right = 2, kAudioChannelLabel_Center = 3,
    kAudioChannelLabel_LFEScreen = 4, kAudioChannelLabel_LeftSurround = 5, kAudioChannelLabel_RightSurround = 6,
    kAudioChannelLabel_LeftCenter = 7, kAudioChannelLabel_RightCenter = 8, kAudioChannelLabel_CenterSurround = 9,
    kAudioChannelLabel_LeftSurroundDirect = 10, kAudioChannelLabel_RightSurroundDirect = 11,
    kAudioChannelLabel_TopCenterSurround = 12, kAudioChannelLabel_VerticalHeightLeft = 13,
    kAudioChannelLabel_VerticalHeightCenter = 14, kAudioChannelLabel_VerticalHeightRight = 15,
    kAudioChannelLabel_TopBackLeft = 16, kAudioChannelLabel_TopBackCenter = 17, kAudioChannelLabel_TopBackRight = 18,
    kAudioChannelLabel_RearSurroundLeft = 33, kAudioChannelLabel_RearSurroundRight = 34,
    kAudioChannelLabel_LeftWide = 35, kAudioChannelLabel_RightWide = 36, kAudioChannelLabel_LFE2 = 37,
    kAudioChannelLabel_LeftTotal = 38, kAudioChannelLabel_RightTotal = 39, kAudioChannelLabel_HearingImpaired = 40,
    kAudioChannelLabel_Narration = 41, kAudioChannelLabel_Mono = 42, kAudioChannelLabel_DialogCentricMix = 43,
    kAudioChannelLabel_CenterSurroundDirect = 44, kAudioChannelLabel_Haptic = 45,
    kAudioChannelLabel_Ambisonic_W = 200, kAudioChannelLabel_Ambisonic_X = 201, kAudioChannelLabel_Ambisonic_Y = 202,
    kAudioChannelLabel_Ambisonic_Z = 203, kAudioChannelLabel_MS_Mid = 204, kAudioChannelLabel_MS_Side = 205,
    kAudioChannelLabel_XY_X = 206, kAudioChannelLabel_XY_Y = 207, kAudioChannelLabel_HeadphonesLeft = 301,
    kAudioChannelLabel_HeadphonesRight = 302, kAudioChannelLabel_ClickTrack = 304,
    kAudioChannelLabel_ForeignLanguage = 305, kAudioChannelLabel_Discrete = 400,
    kAudioChannelLabel_Discrete_0 = 0x10000, kAudioChannelLabel_Discrete_1 = 0x10001,
    kAudioChannelLabel_Discrete_2 = 0x10002, kAudioChannelLabel_Discrete_3 = 0x10003,
    kAudioChannelLabel_Discrete_4 = 0x10004, kAudioChannelLabel_Discrete_5 = 0x10005,
    kAudioChannelLabel_Discrete_6 = 0x10006, kAudioChannelLabel_Discrete_7 = 0x10007,
    kAudioChannelLabel_Discrete_8 = 0x10008, kAudioChannelLabel_Discrete_9 = 0x10009,
    kAudioChannelLabel_Discrete_10 = 0x1000a, kAudioChannelLabel_Discrete_11 = 0x1000b,
    kAudioChannelLabel_Discrete_12 = 0x1000c, kAudioChannelLabel_Discrete_13 = 0x1000d,
    kAudioChannelLabel_Discrete_14 = 0x1000e, kAudioChannelLabel_Discrete_15 = 0x1000f,
    kAudioChannelLabel_Discrete_65535 = 0x1ffff
};

typedef struct OpaqueAudioComponent *AudioComponent;
typedef struct ComponentInstanceRecord *AudioComponentInstance, *AudioUnit;
typedef struct AudioTimeStamp AudioTimeStamp; /* only handed on */
typedef UInt32 AudioUnitPropertyID, AudioUnitScope, AudioUnitElement, AudioUnitRenderActionFlags;
typedef struct AudioComponentDescription {
    FourCharCode componentType, componentSubType, componentManufacturer;
    UInt32 componentFlags, componentFlagsMask;
} AudioComponentDescription;
typedef void (*AudioUnitPropertyListenerProc)(void *ref, AudioUnit u, AudioUnitPropertyID p, AudioUnitScope s, AudioUnitElement e);
typedef OSStatus (*AURenderCallback)(void *ref, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *when, UInt32 bus,
                                     UInt32 frames, AudioBufferList *data);
typedef struct AURenderCallbackStruct {
    AURenderCallback inputProc;
    void *inputProcRefCon;
} AURenderCallbackStruct;
enum {
    kAudioUnitType_Output = 0x61756f75, /* 'auou' */
    kAudioUnitSubType_HALOutput = 0x6168616c, /* 'ahal' */
    kAudioUnitManufacturer_Apple = 0x6170706c /* 'appl' */
};
enum { kAudioUnitScope_Global = 0, kAudioUnitScope_Input = 1, kAudioUnitScope_Output = 2 };
enum {
    kAudioUnitProperty_StreamFormat = 8, kAudioUnitProperty_MaximumFramesPerSlice = 14,
    kAudioUnitProperty_AudioChannelLayout = 19, kAudioUnitProperty_SetRenderCallback = 23,
    kAudioOutputUnitProperty_CurrentDevice = 2000, kAudioOutputUnitProperty_IsRunning = 2001,
    kAudioOutputUnitProperty_EnableIO = 2003, kAudioOutputUnitProperty_SetInputCallback = 2005
};

#if defined(__OBJC__)
#include "openfsd_cocoa.h"
#endif

#endif
