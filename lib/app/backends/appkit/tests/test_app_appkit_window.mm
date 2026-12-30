// Tests of the AppKit backend's views: the key events that a view delivers for AppKit's events.

#include "app/backends/appkit/src/app_appkit.h"

#include "tools/harness/test.h"

// A view that records the events it delivers, in place of a window's callback.
@interface TestAppKitView : PrAppKitView
@property(nonatomic) PrAppEventKind kind;
@property(nonatomic) PrAppKeyCode code;
@property(nonatomic) BOOL repeat;
@property(nonatomic) int delivered;
@end

@implementation TestAppKitView
- (void)deliver:(const PrAppEvent&)event {
    self.kind = event.kind;
    self.code = event.keyboard.code;
    self.repeat = event.keyboard.repeat;
    ++self.delivered;
}
@end

namespace pr_impl {

namespace {

// Returns an event of `type` for the key `keyCode`, with `flags` held.
NSEvent* keyEvent(NSEventType type, NSEventModifierFlags flags, unsigned short keyCode) {
    NSString* characters = type == NSEventTypeFlagsChanged ? @"" : @"a";
    return [NSEvent keyEventWithType:type location:NSZeroPoint modifierFlags:flags timestamp:0 windowNumber:0
        context:nil characters:characters charactersIgnoringModifiers:characters isARepeat:NO keyCode:keyCode];
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a modifier's press and release deliver a key down and a key up that do not repeat") {
    // The left Shift key, and the device-dependent flag that says it is down.
    const unsigned short shift = 56;
    const NSEventModifierFlags leftShift = 0x0002;
    TestAppKitView* view = [[TestAppKitView alloc] initWithFrame:NSMakeRect(0, 0, 100, 100)];
    [view flagsChanged:keyEvent(NSEventTypeFlagsChanged, NSEventModifierFlagShift | leftShift, shift)];
    CHECK(view.delivered == 1);
    CHECK(view.kind == PrAppEventKind_KeyDown);
    CHECK(view.code == PrAppKeyCode_ShiftLeft);
    CHECK_FALSE(view.repeat);
    [view flagsChanged:keyEvent(NSEventTypeFlagsChanged, 0, shift)];
    CHECK(view.delivered == 2);
    CHECK(view.kind == PrAppEventKind_KeyUp);
    CHECK(view.code == PrAppKeyCode_ShiftLeft);
}

TEST_CASE("a key down repeats as AppKit says") {
    const unsigned short a = 0;
    TestAppKitView* view = [[TestAppKitView alloc] initWithFrame:NSMakeRect(0, 0, 100, 100)];
    NSEvent* held = [NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:0 timestamp:0
        windowNumber:0 context:nil characters:@"a" charactersIgnoringModifiers:@"a" isARepeat:YES keyCode:a];
    [view key:held kind:PrAppEventKind_KeyDown];
    CHECK(view.delivered == 1);
    CHECK(view.kind == PrAppEventKind_KeyDown);
    CHECK(view.repeat);
    [view key:keyEvent(NSEventTypeKeyUp, 0, a) kind:PrAppEventKind_KeyUp];
    CHECK(view.delivered == 2);
    CHECK_FALSE(view.repeat);
}
