// The Android backend's input, without the platform (android_input.h).

#include "app/backends/android/src/android_input.h"

#include "pr/count_of.h"
#include "pr/float.h"

#include <android/input.h>
#include <android/keycodes.h>

namespace pr_impl {

// The keys by Android key code. A key that types a character means that character, uppercase for a letter.
constexpr AndroidKey kAndroidKeys[] = {
    {AKEYCODE_A, PrAppKeyCode_KeyA, 'A'},
    {AKEYCODE_B, PrAppKeyCode_KeyB, 'B'},
    {AKEYCODE_C, PrAppKeyCode_KeyC, 'C'},
    {AKEYCODE_D, PrAppKeyCode_KeyD, 'D'},
    {AKEYCODE_E, PrAppKeyCode_KeyE, 'E'},
    {AKEYCODE_F, PrAppKeyCode_KeyF, 'F'},
    {AKEYCODE_G, PrAppKeyCode_KeyG, 'G'},
    {AKEYCODE_H, PrAppKeyCode_KeyH, 'H'},
    {AKEYCODE_I, PrAppKeyCode_KeyI, 'I'},
    {AKEYCODE_J, PrAppKeyCode_KeyJ, 'J'},
    {AKEYCODE_K, PrAppKeyCode_KeyK, 'K'},
    {AKEYCODE_L, PrAppKeyCode_KeyL, 'L'},
    {AKEYCODE_M, PrAppKeyCode_KeyM, 'M'},
    {AKEYCODE_N, PrAppKeyCode_KeyN, 'N'},
    {AKEYCODE_O, PrAppKeyCode_KeyO, 'O'},
    {AKEYCODE_P, PrAppKeyCode_KeyP, 'P'},
    {AKEYCODE_Q, PrAppKeyCode_KeyQ, 'Q'},
    {AKEYCODE_R, PrAppKeyCode_KeyR, 'R'},
    {AKEYCODE_S, PrAppKeyCode_KeyS, 'S'},
    {AKEYCODE_T, PrAppKeyCode_KeyT, 'T'},
    {AKEYCODE_U, PrAppKeyCode_KeyU, 'U'},
    {AKEYCODE_V, PrAppKeyCode_KeyV, 'V'},
    {AKEYCODE_W, PrAppKeyCode_KeyW, 'W'},
    {AKEYCODE_X, PrAppKeyCode_KeyX, 'X'},
    {AKEYCODE_Y, PrAppKeyCode_KeyY, 'Y'},
    {AKEYCODE_Z, PrAppKeyCode_KeyZ, 'Z'},
    {AKEYCODE_0, PrAppKeyCode_Digit0, '0'},
    {AKEYCODE_1, PrAppKeyCode_Digit1, '1'},
    {AKEYCODE_2, PrAppKeyCode_Digit2, '2'},
    {AKEYCODE_3, PrAppKeyCode_Digit3, '3'},
    {AKEYCODE_4, PrAppKeyCode_Digit4, '4'},
    {AKEYCODE_5, PrAppKeyCode_Digit5, '5'},
    {AKEYCODE_6, PrAppKeyCode_Digit6, '6'},
    {AKEYCODE_7, PrAppKeyCode_Digit7, '7'},
    {AKEYCODE_8, PrAppKeyCode_Digit8, '8'},
    {AKEYCODE_9, PrAppKeyCode_Digit9, '9'},
    {AKEYCODE_GRAVE, PrAppKeyCode_Backquote, '`'},
    {AKEYCODE_MINUS, PrAppKeyCode_Minus, '-'},
    {AKEYCODE_EQUALS, PrAppKeyCode_Equal, '='},
    {AKEYCODE_LEFT_BRACKET, PrAppKeyCode_BracketLeft, '['},
    {AKEYCODE_RIGHT_BRACKET, PrAppKeyCode_BracketRight, ']'},
    {AKEYCODE_BACKSLASH, PrAppKeyCode_Backslash, '\\'},
    {AKEYCODE_SEMICOLON, PrAppKeyCode_Semicolon, ';'},
    {AKEYCODE_APOSTROPHE, PrAppKeyCode_Quote, '\''},
    {AKEYCODE_COMMA, PrAppKeyCode_Comma, ','},
    {AKEYCODE_PERIOD, PrAppKeyCode_Period, '.'},
    {AKEYCODE_SLASH, PrAppKeyCode_Slash, '/'},
    {AKEYCODE_SPACE, PrAppKeyCode_Space, ' '},
    {AKEYCODE_ENTER, PrAppKeyCode_Enter, PrAppKey_Enter},
    {AKEYCODE_TAB, PrAppKeyCode_Tab, PrAppKey_Tab},
    {AKEYCODE_DEL, PrAppKeyCode_Backspace, PrAppKey_Backspace},
    {AKEYCODE_FORWARD_DEL, PrAppKeyCode_Delete, PrAppKey_Delete},
    {AKEYCODE_ESCAPE, PrAppKeyCode_Escape, PrAppKey_Escape},
    {AKEYCODE_INSERT, PrAppKeyCode_Insert, PrAppKey_Insert},
    {AKEYCODE_MOVE_HOME, PrAppKeyCode_Home, PrAppKey_Home},
    {AKEYCODE_MOVE_END, PrAppKeyCode_End, PrAppKey_End},
    {AKEYCODE_PAGE_UP, PrAppKeyCode_PageUp, PrAppKey_PageUp},
    {AKEYCODE_PAGE_DOWN, PrAppKeyCode_PageDown, PrAppKey_PageDown},
    {AKEYCODE_DPAD_LEFT, PrAppKeyCode_ArrowLeft, PrAppKey_Left},
    {AKEYCODE_DPAD_RIGHT, PrAppKeyCode_ArrowRight, PrAppKey_Right},
    {AKEYCODE_DPAD_UP, PrAppKeyCode_ArrowUp, PrAppKey_Up},
    {AKEYCODE_DPAD_DOWN, PrAppKeyCode_ArrowDown, PrAppKey_Down},
    {AKEYCODE_SHIFT_LEFT, PrAppKeyCode_ShiftLeft, PrAppKey_Shift},
    {AKEYCODE_SHIFT_RIGHT, PrAppKeyCode_ShiftRight, PrAppKey_Shift},
    {AKEYCODE_CTRL_LEFT, PrAppKeyCode_ControlLeft, PrAppKey_Control},
    {AKEYCODE_CTRL_RIGHT, PrAppKeyCode_ControlRight, PrAppKey_Control},
    {AKEYCODE_ALT_LEFT, PrAppKeyCode_AltLeft, PrAppKey_Alt},
    {AKEYCODE_ALT_RIGHT, PrAppKeyCode_AltRight, PrAppKey_Alt},
    {AKEYCODE_META_LEFT, PrAppKeyCode_MetaLeft, PrAppKey_Meta},
    {AKEYCODE_META_RIGHT, PrAppKeyCode_MetaRight, PrAppKey_Meta},
    {AKEYCODE_CAPS_LOCK, PrAppKeyCode_CapsLock, PrAppKey_CapsLock},
    {AKEYCODE_NUM_LOCK, PrAppKeyCode_NumLock, PrAppKey_NumLock},
    {AKEYCODE_SCROLL_LOCK, PrAppKeyCode_ScrollLock, PrAppKey_Unknown},
    {AKEYCODE_FUNCTION, PrAppKeyCode_Fn, PrAppKey_Fn},
    {AKEYCODE_MENU, PrAppKeyCode_ContextMenu, PrAppKey_ContextMenu},
    {AKEYCODE_HELP, PrAppKeyCode_Help, PrAppKey_Help},
    {AKEYCODE_SYSRQ, PrAppKeyCode_PrintScreen, PrAppKey_Unknown},
    {AKEYCODE_BREAK, PrAppKeyCode_Pause, PrAppKey_Unknown},
    {AKEYCODE_F1, PrAppKeyCode_F1, PrAppKey_F1},
    {AKEYCODE_F2, PrAppKeyCode_F2, PrAppKey_F2},
    {AKEYCODE_F3, PrAppKeyCode_F3, PrAppKey_F3},
    {AKEYCODE_F4, PrAppKeyCode_F4, PrAppKey_F4},
    {AKEYCODE_F5, PrAppKeyCode_F5, PrAppKey_F5},
    {AKEYCODE_F6, PrAppKeyCode_F6, PrAppKey_F6},
    {AKEYCODE_F7, PrAppKeyCode_F7, PrAppKey_F7},
    {AKEYCODE_F8, PrAppKeyCode_F8, PrAppKey_F8},
    {AKEYCODE_F9, PrAppKeyCode_F9, PrAppKey_F9},
    {AKEYCODE_F10, PrAppKeyCode_F10, PrAppKey_F10},
    {AKEYCODE_F11, PrAppKeyCode_F11, PrAppKey_F11},
    {AKEYCODE_F12, PrAppKeyCode_F12, PrAppKey_F12},
    {AKEYCODE_NUMPAD_0, PrAppKeyCode_Numpad0, '0'},
    {AKEYCODE_NUMPAD_1, PrAppKeyCode_Numpad1, '1'},
    {AKEYCODE_NUMPAD_2, PrAppKeyCode_Numpad2, '2'},
    {AKEYCODE_NUMPAD_3, PrAppKeyCode_Numpad3, '3'},
    {AKEYCODE_NUMPAD_4, PrAppKeyCode_Numpad4, '4'},
    {AKEYCODE_NUMPAD_5, PrAppKeyCode_Numpad5, '5'},
    {AKEYCODE_NUMPAD_6, PrAppKeyCode_Numpad6, '6'},
    {AKEYCODE_NUMPAD_7, PrAppKeyCode_Numpad7, '7'},
    {AKEYCODE_NUMPAD_8, PrAppKeyCode_Numpad8, '8'},
    {AKEYCODE_NUMPAD_9, PrAppKeyCode_Numpad9, '9'},
    {AKEYCODE_NUMPAD_ADD, PrAppKeyCode_NumpadAdd, '+'},
    {AKEYCODE_NUMPAD_SUBTRACT, PrAppKeyCode_NumpadSubtract, '-'},
    {AKEYCODE_NUMPAD_MULTIPLY, PrAppKeyCode_NumpadMultiply, '*'},
    {AKEYCODE_NUMPAD_DIVIDE, PrAppKeyCode_NumpadDivide, '/'},
    {AKEYCODE_NUMPAD_DOT, PrAppKeyCode_NumpadDecimal, '.'},
    {AKEYCODE_NUMPAD_COMMA, PrAppKeyCode_NumpadComma, ','},
    {AKEYCODE_NUMPAD_EQUALS, PrAppKeyCode_NumpadEqual, '='},
    {AKEYCODE_NUMPAD_ENTER, PrAppKeyCode_NumpadEnter, PrAppKey_Enter},
    // A Japanese keyboard's keys, which a US layout lacks, and the system's back key and the clear key of some
    // keyboards, which have no place on a desktop keyboard.
    {AKEYCODE_RO, PrAppKeyCode_IntlRo, PrAppKey_Unknown},
    {AKEYCODE_YEN, PrAppKeyCode_IntlYen, PrAppKey_Unknown},
    {AKEYCODE_BACK, PrAppKeyCode_Unidentified, PrAppKey_GoBack},
    {AKEYCODE_CLEAR, PrAppKeyCode_Unidentified, PrAppKey_Clear},
};

constexpr uint32_t kAndroidKeyCount = uint32_t(countOf(kAndroidKeys));

bool androidKeyOf(int32_t keycode, AndroidKey* out) {
    for (uint32_t i = 0; i < kAndroidKeyCount; ++i) {
        if (kAndroidKeys[i].keycode == keycode) {
            *out = kAndroidKeys[i];
            return true;
        }
    }
    return false;
}

PrAppModifierFlags androidModifiersOf(int32_t meta) {
    PrAppModifierFlags modifiers = 0;
    if ((meta & AMETA_SHIFT_ON) != 0)
        modifiers |= PrAppModifierFlag_Shift;
    if ((meta & AMETA_CTRL_ON) != 0)
        modifiers |= PrAppModifierFlag_Control;
    if ((meta & AMETA_ALT_ON) != 0)
        modifiers |= PrAppModifierFlag_Alt;
    if ((meta & AMETA_META_ON) != 0)
        modifiers |= PrAppModifierFlag_Super;
    if ((meta & AMETA_CAPS_LOCK_ON) != 0)
        modifiers |= PrAppModifierFlag_CapsLock;
    return modifiers;
}

uint32_t androidByteOffset(PrStringView text, uint32_t units) {
    uint32_t at = 0;
    while (at < text.size && units > 0) {
        // The lead byte says how many bytes the character has, and one of four is a surrogate pair.
        uint8_t lead = uint8_t(text.data[at]);
        uint32_t bytes = lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
        uint32_t size = bytes == 4 ? 2 : 1;
        if (units < size)
            break;
        units -= size;
        at += bytes;
    }
    return at < text.size ? at : uint32_t(text.size);
}

namespace {

constexpr float kDegreesPerRadian = 180 / kPrF32Pi;

// The events that one motion event makes, as they are added.
struct MotionOut {
    PrAppEvent* events;
    uint32_t count;
};

PrAppPointerType pointerTypeOf(int32_t tool) {
    switch (tool) {
        case AMOTION_EVENT_TOOL_TYPE_MOUSE: return PrAppPointerType_Mouse;
        case AMOTION_EVENT_TOOL_TYPE_STYLUS:
        case AMOTION_EVENT_TOOL_TYPE_ERASER: return PrAppPointerType_Pen;
        default: return PrAppPointerType_Touch;
    }
}

// Returns the number of a mouse's button in a press or a release (PrAppPointerEvent::button), or -1 for none.
int32_t mouseButtonOf(int32_t button) {
    switch (button) {
        case AMOTION_EVENT_BUTTON_PRIMARY: return 0;
        case AMOTION_EVENT_BUTTON_SECONDARY: return 1;
        case AMOTION_EVENT_BUTTON_TERTIARY: return 2;
        case AMOTION_EVENT_BUTTON_BACK: return kPrAppPointerButtonBack;
        case AMOTION_EVENT_BUTTON_FORWARD: return kPrAppPointerButtonForward;
        default: return -1;
    }
}

// Returns a pressure in [0, 1]: a finger's, or 0.5 where it reports none, or a pen's.
float pressureOf(const AndroidMotionPointer& pointer, PrAppPointerType type) {
    float pressure = pointer.pressure < 0 ? 0.0f : pointer.pressure > 1 ? 1.0f : pointer.pressure;
    if (type == PrAppPointerType_Touch && pressure == 0)
        return 0.5f;
    return pressure;
}

// Returns the event of `kind` for `pointer`. A pointer that is not down reports no pressure.
PrAppEvent pointerEvent(const AndroidPointers& pointers, const AndroidMotion& motion, const AndroidMotionPointer& pointer,
        PrAppEventKind kind) {
    PrAppPointerType type = pointerTypeOf(pointer.tool);
    PrAppEvent event{};
    event.kind = kind;
    event.time = motion.time;
    event.modifiers = motion.modifiers;
    event.pointer.position = PrVec2{pointer.position.x / pointers.pixelRatio, pointer.position.y / pointers.pixelRatio};
    event.pointer.type = type;
    if (type == PrAppPointerType_Mouse) {
        event.pointer.id = kPrAppPointerMouse;
        event.pointer.primary = true;
        event.pointer.pressure = pointers.mouseButtons != 0 ? 0.5f : 0.0f;
        return event;
    }
    event.pointer.id = kAndroidTouchPointerBase + uint32_t(pointer.id);
    event.pointer.primary = pointer.id == pointers.primary || pointers.primary < 0;
    bool down = kind == PrAppEventKind_PointerDown || (kind == PrAppEventKind_PointerMove && pointers.primary >= 0);
    event.pointer.pressure = down ? pressureOf(pointer, type) : 0.0f;
    if (pointer.tool == AMOTION_EVENT_TOOL_TYPE_ERASER)
        event.pointer.button = kPrAppPointerButtonEraser;
    if (type == PrAppPointerType_Pen) {
        // The pen leans by `tilt` toward `orientation`, whose up is the screen's: the tilt's parts along +x and +y.
        float lean = prF32Tan(pointer.tilt);
        event.pointer.tilt = PrVec2{
            prF32Atan(lean * prF32Sin(pointer.orientation)) * kDegreesPerRadian,
            prF32Atan(-lean * prF32Cos(pointer.orientation)) * kDegreesPerRadian,
        };
    } else {
        event.pointer.contactSize =
            PrVec2{pointer.touchMajor / pointers.pixelRatio, pointer.touchMinor / pointers.pixelRatio};
    }
    return event;
}

void add(MotionOut& out, const PrAppEvent& event) {
    if (out.count < kAndroidMotionEvents)
        out.events[out.count++] = event;
}

// Counts a press's clicks: it continues a multi-click if it follows the last press soon, near it and of the same button
// and pointer type.
uint32_t countClick(AndroidPointers& pointers, const PrAppEvent& press) {
    PrVec2 at = press.pointer.position;
    float slop = press.pointer.type == PrAppPointerType_Mouse ? kAndroidClickDistanceMouse : kAndroidClickDistanceTouch;
    float dx = at.x - pointers.clickPoint.x;
    float dy = at.y - pointers.clickPoint.y;
    bool continues = pointers.clicks != 0 && press.pointer.type == pointers.clickType &&
        press.pointer.button == pointers.clickButton && press.time - pointers.clickTime <= kAndroidClickMilliseconds &&
        dx * dx + dy * dy <= slop * slop;
    pointers.clicks = continues ? pointers.clicks + 1 : 1;
    pointers.clickTime = press.time;
    pointers.clickPoint = at;
    pointers.clickButton = press.pointer.button;
    pointers.clickType = press.pointer.type;
    return pointers.clicks;
}

bool penInside(const AndroidPointers& pointers, int32_t id) {
    return id >= 0 && id < 32 && (pointers.penInside & (uint32_t(1) << id)) != 0;
}

void setPenInside(AndroidPointers& pointers, int32_t id, bool inside) {
    if (id < 0 || id >= 32)
        return;
    if (inside)
        pointers.penInside |= uint32_t(1) << id;
    else
        pointers.penInside &= ~(uint32_t(1) << id);
}

// The mouse's events: it enters with the first, and its movement is from where it was last.
void mouse(AndroidPointers& pointers, const AndroidMotion& motion, int32_t action, MotionOut& out) {
    const AndroidMotionPointer& pointer = motion.pointers[0];
    PrAppEvent event = pointerEvent(pointers, motion, pointer, PrAppEventKind_PointerMove);
    PrVec2 at = event.pointer.position;
    if (!pointers.mouseInside) {
        pointers.mouseInside = true;
        pointers.mouse = at;
        PrAppEvent enter = event;
        enter.kind = PrAppEventKind_PointerEnter;
        add(out, enter);
    }
    PrVec2 movement{at.x - pointers.mouse.x, at.y - pointers.mouse.y};
    pointers.mouse = at;
    switch (action) {
        case AMOTION_EVENT_ACTION_HOVER_MOVE:
        case AMOTION_EVENT_ACTION_MOVE:
            event.pointer.movement = movement;
            add(out, event);
            break;
        case AMOTION_EVENT_ACTION_BUTTON_PRESS:
        case AMOTION_EVENT_ACTION_BUTTON_RELEASE: {
            int32_t button = mouseButtonOf(motion.actionButton);
            if (button < 0)
                break;
            bool press = action == AMOTION_EVENT_ACTION_BUTTON_PRESS;
            if (press)
                pointers.mouseButtons |= uint32_t(1) << button;
            else
                pointers.mouseButtons &= ~(uint32_t(1) << button);
            event =
                pointerEvent(pointers, motion, pointer, press ? PrAppEventKind_PointerDown : PrAppEventKind_PointerUp);
            event.pointer.button = uint8_t(button);
            if (press)
                event.pointer.clicks = countClick(pointers, event);
            add(out, event);
            break;
        }
        case AMOTION_EVENT_ACTION_CANCEL:
            if (pointers.mouseButtons != 0) {
                pointers.mouseButtons = 0;
                event.kind = PrAppEventKind_PointerCancel;
                event.pointer.pressure = 0;
                add(out, event);
            }
            break;
        case AMOTION_EVENT_ACTION_SCROLL: {
            PrAppEvent scroll{};
            scroll.kind = PrAppEventKind_Scroll;
            scroll.time = motion.time;
            scroll.modifiers = motion.modifiers;
            scroll.scroll.position = at;
            // Android's vertical axis is positive as the wheel turns up, which scrolls up, toward negative y.
            scroll.scroll.delta = PrVec2{motion.scroll.x, -motion.scroll.y};
            scroll.scroll.unit = PrAppScrollUnit_Line;
            add(out, scroll);
            break;
        }
        default:
            // The touch of a mouse's button duplicates the button's press and release, which report it.
            break;
    }
}

// A finger's or a pen's press: it enters first, unless it is a pen that hovered, and the first pointer to touch is the
// primary one.
void press(AndroidPointers& pointers, const AndroidMotion& motion, const AndroidMotionPointer& pointer, bool first,
        MotionOut& out) {
    if (first)
        pointers.primary = pointer.id;
    bool pen = pointerTypeOf(pointer.tool) == PrAppPointerType_Pen;
    if (!pen || !penInside(pointers, pointer.id))
        add(out, pointerEvent(pointers, motion, pointer, PrAppEventKind_PointerEnter));
    if (pen)
        setPenInside(pointers, pointer.id, true);
    PrAppEvent event = pointerEvent(pointers, motion, pointer, PrAppEventKind_PointerDown);
    event.pointer.clicks = countClick(pointers, event);
    add(out, event);
}

// A finger's or a pen's release or cancel, which leaves after it.
void release(AndroidPointers& pointers, const AndroidMotion& motion, const AndroidMotionPointer& pointer,
        PrAppEventKind kind, MotionOut& out) {
    add(out, pointerEvent(pointers, motion, pointer, kind));
    add(out, pointerEvent(pointers, motion, pointer, PrAppEventKind_PointerLeave));
    setPenInside(pointers, pointer.id, false);
}

// A pen's hover, which enters as it begins and leaves as it ends.
void hover(AndroidPointers& pointers, const AndroidMotion& motion, const AndroidMotionPointer& pointer, int32_t action,
        MotionOut& out) {
    bool inside = penInside(pointers, pointer.id);
    if (action == AMOTION_EVENT_ACTION_HOVER_EXIT) {
        if (inside)
            add(out, pointerEvent(pointers, motion, pointer, PrAppEventKind_PointerLeave));
        setPenInside(pointers, pointer.id, false);
        return;
    }
    if (!inside)
        add(out, pointerEvent(pointers, motion, pointer, PrAppEventKind_PointerEnter));
    setPenInside(pointers, pointer.id, true);
    if (action == AMOTION_EVENT_ACTION_HOVER_MOVE)
        add(out, pointerEvent(pointers, motion, pointer, PrAppEventKind_PointerMove));
}

} // namespace

AndroidPointers androidPointersStart(float pixelRatio) {
    AndroidPointers pointers{};
    pointers.pixelRatio = pixelRatio > 0 ? pixelRatio : 1.0f;
    pointers.primary = -1;
    return pointers;
}

uint32_t androidMotionEvents(AndroidPointers& pointers, const AndroidMotion& motion, PrAppEvent* events) {
    MotionOut out{events, 0};
    uint32_t count = motion.count < kAndroidMotionPointers ? motion.count : kAndroidMotionPointers;
    if (count == 0)
        return 0;
    int32_t action = motion.action & AMOTION_EVENT_ACTION_MASK;
    uint32_t index = uint32_t(motion.action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >>
        AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    if (index >= count)
        index = 0;
    const AndroidMotionPointer& acting = motion.pointers[index];
    if (pointerTypeOf(acting.tool) == PrAppPointerType_Mouse) {
        mouse(pointers, motion, action, out);
        return out.count;
    }
    switch (action) {
        case AMOTION_EVENT_ACTION_DOWN:
        case AMOTION_EVENT_ACTION_POINTER_DOWN:
            press(pointers, motion, acting, action == AMOTION_EVENT_ACTION_DOWN, out);
            break;
        case AMOTION_EVENT_ACTION_MOVE:
            for (uint32_t i = 0; i < count; ++i)
                add(out, pointerEvent(pointers, motion, motion.pointers[i], PrAppEventKind_PointerMove));
            break;
        case AMOTION_EVENT_ACTION_UP:
        case AMOTION_EVENT_ACTION_POINTER_UP:
            release(pointers, motion, acting, PrAppEventKind_PointerUp, out);
            if (action == AMOTION_EVENT_ACTION_UP)
                pointers.primary = -1;
            break;
        case AMOTION_EVENT_ACTION_CANCEL:
            for (uint32_t i = 0; i < count; ++i)
                release(pointers, motion, motion.pointers[i], PrAppEventKind_PointerCancel, out);
            pointers.primary = -1;
            break;
        case AMOTION_EVENT_ACTION_HOVER_ENTER:
        case AMOTION_EVENT_ACTION_HOVER_MOVE:
        case AMOTION_EVENT_ACTION_HOVER_EXIT:
            hover(pointers, motion, acting, action, out);
            break;
        default:
            break;
    }
    return out.count;
}

AndroidFrameInsets androidFrameInsets(const AndroidInsets& insets, PrVec2 pixels, float pixelRatio) {
    AndroidFrameInsets frame{};
    if (pixels.x <= 0 || pixels.y <= 0 || pixelRatio <= 0)
        return frame;
    auto clamped = [](int32_t inset, float extent) {
        return inset <= 0 ? 0.0f : float(inset) < extent ? float(inset) : extent;
    };
    float bottom = clamped(insets.bottom, pixels.y);
    frame.safeArea = PrAppInsets{
        .top = clamped(insets.top, pixels.y) / pixelRatio,
        .right = clamped(insets.right, pixels.x) / pixelRatio,
        .bottom = bottom / pixelRatio,
        .left = clamped(insets.left, pixels.x) / pixelRatio,
    };
    float ime = clamped(insets.ime, pixels.y);
    if (ime > bottom)
        frame.keyboard = PrRect{0, (pixels.y - ime) / pixelRatio, pixels.x / pixelRatio, pixels.y / pixelRatio};
    return frame;
}

} // namespace pr_impl
