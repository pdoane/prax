// The Android backend's input, without the platform: the table of Android's key codes, the modifiers of its meta state,
// the translation of a motion event, read into plain structs, into Prax's pointer and scroll events, and the insets of
// the system's bars and of the on-screen keyboard. The backend reads each AInputEvent into these, so that a test drives
// the same translation without a device.

#pragma once

#include "pr/app.h"
#include "pr/base.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// ---------------------------------------------------------------------------------------------------------------------
// Keys

// An Android key code (AKEYCODE_*), the position that it names, and what it means on a US layout. The NDK has no
// keyboard layouts, so a key's meaning is the one that it has there; the text that it types comes from the input
// method.
struct AndroidKey {
    int32_t keycode;
    PrAppKeyCode code;
    PrAppKey key;
};

// The keys that the backend knows, each once.
extern const AndroidKey kAndroidKeys[];
extern const uint32_t kAndroidKeyCount;

// Writes the position and the meaning of `keycode` to `out`, and returns true, or returns false for a key that the
// table lacks, which the system then handles, as it does the volume keys.
bool androidKeyOf(int32_t keycode, AndroidKey* out);

// Returns the modifiers of an Android meta state (AMETA_*).
PrAppModifierFlags androidModifiersOf(int32_t meta);

// Returns the byte offset in `text` of an offset in UTF-16 code units, which is what Java counts in, or the text's size
// for an offset past its end.
uint32_t androidByteOffset(PrStringView text, uint32_t units);

// ---------------------------------------------------------------------------------------------------------------------
// Motion

// The most pointers that a motion event reports.
constexpr uint32_t kAndroidMotionPointers = 16;

// The most events that one motion event translates into: a touch's enter and press, or its release and leave, for each
// pointer.
constexpr uint32_t kAndroidMotionEvents = 2 * kAndroidMotionPointers;

// The id that a touch's or a pen's pointer begins at, past the mouse's (kPrAppPointerMouse).
constexpr uint32_t kAndroidTouchPointerBase = 2;

// How close in time, in milliseconds, a press must be to the one before to continue a multi-click, and how close in
// place, in logical pixels, for the mouse and for a finger or a pen.
constexpr double kAndroidClickMilliseconds = 400;
constexpr float kAndroidClickDistanceMouse = 5.0f;
constexpr float kAndroidClickDistanceTouch = 16.0f;

// A pointer of a motion event, as AMotionEvent reports it: positions and sizes in the window's pixels, and angles in
// radians.
struct AndroidMotionPointer {
    int32_t id;                 // AMotionEvent_getPointerId
    int32_t tool;               // AMOTION_EVENT_TOOL_TYPE_*
    PrVec2 position;
    float pressure;
    float touchMajor;
    float touchMinor;
    float tilt;                 // AMOTION_EVENT_AXIS_TILT: from the screen's normal
    float orientation;          // AMOTION_EVENT_AXIS_ORIENTATION: clockwise from the screen's up
};

// A motion event, as AMotionEvent reports it.
struct AndroidMotion {
    int32_t action;             // AMotionEvent_getAction: the action, with the index of its pointer
    int32_t actionButton;       // AMotionEvent_getActionButton: the button that a press or a release changes
    int32_t buttons;            // AMotionEvent_getButtonState
    PrVec2 scroll;              // AMOTION_EVENT_AXIS_HSCROLL and AXIS_VSCROLL of the first pointer
    PrClockTime time;
    PrAppModifierFlags modifiers;
    uint32_t count;
    AndroidMotionPointer pointers[kAndroidMotionPointers];
};

// What the translation keeps between events: the display's scale, the pointer that is primary among the touches and
// pens, where the mouse is and whether it entered, the pens that hover, and the press that the next continues as a
// multi-click.
struct AndroidPointers {
    float pixelRatio;           // the window's pixels per logical pixel
    int32_t primary;            // the Android id of the primary touch or pen, or -1
    bool mouseInside;
    PrVec2 mouse;
    uint32_t mouseButtons;      // by bit of PrAppPointerEvent::button
    uint32_t penInside;         // by bit of the Android id of a pen
    PrClockTime clickTime;
    PrVec2 clickPoint;
    uint8_t clickButton;
    PrAppPointerType clickType;
    uint32_t clicks;
};

// Returns the state of a window that no pointer has reached, at `pixelRatio`.
AndroidPointers androidPointersStart(float pixelRatio);

// Writes the events that `motion` makes to `events`, which holds kAndroidMotionEvents, and returns their number.
//
// A finger is over the window only while it touches: its press comes after PointerEnter and its release before
// PointerLeave. A pen enters as it hovers or touches, and leaves as it stops hovering or lifts. The mouse enters with
// its first event and never leaves, since the window fills the display; its buttons come from the presses and releases
// of buttons, which Android reports apart from the touch of its first button. A scroll is the mouse wheel's, in lines.
uint32_t androidMotionEvents(AndroidPointers& pointers, const AndroidMotion& motion, PrAppEvent* events);

// ---------------------------------------------------------------------------------------------------------------------
// Insets

// The insets that the activity reports (PraxActivity.reportInsets), in the window's pixels: those of the system's bars
// and the display's cutout at each edge, and the input method's at the bottom.
struct AndroidInsets {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
    int32_t ime;
    PR_EQUALITY(AndroidInsets)
};

// A frame's safe area and keyboard (PrAppFrame), in logical pixels.
struct AndroidFrameInsets {
    PrAppInsets safeArea;
    PrRect keyboard;
};

// Returns the safe area and the keyboard that `insets` make in a window of `pixels`, at `pixelRatio` pixels per logical
// pixel. Each inset is clamped to the window. The input method's inset counts from the bottom of the window, over the
// navigation bar, so the keyboard is the band of that inset at the bottom, empty while it is no more than the bottom
// inset, and the bottom that the content keeps clear is the larger of the two, never their sum. A window without pixels
// has neither.
AndroidFrameInsets androidFrameInsets(const AndroidInsets& insets, PrVec2 pixels, float pixelRatio);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
