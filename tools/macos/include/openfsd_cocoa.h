/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What GLFW's Cocoa files use of Foundation and AppKit (see openfsd_apple.h). */
#ifndef OPENFSD_COCOA_H
#define OPENFSD_COCOA_H

#include <objc/NSObject.h>
#include <objc/objc.h>

/* ---- Foundation ---- */

@class NSString;
@interface NSObject (KeyValueOpenfsd)
- (id)valueForKey:(NSString *)key;
@end
@interface NSObject (LayerOpenfsd) /* Core Animation's, sent to a CAMetalLayer that is looked up by its name */
+ (id)layer;
- (void)setContentsScale:(double)s;
@end

typedef double NSTimeInterval;
typedef CGPoint NSPoint;
typedef CGSize NSSize;
typedef CGRect NSRect;
typedef struct _NSRange {
    NSUInteger location, length;
} NSRange;
typedef NSRange *NSRangePointer;
typedef unsigned short unichar;

#define NS_OPENFSD_INLINE static __inline__ __attribute__((always_inline))
#define NSNotFound NSIntegerMax

NS_OPENFSD_INLINE NSPoint NSMakePoint(CGFloat x, CGFloat y) { NSPoint p; p.x = x; p.y = y; return p; }
NS_OPENFSD_INLINE NSSize NSMakeSize(CGFloat w, CGFloat h) { NSSize s; s.width = w; s.height = h; return s; }
NS_OPENFSD_INLINE NSRect NSMakeRect(CGFloat x, CGFloat y, CGFloat w, CGFloat h)
{
    NSRect r;
    r.origin.x = x;
    r.origin.y = y;
    r.size.width = w;
    r.size.height = h;
    return r;
}
NS_OPENFSD_INLINE NSRange NSMakeRange(NSUInteger at, NSUInteger n) { NSRange r; r.location = at; r.length = n; return r; }
NS_OPENFSD_INLINE NSPoint NSPointFromCGPoint(CGPoint p) { return p; }
NS_OPENFSD_INLINE CGPoint NSPointToCGPoint(NSPoint p) { return p; }
extern BOOL NSMouseInRect(NSPoint p, NSRect r, BOOL flipped);
extern SEL NSSelectorFromString(NSString *name);

typedef struct {
    unsigned long state;
    id __unsafe_unretained *itemsPtr;
    unsigned long *mutationsPtr;
    unsigned long extra[5];
} NSFastEnumerationState;
@protocol NSFastEnumeration
- (NSUInteger)countByEnumeratingWithState:(NSFastEnumerationState *)state
                                  objects:(id __unsafe_unretained [])buffer
                                    count:(NSUInteger)len;
@end

@class NSArray, NSAttributedString, NSBundle, NSColor, NSCursor, NSDate, NSDictionary, NSError, NSEvent, NSImage, NSMenu;
@class NSMenuItem, NSNotification, NSOpenGLPixelFormat, NSPasteboard, NSScreen, NSURL, NSView, NSWindow;

typedef NSString *NSNotificationName;
typedef NSString *NSRunLoopMode;
enum { NSUTF32StringEncoding = 0x8c000100 };

@interface NSString : NSObject
@property(readonly) NSUInteger length;
@property(readonly) const char *UTF8String;
@property(readonly, copy) NSString *decomposedStringWithCanonicalMapping;
+ (instancetype)stringWithUTF8String:(const char *)z;
+ (instancetype)stringWithFormat:(NSString *)f, ... __attribute__((format(__NSString__, 1, 2)));
- (BOOL)isEqualToString:(NSString *)s;
- (BOOL)getBytes:(void *)buffer
         maxLength:(NSUInteger)cap
        usedLength:(NSUInteger *)used
          encoding:(NSUInteger)encoding
           options:(NSUInteger)options
             range:(NSRange)range
    remainingRange:(NSRangePointer)left;
@end
@interface NSMutableString : NSString
- (void)setString:(NSString *)s;
@end
@interface NSAttributedString : NSObject
@property(readonly) NSUInteger length;
@property(readonly, copy) NSString *string;
- (instancetype)initWithString:(NSString *)s;
- (instancetype)initWithAttributedString:(NSAttributedString *)s;
@end
@interface NSMutableAttributedString : NSAttributedString
@property(readonly, retain) NSMutableString *mutableString;
@end
@interface NSData : NSObject
@property(readonly) const void *bytes;
@end
@interface NSNumber : NSObject
+ (NSNumber *)numberWithBool:(BOOL)v;
@property(readonly) unsigned int unsignedIntValue;
@end
@interface NSArray : NSObject <NSFastEnumeration>
@property(readonly) NSUInteger count;
- (id)objectAtIndexedSubscript:(NSUInteger)i;
- (id)objectAtIndex:(NSUInteger)i;
- (BOOL)containsObject:(id)o;
+ (instancetype)array;
+ (instancetype)arrayWithObjects:(const id[])o count:(NSUInteger)n;
@end
@interface NSDictionary : NSObject
- (id)objectForKey:(id)key;
- (id)objectForKeyedSubscript:(id)key;
+ (instancetype)dictionaryWithObjects:(const id[])o forKeys:(const id[])k count:(NSUInteger)n;
@end
@interface NSDate : NSObject
@property(class, readonly, copy) NSDate *distantPast, *distantFuture;
+ (instancetype)dateWithTimeIntervalSinceNow:(NSTimeInterval)s;
@end
@interface NSURL : NSObject
@property(readonly) const char *fileSystemRepresentation;
@end
@interface NSBundle : NSObject
@property(class, readonly, retain) NSBundle *mainBundle;
@property(readonly, copy) NSDictionary *infoDictionary;
+ (NSBundle *)bundleWithPath:(NSString *)path;
- (Class)classNamed:(NSString *)name;
- (NSString *)pathForResource:(NSString *)name ofType:(NSString *)ext;
@end
@interface NSBundle (NSNibLoadingOpenfsd)
- (BOOL)loadNibNamed:(NSString *)name owner:(id)owner topLevelObjects:(NSArray **)objects;
@end
@interface NSUserDefaults : NSObject
@property(class, readonly, retain) NSUserDefaults *standardUserDefaults;
- (void)registerDefaults:(NSDictionary *)d;
@end
@interface NSThread : NSObject
+ (void)detachNewThreadSelector:(SEL)s toTarget:(id)t withObject:(id)o;
@end
@interface NSNotification : NSObject
@end
@interface NSNotificationCenter : NSObject
@property(class, readonly, retain) NSNotificationCenter *defaultCenter;
- (void)addObserver:(id)o selector:(SEL)s name:(NSNotificationName)n object:(id)from;
- (void)removeObserver:(id)o;
- (void)removeObserver:(id)o name:(NSNotificationName)n object:(id)from;
@end
@interface NSProcessInfo : NSObject
@end
extern NSRunLoopMode const NSDefaultRunLoopMode;

/* ---- AppKit ---- */

typedef NSUInteger NSEventMask, NSEventModifierFlags, NSWindowStyleMask, NSWindowCollectionBehavior, NSDragOperation;
typedef NSUInteger NSTrackingAreaOptions, NSBitmapFormat, NSBackingStoreType, NSEventType, NSWindowOcclusionState;
typedef NSUInteger NSApplicationTerminateReply, NSRequestUserAttentionType;
typedef NSInteger NSApplicationActivationPolicy, NSWindowTabbingMode, NSWindowLevel, NSOpenGLContextParameter;
typedef NSString *NSPasteboardType;
typedef NSString *NSColorSpaceName;
typedef uint32_t NSOpenGLPixelFormatAttribute;

#define NSEventMaskAny NSUIntegerMax
static const NSEventMask NSEventMaskKeyUp = 1ULL << 11;
static const NSEventModifierFlags NSEventModifierFlagCapsLock = 1 << 16, NSEventModifierFlagShift = 1 << 17,
                                  NSEventModifierFlagControl = 1 << 18, NSEventModifierFlagOption = 1 << 19,
                                  NSEventModifierFlagCommand = 1 << 20,
                                  NSEventModifierFlagDeviceIndependentFlagsMask = 0xffff0000UL;
enum { NSEventTypeApplicationDefined = 15 };
enum {
    NSWindowStyleMaskBorderless = 0, NSWindowStyleMaskTitled = 1, NSWindowStyleMaskClosable = 2,
    NSWindowStyleMaskMiniaturizable = 4, NSWindowStyleMaskResizable = 8
};
enum {
    NSWindowCollectionBehaviorManaged = 1 << 2, NSWindowCollectionBehaviorFullScreenPrimary = 1 << 7,
    NSWindowCollectionBehaviorFullScreenNone = 1 << 9
};
enum { NSWindowOcclusionStateVisible = 1UL << 1, NSWindowTabbingModeDisallowed = 2, NSBackingStoreBuffered = 2 };
enum {
    NSTrackingMouseEnteredAndExited = 1, NSTrackingCursorUpdate = 4, NSTrackingActiveInKeyWindow = 0x20,
    NSTrackingAssumeInside = 0x100, NSTrackingInVisibleRect = 0x200, NSTrackingEnabledDuringMouseDrag = 0x400
};
enum { NSDragOperationGeneric = 4, NSBitmapFormatAlphaNonpremultiplied = 2, NSInformationalRequest = 10 };
enum { NSTerminateCancel = 0, NSApplicationActivationPolicyRegular = 0 };
#define NSNormalWindowLevel 0
#define NSFloatingWindowLevel 3
#define NSMainMenuWindowLevel 24
enum { NSOpenGLContextParameterSwapInterval = 222, NSOpenGLContextParameterSurfaceOpacity = 236 };
enum {
    NSOpenGLPFADoubleBuffer = 5, NSOpenGLPFAStereo = 6, NSOpenGLPFAAuxBuffers = 7, NSOpenGLPFAColorSize = 8,
    NSOpenGLPFAAlphaSize = 11, NSOpenGLPFADepthSize = 12, NSOpenGLPFAStencilSize = 13, NSOpenGLPFAAccumSize = 14,
    NSOpenGLPFASampleBuffers = 55, NSOpenGLPFASamples = 56, NSOpenGLPFAAccelerated = 73,
    NSOpenGLPFAClosestPolicy = 74, NSOpenGLPFAAllowOfflineRenderers = 96, NSOpenGLPFAOpenGLProfile = 99
};
enum { NSOpenGLProfileVersion3_2Core = 0x3200, NSOpenGLProfileVersion4_1Core = 0x4100 };

extern NSPasteboardType const NSPasteboardTypeString, NSPasteboardTypeURL;
extern NSString *const NSPasteboardURLReadingFileURLsOnlyKey;
extern NSColorSpaceName const NSCalibratedRGBColorSpace;
extern NSNotificationName const NSTextInputContextKeyboardSelectionDidChangeNotification;

@protocol NSApplicationDelegate <NSObject>
@end
@protocol NSWindowDelegate <NSObject>
@end
@protocol NSDraggingInfo <NSObject>
@property(readonly) NSPoint draggingLocation;
@property(readonly, retain) NSPasteboard *draggingPasteboard;
@end
@protocol NSTextInputClient
- (void)insertText:(id)s replacementRange:(NSRange)r;
- (void)doCommandBySelector:(SEL)s;
- (void)setMarkedText:(id)s selectedRange:(NSRange)sel replacementRange:(NSRange)r;
- (void)unmarkText;
- (NSRange)selectedRange;
- (NSRange)markedRange;
- (BOOL)hasMarkedText;
- (NSAttributedString *)attributedSubstringForProposedRange:(NSRange)r actualRange:(NSRangePointer)is;
- (NSArray *)validAttributesForMarkedText;
- (NSRect)firstRectForCharacterRange:(NSRange)r actualRange:(NSRangePointer)is;
- (NSUInteger)characterIndexForPoint:(NSPoint)p;
@end

@interface NSResponder : NSObject
- (void)interpretKeyEvents:(NSArray *)events;
@end
@interface NSEvent : NSObject
@property(readonly) NSEventModifierFlags modifierFlags;
@property(class, readonly) NSEventModifierFlags modifierFlags;
@property(readonly) NSPoint locationInWindow;
@property(readonly) CGFloat deltaX, deltaY, scrollingDeltaX, scrollingDeltaY;
@property(readonly) BOOL hasPreciseScrollingDeltas;
@property(readonly) NSInteger buttonNumber;
@property(readonly) unsigned short keyCode;
@property(readonly, copy) NSString *characters;
@property(class, readonly) NSPoint mouseLocation;
@property(class, readonly) NSTimeInterval doubleClickInterval;
+ (NSEvent *)otherEventWithType:(NSEventType)t
                       location:(NSPoint)p
                  modifierFlags:(NSEventModifierFlags)m
                      timestamp:(NSTimeInterval)s
                   windowNumber:(NSInteger)w
                        context:(id)c
                        subtype:(short)st
                          data1:(NSInteger)d1
                          data2:(NSInteger)d2;
+ (id)addLocalMonitorForEventsMatchingMask:(NSEventMask)m handler:(NSEvent * (^)(NSEvent *ev))block;
+ (void)removeMonitor:(id)m;
@end
@interface NSMenuItem : NSObject
+ (NSMenuItem *)separatorItem;
@property(retain) NSMenu *submenu;
@property NSEventModifierFlags keyEquivalentModifierMask;
@end
@interface NSMenu : NSObject
- (instancetype)initWithTitle:(NSString *)t;
- (NSMenuItem *)addItemWithTitle:(NSString *)t action:(SEL)a keyEquivalent:(NSString *)k;
- (void)addItem:(NSMenuItem *)i;
@end
@interface NSApplication : NSResponder
@property(class, readonly, retain) NSApplication *sharedApplication;
@property(assign) id<NSApplicationDelegate> delegate;
@property(readonly, assign) NSWindow *keyWindow;
@property(readonly, retain) NSEvent *currentEvent;
@property(retain) NSMenu *mainMenu, *servicesMenu, *windowsMenu;
- (void)activateIgnoringOtherApps:(BOOL)yes;
- (void)hide:(id)from;
- (void)hideOtherApplications:(id)from;
- (void)unhideAllApplications:(id)from;
- (void)run;
- (void)stop:(id)from;
- (void)terminate:(id)from;
- (void)sendEvent:(NSEvent *)ev;
- (void)postEvent:(NSEvent *)ev atStart:(BOOL)first;
- (NSEvent *)nextEventMatchingMask:(NSEventMask)m untilDate:(NSDate *)d inMode:(NSRunLoopMode)mode dequeue:(BOOL)take;
- (NSInteger)requestUserAttention:(NSRequestUserAttentionType)t;
- (BOOL)setActivationPolicy:(NSApplicationActivationPolicy)p;
- (void)orderFrontStandardAboutPanel:(id)from;
- (void)arrangeInFront:(id)from;
@end
extern NSApplication *NSApp;
@interface NSRunningApplication : NSObject
@property(class, readonly, retain) NSRunningApplication *currentApplication;
@property(readonly, getter=isFinishedLaunching) BOOL finishedLaunching;
@end
@interface NSColor : NSObject
@property(class, readonly, retain) NSColor *clearColor;
@end
@interface NSImageRep : NSObject
@end
@interface NSBitmapImageRep : NSImageRep
- (instancetype)initWithBitmapDataPlanes:(unsigned char **)planes
                              pixelsWide:(NSInteger)w
                              pixelsHigh:(NSInteger)h
                           bitsPerSample:(NSInteger)bps
                         samplesPerPixel:(NSInteger)spp
                                hasAlpha:(BOOL)alpha
                                isPlanar:(BOOL)planar
                          colorSpaceName:(NSColorSpaceName)space
                            bitmapFormat:(NSBitmapFormat)f
                             bytesPerRow:(NSInteger)row
                            bitsPerPixel:(NSInteger)bpp;
@property(readonly) unsigned char *bitmapData;
@end
@interface NSImage : NSObject
- (instancetype)initWithSize:(NSSize)s;
- (instancetype)initByReferencingFile:(NSString *)path;
- (instancetype)initWithContentsOfFile:(NSString *)path;
- (void)addRepresentation:(NSImageRep *)r;
@end
@interface NSCursor : NSObject
@property(class, readonly, retain) NSCursor *arrowCursor, *IBeamCursor, *crosshairCursor, *pointingHandCursor;
@property(class, readonly, retain) NSCursor *resizeLeftRightCursor, *resizeUpDownCursor, *closedHandCursor;
@property(class, readonly, retain) NSCursor *operationNotAllowedCursor;
- (instancetype)initWithImage:(NSImage *)i hotSpot:(NSPoint)p;
- (void)set;
+ (void)hide;
+ (void)unhide;
@end
@interface NSScreen : NSObject
@property(class, readonly, copy) NSArray *screens;
@property(readonly) NSRect frame, visibleFrame;
@property(readonly, copy) NSDictionary *deviceDescription;
@property(readonly) CGFloat maximumFramesPerSecond;
- (NSRect)convertRectToBacking:(NSRect)r;
@end
@interface NSScreen (NameOpenfsd)
@property(readonly, copy) NSString *localizedName;
@end
@interface NSPasteboard : NSObject
@property(class, readonly, retain) NSPasteboard *generalPasteboard;
@property(readonly, copy) NSArray *types;
- (NSInteger)declareTypes:(NSArray *)t owner:(id)o;
- (BOOL)setString:(NSString *)s forType:(NSPasteboardType)t;
- (NSString *)stringForType:(NSPasteboardType)t;
- (NSArray *)readObjectsForClasses:(NSArray *)c options:(NSDictionary *)o;
@end
@interface NSTrackingArea : NSObject
- (instancetype)initWithRect:(NSRect)r options:(NSTrackingAreaOptions)o owner:(id)owner userInfo:(NSDictionary *)i;
@end
@interface NSView : NSResponder
@property NSRect frame, bounds;
@property BOOL wantsLayer;
@property(retain) id layer;
@property BOOL wantsBestResolutionOpenGLSurface;
- (instancetype)initWithFrame:(NSRect)r;
- (NSRect)convertRectToBacking:(NSRect)r;
- (BOOL)mouse:(NSPoint)p inRect:(NSRect)r;
- (void)addTrackingArea:(NSTrackingArea *)a;
- (void)removeTrackingArea:(NSTrackingArea *)a;
- (void)updateTrackingAreas;
- (void)registerForDraggedTypes:(NSArray *)t;
@end
@interface NSWindow : NSResponder
@property(assign) id<NSWindowDelegate> delegate;
@property(retain) NSView *contentView;
@property(copy) NSString *title, *miniwindowTitle;
- (BOOL)setFrameAutosaveName:(NSString *)n;
@property(copy) NSColor *backgroundColor;
@property(readonly) NSRect frame;
@property(readonly) NSPoint mouseLocationOutsideOfEventStream;
@property NSWindowStyleMask styleMask;
@property NSWindowLevel level;
@property NSWindowCollectionBehavior collectionBehavior;
@property(readonly) NSWindowOcclusionState occlusionState;
@property NSWindowTabbingMode tabbingMode;
@property CGFloat alphaValue;
@property BOOL hasShadow, ignoresMouseEvents, acceptsMouseMovedEvents, restorable;
@property(getter=isOpaque) BOOL opaque;
@property(getter=isReleasedWhenClosed) BOOL releasedWhenClosed;
@property(readonly, getter=isVisible) BOOL visible;
@property(readonly, getter=isKeyWindow) BOOL keyWindow;
@property(readonly, getter=isMiniaturized) BOOL miniaturized;
@property(readonly, getter=isZoomed) BOOL zoomed;
@property NSSize contentAspectRatio, contentMinSize, contentMaxSize, resizeIncrements, minSize, maxSize;
- (instancetype)initWithContentRect:(NSRect)r styleMask:(NSWindowStyleMask)s backing:(NSBackingStoreType)b defer:(BOOL)d;
- (NSRect)frameRectForContentRect:(NSRect)r;
+ (NSRect)frameRectForContentRect:(NSRect)r styleMask:(NSWindowStyleMask)s;
+ (NSInteger)windowNumberAtPoint:(NSPoint)p belowWindowWithWindowNumber:(NSInteger)n;
- (void)sendEvent:(NSEvent *)ev;
@property(readonly) NSInteger windowNumber;
@property(readonly) CGFloat backingScaleFactor;
- (NSRect)contentRectForFrameRect:(NSRect)r;
- (NSRect)convertRectToScreen:(NSRect)r;
- (NSRect)convertRectFromScreen:(NSRect)r;
- (NSRect)convertRectToBacking:(NSRect)r;
- (NSPoint)convertPointToBacking:(NSPoint)p;
- (NSPoint)cascadeTopLeftFromPoint:(NSPoint)p;
- (NSWindowStyleMask)styleMask;
- (void)setFrame:(NSRect)r display:(BOOL)d;
- (void)setFrameOrigin:(NSPoint)p;
- (void)setContentSize:(NSSize)s;
- (BOOL)makeFirstResponder:(NSResponder *)r;
- (void)makeKeyAndOrderFront:(id)from;
- (void)orderFront:(id)from;
- (void)orderOut:(id)from;
- (void)center;
- (void)close;
- (void)miniaturize:(id)from;
- (void)deminiaturize:(id)from;
- (void)performMiniaturize:(id)from;
- (void)zoom:(id)from;
- (void)performZoom:(id)from;
- (void)toggleFullScreen:(id)from;
- (void)invalidateCursorRectsForView:(NSView *)v;
@end
@interface NSOpenGLPixelFormat : NSObject
- (instancetype)initWithAttributes:(const NSOpenGLPixelFormatAttribute *)a;
@end
@interface NSOpenGLContext : NSObject
- (instancetype)initWithFormat:(NSOpenGLPixelFormat *)f shareContext:(NSOpenGLContext *)c;
@property(retain) NSView *view;
- (void)setValues:(const int *)v forParameter:(NSOpenGLContextParameter)p;
- (void)getValues:(int *)v forParameter:(NSOpenGLContextParameter)p;
- (void)makeCurrentContext;
- (void)flushBuffer;
- (void)update;
+ (void)clearCurrentContext;
@end

#endif
