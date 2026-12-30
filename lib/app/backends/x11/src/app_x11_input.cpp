// The X11 backend's input: the keyboard through XKB, global hotkeys, the pointer's buttons, motion and crossings, the
// keyboard's focus, the cursors, the pointer's modes, and a custom title bar's regions.

#include "app/backends/x11/src/app_x11_input.h"

#include "pr/string_ops.h"

#include "app/backends/x11/src/app_x11_data.h"
#include "app/backends/x11/src/app_x11_display.h"
#include "app/backends/x11/src/app_x11_window.h"

#include <stdlib.h>

namespace pr_impl {

namespace {

// X11's keycodes are evdev's plus 8.
constexpr uint32_t kKeycodeOffset = 8;

// The modifiers of an event's state, whose other bits are the pointer's buttons and the layout.
constexpr uint16_t kModifierBits = 0xFF;

// _NET_WM_MOVERESIZE's direction that moves the window, and its source of an application.
constexpr uint32_t kMoveResizeMove = 8;
constexpr uint32_t kSourceApplication = 1;

X11App* appOf(const X11Window* window) {
    return static_cast<X11App*>(window->app);
}

PrVec2 logicalOf(const X11App* app, int32_t x, int32_t y) {
    return PrVec2{float(x) / app->scale, float(y) / app->scale};
}

// The events that XKB sends, which share their first fields.
union XkbEvent {
    struct {
        uint8_t response_type;
        uint8_t xkbType;
        uint16_t sequence;
        xcb_timestamp_t time;
        uint8_t deviceID;
    } any;
    xcb_xkb_new_keyboard_notify_event_t newKeyboard;
    xcb_xkb_map_notify_event_t map;
    xcb_xkb_state_notify_event_t state;
};

void loadKeymap(X11App* app) {
    AppLinuxKeyboard& keyboard = app->keyboard;
    if (keyboard.context == nullptr)
        return;
    xkb_keymap* keymap = xkb_x11_keymap_new_from_device(keyboard.context, app->connection, app->keyboardDevice,
        XKB_KEYMAP_COMPILE_NO_FLAGS);
    xkb_state* state = keymap != nullptr ? xkb_x11_state_new_from_device(keymap, app->connection, app->keyboardDevice) : nullptr;
    if (keymap != nullptr && state == nullptr) {
        xkb_keymap_unref(keymap);
        keymap = nullptr;
    }
    appLinuxKeyboardSetKeymap(keyboard, keymap, state);
}

// Returns the modifiers that the lock keys set: Caps Lock's, which the protocol fixes, and Num Lock's and Scroll
// Lock's, which the keymap chooses, if it gives them any.
uint16_t lockModifiersOf(X11App* app) {
    uint16_t locks = XCB_MOD_MASK_LOCK;
    xkb_keymap* keymap = app->keyboard.keymap;
    xcb_get_modifier_mapping_reply_t* reply = xcb_get_modifier_mapping_reply(app->connection,
        xcb_get_modifier_mapping(app->connection), nullptr);
    if (reply == nullptr || keymap == nullptr) {
        free(reply);
        return locks;
    }
    // The keys of each of the eight modifiers, in the order of their bits.
    const xcb_keycode_t* keys = xcb_get_modifier_mapping_keycodes(reply);
    uint32_t perModifier = reply->keycodes_per_modifier;
    for (uint32_t i = 0; i < 8 * perModifier; ++i) {
        const xkb_keysym_t* symbols = nullptr;
        if (keys[i] == 0 || xkb_keymap_key_get_syms_by_level(keymap, keys[i], 0, 0, &symbols) != 1)
            continue;
        if (symbols[0] == XKB_KEY_Num_Lock || symbols[0] == XKB_KEY_Scroll_Lock)
            locks |= uint16_t(1u << (i / perModifier));
    }
    free(reply);
    return locks;
}

void ungrabHotkey(X11App* app, const X11Hotkey& hotkey) {
    // Each subset of the lock keys' modifiers, from all of them down to none.
    for (uint32_t locks = app->lockModifiers;; locks = (locks - 1) & app->lockModifiers) {
        xcb_ungrab_key(app->connection, hotkey.key, app->screen->root, uint16_t(hotkey.modifiers | locks));
        if (locks == 0)
            break;
    }
}

// Grabs the hotkey's key under each combination of the lock keys, since a grab takes the exact modifiers. Returns
// NotAllowed, with nothing grabbed, if another application holds one of them.
PrStatus grabHotkey(X11App* app, const X11Hotkey& hotkey) {
    xcb_void_cookie_t grabs[kModifierBits + 1];
    uint32_t count = 0;
    for (uint32_t locks = app->lockModifiers;; locks = (locks - 1) & app->lockModifiers) {
        // The application's own windows still get their keys while the hotkey's key is down, so that they see the
        // modifiers' release.
        grabs[count++] = xcb_grab_key_checked(app->connection, 1, app->screen->root, uint16_t(hotkey.modifiers | locks),
            hotkey.key, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
        if (locks == 0)
            break;
    }
    PrStatus status = PrStatus_Ok;
    for (uint32_t i = 0; i < count; ++i) {
        xcb_generic_error_t* error = xcb_request_check(app->connection, grabs[i]);
        if (error != nullptr && status == PrStatus_Ok)
            status = error->error_code == XCB_ACCESS ? PrStatus_NotAllowed : PrStatus_NotSupported;
        free(error);
    }
    if (status != PrStatus_Ok)
        ungrabHotkey(app, hotkey);
    return status;
}

// Grabs the hotkeys again if the keymap moved the lock keys to other modifiers.
void hotkeysKeymapChanged(X11App* app) {
    if (app->hotkeys.count == 0)
        return;
    uint16_t locks = lockModifiersOf(app);
    if (locks == app->lockModifiers)
        return;
    for (uint32_t i = 0; i < app->hotkeys.count; ++i)
        ungrabHotkey(app, app->hotkeys.data[i]);
    app->lockModifiers = locks;
    for (uint32_t i = 0; i < app->hotkeys.count; ++i)
        grabHotkey(app, app->hotkeys.data[i]);
}

// Handles a key's event if it is a hotkey's, and returns whether it is.
bool hotkeyEvent(X11App* app, const xcb_key_press_event_t* event, bool pressed) {
    uint16_t modifiers = uint16_t(event->state & kModifierBits & ~app->lockModifiers);
    for (uint32_t i = 0; i < app->hotkeys.count; ++i) {
        X11Hotkey& hotkey = app->hotkeys.data[i];
        if (hotkey.key != event->detail)
            continue;
        // The modifiers may go before the key does.
        if (hotkey.held) {
            hotkey.held = pressed;
            return true;
        }
        if (!pressed || hotkey.modifiers != modifiers)
            continue;
        hotkey.held = true;
        PrAppEvent hotkeyPressed{};
        hotkeyPressed.kind = PrAppEventKind_Hotkey;
        hotkeyPressed.time = appLinuxNow();
        hotkeyPressed.modifiers = appLinuxKeyboardModifiers(app->keyboard);
        hotkeyPressed.tag = hotkey.tag;
        appLinuxDeliver(app, nullptr, hotkeyPressed);
        return true;
    }
    return false;
}

void selectXkbEvents(X11App* app) {
    constexpr uint16_t kEvents = XCB_XKB_EVENT_TYPE_NEW_KEYBOARD_NOTIFY | XCB_XKB_EVENT_TYPE_MAP_NOTIFY |
        XCB_XKB_EVENT_TYPE_STATE_NOTIFY;
    constexpr uint16_t kKeyboardDetails = XCB_XKB_NKN_DETAIL_KEYCODES;
    constexpr uint16_t kMapParts = XCB_XKB_MAP_PART_KEY_TYPES | XCB_XKB_MAP_PART_KEY_SYMS |
        XCB_XKB_MAP_PART_MODIFIER_MAP | XCB_XKB_MAP_PART_EXPLICIT_COMPONENTS | XCB_XKB_MAP_PART_KEY_ACTIONS |
        XCB_XKB_MAP_PART_VIRTUAL_MODS | XCB_XKB_MAP_PART_VIRTUAL_MOD_MAP;
    constexpr uint16_t kStateDetails = XCB_XKB_STATE_PART_MODIFIER_BASE | XCB_XKB_STATE_PART_MODIFIER_LATCH |
        XCB_XKB_STATE_PART_MODIFIER_LOCK | XCB_XKB_STATE_PART_GROUP_BASE | XCB_XKB_STATE_PART_GROUP_LATCH |
        XCB_XKB_STATE_PART_GROUP_LOCK;
    xcb_xkb_select_events_details_t details{};
    details.affectNewKeyboard = kKeyboardDetails;
    details.newKeyboardDetails = kKeyboardDetails;
    details.affectState = kStateDetails;
    details.stateDetails = kStateDetails;
    xcb_xkb_select_events_aux(app->connection, xcb_xkb_device_spec_t(app->keyboardDevice), kEvents, 0, 0, kMapParts,
        kMapParts, &details);
    // A held key repeats its presses without releases between them, so that a repeat is told from a new press.
    xcb_discard_reply(app->connection, xcb_xkb_per_client_flags(app->connection,
        xcb_xkb_device_spec_t(XCB_XKB_ID_USE_CORE_KBD), XCB_XKB_PER_CLIENT_FLAG_DETECTABLE_AUTO_REPEAT,
        XCB_XKB_PER_CLIENT_FLAG_DETECTABLE_AUTO_REPEAT, 0, 0, 0).sequence);
}

// Delivers CloseRequested to the popups that show, but for `except` and the popups that it belongs to, as a press
// elsewhere in the application closes them.
void closePopups(X11App* app, X11Window* PR_NULLABLE except) {
    RawArray<X11Window*> popups;
    RawArray<uint64_t> serials;
    for (uint32_t i = 0; i < app->windows.count; ++i) {
        X11Window* window = static_cast<X11Window*>(app->windows.data[i]);
        if (window->role != PrAppWindowRole_Popup || !window->shown)
            continue;
        bool kept = false;
        for (X11Window* at = except; at != nullptr && !kept; at = at->parent)
            kept = at == window;
        if (!kept) {
            popups.push(window);
            serials.push(window->serial);
        }
    }
    for (uint32_t i = 0; i < popups.count; ++i) {
        if (!appLinuxWindowIsOpen(app, popups.data[i], serials.data[i]))
            continue;
        PrAppEvent event{};
        event.kind = PrAppEventKind_CloseRequested;
        event.time = appLinuxNow();
        appLinuxDeliver(popups.data[i], event);
    }
    popups.reset();
    serials.reset();
}

xcb_cursor_t invisibleCursor(X11App* app) {
    if (app->invisibleCursor != XCB_NONE)
        return app->invisibleCursor;
    xcb_pixmap_t pixmap = xcb_generate_id(app->connection);
    xcb_create_pixmap(app->connection, 1, pixmap, app->screen->root, 1, 1);
    app->invisibleCursor = xcb_generate_id(app->connection);
    xcb_create_cursor(app->connection, app->invisibleCursor, pixmap, pixmap, 0, 0, 0, 0, 0, 0, 0, 0);
    xcb_free_pixmap(app->connection, pixmap);
    return app->invisibleCursor;
}

xcb_cursor_t cursorOf(X11App* app, PrAppCursor shape) {
    if (shape == PrAppCursor_None)
        return invisibleCursor(app);
    if (shape >= PrAppCursor_Count || app->cursors == nullptr)
        return XCB_NONE;
    if (app->cursorShapes[shape] == XCB_NONE) {
        xcb_cursor_t cursor = xcb_cursor_load_cursor(app->cursors, appLinuxCursorName(shape));
        const char* fallback = appLinuxCursorFallback(shape);
        if (cursor == XCB_NONE && fallback != nullptr)
            cursor = xcb_cursor_load_cursor(app->cursors, fallback);
        app->cursorShapes[shape] = cursor;
    }
    return app->cursorShapes[shape];
}

// Grabs the pointer to the window, confined to it, and hides the cursor while the pointer is locked.
void grab(X11Window* window) {
    X11App* app = appOf(window);
    bool locked = window->pointerMode == PrAppPointerMode_Locked || window->pointerMode == PrAppPointerMode_LockedRaw;
    xcb_cursor_t cursor = locked ? invisibleCursor(app) : XCB_NONE;
    xcb_grab_pointer_reply_t* reply = xcb_grab_pointer_reply(app->connection,
        xcb_grab_pointer(app->connection, 1, window->window,
            XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE | XCB_EVENT_MASK_POINTER_MOTION |
                XCB_EVENT_MASK_ENTER_WINDOW | XCB_EVENT_MASK_LEAVE_WINDOW,
            XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC, window->window, cursor, XCB_CURRENT_TIME), nullptr);
    window->grabbed = reply != nullptr && reply->status == XCB_GRAB_STATUS_SUCCESS;
    free(reply);
    if (window->grabbed && locked) {
        window->lockCenter = PrVec2{float(window->width / 2), float(window->height / 2)};
        xcb_warp_pointer(app->connection, XCB_NONE, window->window, 0, 0, 0, 0, int16_t(window->lockCenter.x),
            int16_t(window->lockCenter.y));
    }
}

// Applies the window's pointer mode while it has the keyboard.
void applyPointerMode(X11Window* window) {
    x11Ungrab(window);
    if (window->active && window->pointerMode != PrAppPointerMode_Free && window->mapped)
        grab(window);
}

// Handles a press of the primary button in a custom title bar's region, and returns true if the region takes it: a drag
// moves the window, and a double click of it maximizes or restores the window, and a button acts on its release.
// `touch` is the finger that pressed, or null for the pointer.
bool titleBarPress(X11Window* window, PrVec2 point, PrVec2 root, uint8_t button,
        const xcb_input_touch_begin_event_t* PR_NULLABLE touch) {
    X11App* app = appOf(window);
    if (window->decoration != PrAppWindowDecoration_Custom || window->fullscreen)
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
    if (second) {
        x11SetState(window, window->maximized ? PrAppWindowState_Normal : PrAppWindowState_Maximized);
        return true;
    }
    // The window manager moves the window by the pointer, once the press's implicit grab ends. A finger moves the
    // pointer once this window refuses its touch.
    if (touch != nullptr)
        xcb_input_xi_allow_events(app->connection, XCB_CURRENT_TIME, touch->deviceid, XCB_INPUT_EVENT_MODE_REJECT_TOUCH,
            touch->detail, touch->event);
    else
        xcb_ungrab_pointer(app->connection, XCB_CURRENT_TIME);
    x11SendRootMessage(app, window->window, app->atoms[X11Atom_NetWmMoveResize], uint32_t(root.x),
        uint32_t(root.y), kMoveResizeMove, button, kSourceApplication);
    xcb_flush(app->connection);
    return true;
}

// Acts on the release of a custom title bar's button over the region that was pressed.
bool titleBarRelease(X11Window* window, PrVec2 point) {
    PrAppTitleBarRegionKind pressed = window->pressedRegion;
    if (pressed == PrAppTitleBarRegionKind_Client)
        return false;
    window->pressedRegion = PrAppTitleBarRegionKind_Client;
    if (appTitleBarRegionAt(window->titleBar, point) != pressed)
        return true;
    switch (pressed) {
        case PrAppTitleBarRegionKind_Minimize:
            x11SetState(window, PrAppWindowState_Minimized);
            break;
        case PrAppTitleBarRegionKind_Maximize:
            x11SetState(window, window->maximized ? PrAppWindowState_Normal : PrAppWindowState_Maximized);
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

// Brings the modal dialog that blocks `window` forward, as a press on the window does.
void showBlockingDialog(X11App* app, X11Window* window) {
    for (uint32_t i = 0; i < app->windows.count; ++i) {
        X11Window* dialog = static_cast<X11Window*>(app->windows.data[i]);
        if (dialog->modal && dialog->shown && dialog->parent == window) {
            prAppWindowFocus(dialog);
            break;
        }
    }
}

// The fingers that a touch screen is taken to track where it does not say.
constexpr uint8_t kTouchPoints = 10;

double valueOf(xcb_input_fp3232_t value) {
    return double(value.integral) + double(value.frac) / 4294967296.0;
}

// Reads the scroll axes of the master pointers, whose values are unknown until a motion reports them.
void readScrollAxes(X11App* app) {
    app->scrollAxes.clear();
    xcb_input_xi_query_device_reply_t* reply = xcb_input_xi_query_device_reply(app->connection,
        xcb_input_xi_query_device(app->connection, XCB_INPUT_DEVICE_ALL_MASTER), nullptr);
    if (reply == nullptr)
        return;
    xcb_input_xi_device_info_iterator_t devices = xcb_input_xi_query_device_infos_iterator(reply);
    for (; devices.rem != 0; xcb_input_xi_device_info_next(&devices)) {
        const xcb_input_xi_device_info_t* device = devices.data;
        if (device->type != XCB_INPUT_DEVICE_TYPE_MASTER_POINTER)
            continue;
        xcb_input_device_class_iterator_t classes = xcb_input_xi_device_info_classes_iterator(device);
        for (; classes.rem != 0; xcb_input_device_class_next(&classes)) {
            if (classes.data->type != XCB_INPUT_DEVICE_CLASS_TYPE_SCROLL)
                continue;
            const xcb_input_scroll_class_t* scroll = reinterpret_cast<const xcb_input_scroll_class_t*>(classes.data);
            double increment = valueOf(scroll->increment);
            if (increment == 0)
                continue;
            app->scrollAxes.push(X11ScrollAxis{
                .device = device->deviceid,
                .number = scroll->number,
                .horizontal = scroll->scroll_type == XCB_INPUT_SCROLL_TYPE_HORIZONTAL,
                .increment = increment,
            });
        }
    }
    free(reply);
}

// Reads the pointers that the device has from its slave devices, whose classes say what each reports: a direct touch
// class is a touch screen's, and a touchpad's is dependent. The server's own test device is no mouse.
void readPointers(X11App* app) {
    xcb_input_xi_query_device_reply_t* reply = xcb_input_xi_query_device_reply(app->connection,
        xcb_input_xi_query_device(app->connection, XCB_INPUT_DEVICE_ALL), nullptr);
    if (reply == nullptr)
        return;
    PrAppPointers pointers{};
    xcb_input_xi_device_info_iterator_t devices = xcb_input_xi_query_device_infos_iterator(reply);
    for (; devices.rem != 0; xcb_input_xi_device_info_next(&devices)) {
        const xcb_input_xi_device_info_t* device = devices.data;
        if (device->type != XCB_INPUT_DEVICE_TYPE_SLAVE_POINTER)
            continue;
        uint8_t direct = 0;
        xcb_input_device_class_iterator_t classes = xcb_input_xi_device_info_classes_iterator(device);
        for (; classes.rem != 0; xcb_input_device_class_next(&classes)) {
            const xcb_input_touch_class_t* touch = reinterpret_cast<const xcb_input_touch_class_t*>(classes.data);
            // No limit is a zero.
            if (classes.data->type == XCB_INPUT_DEVICE_CLASS_TYPE_TOUCH && touch->mode == XCB_INPUT_TOUCH_MODE_DIRECT)
                direct = touch->num_touches != 0 ? touch->num_touches : kTouchPoints;
        }
        if (direct > pointers.touchPoints)
            pointers.touchPoints = direct;
        PrStringView name{
            xcb_input_xi_device_info_name(device),
            uint32_t(xcb_input_xi_device_info_name_length(device)),
        };
        if (direct == 0 && !prStringEndsWith(name, "XTEST pointer"))
            pointers.mouse = true;
    }
    free(reply);
    appLinuxSetPointers(app, pointers);
}

// Handles a finger's event. The server gives the program the fingers of a window that selects them, and presses no
// button for them there.
void touchEvent(X11App* app, const xcb_input_touch_begin_event_t* event) {
    PrClockTime now = appLinuxNow();
    PrVec2 point{
        float(double(event->event_x) / 65536) / app->scale,
        float(double(event->event_y) / 65536) / app->scale,
    };
    if (event->event_type == XCB_INPUT_TOUCH_UPDATE) {
        appLinuxFingerMove(app, event->detail, point, now);
        return;
    }
    if (event->event_type == XCB_INPUT_TOUCH_END) {
        AppLinuxFinger* finger = appLinuxFingerOf(app, event->detail);
        if (finger == nullptr)
            return;
        X11Window* window = static_cast<X11Window*>(finger->window);
        bool titleBar = finger->titleBar;
        if (!titleBar)
            finger->position = point;
        appLinuxFingerUp(app, event->detail, false, now);
        if (titleBar)
            titleBarRelease(window, point);
        return;
    }
    X11Window* window = x11WindowOf(app, event->event);
    if (window == nullptr)
        return;
    if (window->blocked) {
        showBlockingDialog(app, window);
        return;
    }
    uint64_t serial = window->serial;
    closePopups(app, window);
    if (!appLinuxWindowIsOpen(app, window, serial))
        return;
    PrVec2 root{float(event->root_x >> 16), float(event->root_y >> 16)};
    bool titleBar = titleBarPress(window, point, root, 1, event);
    if (appLinuxWindowIsOpen(app, window, serial))
        appLinuxFingerDown(window, event->detail, point, titleBar, now);
}

// The core event of an XInput2 button or motion event, which the core events' handling takes.
xcb_button_press_event_t coreOf(const xcb_input_button_press_event_t* event, uint8_t type) {
    xcb_button_press_event_t core{};
    core.response_type = type;
    core.detail = uint8_t(event->detail);
    core.root = event->root;
    core.event = event->event;
    core.root_x = int16_t(event->root_x >> 16);
    core.root_y = int16_t(event->root_y >> 16);
    core.event_x = int16_t(event->event_x >> 16);
    core.event_y = int16_t(event->event_y >> 16);
    core.same_screen = 1;
    return core;
}

// Delivers the steps of the scroll axes that a motion reports, in lines, which are fractions of a step for a smooth
// device such as a touchpad.
void scrollOf(X11App* app, const xcb_input_button_press_event_t* event) {
    const uint32_t* mask = xcb_input_button_press_valuator_mask(event);
    const xcb_input_fp3232_t* values = xcb_input_button_press_axisvalues(event);
    int valueCount = xcb_input_button_press_axisvalues_length(event);
    PrVec2 delta{0, 0};
    int at = 0;
    for (uint32_t bit = 0; bit < uint32_t(event->valuators_len) * 32 && at < valueCount; ++bit) {
        if ((mask[bit / 32] & (1u << (bit % 32))) == 0)
            continue;
        double value = valueOf(values[at++]);
        for (uint32_t i = 0; i < app->scrollAxes.count; ++i) {
            X11ScrollAxis& axis = app->scrollAxes.data[i];
            if (axis.device != event->deviceid || axis.number != bit)
                continue;
            if (axis.known) {
                float step = float((value - axis.last) / axis.increment);
                if (axis.horizontal)
                    delta.x += step;
                else
                    delta.y += step;
            }
            axis.last = value;
            axis.known = true;
        }
    }
    X11Window* window = x11WindowOf(app, event->event);
    if (window == nullptr || window->blocked || (delta.x == 0 && delta.y == 0))
        return;
    appLinuxScroll(window, delta, PrAppScrollUnit_Line, appLinuxNow());
}

} // namespace

void x11PointerStart(X11App* app) {
    xcb_prefetch_extension_data(app->connection, &xcb_input_id);
    const xcb_query_extension_reply_t* extension = xcb_get_extension_data(app->connection, &xcb_input_id);
    if (extension == nullptr || !extension->present)
        return;
    xcb_input_xi_query_version_reply_t* version = xcb_input_xi_query_version_reply(app->connection,
        xcb_input_xi_query_version(app->connection, 2, 2), nullptr);
    // Smooth scrolling came with XInput 2.1, and touch with 2.2.
    app->xinput = version != nullptr &&
        (version->major_version > 2 || (version->major_version == 2 && version->minor_version >= 2));
    free(version);
    if (!app->xinput)
        return;
    app->xinputOpcode = extension->major_opcode;
    readScrollAxes(app);
    // The root reports the devices that come and go.
    struct {
        xcb_input_event_mask_t head;
        uint32_t mask;
    } selection{
        .head = {.deviceid = XCB_INPUT_DEVICE_ALL, .mask_len = 1}, .mask = XCB_INPUT_XI_EVENT_MASK_HIERARCHY,
    };
    xcb_input_xi_select_events(app->connection, app->screen->root, 1, &selection.head);
    readPointers(app);
}

void x11SelectPointer(X11App* app, xcb_window_t window) {
    if (!app->xinput)
        return;
    struct {
        xcb_input_event_mask_t head;
        uint32_t mask;
    } selection{
        .head = {.deviceid = XCB_INPUT_DEVICE_ALL_MASTER, .mask_len = 1},
            .mask = XCB_INPUT_XI_EVENT_MASK_BUTTON_PRESS | XCB_INPUT_XI_EVENT_MASK_BUTTON_RELEASE |
            XCB_INPUT_XI_EVENT_MASK_MOTION | XCB_INPUT_XI_EVENT_MASK_DEVICE_CHANGED |
            XCB_INPUT_XI_EVENT_MASK_TOUCH_BEGIN | XCB_INPUT_XI_EVENT_MASK_TOUCH_UPDATE |
            XCB_INPUT_XI_EVENT_MASK_TOUCH_END,
    };
    xcb_input_xi_select_events(app->connection, window, 1, &selection.head);
}

void x11InputEvent(X11App* app, const xcb_ge_generic_event_t* event) {
    const xcb_input_button_press_event_t* pointer = reinterpret_cast<const xcb_input_button_press_event_t*>(event);
    switch (event->event_type) {
        case XCB_INPUT_BUTTON_PRESS:
        case XCB_INPUT_BUTTON_RELEASE: {
            // The server emulates a wheel's steps for a smooth scroll, which the motion's scroll axes report instead.
            bool emulated = (pointer->flags & XCB_INPUT_POINTER_EVENT_FLAGS_POINTER_EMULATED) != 0;
            if (emulated && pointer->detail >= 4 && pointer->detail <= 7)
                return;
            bool pressed = event->event_type == XCB_INPUT_BUTTON_PRESS;
            xcb_button_press_event_t core = coreOf(pointer, pressed ? XCB_BUTTON_PRESS : XCB_BUTTON_RELEASE);
            x11ButtonEvent(app, &core, pressed);
            break;
        }
        case XCB_INPUT_MOTION: {
            scrollOf(app, pointer);
            xcb_button_press_event_t core = coreOf(pointer, XCB_MOTION_NOTIFY);
            x11MotionEvent(app, reinterpret_cast<const xcb_motion_notify_event_t*>(&core));
            break;
        }
        case XCB_INPUT_TOUCH_BEGIN:
        case XCB_INPUT_TOUCH_UPDATE:
        case XCB_INPUT_TOUCH_END:
            touchEvent(app, reinterpret_cast<const xcb_input_touch_begin_event_t*>(event));
            break;
        case XCB_INPUT_HIERARCHY:
            readPointers(app);
            break;
        case XCB_INPUT_DEVICE_CHANGED:
            readScrollAxes(app);
            break;
        default:
            break;
    }
}

void x11KeyboardStart(X11App* app) {
    uint16_t major = 0;
    uint16_t minor = 0;
    uint8_t firstEvent = 0;
    uint8_t firstError = 0;
    if (!xkb_x11_setup_xkb_extension(app->connection, XKB_X11_MIN_MAJOR_XKB_VERSION, XKB_X11_MIN_MINOR_XKB_VERSION,
            XKB_X11_SETUP_XKB_EXTENSION_NO_FLAGS, &major, &minor, &firstEvent, &firstError))
        return;
    app->xkbEvent = firstEvent;
    app->keyboardDevice = xkb_x11_get_core_keyboard_device_id(app->connection);
    if (app->keyboardDevice < 0)
        return;
    loadKeymap(app);
    selectXkbEvents(app);
}

void x11XkbEvent(X11App* app, const xcb_generic_event_t* event) {
    const XkbEvent* xkb = reinterpret_cast<const XkbEvent*>(event);
    if (xkb->any.deviceID != app->keyboardDevice)
        return;
    switch (xkb->any.xkbType) {
        case XCB_XKB_NEW_KEYBOARD_NOTIFY:
            if ((xkb->newKeyboard.changed & XCB_XKB_NKN_DETAIL_KEYCODES) == 0)
                return;
            loadKeymap(app);
            hotkeysKeymapChanged(app);
            appLinuxDeliverKind(app, PrAppEventKind_KeyboardLayoutChanged);
            break;
        case XCB_XKB_MAP_NOTIFY:
            loadKeymap(app);
            hotkeysKeymapChanged(app);
            appLinuxDeliverKind(app, PrAppEventKind_KeyboardLayoutChanged);
            break;
        case XCB_XKB_STATE_NOTIFY: {
            const xcb_xkb_state_notify_event_t& state = xkb->state;
            uint32_t layout = 0;
            if (app->keyboard.state != nullptr)
                layout = xkb_state_serialize_layout(app->keyboard.state, XKB_STATE_LAYOUT_EFFECTIVE);
            appLinuxKeyboardUpdateMask(app->keyboard, state.baseMods, state.latchedMods, state.lockedMods,
                uint32_t(state.lockedGroup));
            // A switch of the layout changes the keys' labels.
            if (appLinuxKeyboardLayoutChanged(app->keyboard, &layout))
                appLinuxDeliverKind(app, PrAppEventKind_KeyboardLayoutChanged);
            break;
        }
        default:
            break;
    }
}

void x11KeyEvent(X11App* app, const xcb_key_press_event_t* event, bool pressed) {
    if (hotkeyEvent(app, event, pressed))
        return;
    X11Window* window = x11WindowOf(app, event->event);
    if (window == nullptr || window->blocked || event->detail < kKeycodeOffset)
        return;
    uint32_t code = event->detail - kKeycodeOffset;
    bool repeat = false;
    if (pressed) {
        for (uint32_t i = 0; i < window->keysDown.count; ++i)
            repeat |= window->keysDown.data[i] == code;
    }
    appLinuxKey(window, code, pressed, repeat, appLinuxNow());
}

void x11ButtonEvent(X11App* app, const xcb_button_press_event_t* event, bool pressed) {
    X11Window* window = x11WindowOf(app, event->event);
    if (window == nullptr)
        return;
    if (window->blocked) {
        if (pressed)
            showBlockingDialog(app, window);
        return;
    }
    PrClockTime now = appLinuxNow();
    PrVec2 point = logicalOf(app, event->event_x, event->event_y);
    uint64_t serial = window->serial;
    if (pressed)
        closePopups(app, window);
    if (!appLinuxWindowIsOpen(app, window, serial))
        return;
    // Buttons 4 to 7 are the wheel's steps, up, down, left and right, which press and release at once.
    if (event->detail >= 4 && event->detail <= 7) {
        if (!pressed)
            return;
        PrVec2 delta{0, 0};
        if (event->detail == 4)
            delta.y = -1;
        else if (event->detail == 5)
            delta.y = 1;
        else if (event->detail == 6)
            delta.x = -1;
        else
            delta.x = 1;
        window->pointer = point;
        appLinuxScroll(window, delta, PrAppScrollUnit_Line, now);
        return;
    }
    uint8_t button = 0;
    switch (event->detail) {
        case 1: button = 0; break;
        case 2: button = 2; break;
        case 3: button = 1; break;
        case 8: button = 3; break;
        case 9: button = 4; break;
        default: return;
    }
    if (button == 0 && pressed &&
            titleBarPress(window, point, PrVec2{float(event->root_x), float(event->root_y)}, event->detail, nullptr))
        return;
    if (button == 0 && !pressed && titleBarRelease(window, point))
        return;
    appLinuxPointer(window, pressed ? PrAppEventKind_PointerDown : PrAppEventKind_PointerUp, point, button, now);
}

void x11MotionEvent(X11App* app, const xcb_motion_notify_event_t* event) {
    X11Window* window = x11WindowOf(app, event->event);
    if (window == nullptr || window->blocked)
        return;
    PrVec2 point = logicalOf(app, event->event_x, event->event_y);
    bool locked = window->grabbed &&
        (window->pointerMode == PrAppPointerMode_Locked || window->pointerMode == PrAppPointerMode_LockedRaw);
    if (locked) {
        // The pointer returns to the window's center after each move, and the move that the return makes is none.
        PrVec2 center = window->lockCenter;
        PrVec2 moved{float(event->event_x) - center.x, float(event->event_y) - center.y};
        if (moved.x == 0 && moved.y == 0)
            return;
        xcb_warp_pointer(app->connection, XCB_NONE, window->window, 0, 0, 0, 0, int16_t(center.x), int16_t(center.y));
        appLinuxPointer(window, PrAppEventKind_PointerMove, window->pointer, 0, appLinuxNow(),
            PrVec2{moved.x / app->scale, moved.y / app->scale});
        return;
    }
    PrVec2 movement = window->pointerInside ? point - window->pointer : PrVec2{0, 0};
    appLinuxPointer(window, PrAppEventKind_PointerMove, point, 0, appLinuxNow(), movement);
}

void x11CrossingEvent(X11App* app, const xcb_enter_notify_event_t* event, bool entered) {
    X11Window* window = x11WindowOf(app, event->event);
    // The crossings that a grab makes leave the pointer where it is.
    if (window == nullptr || event->mode != XCB_NOTIFY_MODE_NORMAL || event->detail == XCB_NOTIFY_DETAIL_INFERIOR)
        return;
    PrClockTime now = appLinuxNow();
    for (uint32_t i = 0; i < app->scrollAxes.count; ++i)
        app->scrollAxes.data[i].known = false;
    if (entered && !window->blocked)
        appLinuxPointerEnter(window, logicalOf(app, event->event_x, event->event_y), now);
    else if (!entered)
        appLinuxPointerLeave(window, now);
}

void x11FocusEvent(X11App* app, const xcb_focus_in_event_t* event, bool focused) {
    X11Window* window = x11WindowOf(app, event->event);
    if (window == nullptr || event->detail == XCB_NOTIFY_DETAIL_POINTER || event->mode == XCB_NOTIFY_MODE_GRAB ||
            event->mode == XCB_NOTIFY_MODE_UNGRAB)
        return;
    if (window->active == focused)
        return;
    window->active = focused;
    PrClockTime now = appLinuxNow();
    uint64_t serial = window->serial;
    if (focused) {
        app->focused = window;
        applyPointerMode(window);
    } else {
        if (app->focused == window)
            app->focused = nullptr;
        // The pointer returns to Free as the window stops being active.
        window->pointerMode = PrAppPointerMode_Free;
        x11Ungrab(window);
        if (app->keyboard.compose != nullptr)
            xkb_compose_state_reset(app->keyboard.compose);
        appLinuxReleaseKeys(window, now);
        if (!appLinuxWindowIsOpen(app, window, serial))
            return;
    }
    x11RequestFrame(window);
    x11LifecycleMayChange(app);
}

PrStatus x11HotkeyRegister(PrApp* base, PrAppHotkey hotkey, uint64_t tag) {
    X11App* app = x11AppOf(base);
    if (!app->running)
        return PrStatus_InvalidState;
    uint32_t code = appLinuxEvdevOfKeyCode(hotkey.code);
    if (app->headless || app->connection == nullptr || code == 0 ||
            code + kKeycodeOffset > xcb_get_setup(app->connection)->max_keycode)
        return PrStatus_NotSupported;
    x11HotkeyUnregister(app, tag);
    X11Hotkey added{.tag = tag, .key = xcb_keycode_t(code + kKeycodeOffset)};
    if ((hotkey.modifiers & PrAppModifierFlag_Shift) != 0)
        added.modifiers |= XCB_MOD_MASK_SHIFT;
    if ((hotkey.modifiers & PrAppModifierFlag_Control) != 0)
        added.modifiers |= XCB_MOD_MASK_CONTROL;
    if ((hotkey.modifiers & PrAppModifierFlag_Alt) != 0)
        added.modifiers |= XCB_MOD_MASK_1;
    if ((hotkey.modifiers & PrAppModifierFlag_Super) != 0)
        added.modifiers |= XCB_MOD_MASK_4;
    // The server lets a client grab a key again, but the first ungrab would end both.
    for (uint32_t i = 0; i < app->hotkeys.count; ++i) {
        if (app->hotkeys.data[i].key == added.key && app->hotkeys.data[i].modifiers == added.modifiers)
            return PrStatus_NotAllowed;
    }
    if (app->hotkeys.count == 0)
        app->lockModifiers = lockModifiersOf(app);
    PrStatus status = grabHotkey(app, added);
    if (status == PrStatus_Ok)
        app->hotkeys.push(added);
    return status;
}

void x11HotkeyUnregister(PrApp* base, uint64_t tag) {
    X11App* app = x11AppOf(base);
    for (uint32_t i = 0; i < app->hotkeys.count; ++i) {
        if (app->hotkeys.data[i].tag == tag) {
            ungrabHotkey(app, app->hotkeys.data[i]);
            app->hotkeys.erase(i);
            return;
        }
    }
}

void x11HotkeysReset(X11App* app) {
    for (uint32_t i = 0; i < app->hotkeys.count; ++i)
        ungrabHotkey(app, app->hotkeys.data[i]);
    app->hotkeys.reset();
}

void x11ApplyCursor(AppLinuxWindow* base, PrAppCursor shape) {
    X11Window* window = static_cast<X11Window*>(base);
    X11App* app = appOf(window);
    if (window->window == XCB_WINDOW_NONE)
        return;
    xcb_cursor_t cursor = cursorOf(app, shape);
    xcb_change_window_attributes(app->connection, window->window, XCB_CW_CURSOR, &cursor);
}

void x11CursorsReset(X11App* app) {
    for (uint32_t i = 0; i < PrAppCursor_Count; ++i) {
        if (app->cursorShapes[i] != XCB_NONE)
            xcb_free_cursor(app->connection, app->cursorShapes[i]);
        app->cursorShapes[i] = XCB_NONE;
    }
    if (app->invisibleCursor != XCB_NONE)
        xcb_free_cursor(app->connection, app->invisibleCursor);
    app->invisibleCursor = XCB_NONE;
}

void x11SetPointerMode(PrAppWindow* base, PrAppPointerMode mode) {
    X11Window* window = static_cast<X11Window*>(base);
    if (window->pointerMode == mode)
        return;
    window->pointerMode = mode;
    if (window->window != XCB_WINDOW_NONE && !appOf(window)->headless)
        applyPointerMode(window);
    x11RequestFrame(window);
}

PrAppPointerMode x11PointerMode(const PrAppWindow* base) {
    return static_cast<const X11Window*>(base)->pointerMode;
}

void x11Ungrab(X11Window* window) {
    if (!window->grabbed)
        return;
    window->grabbed = false;
    xcb_ungrab_pointer(appOf(window)->connection, XCB_CURRENT_TIME);
}

} // namespace pr_impl
