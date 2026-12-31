// The Wayland application backend's state: the application, its windows, and what their parts share. Each part of the
// backend has a source of its own: the application, its globals and its loop (app_wayland.cpp), the displays
// (app_wayland_display.cpp), the windows (app_wayland_window.cpp), and the input (app_wayland_input.cpp).

#pragma once

#include "pr/app_wayland.h"

#include "app/backends/shared/src/app_shared_linux.h"

#include "wayland-protocols/fractional-scale-v1-client-protocol.h"
#include "wayland-protocols/pointer-constraints-unstable-v1-client-protocol.h"
#include "wayland-protocols/relative-pointer-unstable-v1-client-protocol.h"
#include "wayland-protocols/viewporter-client-protocol.h"
#include "wayland-protocols/xdg-activation-v1-client-protocol.h"
#include "wayland-protocols/xdg-output-unstable-v1-client-protocol.h"
#include "wayland-protocols/xdg-shell-client-protocol.h"

#include <libdecor.h>
#include <wayland-client.h>
#include <wayland-cursor.h>

// wlr-layer-shell names an argument `namespace`, which is a keyword in C++; its header comes after the headers that it
// includes, so that the name changes in its own declarations only.
#define namespace layerNamespace
#include "wayland-protocols/wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A display: the compositor's output, and what it and xdg-output report of it. `x` and `y` are its position in the
// compositor's logical space, and `logicalWidth` and `logicalHeight` its extent there.
struct WaylandOutput {
    wl_output* output;
    zxdg_output_v1* PR_NULLABLE xdgOutput;
    uint32_t name;                  // the registry's name of the global
    PrAppDisplayId id;
    PrRawString label;
    int32_t x;
    int32_t y;
    int32_t width;                  // the current mode, in the output's pixels
    int32_t height;
    int32_t logicalWidth;
    int32_t logicalHeight;
    int32_t scale;
    int32_t refresh;                // millihertz
    int32_t transform;
    bool done;                      // the output reported all of itself
};

struct WaylandWindow;

// The forms of content that an offer of the selection holds, by the MIME types that it offers.
enum {
    WaylandOfferFlag_Text = 1 << 0,
    WaylandOfferFlag_Html = 1 << 1,
    WaylandOfferFlag_Uris = 1 << 2,
};
typedef uint8_t WaylandOfferFlags;

// An offer that the compositor introduced, and the forms that it holds.
struct WaylandOffer {
    wl_data_offer* offer;
    WaylandOfferFlags forms;
    bool utf8;                      // the text is offered as text/plain;charset=utf-8
};

// A read of the clipboard that another client owns, which waits for its transfer: the request that it answers and the
// kind of data that it reads.
struct WaylandRead {
    uint32_t request;
    PrAppDataReadKind kind;
};

// The application's state, after the shared state (app_shared_linux.h).
struct WaylandApp : AppLinux {
    wl_display* display;
    wl_registry* PR_NULLABLE registry;

    // The globals that the backend binds, as the compositor offers them.
    wl_compositor* PR_NULLABLE compositor;
    uint32_t compositorVersion;
    wl_shm* PR_NULLABLE shm;
    xdg_wm_base* PR_NULLABLE wmBase;
    wp_viewporter* PR_NULLABLE viewporter;
    wp_fractional_scale_manager_v1* PR_NULLABLE fractionalScale;
    zwp_pointer_constraints_v1* PR_NULLABLE constraints;
    zwp_relative_pointer_manager_v1* PR_NULLABLE relativePointers;
    xdg_activation_v1* PR_NULLABLE activation;
    zxdg_output_manager_v1* PR_NULLABLE outputManager;

    // wlr-layer-shell, which wlroots compositors (sway, river, labwc), Hyprland and KDE offer and GNOME does not. With
    // it, an Overlay window is a layer surface (app_wayland_window.cpp).
    zwlr_layer_shell_v1* PR_NULLABLE layerShell;
    uint32_t layerShellVersion;

    wl_seat* PR_NULLABLE seat;
    uint32_t seatVersion;
    wl_pointer* PR_NULLABLE seatPointer;
    wl_keyboard* PR_NULLABLE seatKeyboard;
    wl_touch* PR_NULLABLE seatTouch;

    // The clipboard: the seat's data device, the offers that the compositor introduced, the selection's offer, and the
    // source that offers this application's content while it owns the selection. The reads of another client's
    // selection wait in order, and any thread may add one, so `soonLock` guards them. The first's transfer reads from
    // `transferFd` until the owner closes it.
    wl_data_device_manager* PR_NULLABLE dataManager;
    wl_data_device* PR_NULLABLE dataDevice;
    RawArray<WaylandOffer> offers;
    wl_data_offer* PR_NULLABLE selection;
    wl_data_source* PR_NULLABLE source;
    RawArray<WaylandRead> reads;
    int transferFd;
    RawArray<uint8_t> transferBytes;

    // The displays, in the order the compositor announced them. `displaysChanged` is set once their list changed since
    // the last DisplaysChanged event.
    RawArray<WaylandOutput*> outputs;
    bool displaysChanged;

    // libdecor, which decorates the toplevels where the compositor does not.
    libdecor* PR_NULLABLE decor;

    // The cursor theme at the scale it was loaded for, and the surface that shows the cursor.
    wl_cursor_theme* PR_NULLABLE cursorTheme;
    int32_t cursorScale;
    wl_surface* PR_NULLABLE cursorSurface;

    // The pointer: the window that it is over, the serial of its entry, which a cursor needs, the serial of the last
    // input, which a move, a popup's grab and the clipboard need, and a scroll that accumulates until the event's
    // frame.
    WaylandWindow* PR_NULLABLE pointerWindow;
    uint32_t pointerSerial;
    uint32_t inputSerial;

    // The last press of a button or a key, which a popup that opens soon after grabs the seat with.
    uint32_t pressSerial;
    PrClockTime pressTime;
    PrVec2 scroll;
    PrVec2 scrollPixels;
    bool scrollLines;

    // The keyboard: the window that has it, and the key that repeats while it is held, as the compositor's rate and
    // delay say. `layout` is the layout that the state was last in.
    WaylandWindow* PR_NULLABLE keyboardWindow;

    // The window that lost the keyboard in the events being dispatched, which stops being active once they are, unless
    // the keyboard only moved to a popup that it owns.
    WaylandWindow* PR_NULLABLE leaving;
    uint64_t leavingSerial;

    int32_t repeatRate;
    int32_t repeatDelay;
    uint32_t repeatCode;
    PrClockTime repeatNext;
    uint32_t layout;
};

// A window's state, after the shared state (app_shared_linux.h).
struct WaylandWindow : AppLinuxWindow {
    wl_surface* surface;
    PrSurfaceWayland native;

    // The role of the surface: the libdecor frame of a toplevel, the xdg_surface and the xdg_popup of a popup, or the
    // layer surface of an overlay where the compositor has wlr-layer-shell. A hidden window has none. `layerKeyboard`
    // is set once the program focused the overlay, which then takes the keyboard while it shows.
    libdecor_frame* PR_NULLABLE frame;
    xdg_surface* PR_NULLABLE xdgSurface;
    xdg_popup* PR_NULLABLE popup;
    zwlr_layer_surface_v1* PR_NULLABLE layer;
    bool layerKeyboard;

    wp_viewport* PR_NULLABLE viewport;
    wp_fractional_scale_v1* PR_NULLABLE fractional;
    PrAppWindowDecoration decoration;
    PrAppWindowBackdrop backdrop;
    bool transparent;

    // The extent of the content in logical pixels, as the compositor configured it, and the extent that the program
    // asked for, which a floating window takes. `configured` is set once the compositor configured the role.
    uint32_t width;
    uint32_t height;
    PrUVec2 floating;
    bool configured;

    // The scale of the content: the fractional scale that the compositor prefers, in 120ths, or else the largest scale
    // of the outputs that the surface is on, and the buffer scale that the surface was last given.
    uint32_t preferredScale;
    int32_t preferredBufferScale;   // wl_surface's preference, from version 6, or zero
    RawArray<WaylandOutput*> entered;
    int32_t bufferScale;
    bool viewported;

    bool shown;
    bool maximized;
    bool fullscreen;
    bool suspended;                 // the compositor shows no part of the window
    bool active;
    bool blocked;                   // a modal dialog of the window shows, and the window takes no input

    // The window that a Dialog or a Popup belongs to, or null, and the placement of a popup against it.
    WaylandWindow* PR_NULLABLE parent;
    bool modal;
    PrAppPopupPlacement placement;

    // Frames: the frame callback that waits for the compositor, and since when, and the next fallback frame, which
    // times the frames of a window that nothing paces.
    wl_callback* PR_NULLABLE callback;
    PrClockTime callbackSince;
    PrClockTime fallbackAt;

    // The pointer's mode, and the constraint and the relative pointer that apply it.
    PrAppPointerMode pointerMode;
    zwp_locked_pointer_v1* PR_NULLABLE locked;
    zwp_confined_pointer_v1* PR_NULLABLE confined;
    zwp_relative_pointer_v1* PR_NULLABLE relative;

    // A press in a region of a custom title bar, which acts once it is released over the same region.
    PrAppTitleBarRegionKind pressedRegion;
};

// Returns the backend's state of an application of the backend.
WaylandApp* waylandAppOf(PrApp* app);
const WaylandApp* waylandAppOf(const PrApp* app);

// Returns the window of the application whose surface is `surface`, or null.
WaylandWindow* PR_NULLABLE waylandWindowOf(WaylandApp* app, wl_surface* PR_NULLABLE surface);

// Computes the application's lifecycle from its windows, and delivers LifecycleChanged if it changed.
void waylandLifecycleMayChange(WaylandApp* app);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
