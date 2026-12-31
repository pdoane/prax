// The X11 application backend's state: the application, its windows, and what their parts share. Each part of the
// backend has a source of its own: the application and its loop (app_x11.cpp), the displays (app_x11_display.cpp), the
// windows (app_x11_window.cpp), and the input (app_x11_input.cpp).

#pragma once

#include "pr/app_x11.h"

#include "app/backends/shared/src/app_shared_linux.h"

#include <xcb/present.h>
#include <xcb/randr.h>
#include <xcb/xcb.h>
#include <xcb/xcb_cursor.h>
#include <xcb/xfixes.h>
#include <xcb/xinput.h>
// xkb.h names a member `explicit`, which C++ reserves.
#define explicit explicit_
#include <xcb/xkb.h>
#undef explicit
#include <xkbcommon/xkbcommon-x11.h>

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The atoms that the backend uses, interned once, by their index in X11App::atoms.
enum {
    X11Atom_WmProtocols,
    X11Atom_WmDeleteWindow,
    X11Atom_WmChangeState,
    X11Atom_WmState,
    X11Atom_Utf8String,
    X11Atom_NetWmName,
    X11Atom_NetWmIconName,
    X11Atom_NetWmPid,
    X11Atom_NetWmPing,
    X11Atom_NetWmIcon,
    X11Atom_NetWmState,
    X11Atom_NetWmStateMaximizedVert,
    X11Atom_NetWmStateMaximizedHorz,
    X11Atom_NetWmStateFullscreen,
    X11Atom_NetWmStateHidden,
    X11Atom_NetWmStateAbove,
    X11Atom_NetWmStateModal,
    X11Atom_NetWmStateDemandsAttention,
    X11Atom_NetWmStateSkipTaskbar,
    X11Atom_NetWmStateSkipPager,
    X11Atom_NetWmStateFocused,
    X11Atom_NetWmWindowType,
    X11Atom_NetWmWindowTypeNormal,
    X11Atom_NetWmWindowTypeDialog,
    X11Atom_NetWmWindowTypePopupMenu,
    X11Atom_NetWmWindowTypeUtility,
    X11Atom_NetWmWindowOpacity,
    X11Atom_NetWmMoveResize,
    X11Atom_NetActiveWindow,
    X11Atom_NetWorkarea,
    X11Atom_NetFrameExtents,
    X11Atom_NetWmCmS0,
    X11Atom_MotifWmHints,
    X11Atom_ResourceManager,
    X11Atom_Clipboard,
    X11Atom_Primary,
    X11Atom_Targets,
    X11Atom_Incr,
    X11Atom_TextPlain,
    X11Atom_TextPlainUtf8,
    X11Atom_TextHtml,
    X11Atom_TextUriList,
    X11Atom_PrSelection,
    X11Atom_Count,
};
typedef uint32_t X11Atom;

// A display that RandR reports: a monitor's area in root pixels, its name, its refresh rate and rotation.
struct X11Monitor {
    PrAppDisplayId id;
    PrRawString name;
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    float refreshRate;
    PrAppOrientation orientation;
    bool primary;
};

struct X11Window;

// A scroll axis of a master pointer, which XInput2 reports as a valuator: the device and the valuator, whether it
// scrolls across, the change of its value that one step of a wheel makes, and its last value, if known.
struct X11ScrollAxis {
    uint16_t device;
    uint16_t number;
    bool horizontal;
    double increment;
    double last;
    bool known;
};

// A read of the clipboard or of the selection that another application owns, which waits for its transfer: the request
// that it answers, the kind of data that it reads, and the custom type that it reads.
struct X11Read {
    uint32_t request;
    PrAppDataSource source;
    PrAppDataReadKind kind;
    PrRawString type;
};

// The transfer of the read at the head of the queue: the target that it asked the owner for, the targets that it tries
// after that one, and the bytes so far of an incremental transfer.
struct X11Transfer {
    bool active;
    xcb_atom_t target;
    uint32_t fallback;
    bool incremental;
    RawArray<uint8_t> bytes;
    PrClockTime started;
};

// A global hotkey: the key's keycode, and the modifiers of its combination, as the server knows them. `held` is true
// from its press until its release, between which the key repeats.
struct X11Hotkey {
    uint64_t tag;
    xcb_keycode_t key;
    uint16_t modifiers;
    bool held;
};

// The application's state, after the shared state (app_shared_linux.h).
struct X11App : AppLinux {
    xcb_connection_t* PR_NULLABLE connection;
    xcb_screen_t* PR_NULLABLE screen;
    xcb_atom_t atoms[X11Atom_Count];

    // A hidden window of the application's own, which owns the clipboard and the selection and receives their
    // transfers.
    xcb_window_t helper;

    // The scale of logical pixels to the screen's pixels, from Xft.dpi, which X11 has one of for every display.
    float scale;

    // XKB: its first event, and the core keyboard.
    uint8_t xkbEvent;
    int32_t keyboardDevice;

    // RandR: its first event, and the monitors as it last reported them. `monitorsStale` is set once they changed.
    bool randr;
    uint8_t randrEvent;
    RawArray<X11Monitor> monitors;
    bool monitorsStale;

    // Present, whose completion of a notify paces the frames, and XFixes, which shapes a window's input and reports the
    // selections' new owners.
    bool present;
    uint8_t presentOpcode;
    bool xfixes;
    uint8_t xfixesEvent;

    // XInput2 from 2.2, which reports the pointer's buttons and motion with the scroll axes' smooth steps, and the
    // scroll axes of the master pointers.
    bool xinput;
    uint8_t xinputOpcode;
    RawArray<X11ScrollAxis> scrollAxes;

    // The cursors by shape, loaded from the theme on first use, and the cursor that shows nothing.
    xcb_cursor_context_t* PR_NULLABLE cursors;
    xcb_cursor_t cursorShapes[PrAppCursor_Count];
    xcb_cursor_t invisibleCursor;

    // A compositing manager composes windows, so a window of a visual with alpha shows what is behind it.
    bool composited;
    xcb_visualid_t alphaVisual;
    xcb_colormap_t alphaColormap;

    // The reads of the clipboard and of the selection that wait for their transfers, in order, and the transfer of the
    // first. Any thread may add a read, so `soonLock` guards the queue.
    RawArray<X11Read> reads;
    X11Transfer transfer;

    // This application owns the clipboard or the selection, whose content is its own store (AppLinux).
    bool ownsClipboard;
    bool ownsSelection;

    // The window that has the keyboard, or null.
    X11Window* PR_NULLABLE focused;

    // The global hotkeys, whose keys the application grabs on the root, and the modifiers of the lock keys, under every
    // combination of which it grabs them.
    RawArray<X11Hotkey> hotkeys;
    uint16_t lockModifiers;
};

// A window's state, after the shared state (app_shared_linux.h).
struct X11Window : AppLinuxWindow {
    xcb_window_t window;            // none for a window of a headless application without a connection
    PrSurfaceXcb surface;
    bool overrideRedirect;          // a popup or an overlay, which the window manager does not manage
    bool transparent;
    PrAppWindowBackdrop backdrop;
    PrAppWindowDecoration decoration;

    // The extent of the content in the screen's pixels, and its position on the root, as the server last reported them.
    uint32_t width;
    uint32_t height;
    int32_t x;
    int32_t y;
    bool placed;                    // the position is known

    // The program's visibility, whether the server maps the window, and whether the application hid it.
    bool shown;
    bool mapped;
    bool hiddenByApp;

    // The window's state as _NET_WM_STATE reports it.
    bool maximized;
    bool fullscreen;
    bool minimized;
    bool above;

    bool active;
    bool blocked;                   // a modal dialog of the window shows, and the window takes no input
    float aspectRatio;
    float opacity;

    // The window that a Dialog or a Popup belongs to, or null, and the placement of a popup against it.
    X11Window* PR_NULLABLE parent;
    bool modal;
    PrAppPopupPlacement popup;

    // Frames: a Present notify waits for the next refresh, as of `presentSince`, and the window's next fallback frame,
    // which times frames where no refresh paces them.
    uint32_t presentEvent;
    bool presentPending;
    PrClockTime presentSince;
    uint64_t msc;
    PrClockTime fallbackAt;

    // The pointer's mode, and the pointer grab that confines or locks it.
    PrAppPointerMode pointerMode;
    bool grabbed;
    PrVec2 lockCenter;

    // A press in a region of a custom title bar, which acts once it is released over the same region.
    PrAppTitleBarRegionKind pressedRegion;
};

// Returns the backend's state of an application of the backend.
X11App* x11AppOf(PrApp* app);
const X11App* x11AppOf(const PrApp* app);

// Returns the window of the application whose X11 window is `id`, or null.
X11Window* PR_NULLABLE x11WindowOf(X11App* app, xcb_window_t id);

// Sends a client message of `type` to the root window, as EWMH asks for a change of a managed window's state.
void x11SendRootMessage(X11App* app, xcb_window_t window, xcb_atom_t type, uint32_t d0, uint32_t d1 = 0,
    uint32_t d2 = 0, uint32_t d3 = 0, uint32_t d4 = 0);

// Computes the application's lifecycle from its windows, and delivers LifecycleChanged if it changed.
void x11LifecycleMayChange(X11App* app);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
