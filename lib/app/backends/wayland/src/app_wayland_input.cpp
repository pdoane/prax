// The Wayland backend's input: the seat's pointer and keyboard, the keys' repeats, which Wayland leaves to the client,
// the cursors of the user's theme, the pointer's constraints, and a custom title bar's regions.

#include "app/backends/wayland/src/app_wayland_input.h"

#include "app/backends/wayland/src/app_wayland_display.h"
#include "app/backends/wayland/src/app_wayland_window.h"

#include <linux/input-event-codes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

namespace pr_impl {

namespace {

// The cursor's size in logical pixels where XCURSOR_SIZE does not say.
constexpr int32_t kCursorSize = 24;

WaylandApp* appOf(const WaylandWindow* window) {
    return static_cast<WaylandApp*>(window->app);
}

PrVec2 pointOf(wl_fixed_t x, wl_fixed_t y) {
    return PrVec2{float(wl_fixed_to_double(x)), float(wl_fixed_to_double(y))};
}

// Loads the user's cursor theme at the scale of the window that the pointer is over.
wl_cursor_theme* PR_NULLABLE themeOf(WaylandApp* app, int32_t scale) {
    if (app->shm == nullptr)
        return nullptr;
    if (app->cursorTheme != nullptr && app->cursorScale == scale)
        return app->cursorTheme;
    if (app->cursorTheme != nullptr)
        wl_cursor_theme_destroy(app->cursorTheme);
    int32_t size = kCursorSize;
    const char* sized = getenv("XCURSOR_SIZE");
    if (sized != nullptr && atoi(sized) > 0)
        size = atoi(sized);
    app->cursorTheme = wl_cursor_theme_load(getenv("XCURSOR_THEME"), size * scale, app->shm);
    app->cursorScale = scale;
    return app->cursorTheme;
}

// Shows the cursor of `shape` for the pointer that entered with the serial of the last entry.
void showCursor(WaylandApp* app, WaylandWindow* window, PrAppCursor shape) {
    if (app->seatPointer == nullptr)
        return;
    bool locked = window->pointerMode == PrAppPointerMode_Locked || window->pointerMode == PrAppPointerMode_LockedRaw;
    if (shape == PrAppCursor_None || locked) {
        wl_pointer_set_cursor(app->seatPointer, app->pointerSerial, nullptr, 0, 0);
        return;
    }
    int32_t scale = int32_t(waylandScaleOf(window) + 0.99f);
    wl_cursor_theme* theme = themeOf(app, scale > 0 ? scale : 1);
    if (theme == nullptr)
        return;
    wl_cursor* cursor = wl_cursor_theme_get_cursor(theme, appLinuxCursorName(shape));
    const char* fallback = appLinuxCursorFallback(shape);
    if (cursor == nullptr && fallback != nullptr)
        cursor = wl_cursor_theme_get_cursor(theme, fallback);
    if (cursor == nullptr)
        cursor = wl_cursor_theme_get_cursor(theme, "left_ptr");
    if (cursor == nullptr || cursor->image_count == 0)
        return;
    wl_cursor_image* image = cursor->images[0];
    wl_buffer* buffer = wl_cursor_image_get_buffer(image);
    if (buffer == nullptr)
        return;
    if (app->cursorSurface == nullptr)
        app->cursorSurface = wl_compositor_create_surface(app->compositor);
    wl_surface_set_buffer_scale(app->cursorSurface, app->cursorScale);
    wl_surface_attach(app->cursorSurface, buffer, 0, 0);
    wl_surface_damage(app->cursorSurface, 0, 0, int32_t(image->width), int32_t(image->height));
    wl_surface_commit(app->cursorSurface);
    wl_pointer_set_cursor(app->seatPointer, app->pointerSerial, app->cursorSurface,
        int32_t(image->hotspot_x) / app->cursorScale, int32_t(image->hotspot_y) / app->cursorScale);
}

// The window that a popup belongs to, through its parents, which takes the keyboard's input in its place, as a popup
// never takes the keyboard. Any other window is its own.
WaylandWindow* PR_NULLABLE ownerOf(WaylandWindow* PR_NULLABLE window) {
    while (window != nullptr && window->role == PrAppWindowRole_Popup && window->parent != nullptr)
        window = window->parent;
    return window;
}

// The window stops being active: it releases its keys, and its pointer returns to Free.
void deactivate(WaylandApp* app, WaylandWindow* window) {
    window->active = false;
    window->pointerMode = PrAppPointerMode_Free;
    waylandUnconstrain(window);
    if (app->keyboard.compose != nullptr)
        xkb_compose_state_reset(app->keyboard.compose);
    uint64_t serial = window->serial;
    appLinuxReleaseKeys(window, appLinuxNow());
    if (appLinuxWindowIsOpen(app, window, serial))
        waylandRequestFrame(window);
    waylandLifecycleMayChange(app);
}

// ---------------------------------------------------------------------------------------------------------------------
// The custom title bar

// Handles a press of the primary button in a custom title bar's region, and returns true if the region takes it: a drag
// moves the window, and a double click of it maximizes or restores the window, and a button acts on its release.
bool titleBarPress(WaylandApp* app, WaylandWindow* window, PrVec2 point, uint32_t serial) {
    if (window->decoration != PrAppWindowDecoration_Custom || window->fullscreen || window->frame == nullptr)
        return false;
    PrAppTitleBarRegionKind kind = appTitleBarRegionAt(window->titleBar, point);
    if (kind == PrAppTitleBarRegionKind_Client)
        return false;
    if (kind != PrAppTitleBarRegionKind_Drag) {
        window->pressedRegion = kind;
        return true;
    }
    PrClockTime now = appLinuxNow();
    bool second = !prClockTimeIsNone(window->clickTime) &&
        now - window->clickTime <= kLinuxDoubleClickMilliseconds && window->clickButton == 0;
    window->clickTime = second ? prClockTimeNone() : now;
    window->clickButton = 0;
    if (second)
        waylandSetState(window, window->maximized ? PrAppWindowState_Normal : PrAppWindowState_Maximized);
    else if (app->seat != nullptr)
        libdecor_frame_move(window->frame, app->seat, serial);
    return true;
}

bool titleBarRelease(WaylandWindow* window, PrVec2 point) {
    PrAppTitleBarRegionKind pressed = window->pressedRegion;
    if (pressed == PrAppTitleBarRegionKind_Client)
        return false;
    window->pressedRegion = PrAppTitleBarRegionKind_Client;
    if (appTitleBarRegionAt(window->titleBar, point) != pressed)
        return true;
    switch (pressed) {
        case PrAppTitleBarRegionKind_Minimize:
            waylandSetState(window, PrAppWindowState_Minimized);
            break;
        case PrAppTitleBarRegionKind_Maximize:
            waylandSetState(window, window->maximized ? PrAppWindowState_Normal : PrAppWindowState_Maximized);
            break;
        case PrAppTitleBarRegionKind_Close: {
            PrAppEvent event{};
            event.kind = PrAppEventKind_CloseRequested;
            event.time = appLinuxNow();
            appLinuxDeliver(window, event);
            break;
        }
        default:
            break;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// The pointer

void pointerEnter(void* data, wl_pointer*, uint32_t serial, wl_surface* surface, wl_fixed_t x, wl_fixed_t y) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    WaylandWindow* window = waylandWindowOf(app, surface);
    app->pointerSerial = serial;
    app->pointerWindow = window;
    if (window == nullptr)
        return;
    showCursor(app, window, window->cursor);
    if (!window->blocked)
        appLinuxPointerEnter(window, pointOf(x, y), appLinuxNow());
}

void pointerLeave(void* data, wl_pointer*, uint32_t, wl_surface* surface) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    WaylandWindow* window = waylandWindowOf(app, surface);
    if (app->pointerWindow == window)
        app->pointerWindow = nullptr;
    if (window != nullptr)
        appLinuxPointerLeave(window, appLinuxNow());
}

void pointerMotion(void* data, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    WaylandWindow* window = app->pointerWindow;
    if (window == nullptr || window->blocked || window->locked != nullptr)
        return;
    PrVec2 point = pointOf(x, y);
    PrVec2 movement = window->pointerInside ? point - window->pointer : PrVec2{0, 0};
    appLinuxPointer(window, PrAppEventKind_PointerMove, point, 0, appLinuxNow(), movement);
}

void pointerButton(void* data, wl_pointer*, uint32_t serial, uint32_t, uint32_t code, uint32_t state) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    app->inputSerial = serial;
    if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
        app->pressSerial = serial;
        app->pressTime = appLinuxNow();
    }
    WaylandWindow* window = app->pointerWindow;
    if (window == nullptr)
        return;
    bool pressed = state == WL_POINTER_BUTTON_STATE_PRESSED;
    if (window->blocked)
        return;
    uint8_t button = 0;
    switch (code) {
        case BTN_LEFT: button = 0; break;
        case BTN_RIGHT: button = 1; break;
        case BTN_MIDDLE: button = 2; break;
        case BTN_SIDE:
        case BTN_BACK: button = 3; break;
        case BTN_EXTRA:
        case BTN_FORWARD: button = 4; break;
        default: return;
    }
    uint64_t serialOfWindow = window->serial;
    if (pressed)
        waylandClosePopups(app, window);
    if (!appLinuxWindowIsOpen(app, window, serialOfWindow))
        return;
    PrVec2 point = window->pointer;
    if (button == 0 && pressed && titleBarPress(app, window, point, serial))
        return;
    if (button == 0 && !pressed && titleBarRelease(window, point))
        return;
    appLinuxPointer(window, pressed ? PrAppEventKind_PointerDown : PrAppEventKind_PointerUp, point, button,
        appLinuxNow());
}

void pointerAxis(void* data, wl_pointer*, uint32_t, uint32_t axis, wl_fixed_t value) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    double amount = wl_fixed_to_double(value);
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
        app->scrollPixels.y += float(amount);
    else
        app->scrollPixels.x += float(amount);
}

void pointerFrame(void* data, wl_pointer*) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    WaylandWindow* window = app->pointerWindow;
    PrVec2 lines = app->scroll;
    PrVec2 pixels = app->scrollPixels;
    bool wheel = app->scrollLines;
    app->scroll = PrVec2{0, 0};
    app->scrollPixels = PrVec2{0, 0};
    app->scrollLines = false;
    if (window == nullptr || window->blocked || (pixels.x == 0 && pixels.y == 0 && lines.x == 0 && lines.y == 0))
        return;
    // A wheel that turns in steps scrolls by lines, and a trackpad or a smooth wheel by pixels.
    if (wheel)
        appLinuxScroll(window, lines, PrAppScrollUnit_Line, appLinuxNow());
    else
        appLinuxScroll(window, pixels, PrAppScrollUnit_Pixel, appLinuxNow());
}

void pointerAxisSource(void* data, wl_pointer*, uint32_t source) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    app->scrollLines = source == WL_POINTER_AXIS_SOURCE_WHEEL || source == WL_POINTER_AXIS_SOURCE_WHEEL_TILT;
}

void pointerAxisStop(void*, wl_pointer*, uint32_t, uint32_t) {
}

void pointerAxisDiscrete(void* data, wl_pointer*, uint32_t axis, int32_t discrete) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
        app->scroll.y += float(discrete);
    else
        app->scroll.x += float(discrete);
    app->scrollLines = true;
}

void pointerAxisValue120(void* data, wl_pointer*, uint32_t axis, int32_t value) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
        app->scroll.y += float(value) / 120.0f;
    else
        app->scroll.x += float(value) / 120.0f;
    app->scrollLines = true;
}

void pointerAxisRelativeDirection(void*, wl_pointer*, uint32_t, uint32_t) {
}

constexpr wl_pointer_listener kPointerListener = {
    .enter = pointerEnter,
    .leave = pointerLeave,
    .motion = pointerMotion,
    .button = pointerButton,
    .axis = pointerAxis,
    .frame = pointerFrame,
    .axis_source = pointerAxisSource,
    .axis_stop = pointerAxisStop,
    .axis_discrete = pointerAxisDiscrete,
    .axis_value120 = pointerAxisValue120,
    .axis_relative_direction = pointerAxisRelativeDirection,
};

// ---------------------------------------------------------------------------------------------------------------------
// Touch

// The fingers that a touch screen is taken to track, since the protocol does not say.
constexpr uint8_t kTouchPoints = 10;

void touchDown(void* data, wl_touch*, uint32_t serial, uint32_t, wl_surface* surface, int32_t id, wl_fixed_t x,
        wl_fixed_t y) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    app->inputSerial = serial;
    app->pressSerial = serial;
    app->pressTime = appLinuxNow();
    WaylandWindow* window = waylandWindowOf(app, surface);
    if (window == nullptr || window->blocked)
        return;
    uint64_t serialOfWindow = window->serial;
    waylandClosePopups(app, window);
    if (!appLinuxWindowIsOpen(app, window, serialOfWindow))
        return;
    PrVec2 point = pointOf(x, y);
    bool titleBar = titleBarPress(app, window, point, serial);
    if (appLinuxWindowIsOpen(app, window, serialOfWindow))
        appLinuxFingerDown(window, uint32_t(id), point, titleBar, appLinuxNow());
}

void touchUp(void* data, wl_touch*, uint32_t serial, uint32_t, int32_t id) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    app->inputSerial = serial;
    AppLinuxFinger* finger = appLinuxFingerOf(app, uint32_t(id));
    if (finger == nullptr)
        return;
    WaylandWindow* window = static_cast<WaylandWindow*>(finger->window);
    PrVec2 point = finger->position;
    bool titleBar = finger->titleBar;
    appLinuxFingerUp(app, uint32_t(id), false, appLinuxNow());
    if (titleBar)
        titleBarRelease(window, point);
}

void touchMotion(void* data, wl_touch*, uint32_t, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    appLinuxFingerMove(static_cast<WaylandApp*>(data), uint32_t(id), pointOf(x, y), appLinuxNow());
}

void touchFrame(void*, wl_touch*) {
}

// Cancels the fingers that are down, whose touches the compositor or a touch screen that is gone no longer reports.
void cancelFingers(WaylandApp* app) {
    while (app->fingers.count != 0) {
        AppLinuxFinger finger = app->fingers.last();
        if (finger.titleBar && appLinuxWindowIsOpen(app, finger.window, finger.serial))
            static_cast<WaylandWindow*>(finger.window)->pressedRegion = PrAppTitleBarRegionKind_Client;
        appLinuxFingerUp(app, finger.number, true, appLinuxNow());
    }
}

void touchCancel(void* data, wl_touch*) {
    cancelFingers(static_cast<WaylandApp*>(data));
}

void touchShape(void* data, wl_touch*, int32_t id, wl_fixed_t major, wl_fixed_t minor) {
    AppLinuxFinger* finger = appLinuxFingerOf(static_cast<WaylandApp*>(data), uint32_t(id));
    if (finger != nullptr)
        finger->contactSize = pointOf(minor, major);
}

void touchOrientation(void*, wl_touch*, int32_t, wl_fixed_t) {
}

constexpr wl_touch_listener kTouchListener = {
    .down = touchDown,
    .up = touchUp,
    .motion = touchMotion,
    .frame = touchFrame,
    .cancel = touchCancel,
    .shape = touchShape,
    .orientation = touchOrientation,
};

void relativeMotion(void* data, zwp_relative_pointer_v1*, uint32_t, uint32_t, wl_fixed_t dx, wl_fixed_t dy,
        wl_fixed_t rawDx, wl_fixed_t rawDy) {
    WaylandWindow* window = static_cast<WaylandWindow*>(data);
    if (window->locked == nullptr || window->blocked)
        return;
    bool raw = window->pointerMode == PrAppPointerMode_LockedRaw;
    PrVec2 movement = raw ? pointOf(rawDx, rawDy) : pointOf(dx, dy);
    appLinuxPointer(window, PrAppEventKind_PointerMove, window->pointer, 0, appLinuxNow(), movement);
}

constexpr zwp_relative_pointer_v1_listener kRelativeListener = {.relative_motion = relativeMotion};

// Constrains the pointer to the window, or locks it there, as its mode says, while the window has the keyboard.
void constrain(WaylandWindow* window) {
    WaylandApp* app = appOf(window);
    waylandUnconstrain(window);
    if (!window->active || app->seatPointer == nullptr || app->constraints == nullptr)
        return;
    switch (window->pointerMode) {
        case PrAppPointerMode_Confined:
            window->confined = zwp_pointer_constraints_v1_confine_pointer(app->constraints, window->surface,
                app->seatPointer, nullptr, ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT);
            break;
        case PrAppPointerMode_Locked:
        case PrAppPointerMode_LockedRaw:
            window->locked =
                zwp_pointer_constraints_v1_lock_pointer(app->constraints, window->surface, app->seatPointer,
                    nullptr, ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT);
            if (app->relativePointers != nullptr) {
                window->relative = zwp_relative_pointer_manager_v1_get_relative_pointer(app->relativePointers,
                    app->seatPointer);
                zwp_relative_pointer_v1_add_listener(window->relative, &kRelativeListener, window);
            }
            break;
        default:
            break;
    }
    if (app->pointerWindow == window)
        showCursor(app, window, window->cursor);
}

// ---------------------------------------------------------------------------------------------------------------------
// The keyboard

void keyboardKeymap(void* data, wl_keyboard*, uint32_t format, int32_t fd, uint32_t size) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || app->keyboard.context == nullptr) {
        close(fd);
        return;
    }
    void* text = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (text == MAP_FAILED)
        return;
    xkb_keymap* keymap = xkb_keymap_new_from_buffer(app->keyboard.context, static_cast<const char*>(text),
        strnlen(static_cast<const char*>(text), size), XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(text, size);
    if (keymap == nullptr)
        return;
    bool replaced = app->keyboard.keymap != nullptr;
    appLinuxKeyboardSetKeymap(app->keyboard, keymap, xkb_state_new(keymap));
    app->layout = 0;
    if (replaced)
        appLinuxDeliverKind(app, PrAppEventKind_KeyboardLayoutChanged);
}

void keyboardEnter(void* data, wl_keyboard*, uint32_t serial, wl_surface* surface, wl_array*) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    app->inputSerial = serial;
    // A popup's grab gives it the keyboard, whose input goes to the window that owns the popup.
    WaylandWindow* window = ownerOf(waylandWindowOf(app, surface));
    app->keyboardWindow = window;
    if (app->leaving == window)
        app->leaving = nullptr;
    if (window == nullptr || window->active)
        return;
    window->active = true;
    constrain(window);
    waylandRequestFrame(window);
    waylandLifecycleMayChange(app);
}

// The window stops being active once the events being dispatched are, since the keyboard may only move to a popup that
// the window owns, which an enter in the same events reports.
void keyboardLeave(void* data, wl_keyboard*, uint32_t, wl_surface* surface) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    WaylandWindow* window = ownerOf(waylandWindowOf(app, surface));
    if (app->keyboardWindow == window)
        app->keyboardWindow = nullptr;
    app->repeatCode = 0;
    if (window == nullptr)
        return;
    app->leaving = window;
    app->leavingSerial = window->serial;
}

void keyboardKey(void* data, wl_keyboard*, uint32_t serial, uint32_t, uint32_t code, uint32_t state) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    app->inputSerial = serial;
    if (state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        app->pressSerial = serial;
        app->pressTime = appLinuxNow();
    }
    WaylandWindow* window = app->keyboardWindow;
    bool pressed = state == WL_KEYBOARD_KEY_STATE_PRESSED;
    PrClockTime now = appLinuxNow();
    if (pressed && app->repeatRate > 0 && appLinuxKeyboardRepeats(app->keyboard, code)) {
        app->repeatCode = code;
        app->repeatNext = now + double(app->repeatDelay);
    } else if (!pressed && app->repeatCode == code) {
        app->repeatCode = 0;
    }
    if (window == nullptr || window->blocked)
        return;
    appLinuxKey(window, code, pressed, false, now);
}

void keyboardModifiers(void* data, wl_keyboard*, uint32_t, uint32_t depressed, uint32_t latched, uint32_t locked,
        uint32_t group) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    appLinuxKeyboardUpdateMask(app->keyboard, depressed, latched, locked, group);
    // A switch of the layout changes the keys' labels.
    if (appLinuxKeyboardLayoutChanged(app->keyboard, &app->layout))
        appLinuxDeliverKind(app, PrAppEventKind_KeyboardLayoutChanged);
}

void keyboardRepeatInfo(void* data, wl_keyboard*, int32_t rate, int32_t delay) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    app->repeatRate = rate;
    app->repeatDelay = delay;
}

constexpr wl_keyboard_listener kKeyboardListener = {
    .keymap = keyboardKeymap,
    .enter = keyboardEnter,
    .leave = keyboardLeave,
    .key = keyboardKey,
    .modifiers = keyboardModifiers,
    .repeat_info = keyboardRepeatInfo,
};

} // namespace

void waylandSeatCapabilities(WaylandApp* app, uint32_t capabilities) {
    bool pointer = (capabilities & WL_SEAT_CAPABILITY_POINTER) != 0;
    bool keyboard = (capabilities & WL_SEAT_CAPABILITY_KEYBOARD) != 0;
    if (pointer && app->seatPointer == nullptr) {
        app->seatPointer = wl_seat_get_pointer(app->seat);
        wl_pointer_add_listener(app->seatPointer, &kPointerListener, app);
    } else if (!pointer && app->seatPointer != nullptr) {
        wl_pointer_release(app->seatPointer);
        app->seatPointer = nullptr;
        app->pointerWindow = nullptr;
    }
    bool touch = (capabilities & WL_SEAT_CAPABILITY_TOUCH) != 0;
    if (touch && app->seatTouch == nullptr) {
        app->seatTouch = wl_seat_get_touch(app->seat);
        wl_touch_add_listener(app->seatTouch, &kTouchListener, app);
    } else if (!touch && app->seatTouch != nullptr) {
        wl_touch_release(app->seatTouch);
        app->seatTouch = nullptr;
        cancelFingers(app);
    }
    appLinuxSetPointers(app, PrAppPointers{.touchPoints = touch ? kTouchPoints : uint8_t(0), .mouse = pointer});
    if (keyboard && app->seatKeyboard == nullptr) {
        app->seatKeyboard = wl_seat_get_keyboard(app->seat);
        wl_keyboard_add_listener(app->seatKeyboard, &kKeyboardListener, app);
    } else if (!keyboard && app->seatKeyboard != nullptr) {
        wl_keyboard_release(app->seatKeyboard);
        app->seatKeyboard = nullptr;
        app->keyboardWindow = nullptr;
        app->repeatCode = 0;
    }
}

void waylandInputReset(WaylandApp* app) {
    if (app->seatPointer != nullptr)
        wl_pointer_release(app->seatPointer);
    app->seatPointer = nullptr;
    if (app->seatTouch != nullptr)
        wl_touch_release(app->seatTouch);
    app->seatTouch = nullptr;
    if (app->seatKeyboard != nullptr)
        wl_keyboard_release(app->seatKeyboard);
    app->seatKeyboard = nullptr;
    if (app->cursorSurface != nullptr)
        wl_surface_destroy(app->cursorSurface);
    app->cursorSurface = nullptr;
    if (app->cursorTheme != nullptr)
        wl_cursor_theme_destroy(app->cursorTheme);
    app->cursorTheme = nullptr;
}

void waylandRepeatKeys(WaylandApp* app) {
    if (app->repeatCode == 0 || app->repeatRate <= 0)
        return;
    PrClockTime now = appLinuxNow();
    double interval = 1000.0 / double(app->repeatRate);
    // A loop that fell behind repeats once, and does not catch up.
    if (now < app->repeatNext)
        return;
    app->repeatNext = now + interval;
    WaylandWindow* window = app->keyboardWindow;
    if (window != nullptr && !window->blocked)
        appLinuxKey(window, app->repeatCode, true, true, now);
}

PrClockTime waylandRepeatDeadline(const WaylandApp* app) {
    return app->repeatCode != 0 && app->repeatRate > 0 ? app->repeatNext : prClockTimeNone();
}

void waylandApplyCursor(AppLinuxWindow* base, PrAppCursor cursor) {
    WaylandWindow* window = static_cast<WaylandWindow*>(base);
    WaylandApp* app = appOf(window);
    if (app->pointerWindow == window)
        showCursor(app, window, cursor);
}

void waylandSetPointerMode(PrAppWindow* base, PrAppPointerMode mode) {
    WaylandWindow* window = static_cast<WaylandWindow*>(base);
    if (window->pointerMode == mode)
        return;
    window->pointerMode = mode;
    constrain(window);
    waylandRequestFrame(window);
}

PrAppPointerMode waylandPointerMode(const PrAppWindow* base) {
    return static_cast<const WaylandWindow*>(base)->pointerMode;
}

void waylandUnconstrain(WaylandWindow* window) {
    if (window->relative != nullptr)
        zwp_relative_pointer_v1_destroy(window->relative);
    window->relative = nullptr;
    if (window->locked != nullptr)
        zwp_locked_pointer_v1_destroy(window->locked);
    window->locked = nullptr;
    if (window->confined != nullptr)
        zwp_confined_pointer_v1_destroy(window->confined);
    window->confined = nullptr;
}

void waylandInputSettle(WaylandApp* app) {
    WaylandWindow* window = app->leaving;
    app->leaving = nullptr;
    if (window == nullptr || window == app->keyboardWindow || !appLinuxWindowIsOpen(app, window, app->leavingSerial))
        return;
    deactivate(app, window);
}

void waylandInputForget(WaylandApp* app, WaylandWindow* window) {
    if (app->leaving == window)
        app->leaving = nullptr;
    if (app->pointerWindow == window)
        app->pointerWindow = nullptr;
    if (app->keyboardWindow == window) {
        app->keyboardWindow = nullptr;
        app->repeatCode = 0;
    }
}

} // namespace pr_impl
