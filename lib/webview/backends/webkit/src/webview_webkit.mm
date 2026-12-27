// The WebKit backend of web views: a WKWebView that it loads, runs and captures. When hidden, it is in a borderless
// window on the main screen below the desktop, where the window server composites it but no one sees it. When shown, it
// is in a clipping view over its host's view.

#include "pr/webview_webkit.h"

#include "pr/alloc.h"
#include "pr/app_mac_keys.h"
#include "pr/apple_string.h"
#include "pr/hash.h"
#include "pr/raw_array.h"
#include "pr/webview_backend.h"

#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#import <WebKit/WebKit.h>

// WebKit's calls that its clients use for tools: running a block once the page's next rendering has reached the screen,
// an image of its window as the window server composites it, of a rect in the screen's coordinates from the top left of
// the main screen, the pixels per CSS pixel that it renders at in place of the window's backing scale factor, whether
// it throttles a page whose window is hidden, and the processes that it runs the page in.
@interface WKWebView (Tools)
- (void)_doAfterNextPresentationUpdate:(void (^)(void))block;
- (NSImage*)_windowSnapshotInRect:(CGRect)rect withOptions:(CGWindowImageOption)options;
@property(nonatomic, setter=_setOverrideDeviceScaleFactor:) CGFloat _overrideDeviceScaleFactor;
@property(nonatomic, setter=_setWindowOcclusionDetectionEnabled:) BOOL _windowOcclusionDetectionEnabled;
@property(nonatomic, readonly) pid_t _webProcessIdentifier;
@property(nonatomic, readonly) pid_t _gpuProcessIdentifier;
@end

@interface WKWebsiteDataStore (Tools)
@property(nonatomic, readonly) pid_t _networkProcessIdentifier;
@end

// The view that clips a shown page, laid out from its top left like the app's view.
@interface PrWebKitClip : NSView
@end

@implementation PrWebKitClip
- (BOOL)isFlipped {
    return YES;
}
@end

// Runs a block once a screen has shown a number of frames. The display link holds the object until then.
@interface PrWebKitFrames : NSObject
@property(nonatomic) int left;
@property(nonatomic, copy, nullable) void (^then)(void);
- (void)frame:(CADisplayLink*)link;
@end

@implementation PrWebKitFrames
- (void)frame:(CADisplayLink*)link {
    if (--self.left > 0)
        return;
    [link invalidate];
    void (^then)(void) = self.then;
    self.then = nil;
    if (then != nil)
        then();
}
@end

@interface PrWebKitView : NSObject <WKNavigationDelegate>
@property(nonatomic, strong) NSWindow* window;
@property(nonatomic, strong) WKWebView* view;
@property(nonatomic, strong, nullable) PrWebKitClip* clip;
@property(nonatomic) NSSize viewport;           // CSS pixels
@property(nonatomic) BOOL shown;
@property(nonatomic) PrRect shownClip;
@property(nonatomic) PrRect shownFrame;
@property(nonatomic, copy, nullable) void (^loaded)(BOOL ok);
@property(nonatomic, copy, nullable) void (^printed)(BOOL ok);
@property(nonatomic) BOOL pdf;                  // the main frame's response is a PDF, which WebKit's viewer shows
@property(nonatomic) uint64_t load;             // incremented by each load, so that a wait for an earlier one ends
- (void)layOut;
@end

// What the window server composites of a page, which is what a capture reads, and so shows the page whether its window
// is seen or the page is shown over its host.
@interface WKWebView (Composited)
// Returns an image of `points` of the page, in the view's points, at the screen's resolution if `best` and otherwise at
// one pixel to the point, or null if there is none.
- (nullable CGImageRef)compositedIn:(NSRect)points best:(BOOL)best;

// Returns a hash of the pixels of the page, or zero if there are none.
- (uint64_t)compositedHash;
@end

@implementation WKWebView (Composited)
- (nullable CGImageRef)compositedIn:(NSRect)points best:(BOOL)best {
    if (self.window == nil || ![self respondsToSelector:@selector(_windowSnapshotInRect:withOptions:)])
        return nullptr;
    NSRect screen = [self.window convertRectToScreen:[self convertRect:points toView:nil]];
    CGFloat top = NSScreen.screens.count > 0 ? NSScreen.screens[0].frame.size.height : 0;
    CGRect global =
        CGRectMake(screen.origin.x, top - screen.origin.y - screen.size.height, screen.size.width, screen.size.height);
    CGWindowImageOption resolution = best ? kCGWindowImageBestResolution : kCGWindowImageNominalResolution;
    NSImage* image = [self _windowSnapshotInRect:global withOptions:resolution];
    return image != nil ? [image CGImageForProposedRect:nullptr context:nil hints:nil] : nullptr;
}
- (uint64_t)compositedHash {
    CGImageRef image = [self compositedIn:self.bounds best:NO];
    if (image == nullptr)
        return 0;
    CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(image));
    if (data == nullptr)
        return 0;
    uint64_t hash = prHashBytes(CFDataGetBytePtr(data), size_t(CFDataGetLength(data)), 1);
    CFRelease(data);
    return hash;
}
@end

@implementation PrWebKitView
- (void)finish:(BOOL)ok {
    void (^loaded)(BOOL) = self.loaded;
    self.loaded = nil;
    if (loaded != nil)
        loaded(ok);
}
// Places the page. While the page is shown, the CSS pixels of its viewport are scaled to its frame by the page's zoom,
// which keeps its layout, and the page is clipped. While the page is hidden, it is at its viewport's size, below the
// desktop.
- (void)layOut {
    if (self.shown) {
        PrRect clip = self.shownClip;
        PrRect frame = self.shownFrame;
        auto length = [](float from, float to) { return CGFloat(to) - CGFloat(from); };
        self.clip.frame = NSMakeRect(CGFloat(clip.left), CGFloat(clip.top), length(clip.left, clip.right),
            length(clip.top, clip.bottom));
        self.view.frame = NSMakeRect(length(clip.left, frame.left), length(clip.top, frame.top),
            length(frame.left, frame.right), length(frame.top, frame.bottom));
        CGFloat width = self.viewport.width;
        self.view.pageZoom = width > 0 ? length(frame.left, frame.right) / width : 1;
        return;
    }
    // A window keeps its top left as its size changes, which would move part of a taller page below the screen's
    // bottom, where the window server composites nothing. The window goes back to the screen's bottom left.
    [self.window setContentSize:self.viewport];
    [self.window setFrameOrigin:NSZeroPoint];
    self.view.frame = NSMakeRect(0, 0, self.viewport.width, self.viewport.height);
    self.view.pageZoom = 1;
}
// Ends a print that runOperationModalForWindow started.
- (void)printOperationDidRun:(NSPrintOperation*)operation success:(BOOL)success contextInfo:(void*)contextInfo {
    (void)operation;
    (void)contextInfo;
    void (^printed)(BOOL) = self.printed;
    self.printed = nil;
    if (printed != nil)
        printed(success);
}
- (void)webView:(WKWebView*)webView decidePolicyForNavigationResponse:(WKNavigationResponse*)response
        decisionHandler:(void (^)(WKNavigationResponsePolicy))decisionHandler {
    (void)webView;
    if (response.isForMainFrame)
        self.pdf = [response.response.MIMEType isEqualToString:@"application/pdf"];
    decisionHandler(WKNavigationResponsePolicyAllow);
}
// Ends load `load` once what the page shows has stayed the same for kStillSamples samples, each kSampleFrames of the
// screen's frames apart, or once kMaxSamples samples have been taken. The samples are of the window server's composite,
// which is what a capture reads. `samples` have been taken, the last of which hashed to `last`, after `still` samples
// that it matched.
- (void)finishOnceStill:(uint64_t)load samples:(uint32_t)samples still:(uint32_t)still last:(uint64_t)last {
    constexpr uint32_t kStillSamples = 4;
    constexpr uint32_t kMaxSamples = 90;
    constexpr int kSampleFrames = 2;
    if (load != self.load || self.loaded == nil)
        return;
    uint64_t hash = [self.view compositedHash];
    still = hash != 0 && hash == last ? still + 1 : 0;
    if (still + 1 >= kStillSamples || samples + 1 >= kMaxSamples) {
        [self finish:YES];
        return;
    }
    __weak PrWebKitView* weak = self;
    PrWebKitFrames* frames = [[PrWebKitFrames alloc] init];
    frames.left = kSampleFrames;
    frames.then = ^{
        [weak finishOnceStill:load samples:samples + 1 still:still last:hash];
    };
    NSScreen* screen = self.view.window.screen != nil ? self.view.window.screen : NSScreen.mainScreen;
    [[screen displayLinkWithTarget:frames selector:@selector(frame:)] addToRunLoop:NSRunLoop.mainRunLoop
        forMode:NSRunLoopCommonModes];
}
- (void)webView:(WKWebView*)webView didFinishNavigation:(WKNavigation*)navigation {
    (void)webView;
    (void)navigation;
    // WebKit's viewer draws a PDF on its own schedule after the navigation ends, so a PDF has loaded once its drawing
    // stands still.
    if (self.pdf) {
        [self finishOnceStill:self.load samples:0 still:0 last:0];
        return;
    }
    [self finish:YES];
}
- (void)webView:(WKWebView*)webView didFailNavigation:(WKNavigation*)navigation withError:(NSError*)error {
    (void)webView;
    (void)navigation;
    (void)error;
    [self finish:NO];
}
- (void)webView:(WKWebView*)webView didFailProvisionalNavigation:(WKNavigation*)navigation withError:(NSError*)error {
    (void)webView;
    (void)navigation;
    (void)error;
    [self finish:NO];
}
@end

namespace pr_impl {

namespace {

struct WebKitView : PrWebView {
    void* object;               // the PrWebKitView, retained
};

PrWebKitView* objectOf(PrWebView* view) {
    return (__bridge PrWebKitView*)static_cast<WebKitView*>(view)->object;
}

void destroy(PrWebView* view) {
    WebKitView* webkit = static_cast<WebKitView*>(view);
    PrWebKitView* object = (__bridge_transfer PrWebKitView*)webkit->object;
    object.loaded = nil;
    object.printed = nil;
    [object.view stopLoading];
    object.view.navigationDelegate = nil;
    [object.view removeFromSuperview];
    [object.clip removeFromSuperview];
    [object.window orderOut:nil];
    prMemoryFree(webkit);
}

void resize(PrWebView* view, PrUVec2 viewport) {
    PrWebKitView* object = objectOf(view);
    object.viewport = NSMakeSize(viewport.x, viewport.y);
    [object layOut];
}

void show(PrWebView* view, const PrSurface* surface, PrRect clip, PrRect frame) {
    if (surface->kind != PrSurfaceKind_NsView)
        return;
    PrWebKitView* object = objectOf(view);
    NSView* host = (__bridge NSView*)surface->handle;
    if (object.clip == nil) {
        object.clip = [[PrWebKitClip alloc] initWithFrame:NSZeroRect];
        object.clip.wantsLayer = YES;
        object.clip.layer.masksToBounds = YES;
    }
    if (object.clip.superview != host)
        [host addSubview:object.clip];
    if (object.view.superview != object.clip) {
        [object.view removeFromSuperview];
        [object.clip addSubview:object.view];
    }
    object.shown = YES;
    object.shownClip = clip;
    object.shownFrame = frame;
    [object layOut];
}

void hide(PrWebView* view) {
    PrWebKitView* object = objectOf(view);
    if (!object.shown)
        return;
    object.shown = NO;
    [object.view removeFromSuperview];
    [object.clip removeFromSuperview];
    object.window.contentView = object.view;
    [object layOut];
}

void load(PrWebView* view, PrStringView url, PrWebViewDoneFn done, void* PR_NULLABLE context) {
    PrWebKitView* object = objectOf(view);
    __weak PrWebKitView* weak = object;
    // A load that replaces a pending one completes the pending one as failed.
    [object finish:NO];
    object.load += 1;
    object.pdf = NO;
    object.loaded = ^(BOOL ok) {
        if (weak != nil)
            done(context, ok ? PrStatus_Ok : PrStatus_NotFound);
    };
    NSURL* target = [NSURL URLWithString:prAppleNSString(url)];
    if (target == nil) {
        dispatch_async(dispatch_get_main_queue(), ^{
            if (weak != nil)
                [weak finish:NO];
        });
        return;
    }
    if (target.isFileURL)
        [object.view loadFileURL:target allowingReadAccessToURL:[NSURL fileURLWithPath:@"/"]];
    else
        [object.view loadRequest:[NSURLRequest requestWithURL:target]];
}

void evaluate(PrWebView* view, PrStringView script, PrWebViewResultFn done, void* PR_NULLABLE context) {
    PrWebKitView* object = objectOf(view);
    __weak PrWebKitView* weak = object;
    // The script runs as global code and is awaited, so that a promise's result is returned once it settles.
    [object.view callAsyncJavaScript:@"return await (0, eval)(script);" arguments:@{@"script" : prAppleNSString(script)}
        inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:^(id result, NSError* error) {
            if (weak == nil)
                return;
            if (error != nil) {
                NSString* message = error.userInfo[@"WKJavaScriptExceptionMessage"];
                PrRawString text = prAppleNSStringToRawString(message != nil ? message : error.localizedDescription);
                done(context, PrStatus_InvalidData, prRawStringView(&text));
                prRawStringReset(&text);
                return;
            }
            NSData* json;
            if (result == nil)
                json = nil;
            else
                json = [NSJSONSerialization dataWithJSONObject:result options:NSJSONWritingFragmentsAllowed error:nil];
            done(context, PrStatus_Ok,
                json == nil ? PrStringView{} : PrStringView{static_cast<const char*>(json.bytes), json.length});
        }];
}

void capture(PrWebView* view, PrRect rect, PrUVec2 size, PrWebViewCaptureFn done, void* PR_NULLABLE context) {
    PrWebKitView* object = objectOf(view);
    __weak PrWebKitView* weak = object;
    // The capture is of the window as the window server composites it, which is what the display shows. A view draws
    // itself into a bitmap (cacheDisplayInRect) without the 3D transforms that the window server applies, and WebKit's
    // snapshot (takeSnapshotWithConfiguration) paints the page again, also flat, and draws a square cap of zero length
    // as a square and its 45° turn. The capture is taken once the page's latest rendering has reached the screen, so
    // that it shows the changes that its scripts have made.
    void (^capture)(void) = ^{
        PrWebKitView* strong = weak;
        if (strong == nil)
            return;
        WKWebView* page = strong.view;
        // Convert the rect to the view's points, whether or not the viewport is shown at some scale.
        NSSize viewport = strong.viewport;
        NSSize bounds = page.bounds.size;
        CGFloat sx = viewport.width > 0 ? bounds.width / viewport.width : 1;
        CGFloat sy = viewport.height > 0 ? bounds.height / viewport.height : 1;
        NSRect points = NSMakeRect(CGFloat(rect.left) * sx, CGFloat(rect.top) * sy,
            CGFloat(rect.right - rect.left) * sx, CGFloat(rect.bottom - rect.top) * sy);
        CGImageRef cg = [page compositedIn:points best:YES];
        if (cg == nullptr) {
            done(context, PrStatus_NotFound, PrPixelView{});
            return;
        }
        // The image has the screen's pixels, and is drawn at the size asked for, in sRGB.
        uint32_t width = size.x;
        uint32_t height = size.y;
        RawArray<uint8_t> bgra;
        bgra.reserve(width * height * 4);
        bgra.count = width * height * 4;
        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGContextRef bitmap = CGBitmapContextCreate(bgra.data, width, height, 8, size_t(width) * 4, space,
            uint32_t(kCGImageAlphaPremultipliedFirst) | uint32_t(kCGBitmapByteOrder32Little));
        CGContextSetInterpolationQuality(bitmap, kCGInterpolationHigh);
        CGContextDrawImage(bitmap, CGRectMake(0, 0, width, height), cg);
        CGContextRelease(bitmap);
        CGColorSpaceRelease(space);
        done(context, PrStatus_Ok, PrPixelView{bgra.data, size_t(width) * 4, {width, height}});
        bgra.reset();
    };
    // The window server composites the page's latest rendering on a frame after it reaches the view, so the capture
    // waits for two of the screen's frames. The screen's display link runs whether or not the window is seen.
    __weak NSScreen* screen = object.view.window.screen != nil ? object.view.window.screen : NSScreen.mainScreen;
    void (^composited)(void) = ^{
        NSScreen* strong = screen;
        if (strong == nil) {
            capture();
            return;
        }
        PrWebKitFrames* frames = [[PrWebKitFrames alloc] init];
        frames.left = 2;
        frames.then = capture;
        [[strong displayLinkWithTarget:frames selector:@selector(frame:)] addToRunLoop:NSRunLoop.mainRunLoop
            forMode:NSRunLoopCommonModes];
    };
    if ([object.view respondsToSelector:@selector(_doAfterNextPresentationUpdate:)])
        [object.view _doAfterNextPresentationUpdate:composited];
    else
        dispatch_async(dispatch_get_main_queue(), composited);
}

void print(PrWebView* view, PrStringView path, PrVec2 paper, PrWebViewDoneFn done, void* PR_NULLABLE context) {
    PrWebKitView* object = objectOf(view);
    NSURL* url = prAppleNSFileUrl(path);
    NSString* saved = prAppleNSString(path);
    if (url == nil || saved == nil) {
        done(context, PrStatus_InvalidData);
        return;
    }
    NSPrintInfo* info = [[NSPrintInfo alloc] init];
    info.jobDisposition = NSPrintSaveJob;
    info.dictionary[NSPrintJobSavingURL] = url;
    // A CSS px is three quarters of a point.
    if (paper.x > 0 && paper.y > 0)
        info.paperSize = NSMakeSize(CGFloat(paper.x) * 0.75, CGFloat(paper.y) * 0.75);
    info.topMargin = 0;
    info.bottomMargin = 0;
    info.leftMargin = 0;
    info.rightMargin = 0;
    info.horizontallyCentered = NO;
    info.verticallyCentered = NO;
    object.printed = ^(BOOL ok) {
        bool written = ok && [[NSFileManager defaultManager] fileExistsAtPath:saved];
        done(context, written ? PrStatus_Ok : PrStatus_Io);
    };
    NSPrintOperation* operation = [object.view printOperationWithPrintInfo:info];
    operation.showsPrintPanel = NO;
    operation.showsProgressPanel = NO;
    operation.view.frame = object.view.bounds;
    // WebKit lays out the pages in its content process, so the print runs with the event loop instead of blocking it.
    [operation runOperationModalForWindow:object.window delegate:object
        didRunSelector:@selector(printOperationDidRun:success:contextInfo:) contextInfo:nullptr];
}

// Returns the characters that a key types, as AppKit gives them to a view: a printable key's character, lowercase
// unless Shift is held, or the character of AppKit's function key or control character for a named key, or nil for a
// key that types none.
NSString* PR_NULLABLE charactersOf(PrAppKey key, PrAppModifierFlags modifiers) {
    if (key > 0 && key < 128) {
        unichar c = unichar(key);
        if (c >= 'A' && c <= 'Z' && (modifiers & PrAppModifierFlag_Shift) == 0)
            c = unichar(c - 'A' + 'a');
        return [NSString stringWithCharacters:&c length:1];
    }
    struct Named {
        PrAppKey key;
        unichar character;
    };
    constexpr Named kNamed[] = {
        {PrAppKey_Left, NSLeftArrowFunctionKey}, {PrAppKey_Right, NSRightArrowFunctionKey},
        {PrAppKey_Up, NSUpArrowFunctionKey}, {PrAppKey_Down, NSDownArrowFunctionKey},
        {PrAppKey_Home, NSHomeFunctionKey}, {PrAppKey_End, NSEndFunctionKey},
        {PrAppKey_PageUp, NSPageUpFunctionKey}, {PrAppKey_PageDown, NSPageDownFunctionKey},
        {PrAppKey_Enter, NSCarriageReturnCharacter}, {PrAppKey_Escape, 0x1b},
        {PrAppKey_Backspace, NSBackspaceCharacter}, {PrAppKey_Delete, NSDeleteFunctionKey},
        {PrAppKey_Tab, NSTabCharacter}, {PrAppKey_Insert, NSInsertFunctionKey}, {PrAppKey_Help, NSHelpFunctionKey},
        {PrAppKey_Clear, NSClearLineFunctionKey},
    };
    for (const Named& named : kNamed) {
        if (named.key == key)
            return [NSString stringWithCharacters:&named.character length:1];
    }
    if (key >= PrAppKey_F1 && key <= PrAppKey_F20) {
        unichar c = unichar(NSF1FunctionKey + (key - PrAppKey_F1));
        return [NSString stringWithCharacters:&c length:1];
    }
    return nil;
}

NSEventModifierFlags flagsOf(PrAppModifierFlags modifiers) {
    NSEventModifierFlags flags = 0;
    if ((modifiers & PrAppModifierFlag_Shift) != 0)
        flags |= NSEventModifierFlagShift;
    if ((modifiers & PrAppModifierFlag_Control) != 0)
        flags |= NSEventModifierFlagControl;
    if ((modifiers & PrAppModifierFlag_Alt) != 0)
        flags |= NSEventModifierFlagOption;
    if ((modifiers & PrAppModifierFlag_Super) != 0)
        flags |= NSEventModifierFlagCommand;
    if ((modifiers & PrAppModifierFlag_CapsLock) != 0)
        flags |= NSEventModifierFlagCapsLock;
    return flags;
}

// Returns the native event of `event`, or nil if the backend does not deliver it.
NSEvent* PR_NULLABLE nativeOf(PrWebKitView* object, const PrAppEvent& event) {
    WKWebView* page = object.view;
    if (event.kind == PrAppEventKind_Scroll) {
        if (event.scroll.unit != PrAppScrollUnit_Pixel || event.scroll.phase != PrAppScrollPhase_None)
            return nil;
        // A wheel's delta is positive toward the content's top and left, the opposite of the event's.
        CGEventRef wheel = CGEventCreateScrollWheelEvent2(nullptr, kCGScrollEventUnitPixel, 2,
            int32_t(-event.scroll.delta.y), int32_t(-event.scroll.delta.x), 0);
        if (wheel == nullptr)
            return nil;
        // The position goes from the viewport's CSS pixels to the view's points, and then to the screen's coordinates
        // from the main screen's top left, where a wheel's location is.
        NSSize viewport = object.viewport;
        NSSize bounds = page.bounds.size;
        CGFloat sx = viewport.width > 0 ? bounds.width / viewport.width : 1;
        CGFloat sy = viewport.height > 0 ? bounds.height / viewport.height : 1;
        NSPoint points = NSMakePoint(CGFloat(event.scroll.position.x) * sx, CGFloat(event.scroll.position.y) * sy);
        NSPoint screen = [page.window convertPointToScreen:[page convertPoint:points toView:nil]];
        CGFloat top = NSScreen.screens.count > 0 ? NSScreen.screens[0].frame.size.height : 0;
        CGEventSetLocation(wheel, CGPointMake(screen.x, top - screen.y));
        CGEventSetFlags(wheel, CGEventFlags(flagsOf(event.modifiers)));
        NSEvent* native = [NSEvent eventWithCGEvent:wheel];
        CFRelease(wheel);
        return native;
    }
    if (event.kind != PrAppEventKind_KeyDown && event.kind != PrAppEventKind_KeyUp)
        return nil;
    uint16_t virtualKey = 0;
    NSString* characters = charactersOf(event.keyboard.key, event.modifiers);
    if (characters == nil || !prAppMacVirtualKey(event.keyboard.code, &virtualKey))
        return nil;
    PrAppKey key = event.keyboard.key;
    NSString* unmodified = key > 0 && key < 128 ? charactersOf(key, 0) : characters;
    NSEventType type = event.kind == PrAppEventKind_KeyDown ? NSEventTypeKeyDown : NSEventTypeKeyUp;
    NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
    return [NSEvent keyEventWithType:type location:NSZeroPoint modifierFlags:flagsOf(event.modifiers) timestamp:now
        windowNumber:page.window.windowNumber context:nil characters:characters charactersIgnoringModifiers:unmodified
        isARepeat:NO keyCode:virtualKey];
}

PrStatus sendInput(PrWebView* view, const PrAppEvent* events, uint32_t count, PrWebViewDoneFn done, void* context) {
    PrWebKitView* object = objectOf(view);
    NSMutableArray<NSEvent*>* natives = [NSMutableArray arrayWithCapacity:count];
    for (uint32_t i = 0; i < count; ++i) {
        NSEvent* native = nativeOf(object, events[i]);
        if (native == nil)
            return PrStatus_NotSupported;
        [natives addObject:native];
    }
    // The page takes each event as its window would hand it on: it sends keys to its focus, as the first responder, and
    // a wheel to what is under the wheel's location.
    WKWebView* page = object.view;
    [page.window makeFirstResponder:page];
    for (NSEvent* native in natives) {
        if (native.type == NSEventTypeScrollWheel)
            [page scrollWheel:native];
        else if (native.type == NSEventTypeKeyDown)
            [page keyDown:native];
        else
            [page keyUp:native];
    }
    // WebKit hands the events to the page's process, and keys come back for their commands, as editing's, before the
    // page renders what they did.
    __weak PrWebKitView* weak = object;
    void (^handled)(void) = ^{
        if (weak != nil)
            done(context, PrStatus_Ok);
    };
    if ([page respondsToSelector:@selector(_doAfterNextPresentationUpdate:)])
        [page _doAfterNextPresentationUpdate:handled];
    else
        dispatch_async(dispatch_get_main_queue(), handled);
    return PrStatus_Ok;
}

uint32_t processes(PrWebView* view, PrWebViewProcess* PR_NULLABLE out, uint32_t capacity) {
    PrWebKitView* object = objectOf(view);
    WKWebView* page = object.view;
    WKWebsiteDataStore* store = page.configuration.websiteDataStore;
    // A process that WebKit does not name, as an older WebKit does not, or that it has not started, is left out.
    pid_t content = [page respondsToSelector:@selector(_webProcessIdentifier)] ? page._webProcessIdentifier : 0;
    pid_t gpu = [page respondsToSelector:@selector(_gpuProcessIdentifier)] ? page._gpuProcessIdentifier : 0;
    pid_t network = [store respondsToSelector:@selector(_networkProcessIdentifier)] ? store._networkProcessIdentifier : 0;
    const PrWebViewProcess found[] = {
        {PrWebViewProcessRole_Content, content},
        {PrWebViewProcessRole_Gpu, gpu},
        {PrWebViewProcessRole_Network, network},
    };
    uint32_t count = 0;
    for (const PrWebViewProcess& process : found) {
        if (process.id <= 0)
            continue;
        if (count < capacity)
            out[count] = process;
        ++count;
    }
    return count;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrStatus prWebViewWebKitCreate(const PrWebViewDesc* desc, PrWebView* PR_NULLABLE* PR_NONNULL out) {
    PrWebKitView* object = [[PrWebKitView alloc] init];
    object.viewport = NSMakeSize(desc->viewport.x, desc->viewport.y);
    NSRect frame = NSMakeRect(0, 0, desc->viewport.x, desc->viewport.y);
    object.window = [[NSWindow alloc] initWithContentRect:frame styleMask:NSWindowStyleMaskBorderless
        backing:NSBackingStoreBuffered defer:NO];
    object.window.releasedWhenClosed = NO;
    object.window.excludedFromWindowsMenu = YES;
    // On the main screen, so that the window server composites the page, and below the desktop, so that no one sees it,
    // in every space.
    object.window.level = CGWindowLevelForKey(kCGDesktopWindowLevelKey) - 1;
    object.window.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces |
        NSWindowCollectionBehaviorStationary | NSWindowCollectionBehaviorIgnoresCycle;
    object.window.ignoresMouseEvents = YES;
    [object.window setFrameOrigin:NSZeroPoint];
    WKWebViewConfiguration* configuration = [[WKWebViewConfiguration alloc] init];
    // The page keeps nothing once the view is gone: no cookies, storage or caches carry over to the next.
    configuration.websiteDataStore = [WKWebsiteDataStore nonPersistentDataStore];
    // A page from a file can read the files beside it. The viewer's players rely on this to read the documents that
    // they play.
    [configuration.preferences setValue:@YES forKey:@"allowFileAccessFromFileURLs"];
    // A print draws backgrounds as the screen does.
    configuration.preferences.shouldPrintBackgrounds = YES;
    object.view = [[WKWebView alloc] initWithFrame:frame configuration:configuration];
    object.view.navigationDelegate = object;
    if (desc->pixelRatio > 0 && [object.view respondsToSelector:@selector(_setOverrideDeviceScaleFactor:)])
        object.view._overrideDeviceScaleFactor = CGFloat(desc->pixelRatio);
    // The window below the desktop counts as hidden, which would throttle the page's rendering and timers.
    if ([object.view respondsToSelector:@selector(_setWindowOcclusionDetectionEnabled:)])
        object.view._windowOcclusionDetectionEnabled = NO;
    if (desc->preferences != nullptr) {
        bool dark = desc->preferences->colorScheme == PrAppColorScheme_Dark;
        object.view.appearance = [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
    }
    object.window.contentView = object.view;
    // The window is ordered in, so that it renders.
    [object.window orderFrontRegardless];
    WebKitView* view = allocZeroed<WebKitView>();
    view->destroyFn = destroy;
    view->resizeFn = resize;
    view->loadFn = load;
    view->evaluateFn = evaluate;
    view->captureFn = capture;
    view->showFn = show;
    view->hideFn = hide;
    view->printFn = print;
    view->sendInputFn = sendInput;
    view->processesFn = processes;
    view->object = (__bridge_retained void*)object;
    *out = view;
    return PrStatus_Ok;
}
