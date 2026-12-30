// The AppKit backend's input: keys, modifiers, cursors, global hotkeys and key labels.

#include "app/backends/appkit/src/app_appkit_input.h"

namespace pr_impl {

namespace {

// The device-dependent flags (NX_DEVICE*KEYMASK in IOKit) that tell a modifier's left key from its right.
constexpr NSEventModifierFlags kLeftControl = 0x0001;
constexpr NSEventModifierFlags kLeftShift = 0x0002;
constexpr NSEventModifierFlags kRightShift = 0x0004;
constexpr NSEventModifierFlags kLeftCommand = 0x0008;
constexpr NSEventModifierFlags kRightCommand = 0x0010;
constexpr NSEventModifierFlags kLeftOption = 0x0020;
constexpr NSEventModifierFlags kRightOption = 0x0040;
constexpr NSEventModifierFlags kRightControl = 0x2000;

// Returns a cursor that shows nothing, for PrAppCursor_None. A hidden cursor would need [NSCursor hide], whose calls
// must balance, so a transparent image stands in for it.
NSCursor* emptyCursor() {
    static NSCursor* empty = [[NSCursor alloc] initWithImage:[[NSImage alloc] initWithSize:NSMakeSize(1, 1)]
        hotSpot:NSZeroPoint];
    return empty;
}

// Returns the cursor of AppKit's undeclared class method `name`, or the arrow if AppKit has none. Only the help and
// busy cursors come from here, and before macOS 15 those that it then declared: some undeclared methods, such as
// `_moveCursor`, answer the selector and then throw.
NSCursor* undeclaredCursor(NSString* name) {
    SEL selector = NSSelectorFromString(name);
    if (![NSCursor respondsToSelector:selector])
        return NSCursor.arrowCursor;
    using CursorFn = NSCursor* (*)(id, SEL);
    NSCursor* cursor = reinterpret_cast<CursorFn>([NSCursor methodForSelector:selector])(NSCursor.class, selector);
    return cursor != nil ? cursor : NSCursor.arrowCursor;
}

// Returns the cursor that resizes or zooms, or null if `cursor` does neither. macOS 15 declares them all. Before it,
// AppKit declared only those of an edge.
NSCursor* PR_NULLABLE resizeCursorFor(PrAppCursor cursor) {
    if (@available(macOS 15.0, *)) {
        constexpr NSCursorFrameResizeDirections kOutward = NSCursorFrameResizeDirectionsOutward;
        constexpr NSCursorFrameResizeDirections kBoth = NSCursorFrameResizeDirectionsAll;
        auto frame = [](NSCursorFrameResizePosition position, NSCursorFrameResizeDirections directions) {
            return [NSCursor frameResizeCursorFromPosition:position inDirections:directions];
        };
        switch (cursor) {
            case PrAppCursor_ResizeN: return frame(NSCursorFrameResizePositionTop, kOutward);
            case PrAppCursor_ResizeE: return frame(NSCursorFrameResizePositionRight, kOutward);
            case PrAppCursor_ResizeS: return frame(NSCursorFrameResizePositionBottom, kOutward);
            case PrAppCursor_ResizeW: return frame(NSCursorFrameResizePositionLeft, kOutward);
            case PrAppCursor_ResizeNE: return frame(NSCursorFrameResizePositionTopRight, kOutward);
            case PrAppCursor_ResizeNW: return frame(NSCursorFrameResizePositionTopLeft, kOutward);
            case PrAppCursor_ResizeSE: return frame(NSCursorFrameResizePositionBottomRight, kOutward);
            case PrAppCursor_ResizeSW: return frame(NSCursorFrameResizePositionBottomLeft, kOutward);
            case PrAppCursor_ResizeX: return frame(NSCursorFrameResizePositionRight, kBoth);
            case PrAppCursor_ResizeY: return frame(NSCursorFrameResizePositionBottom, kBoth);
            case PrAppCursor_ResizeNESW: return frame(NSCursorFrameResizePositionTopRight, kBoth);
            case PrAppCursor_ResizeNWSE: return frame(NSCursorFrameResizePositionTopLeft, kBoth);
            case PrAppCursor_ResizeColumn: return NSCursor.columnResizeCursor;
            case PrAppCursor_ResizeRow: return NSCursor.rowResizeCursor;
            case PrAppCursor_ZoomIn: return NSCursor.zoomInCursor;
            case PrAppCursor_ZoomOut: return NSCursor.zoomOutCursor;
            default: return nil;
        }
    }
    switch (cursor) {
        case PrAppCursor_ResizeN: return NSCursor.resizeUpCursor;
        case PrAppCursor_ResizeE: return NSCursor.resizeRightCursor;
        case PrAppCursor_ResizeS: return NSCursor.resizeDownCursor;
        case PrAppCursor_ResizeW: return NSCursor.resizeLeftCursor;
        case PrAppCursor_ResizeNE: return undeclaredCursor(@"_windowResizeNorthEastCursor");
        case PrAppCursor_ResizeNW: return undeclaredCursor(@"_windowResizeNorthWestCursor");
        case PrAppCursor_ResizeSE: return undeclaredCursor(@"_windowResizeSouthEastCursor");
        case PrAppCursor_ResizeSW: return undeclaredCursor(@"_windowResizeSouthWestCursor");
        case PrAppCursor_ResizeX:
        case PrAppCursor_ResizeColumn: return NSCursor.resizeLeftRightCursor;
        case PrAppCursor_ResizeY:
        case PrAppCursor_ResizeRow: return NSCursor.resizeUpDownCursor;
        case PrAppCursor_ResizeNESW: return undeclaredCursor(@"_windowResizeNorthEastSouthWestCursor");
        case PrAppCursor_ResizeNWSE: return undeclaredCursor(@"_windowResizeNorthWestSouthEastCursor");
        case PrAppCursor_ZoomIn: return undeclaredCursor(@"_zoomInCursor");
        case PrAppCursor_ZoomOut: return undeclaredCursor(@"_zoomOutCursor");
        default: return nil;
    }
}

// Returns a cursor of arrows in four directions, for Move and AllScroll, which AppKit lacks. It is drawn in black with
// a white outline, as the system's cursors are.
NSCursor* moveCursor() {
    static NSCursor* move = [] {
        constexpr CGFloat kSize = 24;
        NSImage* image = [NSImage imageWithSize:NSMakeSize(kSize, kSize) flipped:NO drawingHandler:^BOOL(NSRect bounds) {
            (void)bounds;
            // One arrow, pointing up from the center, turned to each direction.
            NSBezierPath* arrows = [NSBezierPath bezierPath];
            for (int turn = 0; turn < 4; ++turn) {
                NSAffineTransform* transform = [NSAffineTransform transform];
                [transform translateXBy:kSize / 2 yBy:kSize / 2];
                [transform rotateByDegrees:CGFloat(turn * 90)];
                NSBezierPath* arrow = [NSBezierPath bezierPath];
                [arrow moveToPoint:NSMakePoint(-1.5, 0)];
                [arrow lineToPoint:NSMakePoint(-1.5, 6)];
                [arrow lineToPoint:NSMakePoint(-4.5, 6)];
                [arrow lineToPoint:NSMakePoint(0, 10.5)];
                [arrow lineToPoint:NSMakePoint(4.5, 6)];
                [arrow lineToPoint:NSMakePoint(1.5, 6)];
                [arrow lineToPoint:NSMakePoint(1.5, 0)];
                [arrow closePath];
                [arrow transformUsingAffineTransform:transform];
                [arrows appendBezierPath:arrow];
            }
            arrows.lineJoinStyle = NSLineJoinStyleRound;
            arrows.lineWidth = 2;
            [NSColor.whiteColor setStroke];
            [arrows stroke];
            [NSColor.blackColor setFill];
            [arrows fill];
            return YES;
        }];
        return [[NSCursor alloc] initWithImage:image hotSpot:NSMakePoint(kSize / 2, kSize / 2)];
    }();
    return move;
}

// The signature of the application's hot keys, which tells them from those of other code in the process.
constexpr OSType kHotkeySignature = 'PrAx';

OSStatus hotkeyPressed(EventHandlerCallRef, EventRef event, void* context) {
    EventHotKeyID id{};
    OSStatus status = GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, nullptr, sizeof(id), nullptr, &id);
    if (status != noErr || id.signature != kHotkeySignature)
        return eventNotHandledErr;
    [(__bridge PrAppKitHost*)context deliverHotkey:id.id];
    return noErr;
}

UInt32 carbonModifiersOf(PrAppModifierFlags modifiers) {
    UInt32 carbon = 0;
    if ((modifiers & PrAppModifierFlag_Shift) != 0)
        carbon |= shiftKey;
    if ((modifiers & PrAppModifierFlag_Control) != 0)
        carbon |= controlKey;
    if ((modifiers & PrAppModifierFlag_Alt) != 0)
        carbon |= optionKey;
    if ((modifiers & PrAppModifierFlag_Super) != 0)
        carbon |= cmdKey;
    return carbon;
}

// Returns the character that the key `virtualKey` types without modifiers in the current layout, uppercased, or nil if
// it types none that a label can show.
NSString* PR_NULLABLE layoutCharacterOf(uint16_t virtualKey) {
    TISInputSourceRef source = TISCopyCurrentKeyboardLayoutInputSource();
    if (source == nullptr)
        return nil;
    CFDataRef data = static_cast<CFDataRef>(TISGetInputSourceProperty(source, kTISPropertyUnicodeKeyLayoutData));
    NSString* result = nil;
    if (data != nullptr) {
        const UCKeyboardLayout* layout = reinterpret_cast<const UCKeyboardLayout*>(CFDataGetBytePtr(data));
        UInt32 dead = 0;
        UniChar characters[4];
        UniCharCount length = 0;
        OSStatus status = UCKeyTranslate(layout, virtualKey, kUCKeyActionDisplay, 0, LMGetKbdType(),
            kUCKeyTranslateNoDeadKeysBit, &dead, countOf(characters), &length, characters);
        // A control character or a space is a key that a label names rather than shows.
        if (status == noErr && length != 0 && characters[0] > ' ' && characters[0] != 0x7f)
            result = [NSString stringWithCharacters:characters length:length].uppercaseString;
    }
    CFRelease(source);
    return result;
}

} // namespace

bool appKitModifierDown(NSEvent* event, PrAppKeyCode code) {
    NSEventModifierFlags flags = event.modifierFlags;
    switch (code) {
        case PrAppKeyCode_ShiftLeft: return (flags & kLeftShift) != 0;
        case PrAppKeyCode_ShiftRight: return (flags & kRightShift) != 0;
        case PrAppKeyCode_ControlLeft: return (flags & kLeftControl) != 0;
        case PrAppKeyCode_ControlRight: return (flags & kRightControl) != 0;
        case PrAppKeyCode_AltLeft: return (flags & kLeftOption) != 0;
        case PrAppKeyCode_AltRight: return (flags & kRightOption) != 0;
        case PrAppKeyCode_MetaLeft: return (flags & kLeftCommand) != 0;
        case PrAppKeyCode_MetaRight: return (flags & kRightCommand) != 0;
        case PrAppKeyCode_CapsLock: return (flags & NSEventModifierFlagCapsLock) != 0;
        case PrAppKeyCode_Fn: return (flags & NSEventModifierFlagFunction) != 0;
        default: return false;
    }
}

void appKitDescribePen(NSEvent* source, bool eraser, PrAppEvent* event) {
    event->pointer.type = PrAppPointerType_Pen;
    event->pointer.id = kPenPointerBase + uint32_t(source.deviceID);
    event->pointer.pressure = float(source.pressure);
    NSPoint tilt = source.tilt;
    event->pointer.tilt = PrVec2{float(tilt.x) * 90.0f, float(-tilt.y) * 90.0f};
    float twist = 360.0f - float(fmod(double(source.rotation), 360.0));
    event->pointer.twist = twist >= 360.0f ? twist - 360.0f : twist;
    if (eraser && event->kind != PrAppEventKind_PointerMove)
        event->pointer.button = kPrAppPointerButtonEraser;
}

PrAppModifierFlags appKitModifiersOf(NSEventModifierFlags flags) {
    PrAppModifierFlags modifiers = 0;
    if ((flags & NSEventModifierFlagCapsLock) != 0)
        modifiers |= PrAppModifierFlag_CapsLock;
    if ((flags & NSEventModifierFlagShift) != 0)
        modifiers |= PrAppModifierFlag_Shift;
    if ((flags & NSEventModifierFlagControl) != 0)
        modifiers |= PrAppModifierFlag_Control;
    if ((flags & NSEventModifierFlagOption) != 0)
        modifiers |= PrAppModifierFlag_Alt;
    if ((flags & NSEventModifierFlagCommand) != 0)
        modifiers |= PrAppModifierFlag_Super;
    return modifiers;
}

PrAppMacKey appKitMacKeyOf(NSEvent* event) {
    return prAppMacKeyOfVirtualKey(event.keyCode);
}

NSString* PR_NULLABLE appKitCharacterOf(NSEvent* event) {
    NSEventModifierFlags commands = NSEventModifierFlagCommand | NSEventModifierFlagControl;
    // charactersIgnoringModifiers keeps Shift and drops Option, Control and Command.
    NSString* characters = (event.modifierFlags & commands) != 0 ? event.charactersIgnoringModifiers : event.characters;
    unichar first = characters.length != 0 ? [characters characterAtIndex:0] : 0;
    // Excludes control characters, delete, and the private-use range that AppKit assigns to function keys.
    bool printable = first >= 32 && first != 127 && (first < 0xF700 || first > 0xF8FF);
    return printable ? characters : nil;
}

PrAppKey appKitKeyOfCharacter(NSEvent* event) {
    // charactersIgnoringModifiers keeps Shift and drops Option, Control and Command.
    NSString* plain = event.charactersIgnoringModifiers;
    unichar first = plain.length != 0 ? [plain.uppercaseString characterAtIndex:0] : 0;
    return first >= ' ' && first < 127 ? PrAppKey(first) : PrAppKey_Unknown;
}

bool appKitIsDead(NSEvent* event) {
    if (event.characters.length != 0)
        return false;
    NSString* plain = event.charactersIgnoringModifiers;
    return plain.length != 0 && [plain characterAtIndex:0] >= 32;
}

uint32_t appKitWtf8Length(NSString* string, NSUInteger units) {
    uint32_t size = prAppleNSStringToWtf8([string substringToIndex:MIN(units, string.length)], nullptr, 0);
    return size != kPrAppleStringInvalid ? size : 0;
}

NSString* appKitStringOf(PrStringView text) {
    NSString* string = prAppleNSString(text);
    return string != nil ? string : @"";
}

NSCursor* appKitCursorFor(PrAppCursor cursor) {
    if (NSCursor* resize = resizeCursorFor(cursor))
        return resize;
    switch (cursor) {
        case PrAppCursor_None: return emptyCursor();
        case PrAppCursor_ContextMenu: return NSCursor.contextualMenuCursor;
        case PrAppCursor_Help: return undeclaredCursor(@"_helpCursor");
        case PrAppCursor_Hand: return NSCursor.pointingHandCursor;
        case PrAppCursor_Progress: return undeclaredCursor(@"busyButClickableCursor");
        case PrAppCursor_Wait: return undeclaredCursor(@"busyButClickableCursor");
        case PrAppCursor_Cell: return NSCursor.crosshairCursor;
        case PrAppCursor_Crosshair: return NSCursor.crosshairCursor;
        case PrAppCursor_Text: return NSCursor.IBeamCursor;
        case PrAppCursor_VerticalText: return NSCursor.IBeamCursorForVerticalLayout;
        case PrAppCursor_Alias: return NSCursor.dragLinkCursor;
        case PrAppCursor_Copy: return NSCursor.dragCopyCursor;
        case PrAppCursor_Move: return moveCursor();
        case PrAppCursor_NoDrop: return NSCursor.operationNotAllowedCursor;
        case PrAppCursor_NotAllowed: return NSCursor.operationNotAllowedCursor;
        case PrAppCursor_Grab: return NSCursor.openHandCursor;
        case PrAppCursor_Grabbing: return NSCursor.closedHandCursor;
        case PrAppCursor_AllScroll: return moveCursor();
        default: return NSCursor.arrowCursor;
    }
}

void appKitHotkeyUnregister(PrApp* app, uint64_t tag) {
    RawArray<AppKitHotkey>& hotkeys = static_cast<AppKitApp*>(app)->hotkeys;
    for (uint32_t i = 0; i < hotkeys.count; ++i) {
        if (hotkeys.data[i].tag == tag) {
            UnregisterEventHotKey(hotkeys.data[i].ref);
            hotkeys.erase(i);
            return;
        }
    }
}

PrStatus appKitHotkeyRegister(PrApp* app, PrAppHotkey hotkey, uint64_t tag) {
    AppKitApp* appKit = static_cast<AppKitApp*>(app);
    PrAppKitHost* host = appKitHostOf(app);
    if (!host.running)
        return PrStatus_InvalidState;
    uint16_t key = 0;
    if (host.headless || !prAppMacVirtualKey(hotkey.code, &key))
        return PrStatus_NotSupported;
    if (appKit->hotkeyHandler == nullptr) {
        EventTypeSpec pressed{kEventClassKeyboard, kEventHotKeyPressed};
        EventHandlerRef handler = nullptr;
        if (InstallEventHandler(GetApplicationEventTarget(), hotkeyPressed, 1, &pressed, (__bridge void*)host, &handler) != noErr)
            return PrStatus_NotSupported;
        appKit->hotkeyHandler = handler;
    }
    appKitHotkeyUnregister(app, tag);
    uint32_t id = ++appKit->lastHotkeyId;
    EventHotKeyRef ref = nullptr;
    if (RegisterEventHotKey(key, carbonModifiersOf(hotkey.modifiers), EventHotKeyID{kHotkeySignature, id},
            GetApplicationEventTarget(), 0, &ref) != noErr)
        return PrStatus_NotAllowed;
    appKit->hotkeys.push(AppKitHotkey{.tag = tag, .id = id, .ref = ref});
    return PrStatus_Ok;
}

void appKitHotkeysReset(AppKitApp* app) {
    for (uint32_t i = 0; i < app->hotkeys.count; ++i)
        UnregisterEventHotKey(app->hotkeys.data[i].ref);
    app->hotkeys.reset();
    if (app->hotkeyHandler != nullptr)
        RemoveEventHandler(app->hotkeyHandler);
    app->hotkeyHandler = nullptr;
}

PrStringView appKitKeyCodeLabel(const PrApp* app, PrAppKeyCode code) {
    const AppKitApp* appKit = static_cast<const AppKitApp*>(app);
    if (code >= PrAppKeyCode_Count)
        return prAppKeyCodeName(PrAppKeyCode_Unidentified);
    if (!appKit->keyLabeled[code]) {
        appKit->keyLabeled[code] = true;
        uint16_t virtualKey = 0;
        NSString* character = prAppMacVirtualKey(code, &virtualKey) ? layoutCharacterOf(virtualKey) : nil;
        prRawStringReset(&appKit->keyLabels[code]);
        if (character != nil)
            appKit->keyLabels[code] = prAppleNSStringToRawString(character);
    }
    if (!prRawStringIsEmpty(&appKit->keyLabels[code]))
        return prRawStringView(&appKit->keyLabels[code]);
    return prAppKeyCodeName(code);
}

void appKitKeyLabelsReset(AppKitApp* app) {
    for (uint32_t i = 0; i < PrAppKeyCode_Count; ++i) {
        prRawStringReset(&app->keyLabels[i]);
        app->keyLabeled[i] = false;
    }
}

} // namespace pr_impl

