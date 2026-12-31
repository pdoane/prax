// The Wayland backend's windows: their surfaces and roles, their scale, their frames, and what the compositor
// configures of them.

#include "app/backends/wayland/src/app_wayland_window.h"

#include "pr/min_max.h"
#include "pr/posix_string.h"

#include "app/backends/wayland/src/app_wayland_display.h"
#include "app/backends/wayland/src/app_wayland_input.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

namespace pr_impl {

namespace {

// How long a frame waits for the compositor's callback before it runs anyway, as for a window that the compositor does
// not show, and the period of the frames that nothing paces.
constexpr double kCallbackTimeout = 100;

// The title bar of a custom title bar, in logical pixels, where the program draws the window's buttons.
constexpr float kCustomTitleBarHeight = 32;

// How soon after a press a popup opens for the press to grab the seat for it, in seconds. A popup that a press opens,
// such as a menu, closes when the user presses outside the application, and one that opens on its own, such as a
// tooltip, takes no grab, which the compositor would refuse without a fresh press.
constexpr double kPopupGrabMilliseconds = 500;

// The fractional scale's denominator (fractional-scale-v1).
constexpr float kFractionalDenominator = 120;

WaylandWindow* windowOf(PrAppWindow* window) {
    return static_cast<WaylandWindow*>(window);
}

const WaylandWindow* windowOf(const PrAppWindow* window) {
    return static_cast<const WaylandWindow*>(window);
}

WaylandApp* appOf(const WaylandWindow* window) {
    return static_cast<WaylandApp*>(window->app);
}

PrUVec2 limited(const WaylandWindow* window, PrUVec2 extent) {
    PrUVec2 out = extent;
    if (out.x == 0)
        out.x = 640;
    if (out.y == 0)
        out.y = 480;
    if (window->minExtent.x != 0 && out.x < window->minExtent.x)
        out.x = window->minExtent.x;
    if (window->minExtent.y != 0 && out.y < window->minExtent.y)
        out.y = window->minExtent.y;
    if (window->maxExtent.x != 0 && out.x > window->maxExtent.x)
        out.x = window->maxExtent.x;
    if (window->maxExtent.y != 0 && out.y > window->maxExtent.y)
        out.y = window->maxExtent.y;
    return out;
}

bool isFixed(const WaylandWindow* window) {
    return window->minExtent.x != 0 && window->minExtent.x == window->maxExtent.x && window->minExtent.y != 0 &&
        window->minExtent.y == window->maxExtent.y;
}

// The parameters of the window's frame now.
PrAppFrame frameAt(WaylandWindow* window, PrClockTime now) {
    WaylandApp* app = appOf(window);
    PrAppFrame frame{};
    frame.time = now;
    frame.delta = window->framed ? now - window->lastFrame : 0;
    frame.extent = PrVec2{float(window->width), float(window->height)};
    frame.display = prAppDisplayDefault();
    frame.display.pixelRatio = waylandScaleOf(window);
    frame.preferences = app->preferences;
    frame.pointers = app->pointers;
    if (window->decoration == PrAppWindowDecoration_Custom && !window->fullscreen && window->frame != nullptr)
        frame.titleBar = PrAppTitleBar{.height = kCustomTitleBarHeight, .flags = PrAppTitleBarFlag_ProgramButtons};
    // A transparent window's buffers carry alpha, which the compositor composes over what is behind it, and blurs none.
    bool transparent = window->transparent && window->backdrop == PrAppWindowBackdrop_Transparent;
    frame.backdrop = transparent ? PrAppWindowBackdrop_Transparent : PrAppWindowBackdrop_Opaque;
    return frame;
}

// Gives the surface the scale of its content before a frame, whose buffer the program then sizes by the frame's pixel
// ratio: an integer scale as the buffer's scale, and a fractional one through the viewport, which maps the buffer to
// the content's extent.
void applyScale(WaylandWindow* window) {
    float scale = waylandScaleOf(window);
    int32_t integer = int32_t(scale);
    bool fractional = float(integer) != scale && window->viewport != nullptr;
    int32_t bufferScale = fractional ? 1 : (integer > 0 ? integer : 1);
    if (bufferScale != window->bufferScale) {
        window->bufferScale = bufferScale;
        wl_surface_set_buffer_scale(window->surface, bufferScale);
    }
    if (fractional) {
        wp_viewport_set_destination(window->viewport, int32_t(window->width), int32_t(window->height));
        window->viewported = true;
    } else if (window->viewported) {
        wp_viewport_set_destination(window->viewport, -1, -1);
        window->viewported = false;
    }
}

void callbackDone(void* data, wl_callback* callback, uint32_t) {
    WaylandWindow* window = static_cast<WaylandWindow*>(data);
    if (window->callback == callback)
        window->callback = nullptr;
    wl_callback_destroy(callback);
}

constexpr wl_callback_listener kCallbackListener = {.done = callbackDone};

// Runs the window's frame now, with a callback that tells when the compositor wants the next.
void runFrame(WaylandWindow* window) {
    WaylandApp* app = appOf(window);
    if (app->inCallback) {
        window->frameRequested = true;
        return;
    }
    if (window->configured && !app->headless) {
        applyScale(window);
        if (window->callback != nullptr)
            wl_callback_destroy(window->callback);
        window->callback = wl_surface_frame(window->surface);
        wl_callback_add_listener(window->callback, &kCallbackListener, window);
        window->callbackSince = appLinuxNow();
    }
    window->fallbackAt = prClockTimeNone();
    appLinuxWindowRunFrame(window, frameAt(window, appLinuxNow()));
}

// ---------------------------------------------------------------------------------------------------------------------
// The surface

void surfaceEnter(void* data, wl_surface*, wl_output* output) {
    WaylandWindow* window = static_cast<WaylandWindow*>(data);
    // The window takes the scale of the outputs that it is on, which its next frame reports.
    WaylandOutput* entered = waylandOutputOf(appOf(window), output);
    if (entered != nullptr) {
        window->entered.removeFirst(entered);
        window->entered.push(entered);
    }
    waylandRequestFrame(window);
}

void surfaceLeave(void* data, wl_surface*, wl_output* output) {
    WaylandWindow* window = static_cast<WaylandWindow*>(data);
    WaylandOutput* left = waylandOutputOf(appOf(window), output);
    if (left != nullptr)
        window->entered.removeFirst(left);
    waylandRequestFrame(window);
}

void surfacePreferredScale(void* data, wl_surface*, int32_t factor) {
    WaylandWindow* window = static_cast<WaylandWindow*>(data);
    window->preferredBufferScale = factor;
    waylandRequestFrame(window);
}

void surfacePreferredTransform(void*, wl_surface*, uint32_t) {
}

constexpr wl_surface_listener kSurfaceListener = {
    .enter = surfaceEnter,
    .leave = surfaceLeave,
    .preferred_buffer_scale = surfacePreferredScale,
    .preferred_buffer_transform = surfacePreferredTransform,
};

void fractionalPreferred(void* data, wp_fractional_scale_v1*, uint32_t scale) {
    WaylandWindow* window = static_cast<WaylandWindow*>(data);
    window->preferredScale = scale;
    waylandRequestFrame(window);
}

constexpr wp_fractional_scale_v1_listener kFractionalListener = {.preferred_scale = fractionalPreferred};

// ---------------------------------------------------------------------------------------------------------------------
// Toplevels

// The compositor configured the toplevel: its extent, which is the program's own for a floating window, and its state.
// A new extent runs a frame at once, so that the content follows the window.
void frameConfigure(libdecor_frame* frame, libdecor_configuration* configuration, void* data) {
    WaylandWindow* window = static_cast<WaylandWindow*>(data);
    WaylandApp* app = appOf(window);
    libdecor_window_state state = LIBDECOR_WINDOW_STATE_NONE;
    libdecor_configuration_get_window_state(configuration, &state);
    window->maximized = (state & LIBDECOR_WINDOW_STATE_MAXIMIZED) != 0;
    window->fullscreen = (state & LIBDECOR_WINDOW_STATE_FULLSCREEN) != 0;
    window->suspended = (state & LIBDECOR_WINDOW_STATE_SUSPENDED) != 0;
    bool active = (state & LIBDECOR_WINDOW_STATE_ACTIVE) != 0;
    int width = 0;
    int height = 0;
    PrUVec2 extent = window->floating;
    if (libdecor_configuration_get_content_size(configuration, frame, &width, &height) && width > 0 && height > 0)
        extent = PrUVec2{uint32_t(width), uint32_t(height)};
    bool floating = !window->maximized && !window->fullscreen;
    if (floating)
        extent = limited(window, extent);
    libdecor_state* committed = libdecor_state_new(int(extent.x), int(extent.y));
    libdecor_frame_commit(frame, committed, configuration);
    libdecor_state_free(committed);
    if (floating)
        window->floating = extent;
    bool first = !window->configured;
    bool resized = extent.x != window->width || extent.y != window->height;
    window->configured = true;
    window->width = extent.x;
    window->height = extent.y;
    if (active != window->active && app->seatKeyboard == nullptr)
        window->active = active;
    if ((first || resized) && window->shown && app->running && !app->inCallback)
        runFrame(window);
    else
        waylandRequestFrame(window);
    waylandLifecycleMayChange(app);
}

void frameClose(libdecor_frame*, void* data) {
    WaylandWindow* window = static_cast<WaylandWindow*>(data);
    if (window->blocked)
        return;
    PrAppEvent event{};
    event.kind = PrAppEventKind_CloseRequested;
    event.time = appLinuxNow();
    appLinuxDeliver(window, event);
}

void frameCommit(libdecor_frame*, void* data) {
    wl_surface_commit(static_cast<WaylandWindow*>(data)->surface);
}

void frameDismissPopup(libdecor_frame*, const char*, void* data) {
    WaylandWindow* window = static_cast<WaylandWindow*>(data);
    waylandClosePopups(appOf(window), nullptr);
}

libdecor_frame_interface kFrameInterface = {
    .configure = frameConfigure,
    .close = frameClose,
    .commit = frameCommit,
    .dismiss_popup = frameDismissPopup,
};

// The program's name, from the kernel, or "prax".
void programName(char (&name)[64]) {
    strcpy(name, "prax");
    int file = open("/proc/self/comm", O_RDONLY | O_CLOEXEC);
    if (file >= 0) {
        ssize_t got = read(file, name, sizeof(name) - 1);
        close(file);
        if (got > 0) {
            name[got] = '\0';
            if (name[got - 1] == '\n')
                name[got - 1] = '\0';
        }
    }
}

// The application's identity, which the compositor groups its windows by: the program's name.
void writeAppId(libdecor_frame* frame) {
    char name[64];
    programName(name);
    libdecor_frame_set_app_id(frame, name);
}

void writeTitle(WaylandWindow* window) {
    if (window->frame == nullptr)
        return;
    char* title = prPosixStringCopy(prRawStringView(&window->title));
    libdecor_frame_set_title(window->frame, title != nullptr ? title : "");
    prMemoryFree(title);
}

void writeLimits(WaylandWindow* window) {
    if (window->frame == nullptr)
        return;
    libdecor_frame_set_min_content_size(window->frame, int(window->minExtent.x), int(window->minExtent.y));
    libdecor_frame_set_max_content_size(window->frame, int(window->maxExtent.x), int(window->maxExtent.y));
    constexpr libdecor_capabilities kResize =
        libdecor_capabilities(LIBDECOR_ACTION_RESIZE | LIBDECOR_ACTION_FULLSCREEN);
    if (isFixed(window))
        libdecor_frame_unset_capabilities(window->frame, kResize);
    else
        libdecor_frame_set_capabilities(window->frame, kResize);
}

// ---------------------------------------------------------------------------------------------------------------------
// Overlays in the layer shell

// The compositor configured the layer surface: the extent of its output, which an overlay anchored to every edge fills.
void layerConfigure(void* data, zwlr_layer_surface_v1* layer, uint32_t serial, uint32_t width, uint32_t height) {
    WaylandWindow* window = static_cast<WaylandWindow*>(data);
    WaylandApp* app = appOf(window);
    zwlr_layer_surface_v1_ack_configure(layer, serial);
    PrUVec2 extent = width > 0 && height > 0 ? PrUVec2{width, height} : limited(window, window->floating);
    bool first = !window->configured;
    bool resized = extent.x != window->width || extent.y != window->height;
    window->configured = true;
    window->width = extent.x;
    window->height = extent.y;
    if ((first || resized) && window->shown && app->running && !app->inCallback)
        runFrame(window);
    else
        waylandRequestFrame(window);
    waylandLifecycleMayChange(app);
}

void makeRole(WaylandWindow* window);
void dropRole(WaylandWindow* window);

// The compositor took the layer surface away, as when its output went: the overlay takes a new one, on the output that
// the compositor chooses now, and keeps the keyboard if it had it.
void layerClosed(void* data, zwlr_layer_surface_v1*) {
    WaylandWindow* window = static_cast<WaylandWindow*>(data);
    bool keyboard = window->layerKeyboard;
    dropRole(window);
    if (window->shown && !appOf(window)->hidden) {
        window->layerKeyboard = keyboard;
        makeRole(window);
    }
}

constexpr zwlr_layer_surface_v1_listener kLayerListener = {.configure = layerConfigure, .closed = layerClosed};

// Makes the overlay a surface of the overlay layer, above every window and the desktop's panels: anchored to every edge
// of its output with no extent of its own, so that the compositor gives it the whole output, and with no exclusive
// zone, so that it covers the panels' zones rather than moving out of them. It takes the keyboard only once the program
// focuses it (focus), as the role says.
void makeLayer(WaylandWindow* window) {
    WaylandApp* app = appOf(window);
    char name[64];
    programName(name);
    window->layer = zwlr_layer_shell_v1_get_layer_surface(app->layerShell, window->surface, nullptr,
        ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, name);
    zwlr_layer_surface_v1_add_listener(window->layer, &kLayerListener, window);
    zwlr_layer_surface_v1_set_anchor(window->layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_size(window->layer, 0, 0);
    zwlr_layer_surface_v1_set_exclusive_zone(window->layer, -1);
    uint32_t interactivity = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE;
    if (window->layerKeyboard)
        interactivity = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE;
    zwlr_layer_surface_v1_set_keyboard_interactivity(window->layer, interactivity);
    wl_surface_commit(window->surface);
}

// ---------------------------------------------------------------------------------------------------------------------
// Popups

void xdgSurfaceConfigure(void* data, xdg_surface* surface, uint32_t serial) {
    WaylandWindow* window = static_cast<WaylandWindow*>(data);
    xdg_surface_ack_configure(surface, serial);
    bool first = !window->configured;
    window->configured = true;
    WaylandApp* app = appOf(window);
    if (first && window->shown && app->running && !app->inCallback)
        runFrame(window);
    else
        waylandRequestFrame(window);
}

constexpr xdg_surface_listener kXdgSurfaceListener = {.configure = xdgSurfaceConfigure};

void popupConfigure(void* data, xdg_popup*, int32_t, int32_t, int32_t width, int32_t height) {
    WaylandWindow* window = static_cast<WaylandWindow*>(data);
    if (width > 0 && height > 0) {
        window->width = uint32_t(width);
        window->height = uint32_t(height);
    }
}

void popupDone(void* data, xdg_popup*) {
    WaylandWindow* window = static_cast<WaylandWindow*>(data);
    PrAppEvent event{};
    event.kind = PrAppEventKind_CloseRequested;
    event.time = appLinuxNow();
    appLinuxDeliver(window, event);
}

void popupRepositioned(void*, xdg_popup*, uint32_t) {
}

constexpr xdg_popup_listener kPopupListener = {
    .configure = popupConfigure,
    .popup_done = popupDone,
    .repositioned = popupRepositioned,
};

// The xdg_surface of a window, which a popup of it is placed against.
xdg_surface* PR_NULLABLE xdgSurfaceOf(WaylandWindow* window) {
    if (window->frame != nullptr)
        return libdecor_frame_get_xdg_surface(window->frame);
    return window->xdgSurface;
}

// Describes the popup's placement against its anchor to the compositor, which adjusts it to the display as the
// placement allows.
xdg_positioner* positionerOf(WaylandWindow* window) {
    WaylandApp* app = appOf(window);
    xdg_positioner* positioner = xdg_wm_base_create_positioner(app->wmBase);
    const PrAppPopupPlacement& placement = window->placement;
    int32_t width = int32_t(window->floating.x);
    int32_t height = int32_t(window->floating.y);
    xdg_positioner_set_size(positioner, width > 0 ? width : 1, height > 0 ? height : 1);
    // The compositor mirrors nothing for a right-to-left popup, so its sides and its alignment along the line swap
    // here.
    bool rtl = placement.direction == PrAppLayoutDirection_RightToLeft;
    bool vertical = placement.side == PrAppPopupSide_Below || placement.side == PrAppPopupSide_Above;
    bool after = (placement.side == PrAppPopupSide_After) != rtl;
    PrAppPopupAlign align = placement.align;
    if (rtl && vertical && align != PrAppPopupAlign_Center)
        align = align == PrAppPopupAlign_Start ? PrAppPopupAlign_End : PrAppPopupAlign_Start;
    // The gap widens the anchor on both of the sides that the popup may open on, because a compositor that flips a
    // popup keeps its offset as it was. An anchor may not leave its parent, so an offset gives what the parent cuts off
    // of the gap on the side asked for.
    PrRect anchor = placement.anchor;
    PrVec2 offset{0, 0};
    PrVec2 bounds{float(window->parent->width), float(window->parent->height)};
    if (vertical) {
        float top = max(anchor.top - placement.gap, min(anchor.top, 0.0f));
        float bottom = min(anchor.bottom + placement.gap, max(anchor.bottom, bounds.y));
        bool below = placement.side == PrAppPopupSide_Below;
        offset.y = below ? anchor.bottom + placement.gap - bottom : anchor.top - placement.gap - top;
        anchor.top = top;
        anchor.bottom = bottom;
    } else {
        float left = max(anchor.left - placement.gap, min(anchor.left, 0.0f));
        float right = min(anchor.right + placement.gap, max(anchor.right, bounds.x));
        offset.x = after ? anchor.right + placement.gap - right : anchor.left - placement.gap - left;
        anchor.left = left;
        anchor.right = right;
    }
    int32_t anchorWidth = int32_t(anchor.right - anchor.left);
    int32_t anchorHeight = int32_t(anchor.bottom - anchor.top);
    // The anchor is placed in the parent's geometry, which holds the decorations that libdecor draws around its
    // content.
    int anchorX = int(anchor.left);
    int anchorY = int(anchor.top);
    if (window->parent->frame != nullptr)
        libdecor_frame_translate_coordinate(window->parent->frame, anchorX, anchorY, &anchorX, &anchorY);
    xdg_positioner_set_anchor_rect(positioner, anchorX, anchorY, anchorWidth > 0 ? anchorWidth : 1,
        anchorHeight > 0 ? anchorHeight : 1);
    uint32_t edge = XDG_POSITIONER_ANCHOR_BOTTOM;
    uint32_t gravity = XDG_POSITIONER_GRAVITY_BOTTOM;
    switch (placement.side) {
        case PrAppPopupSide_Below:
        case PrAppPopupSide_Above: {
            bool below = placement.side == PrAppPopupSide_Below;
            if (align == PrAppPopupAlign_Start) {
                edge = below ? XDG_POSITIONER_ANCHOR_BOTTOM_LEFT : XDG_POSITIONER_ANCHOR_TOP_LEFT;
                gravity = below ? XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT : XDG_POSITIONER_GRAVITY_TOP_RIGHT;
            } else if (align == PrAppPopupAlign_End) {
                edge = below ? XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT : XDG_POSITIONER_ANCHOR_TOP_RIGHT;
                gravity = below ? XDG_POSITIONER_GRAVITY_BOTTOM_LEFT : XDG_POSITIONER_GRAVITY_TOP_LEFT;
            } else {
                edge = below ? XDG_POSITIONER_ANCHOR_BOTTOM : XDG_POSITIONER_ANCHOR_TOP;
                gravity = below ? XDG_POSITIONER_GRAVITY_BOTTOM : XDG_POSITIONER_GRAVITY_TOP;
            }
            break;
        }
        default: {
            if (align == PrAppPopupAlign_Start) {
                edge = after ? XDG_POSITIONER_ANCHOR_TOP_RIGHT : XDG_POSITIONER_ANCHOR_TOP_LEFT;
                gravity = after ? XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT : XDG_POSITIONER_GRAVITY_BOTTOM_LEFT;
            } else if (align == PrAppPopupAlign_End) {
                edge = after ? XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT : XDG_POSITIONER_ANCHOR_BOTTOM_LEFT;
                gravity = after ? XDG_POSITIONER_GRAVITY_TOP_RIGHT : XDG_POSITIONER_GRAVITY_TOP_LEFT;
            } else {
                edge = after ? XDG_POSITIONER_ANCHOR_RIGHT : XDG_POSITIONER_ANCHOR_LEFT;
                gravity = after ? XDG_POSITIONER_GRAVITY_RIGHT : XDG_POSITIONER_GRAVITY_LEFT;
            }
            break;
        }
    }
    xdg_positioner_set_anchor(positioner, edge);
    xdg_positioner_set_gravity(positioner, gravity);
    uint32_t adjust = 0;
    if ((placement.adjust & PrAppPopupAdjustFlag_Flip) != 0)
        adjust |= XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_X | XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y;
    if ((placement.adjust & PrAppPopupAdjustFlag_Slide) != 0)
        adjust |= XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X | XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y;
    if ((placement.adjust & PrAppPopupAdjustFlag_Resize) != 0)
        adjust |= XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_RESIZE_X | XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_RESIZE_Y;
    xdg_positioner_set_constraint_adjustment(positioner, adjust);
    xdg_positioner_set_offset(positioner, int32_t(offset.x), int32_t(offset.y));
    return positioner;
}

// ---------------------------------------------------------------------------------------------------------------------
// Roles

// Gives the surface its role, as the window shows: a decorated toplevel, or a popup of its parent. The compositor
// configures the role before the first frame.
void makeRole(WaylandWindow* window) {
    WaylandApp* app = appOf(window);
    if (app->headless || window->frame != nullptr || window->popup != nullptr || window->layer != nullptr)
        return;
    window->configured = false;
    // A surface takes a role only while it has no buffer: xdg_wm_base answers a buffer with invalid_surface_state, and
    // the compositor drops the connection. The role's drop detached the buffer, but a program that hides its window
    // from inside a frame still presents that frame afterwards, which attaches one again.
    wl_surface_attach(window->surface, nullptr, 0, 0);
    wl_surface_commit(window->surface);
    if (window->role == PrAppWindowRole_Popup) {
        // A popup of a layer surface has no xdg parent: the layer surface adopts it (get_popup).
        zwlr_layer_surface_v1* layerParent = window->parent != nullptr ? window->parent->layer : nullptr;
        xdg_surface* parent = window->parent != nullptr ? xdgSurfaceOf(window->parent) : nullptr;
        if (parent == nullptr && layerParent == nullptr)
            return;
        window->xdgSurface = xdg_wm_base_get_xdg_surface(app->wmBase, window->surface);
        xdg_surface_add_listener(window->xdgSurface, &kXdgSurfaceListener, window);
        xdg_positioner* positioner = positionerOf(window);
        window->popup = xdg_surface_get_popup(window->xdgSurface, parent, positioner);
        xdg_positioner_destroy(positioner);
        if (layerParent != nullptr)
            zwlr_layer_surface_v1_get_popup(layerParent, window->popup);
        xdg_popup_add_listener(window->popup, &kPopupListener, window);
        bool pressed = app->pressSerial != 0 && appLinuxNow() - app->pressTime <= kPopupGrabMilliseconds;
        if (pressed && app->seat != nullptr)
            xdg_popup_grab(window->popup, app->seat, app->pressSerial);
        window->width = window->floating.x;
        window->height = window->floating.y;
        wl_surface_commit(window->surface);
        return;
    }
    // An overlay is a layer surface where the compositor has the layer shell, and a toplevel without decoration where
    // it does not (GNOME), which the program makes fullscreen to cover the screen.
    if (window->role == PrAppWindowRole_Overlay && app->layerShell != nullptr) {
        makeLayer(window);
        return;
    }
    window->frame = libdecor_decorate(app->decor, window->surface, &kFrameInterface, window);
    writeTitle(window);
    writeAppId(window->frame);
    writeLimits(window);
    // A window that the program draws the title bar of, or that has none, shows no decoration of the system's.
    if (window->decoration != PrAppWindowDecoration_System || window->role == PrAppWindowRole_Overlay) {
        // Hiding the frame sends the content size as the window geometry, and libdecor before 0.2.3 (Ubuntu 24.04 has
        // 0.2.2) sends it even before the first commit, when it is 0x0. wlroots compositors (sway, Hyprland) answer an
        // empty geometry with invalid_size and drop the client; mutter ignores it. So the frame takes the window's
        // floating extent first, which is never empty, and the first configure replaces it as before.
        PrUVec2 extent = limited(window, window->floating);
        libdecor_state* initial = libdecor_state_new(int(extent.x), int(extent.y));
        libdecor_frame_commit(window->frame, initial, nullptr);
        libdecor_state_free(initial);
        libdecor_frame_set_visibility(window->frame, false);
    }
    if (window->parent != nullptr && window->parent->frame != nullptr)
        libdecor_frame_set_parent(window->frame, window->parent->frame);
    if (window->maximized)
        libdecor_frame_set_maximized(window->frame);
    if (window->fullscreen)
        libdecor_frame_set_fullscreen(window->frame, nullptr);
    libdecor_frame_map(window->frame);
}

// Takes the surface's role away, which unmaps it.
void dropRole(WaylandWindow* window) {
    if (window->callback != nullptr)
        wl_callback_destroy(window->callback);
    window->callback = nullptr;
    // A popup of the window goes first, since a popup's parent outlives it.
    WaylandApp* app = appOf(window);
    for (uint32_t i = 0; i < app->windows.count; ++i) {
        WaylandWindow* child = static_cast<WaylandWindow*>(app->windows.data[i]);
        if (child->parent == window && child->popup != nullptr)
            dropRole(child);
        if (child->parent == window && child->frame != nullptr && window->frame != nullptr)
            libdecor_frame_set_parent(child->frame, nullptr);
    }
    if (window->frame != nullptr)
        libdecor_frame_unref(window->frame);
    window->frame = nullptr;
    if (window->popup != nullptr)
        xdg_popup_destroy(window->popup);
    window->popup = nullptr;
    if (window->xdgSurface != nullptr)
        xdg_surface_destroy(window->xdgSurface);
    window->xdgSurface = nullptr;
    if (window->layer != nullptr)
        zwlr_layer_surface_v1_destroy(window->layer);
    window->layer = nullptr;
    window->layerKeyboard = false;
    window->configured = false;
    // The surface keeps no buffer, so that it shows nothing until its role returns.
    wl_surface_attach(window->surface, nullptr, 0, 0);
    wl_surface_commit(window->surface);
}

// Blocks a modal dialog's parent while the dialog shows, and unblocks it once no modal dialog of it shows.
void updateBlocking(WaylandApp* app) {
    for (uint32_t i = 0; i < app->windows.count; ++i)
        static_cast<WaylandWindow*>(app->windows.data[i])->blocked = false;
    for (uint32_t i = 0; i < app->windows.count; ++i) {
        WaylandWindow* window = static_cast<WaylandWindow*>(app->windows.data[i]);
        if (window->modal && window->shown && window->parent != nullptr)
            window->parent->blocked = true;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// The window's functions

void setTitle(PrAppWindow* base, PrStringView title) {
    WaylandWindow* window = windowOf(base);
    appLinuxWindowStoreTitle(window, title);
    writeTitle(window);
    waylandRequestFrame(window);
}

void setExtent(PrAppWindow* base, PrUVec2 extent) {
    WaylandWindow* window = windowOf(base);
    window->floating = limited(window, extent);
    if (window->popup != nullptr) {
        dropRole(window);
        makeRole(window);
        return;
    }
    if (window->maximized || window->fullscreen || window->layer != nullptr)
        return;
    if (window->frame != nullptr && window->configured) {
        libdecor_state* state = libdecor_state_new(int(window->floating.x), int(window->floating.y));
        libdecor_frame_commit(window->frame, state, nullptr);
        libdecor_state_free(state);
    }
    window->width = window->floating.x;
    window->height = window->floating.y;
    waylandRequestFrame(window);
}

void setExtentLimits(PrAppWindow* base, PrUVec2 minExtent, PrUVec2 maxExtent) {
    WaylandWindow* window = windowOf(base);
    window->minExtent = minExtent;
    window->maxExtent = maxExtent;
    writeLimits(window);
    PrUVec2 within = limited(window, window->floating);
    if (within.x != window->floating.x || within.y != window->floating.y)
        setExtent(window, within);
}

void setPopupPlacement(PrAppWindow* base, const PrAppPopupPlacement* placement) {
    WaylandWindow* window = windowOf(base);
    window->placement = *placement;
    if (window->popup != nullptr) {
        dropRole(window);
        makeRole(window);
    }
}

void setVisible(PrAppWindow* base, bool visible) {
    WaylandWindow* window = windowOf(base);
    WaylandApp* app = appOf(window);
    if (window->shown == visible)
        return;
    window->shown = visible;
    updateBlocking(app);
    if (visible && !app->hidden)
        makeRole(window);
    else if (!visible)
        dropRole(window);
    waylandRequestFrame(window);
    waylandLifecycleMayChange(app);
}

bool isVisible(const PrAppWindow* base) {
    return windowOf(base)->shown;
}

bool isOccluded(const PrAppWindow* base) {
    const WaylandWindow* window = windowOf(base);
    return window->shown && window->suspended;
}

bool isActive(const PrAppWindow* base) {
    return windowOf(base)->active;
}

// Wayland lets a client raise its window only with a token of the user's activation, which the backend does not ask
// for, so focusing shows a hidden window and nothing more; an overlay in the layer shell takes the keyboard, which the
// compositor gives it while it shows.
void focus(PrAppWindow* base) {
    WaylandWindow* window = windowOf(base);
    WaylandApp* app = appOf(window);
    if (app->hidden)
        waylandSetHidden(app, false);
    if (!window->shown)
        setVisible(window, true);
    if (window->layer != nullptr && !window->layerKeyboard) {
        window->layerKeyboard = true;
        zwlr_layer_surface_v1_set_keyboard_interactivity(window->layer,
            ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
        wl_surface_commit(window->surface);
    }
}

void setBackdrop(PrAppWindow* base, PrAppWindowBackdrop backdrop) {
    WaylandWindow* window = windowOf(base);
    window->backdrop = backdrop;
    waylandRequestFrame(window);
}

void setPointerPassthrough(PrAppWindow* base, bool passthrough) {
    WaylandWindow* window = windowOf(base);
    WaylandApp* app = appOf(window);
    // An empty input region passes the pointer through, and no region restores the whole surface.
    if (passthrough) {
        wl_region* region = wl_compositor_create_region(app->compositor);
        wl_surface_set_input_region(window->surface, region);
        wl_region_destroy(region);
    } else {
        wl_surface_set_input_region(window->surface, nullptr);
    }
    wl_surface_commit(window->surface);
}

PrSurface surface(const PrAppWindow* base) {
    const WaylandWindow* window = windowOf(base);
    return PrSurface{.kind = PrSurfaceKind_Wayland, .handle = const_cast<PrSurfaceWayland*>(&window->native)};
}

void requestUnpacedFrame(PrAppWindow* base) {
    WaylandWindow* window = windowOf(base);
    if (!appOf(window)->running)
        return;
    window->frameRequested = true;
    window->fallbackAt = appLinuxNow();
}

} // namespace

PrStatus waylandWindowCreate(PrApp* base, const PrAppWindowDesc* desc, PrAppWindow* PR_NULLABLE* PR_NONNULL out) {
    WaylandApp* app = waylandAppOf(base);
    if (!app->running)
        return PrStatus_InvalidState;
    if (app->windowModel == PrAppWindowModel_Single && app->windows.count != 0)
        return PrStatus_NotSupported;
    WaylandWindow* window = allocZeroed<WaylandWindow>();
    appLinuxWindowInit(app, window, desc);
    window->destroyFn = waylandWindowDestroy;
    window->requestFrameFn = waylandRequestFrame;
    window->requestUnpacedFrameFn = requestUnpacedFrame;
    window->setTitleFn = setTitle;
    window->setExtentFn = setExtent;
    window->setExtentLimitsFn = setExtentLimits;
    window->setPopupPlacementFn = setPopupPlacement;
    window->setStateFn = waylandSetState;
    window->stateFn = waylandState;
    window->setVisibleFn = setVisible;
    window->isVisibleFn = isVisible;
    window->isOccludedFn = isOccluded;
    window->isActiveFn = isActive;
    window->focusFn = focus;
    window->setBackdropFn = setBackdrop;
    window->setPointerPassthroughFn = setPointerPassthrough;
    window->setPointerModeFn = waylandSetPointerMode;
    window->pointerModeFn = waylandPointerMode;
    window->surfaceFn = surface;
    window->applyCursorFn = waylandApplyCursor;
    bool popup = desc->role == PrAppWindowRole_Popup;
    bool dialog = desc->role == PrAppWindowRole_Dialog;
    if (desc->parent != nullptr && (popup || dialog))
        window->parent = windowOf(desc->parent);
    window->modal = dialog && desc->modal && window->parent != nullptr;
    window->placement = desc->popup;
    window->shown = !desc->hidden;
    window->decoration = popup ? PrAppWindowDecoration_None : desc->decoration;
    window->backdrop = desc->backdrop;
    window->transparent = desc->transparent || desc->backdrop != PrAppWindowBackdrop_Opaque;
    window->pressedRegion = PrAppTitleBarRegionKind_Client;
    window->floating = limited(window, desc->extent);
    window->width = window->floating.x;
    window->height = window->floating.y;
    window->maximized = desc->state == PrAppWindowState_Maximized && !isFixed(window);
    window->fullscreen = desc->state == PrAppWindowState_Fullscreen;
    window->surface = wl_compositor_create_surface(app->compositor);
    wl_surface_add_listener(window->surface, &kSurfaceListener, window);
    window->native = PrSurfaceWayland{.display = app->display, .surface = window->surface};
    window->bufferScale = 1;
    if (app->viewporter != nullptr)
        window->viewport = wp_viewporter_get_viewport(app->viewporter, window->surface);
    if (app->fractionalScale != nullptr) {
        window->fractional = wp_fractional_scale_manager_v1_get_fractional_scale(app->fractionalScale, window->surface);
        wp_fractional_scale_v1_add_listener(window->fractional, &kFractionalListener, window);
    }
    appLinuxWindowAdded(window);
    updateBlocking(app);
    if (desc->pointerPassthrough)
        setPointerPassthrough(window, true);
    if (window->shown && !app->hidden)
        makeRole(window);
    if (window->shown && desc->state == PrAppWindowState_Minimized && window->frame != nullptr)
        libdecor_frame_set_minimized(window->frame);
    wl_display_flush(app->display);
    waylandRequestFrame(window);
    *out = window;
    return PrStatus_Ok;
}

void waylandWindowDestroy(PrAppWindow* base) {
    WaylandWindow* window = windowOf(base);
    if (appWindowDeliveryDeferDestroy(window->delivery))
        return;
    WaylandApp* app = appOf(window);
    waylandUnconstrain(window);
    waylandInputForget(app, window);
    dropRole(window);
    appLinuxWindowForget(window);
    // A window's dialogs and popups lose their parent, and stay open until the program destroys them. A popup without
    // its parent shows nothing.
    for (uint32_t i = 0; i < app->windows.count; ++i) {
        WaylandWindow* child = static_cast<WaylandWindow*>(app->windows.data[i]);
        if (child->parent == window)
            child->parent = nullptr;
    }
    updateBlocking(app);
    if (window->fractional != nullptr)
        wp_fractional_scale_v1_destroy(window->fractional);
    if (window->viewport != nullptr)
        wp_viewport_destroy(window->viewport);
    wl_surface_destroy(window->surface);
    wl_display_flush(app->display);
    window->entered.reset();
    appLinuxWindowReset(window);
    prMemoryFree(window);
    waylandLifecycleMayChange(app);
}

PrAppFrame waylandFrameState(PrAppWindow* base) {
    return frameAt(windowOf(base), appLinuxNow());
}

void waylandRequestFrame(PrAppWindow* base) {
    WaylandWindow* window = windowOf(base);
    if (!appOf(window)->running)
        return;
    window->frameRequested = true;
}

void waylandSetHidden(PrApp* base, bool hidden) {
    WaylandApp* app = waylandAppOf(base);
    if (app->headless || app->hidden == hidden)
        return;
    app->hidden = hidden;
    for (uint32_t i = 0; i < app->windows.count; ++i) {
        WaylandWindow* window = static_cast<WaylandWindow*>(app->windows.data[i]);
        if (!window->shown)
            continue;
        if (hidden) {
            dropRole(window);
        } else {
            makeRole(window);
            waylandRequestFrame(window);
        }
    }
    waylandLifecycleMayChange(app);
}

PrAppWindowState waylandState(const PrAppWindow* base) {
    const WaylandWindow* window = windowOf(base);
    if (window->fullscreen)
        return PrAppWindowState_Fullscreen;
    return window->maximized ? PrAppWindowState_Maximized : PrAppWindowState_Normal;
}

void waylandSetState(PrAppWindow* base, PrAppWindowState wanted) {
    WaylandWindow* window = windowOf(base);
    if (appOf(window)->headless)
        return;
    // A window without its role yet takes the state as its role is made.
    if (window->frame == nullptr) {
        window->maximized = wanted == PrAppWindowState_Maximized && !isFixed(window);
        window->fullscreen = wanted == PrAppWindowState_Fullscreen;
        return;
    }
    switch (wanted) {
        case PrAppWindowState_Normal:
            if (window->fullscreen)
                libdecor_frame_unset_fullscreen(window->frame);
            if (window->maximized)
                libdecor_frame_unset_maximized(window->frame);
            break;
        case PrAppWindowState_Minimized:
            libdecor_frame_set_minimized(window->frame);
            break;
        case PrAppWindowState_Maximized:
            if (window->fullscreen)
                libdecor_frame_unset_fullscreen(window->frame);
            if (!isFixed(window))
                libdecor_frame_set_maximized(window->frame);
            break;
        case PrAppWindowState_Fullscreen:
            libdecor_frame_set_fullscreen(window->frame, nullptr);
            break;
        default:
            break;
    }
}

float waylandScaleOf(const WaylandWindow* window) {
    if (window->preferredScale != 0)
        return float(window->preferredScale) / kFractionalDenominator;
    if (window->preferredBufferScale > 0)
        return float(window->preferredBufferScale);
    int32_t scale = 0;
    for (uint32_t i = 0; i < window->entered.count; ++i)
        scale = window->entered.data[i]->scale > scale ? window->entered.data[i]->scale : scale;
    // A window that is on no output yet takes the first output's scale.
    WaylandApp* app = appOf(window);
    if (scale == 0 && app->outputs.count != 0)
        scale = app->outputs.data[0]->scale;
    return float(scale > 0 ? scale : 1);
}

void waylandRunDueFrames(WaylandApp* app) {
    PrClockTime now = appLinuxNow();
    RawArray<WaylandWindow*> due;
    RawArray<uint64_t> serials;
    for (uint32_t i = 0; i < app->windows.count; ++i) {
        WaylandWindow* window = static_cast<WaylandWindow*>(app->windows.data[i]);
        if (appLinuxWindowFrameAtDue(window, now)) {
            window->frameAt = prClockTimeNone();
            window->frameRequested = true;
        }
        if (!window->frameRequested || !window->shown || app->hidden)
            continue;
        bool ready = false;
        if (app->headless || !window->configured) {
            // Nothing paces a window that the compositor does not show, so its frames are timed. A window that waits
            // for its first configuration has none.
            if (!app->headless)
                continue;
            if (prClockTimeIsNone(window->fallbackAt))
                window->fallbackAt = appLinuxFallbackFrameTime(window, now);
            ready = now >= window->fallbackAt;
        } else {
            ready = window->callback == nullptr || now >= window->callbackSince + kCallbackTimeout ||
                (!prClockTimeIsNone(window->fallbackAt) && now >= window->fallbackAt);
        }
        if (ready) {
            due.push(window);
            serials.push(window->serial);
        }
    }
    for (uint32_t i = 0; i < due.count && app->running; ++i) {
        if (appLinuxWindowIsOpen(app, due.data[i], serials.data[i]))
            runFrame(due.data[i]);
    }
    due.reset();
    serials.reset();
}

PrClockTime waylandFrameDeadline(const WaylandApp* app) {
    PrClockTime now = appLinuxNow();
    PrClockTime deadline = prClockTimeNone();
    auto earliest = [&](PrClockTime time) { deadline = prClockTimeEarliest(deadline, time); };
    for (uint32_t i = 0; i < app->windows.count; ++i) {
        const WaylandWindow* window = static_cast<const WaylandWindow*>(app->windows.data[i]);
        earliest(window->frameAt);
        if (!window->frameRequested || !window->shown || app->hidden)
            continue;
        earliest(window->fallbackAt);
        if (app->headless) {
            earliest(appLinuxFallbackFrameTime(window, now));
        } else if (window->configured) {
            earliest(window->callback == nullptr ? now : window->callbackSince + kCallbackTimeout);
        }
    }
    return deadline;
}

void waylandClosePopups(WaylandApp* app, WaylandWindow* PR_NULLABLE except) {
    RawArray<WaylandWindow*> popups;
    RawArray<uint64_t> serials;
    for (uint32_t i = 0; i < app->windows.count; ++i) {
        WaylandWindow* window = static_cast<WaylandWindow*>(app->windows.data[i]);
        if (window->role != PrAppWindowRole_Popup || !window->shown)
            continue;
        bool kept = false;
        for (WaylandWindow* at = except; at != nullptr && !kept; at = at->parent)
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

} // namespace pr_impl
