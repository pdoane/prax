// The X11 backend's windows: their creation and properties, their frames, and what the server and the window manager
// report of them.

#include "app/backends/x11/src/app_x11_window.h"

#include "pr/string_ops.h"

#include "app/backends/x11/src/app_x11_data.h"
#include "app/backends/x11/src/app_x11_display.h"
#include "app/backends/x11/src/app_x11_input.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xcb/shape.h>

namespace pr_impl {

namespace {

// How long a frame waits for Present's notice of the refresh before it runs anyway, as for a window that the compositor
// does not show, and the period of the frames that nothing paces.
constexpr double kPresentTimeout = 0.1;
constexpr double kFallbackPeriod = 1.0 / 60.0;

// The title bar of a custom title bar, in logical pixels, where the program draws the window's buttons.
constexpr float kCustomTitleBarHeight = 32;

// The flags of WM_NORMAL_HINTS and of WM_HINTS (ICCCM, section 4.1.2), and the gravity that places a window by its
// content's origin.
constexpr uint32_t kHintPosition = 1 << 0;      // USPosition
constexpr uint32_t kHintMinSize = 1 << 4;
constexpr uint32_t kHintMaxSize = 1 << 5;
constexpr uint32_t kHintAspect = 1 << 7;
constexpr uint32_t kHintGravity = 1 << 9;
constexpr uint32_t kGravityStatic = 10;
constexpr uint32_t kHintInput = 1 << 0;
constexpr uint32_t kHintUrgency = 1 << 8;

// _NET_WM_STATE's actions, and WM_CHANGE_STATE's iconic state.
constexpr uint32_t kStateRemove = 0;
constexpr uint32_t kStateAdd = 1;
constexpr uint32_t kIconicState = 3;

X11Window* windowOf(PrAppWindow* window) {
    return static_cast<X11Window*>(window);
}

const X11Window* windowOf(const PrAppWindow* window) {
    return static_cast<const X11Window*>(window);
}

X11App* appOf(const X11Window* window) {
    return static_cast<X11App*>(window->app);
}

bool hasWindow(const X11Window* window) {
    return window->window != XCB_WINDOW_NONE;
}

void setProperty(X11Window* window, xcb_atom_t property, xcb_atom_t type, uint8_t format, uint32_t count, const void* data) {
    xcb_change_property(appOf(window)->connection, XCB_PROP_MODE_REPLACE, window->window, property, type, format, count, data);
}

uint32_t devicePixels(float logical, float scale) {
    float pixels = logical * scale + 0.5f;
    return pixels < 1 ? 1 : uint32_t(pixels);
}

// Writes WM_NORMAL_HINTS: the extent limits, the aspect ratio, and the gravity that places the window by its content.
// `positioned` says that the program chose the window's position.
void writeSizeHints(X11Window* window, bool positioned) {
    X11App* app = appOf(window);
    uint32_t hints[18] = {};
    hints[0] = kHintGravity | (positioned ? kHintPosition : 0);
    hints[1] = uint32_t(window->x);
    hints[2] = uint32_t(window->y);
    if (window->minExtent.x != 0 || window->minExtent.y != 0) {
        hints[0] |= kHintMinSize;
        hints[5] = window->minExtent.x != 0 ? devicePixels(float(window->minExtent.x), app->scale) : 1;
        hints[6] = window->minExtent.y != 0 ? devicePixels(float(window->minExtent.y), app->scale) : 1;
    }
    if (window->maxExtent.x != 0 || window->maxExtent.y != 0) {
        hints[0] |= kHintMaxSize;
        hints[7] = window->maxExtent.x != 0 ? devicePixels(float(window->maxExtent.x), app->scale) : 0x7FFFFFFF;
        hints[8] = window->maxExtent.y != 0 ? devicePixels(float(window->maxExtent.y), app->scale) : 0x7FFFFFFF;
    }
    if (window->aspectRatio > 0) {
        // The ratio as a fraction of integers.
        hints[0] |= kHintAspect;
        hints[11] = uint32_t(window->aspectRatio * 10000 + 0.5f);
        hints[12] = 10000;
        hints[13] = hints[11];
        hints[14] = hints[12];
    }
    hints[17] = kGravityStatic;
    setProperty(window, XCB_ATOM_WM_NORMAL_HINTS, XCB_ATOM_WM_SIZE_HINTS, 32, 18, hints);
}

void writeWmHints(X11Window* window, bool urgent) {
    uint32_t hints[9] = {};
    hints[0] = kHintInput | (urgent ? kHintUrgency : 0);
    // A popup and an overlay take no input until the program focuses them.
    hints[1] = window->overrideRedirect ? 0 : 1;
    setProperty(window, XCB_ATOM_WM_HINTS, XCB_ATOM_WM_HINTS, 32, 9, hints);
}

void writeTitle(X11Window* window) {
    X11App* app = appOf(window);
    PrStringView title = prRawStringView(&window->title);
    setProperty(window, app->atoms[X11Atom_NetWmName], app->atoms[X11Atom_Utf8String], 8, uint32_t(title.size),
        title.data);
    setProperty(window, app->atoms[X11Atom_NetWmIconName], app->atoms[X11Atom_Utf8String], 8, uint32_t(title.size),
        title.data);
    setProperty(window, XCB_ATOM_WM_NAME, app->atoms[X11Atom_Utf8String], 8, uint32_t(title.size), title.data);
}

// Writes WM_CLASS from the program's name, which the window manager groups the application's windows by.
void writeClass(X11Window* window) {
    char name[64] = "prax";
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
    size_t length = strlen(name);
    char value[130];
    memcpy(value, name, length + 1);
    memcpy(value + length + 1, name, length + 1);
    setProperty(window, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 8, uint32_t(2 * (length + 1)), value);
}

// Asks the window manager for no decoration, where the program draws the window's title bar or none shows.
void writeMotifHints(X11Window* window) {
    X11App* app = appOf(window);
    constexpr uint32_t kDecorationsFlag = 1 << 1;
    uint32_t hints[5] = {kDecorationsFlag, 0, 0, 0, 0};
    if (window->decoration == PrAppWindowDecoration_System)
        xcb_delete_property(app->connection, window->window, app->atoms[X11Atom_MotifWmHints]);
    else
        setProperty(window, app->atoms[X11Atom_MotifWmHints], app->atoms[X11Atom_MotifWmHints], 32, 5, hints);
}

// Writes _NET_WM_STATE, as a window that is not mapped sets its initial state.
void writeInitialState(X11Window* window, PrAppWindowState state) {
    X11App* app = appOf(window);
    xcb_atom_t atoms[8];
    uint32_t count = 0;
    if (state == PrAppWindowState_Maximized) {
        atoms[count++] = app->atoms[X11Atom_NetWmStateMaximizedVert];
        atoms[count++] = app->atoms[X11Atom_NetWmStateMaximizedHorz];
    }
    if (state == PrAppWindowState_Fullscreen)
        atoms[count++] = app->atoms[X11Atom_NetWmStateFullscreen];
    if (window->modal)
        atoms[count++] = app->atoms[X11Atom_NetWmStateModal];
    if (window->above)
        atoms[count++] = app->atoms[X11Atom_NetWmStateAbove];
    if (app->presence == PrAppPresence_Accessory || window->role != PrAppWindowRole_Normal) {
        atoms[count++] = app->atoms[X11Atom_NetWmStateSkipTaskbar];
        atoms[count++] = app->atoms[X11Atom_NetWmStateSkipPager];
    }
    setProperty(window, app->atoms[X11Atom_NetWmState], XCB_ATOM_ATOM, 32, count, atoms);
}

// Changes the window's state through the window manager, which a mapped window asks the root for.
void changeState(X11Window* window, bool add, xcb_atom_t first, xcb_atom_t second = XCB_ATOM_NONE) {
    X11App* app = appOf(window);
    x11SendRootMessage(app, window->window, app->atoms[X11Atom_NetWmState], add ? kStateAdd : kStateRemove, first,
        second, 1);
}

// The parameters of the window's frame now.
PrAppFrame frameAt(X11Window* window, double now) {
    X11App* app = appOf(window);
    PrAppFrame frame{};
    frame.time = now;
    frame.delta = window->framed ? now - window->lastFrame : 0;
    frame.extent = PrVec2{float(window->width) / app->scale, float(window->height) / app->scale};
    frame.display = x11DisplayOf(app);
    frame.preferences = app->preferences;
    if (window->decoration == PrAppWindowDecoration_Custom && !window->fullscreen && !window->overrideRedirect)
        frame.titleBar = PrAppTitleBar{.height = kCustomTitleBarHeight, .flags = PrAppTitleBarFlag_ProgramButtons};
    // A window of a visual with alpha shows what is behind it where a compositing manager composes it, and blurs none.
    bool transparent = window->transparent && app->composited && window->backdrop == PrAppWindowBackdrop_Transparent;
    frame.backdrop = transparent ? PrAppWindowBackdrop_Transparent : PrAppWindowBackdrop_Opaque;
    return frame;
}

// Arranges for the window's requested frame to run: at the display's next refresh, which Present reports, or at the
// fallback's period where nothing paces the window, as while it is not mapped.
void scheduleFrame(X11Window* window) {
    X11App* app = appOf(window);
    if (!window->shown || !window->frameRequested)
        return;
    double now = appLinuxSecondsNow();
    if (app->present && window->mapped && hasWindow(window)) {
        if (!window->presentPending) {
            xcb_present_notify_msc(app->connection, window->window, uint32_t(window->serial), window->msc + 1, 0, 0);
            window->presentPending = true;
            window->presentSince = now;
        }
        return;
    }
    if (window->fallbackAt == 0) {
        double next = window->lastFrame + kFallbackPeriod;
        window->fallbackAt = next > now ? next : now;
    }
}

// Converts the root point of the window's content's origin to where it is now, from the server.
bool readOrigin(X11Window* window, int32_t* x, int32_t* y) {
    X11App* app = appOf(window);
    if (!hasWindow(window) || app->headless)
        return false;
    xcb_translate_coordinates_reply_t* reply = xcb_translate_coordinates_reply(app->connection,
        xcb_translate_coordinates(app->connection, window->window, app->screen->root, 0, 0), nullptr);
    if (reply == nullptr)
        return false;
    *x = reply->dst_x;
    *y = reply->dst_y;
    free(reply);
    return true;
}

void moveTo(X11Window* window, int32_t x, int32_t y) {
    X11App* app = appOf(window);
    window->x = x;
    window->y = y;
    window->placed = true;
    writeSizeHints(window, true);
    uint32_t values[2] = {uint32_t(x), uint32_t(y)};
    xcb_configure_window(app->connection, window->window, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y, values);
}

// Places a popup against its parent by its placement, within the work area of the parent's display.
void placePopup(X11Window* window) {
    X11App* app = appOf(window);
    X11Window* parent = window->parent;
    if (parent == nullptr || !hasWindow(window) || app->headless)
        return;
    int32_t originX = 0;
    int32_t originY = 0;
    if (!readOrigin(parent, &originX, &originY))
        return;
    const X11Monitor* monitor = x11MonitorAt(app, originX, originY);
    if (monitor == nullptr)
        return;
    int32_t workX = 0;
    int32_t workY = 0;
    uint32_t workWidth = 0;
    uint32_t workHeight = 0;
    x11WorkArea(app, *monitor, &workX, &workY, &workWidth, &workHeight);
    // The work area in the parent's logical pixels, which the placement is in.
    float scale = app->scale;
    PrRect work = prRectAt(PrVec2{float(workX - originX) / scale, float(workY - originY) / scale},
        PrVec2{float(workWidth) / scale, float(workHeight) / scale});
    PrVec2 extent{float(window->width) / scale, float(window->height) / scale};
    PrRect placed = prAppPopupRect(&window->popup, extent, work, PrAppLayoutDirection_LeftToRight);
    int32_t x = originX + int32_t(placed.left * scale);
    int32_t y = originY + int32_t(placed.top * scale);
    uint32_t width = devicePixels(placed.right - placed.left, scale);
    uint32_t height = devicePixels(placed.bottom - placed.top, scale);
    uint32_t values[4] = {uint32_t(x), uint32_t(y), width, height};
    xcb_configure_window(app->connection, window->window,
        XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, values);
    window->x = x;
    window->y = y;
    window->placed = true;
}

// Places a new window: centered on its parent or on the display of the active window, at the program's position, or
// where the window manager chooses.
void placeNew(X11Window* window, const PrAppWindowDesc* desc) {
    X11App* app = appOf(window);
    if (desc->placement == PrAppWindowPlacement_Position) {
        int32_t x = 0;
        int32_t y = 0;
        if (x11RootOfPosition(app, desc->position, &x, &y)) {
            moveTo(window, x, y);
            return;
        }
    }
    if (desc->placement == PrAppWindowPlacement_Default && window->parent == nullptr)
        return;
    int32_t areaX = 0;
    int32_t areaY = 0;
    uint32_t areaWidth = 0;
    uint32_t areaHeight = 0;
    X11Window* around = window->parent != nullptr ? window->parent : app->focused;
    int32_t originX = 0;
    int32_t originY = 0;
    if (around != nullptr && around != window && readOrigin(around, &originX, &originY) && window->parent != nullptr) {
        areaX = originX;
        areaY = originY;
        areaWidth = around->width;
        areaHeight = around->height;
    } else {
        x11RefreshMonitors(app);
        const X11Monitor* monitor = around != nullptr ? x11MonitorAt(app, originX, originY) : x11MonitorAt(app, 0, 0);
        if (monitor == nullptr)
            return;
        x11WorkArea(app, *monitor, &areaX, &areaY, &areaWidth, &areaHeight);
    }
    int32_t x = areaX + (int32_t(areaWidth) - int32_t(window->width)) / 2;
    int32_t y = areaY + (int32_t(areaHeight) - int32_t(window->height)) / 2;
    moveTo(window, x, y);
}

// Blocks a modal dialog's parent while the dialog shows, and unblocks it once no modal dialog of it shows.
void updateBlocking(X11App* app) {
    for (uint32_t i = 0; i < app->windows.count; ++i)
        static_cast<X11Window*>(app->windows.data[i])->blocked = false;
    for (uint32_t i = 0; i < app->windows.count; ++i) {
        X11Window* window = static_cast<X11Window*>(app->windows.data[i]);
        if (window->modal && window->shown && window->parent != nullptr)
            window->parent->blocked = true;
    }
}

void mapWindow(X11Window* window) {
    X11App* app = appOf(window);
    if (!hasWindow(window) || app->headless || window->hiddenByApp)
        return;
    xcb_map_window(app->connection, window->window);
    if (window->overrideRedirect) {
        uint32_t above = XCB_STACK_MODE_ABOVE;
        xcb_configure_window(app->connection, window->window, XCB_CONFIG_WINDOW_STACK_MODE, &above);
    }
}

void setTitle(PrAppWindow* base, PrStringView title) {
    X11Window* window = windowOf(base);
    appLinuxWindowStoreTitle(window, title);
    if (hasWindow(window))
        writeTitle(window);
    x11RequestFrame(window);
}

void setExtent(PrAppWindow* base, PrUVec2 extent) {
    X11Window* window = windowOf(base);
    X11App* app = appOf(window);
    PrUVec2 limited = extent;
    if (window->minExtent.x != 0 && limited.x < window->minExtent.x)
        limited.x = window->minExtent.x;
    if (window->minExtent.y != 0 && limited.y < window->minExtent.y)
        limited.y = window->minExtent.y;
    if (window->maxExtent.x != 0 && limited.x > window->maxExtent.x)
        limited.x = window->maxExtent.x;
    if (window->maxExtent.y != 0 && limited.y > window->maxExtent.y)
        limited.y = window->maxExtent.y;
    uint32_t values[2] = {devicePixels(float(limited.x), app->scale), devicePixels(float(limited.y), app->scale)};
    if (!hasWindow(window)) {
        window->width = values[0];
        window->height = values[1];
        x11RequestFrame(window);
        return;
    }
    xcb_configure_window(app->connection, window->window, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, values);
    // An unmapped window's configuration takes effect without the window manager.
    if (!window->mapped || window->overrideRedirect) {
        window->width = values[0];
        window->height = values[1];
        x11RequestFrame(window);
    }
}

void setExtentLimits(PrAppWindow* base, PrUVec2 minExtent, PrUVec2 maxExtent) {
    X11Window* window = windowOf(base);
    window->minExtent = minExtent;
    window->maxExtent = maxExtent;
    if (hasWindow(window))
        writeSizeHints(window, window->placed);
    // A window outside the new limits is resized to fit them.
    X11App* app = appOf(window);
    PrUVec2 extent{uint32_t(float(window->width) / app->scale + 0.5f), uint32_t(float(window->height) / app->scale + 0.5f)};
    bool outside = (minExtent.x != 0 && extent.x < minExtent.x) || (minExtent.y != 0 && extent.y < minExtent.y) ||
        (maxExtent.x != 0 && extent.x > maxExtent.x) || (maxExtent.y != 0 && extent.y > maxExtent.y);
    if (outside)
        setExtent(window, extent);
}

void setAspectRatio(PrAppWindow* base, float ratio) {
    X11Window* window = windowOf(base);
    window->aspectRatio = ratio > 0 ? ratio : 0;
    if (hasWindow(window))
        writeSizeHints(window, window->placed);
}

bool position(const PrAppWindow* base, PrAppDisplayPosition* out) {
    X11Window* window = const_cast<X11Window*>(windowOf(base));
    X11App* app = appOf(window);
    int32_t x = 0;
    int32_t y = 0;
    if (!readOrigin(window, &x, &y))
        return false;
    // The display that shows most of the window is the one that holds its center.
    const X11Monitor* monitor = x11MonitorAt(app, x + int32_t(window->width / 2), y + int32_t(window->height / 2));
    if (monitor == nullptr)
        return false;
    out->display = monitor->id;
    out->position = PrVec2{float(x - monitor->x) / app->scale, float(y - monitor->y) / app->scale};
    return true;
}

void setPosition(PrAppWindow* base, const PrAppDisplayPosition* position) {
    X11Window* window = windowOf(base);
    X11App* app = appOf(window);
    if (!hasWindow(window) || app->headless || window->fullscreen)
        return;
    if (window->maximized)
        changeState(window, false, app->atoms[X11Atom_NetWmStateMaximizedVert],
            app->atoms[X11Atom_NetWmStateMaximizedHorz]);
    const X11Monitor* monitor = x11MonitorOf(app, position->display);
    bool known = monitor != nullptr;
    if (!known)
        monitor = app->monitors.count != 0 ? &app->monitors.data[0] : nullptr;
    if (monitor == nullptr)
        return;
    int32_t workX = 0;
    int32_t workY = 0;
    uint32_t workWidth = 0;
    uint32_t workHeight = 0;
    x11WorkArea(app, *monitor, &workX, &workY, &workWidth, &workHeight);
    int32_t x = monitor->x + int32_t(position->position.x * app->scale + 0.5f);
    int32_t y = monitor->y + int32_t(position->position.y * app->scale + 0.5f);
    bool fits = window->width <= workWidth && window->height <= workHeight;
    if (!known && !fits) {
        x = workX + (int32_t(workWidth) - int32_t(window->width)) / 2;
        y = workY + (int32_t(workHeight) - int32_t(window->height)) / 2;
    }
    // The content stays within the work area.
    int32_t right = workX + int32_t(workWidth) - int32_t(window->width);
    int32_t bottom = workY + int32_t(workHeight) - int32_t(window->height);
    x = x > right ? right : x;
    y = y > bottom ? bottom : y;
    x = x < workX ? workX : x;
    y = y < workY ? workY : y;
    moveTo(window, x, y);
}

bool pointToDisplay(const PrAppWindow* base, PrVec2 point, PrAppDisplayPosition* out) {
    X11Window* window = const_cast<X11Window*>(windowOf(base));
    X11App* app = appOf(window);
    int32_t x = 0;
    int32_t y = 0;
    if (!readOrigin(window, &x, &y))
        return false;
    *out = x11PositionOfRoot(app, x + int32_t(point.x * app->scale), y + int32_t(point.y * app->scale));
    // A point on no display is on the nearest one, outside its bounds.
    const X11Monitor* monitor = x11MonitorOf(app, out->display);
    if (monitor != nullptr) {
        out->position = PrVec2{
            (float(x) + point.x * app->scale - float(monitor->x)) / app->scale,
            (float(y) + point.y * app->scale - float(monitor->y)) / app->scale,
        };
    }
    return out->display != kPrAppDisplayNone;
}

bool pointFromDisplay(const PrAppWindow* base, const PrAppDisplayPosition* position, PrVec2* out) {
    X11Window* window = const_cast<X11Window*>(windowOf(base));
    X11App* app = appOf(window);
    int32_t x = 0;
    int32_t y = 0;
    const X11Monitor* monitor = x11MonitorOf(app, position->display);
    if (monitor == nullptr || !readOrigin(window, &x, &y))
        return false;
    *out = PrVec2{
        (float(monitor->x) + position->position.x * app->scale - float(x)) / app->scale,
        (float(monitor->y) + position->position.y * app->scale - float(y)) / app->scale,
    };
    return true;
}

void setPopupPlacement(PrAppWindow* base, const PrAppPopupPlacement* placement) {
    X11Window* window = windowOf(base);
    window->popup = *placement;
    placePopup(window);
}

void setVisible(PrAppWindow* base, bool visible) {
    X11Window* window = windowOf(base);
    X11App* app = appOf(window);
    if (window->shown == visible)
        return;
    window->shown = visible;
    updateBlocking(app);
    if (!hasWindow(window) || app->headless) {
        x11RequestFrame(window);
        return;
    }
    if (visible) {
        if (window->role == PrAppWindowRole_Popup)
            placePopup(window);
        mapWindow(window);
        x11RequestFrame(window);
    } else {
        xcb_unmap_window(app->connection, window->window);
        // A withdrawn window tells the window manager by a synthetic UnmapNotify (ICCCM, section 4.1.4).
        xcb_unmap_notify_event_t notify{};
        notify.response_type = XCB_UNMAP_NOTIFY;
        notify.event = app->screen->root;
        notify.window = window->window;
        xcb_send_event(app->connection, 0, app->screen->root,
            XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
            reinterpret_cast<const char*>(&notify));
    }
}

bool isVisible(const PrAppWindow* base) {
    return windowOf(base)->shown;
}

bool isOccluded(const PrAppWindow* base) {
    const X11Window* window = windowOf(base);
    return !appOf(window)->headless && hasWindow(window) && window->shown && !window->mapped;
}

bool isActive(const PrAppWindow* base) {
    return windowOf(base)->active;
}

void focus(PrAppWindow* base) {
    X11Window* window = windowOf(base);
    X11App* app = appOf(window);
    if (!hasWindow(window) || app->headless)
        return;
    if (app->hidden)
        x11SetHidden(app, false);
    if (!window->shown)
        setVisible(window, true);
    if (window->minimized)
        mapWindow(window);
    if (window->overrideRedirect) {
        xcb_set_input_focus(app->connection, XCB_INPUT_FOCUS_POINTER_ROOT, window->window, XCB_CURRENT_TIME);
        return;
    }
    // Source 1 is a request of an application (EWMH, _NET_ACTIVE_WINDOW).
    x11SendRootMessage(app, window->window, app->atoms[X11Atom_NetActiveWindow], 1, XCB_CURRENT_TIME, 0);
}

void requestAttention(PrAppWindow* base) {
    X11Window* window = windowOf(base);
    X11App* app = appOf(window);
    if (!hasWindow(window) || app->headless || window->active)
        return;
    changeState(window, true, app->atoms[X11Atom_NetWmStateDemandsAttention]);
    writeWmHints(window, true);
}

void setBackdrop(PrAppWindow* base, PrAppWindowBackdrop backdrop) {
    X11Window* window = windowOf(base);
    window->backdrop = backdrop;
    x11RequestFrame(window);
}

void setOpacity(PrAppWindow* base, float opacity) {
    X11Window* window = windowOf(base);
    X11App* app = appOf(window);
    window->opacity = opacity < 0 ? 0 : opacity > 1 ? 1 : opacity;
    if (!hasWindow(window))
        return;
    if (window->opacity >= 1) {
        xcb_delete_property(app->connection, window->window, app->atoms[X11Atom_NetWmWindowOpacity]);
        return;
    }
    uint32_t value = uint32_t(double(window->opacity) * 4294967295.0);
    setProperty(window, app->atoms[X11Atom_NetWmWindowOpacity], XCB_ATOM_CARDINAL, 32, 1, &value);
}

void setKeepAbove(PrAppWindow* base, bool above) {
    X11Window* window = windowOf(base);
    X11App* app = appOf(window);
    window->above = above;
    if (!hasWindow(window) || window->role != PrAppWindowRole_Normal)
        return;
    if (window->mapped)
        changeState(window, above, app->atoms[X11Atom_NetWmStateAbove]);
    else
        writeInitialState(window, x11State(window));
}

void setPointerPassthrough(PrAppWindow* base, bool passthrough) {
    X11Window* window = windowOf(base);
    X11App* app = appOf(window);
    if (!hasWindow(window) || !app->xfixes)
        return;
    // An empty input region passes the pointer through, and no region restores the window's own.
    xcb_xfixes_region_t region = XCB_NONE;
    if (passthrough) {
        region = xcb_generate_id(app->connection);
        xcb_xfixes_create_region(app->connection, region, 0, nullptr);
    }
    xcb_xfixes_set_window_shape_region(app->connection, window->window, XCB_SHAPE_SK_INPUT, 0, 0, region);
    if (region != XCB_NONE)
        xcb_xfixes_destroy_region(app->connection, region);
}

void setIcon(PrAppWindow* base, PrPixelView pixels) {
    X11Window* window = windowOf(base);
    X11App* app = appOf(window);
    if (!hasWindow(window))
        return;
    if (pixels.data == nullptr || pixels.extent.x == 0 || pixels.extent.y == 0) {
        xcb_delete_property(app->connection, window->window, app->atoms[X11Atom_NetWmIcon]);
        return;
    }
    // _NET_WM_ICON is the width, the height, and then the pixels as ARGB in 32-bit values.
    RawArray<uint32_t> icon;
    icon.push(pixels.extent.x);
    icon.push(pixels.extent.y);
    for (uint32_t y = 0; y < pixels.extent.y; ++y) {
        const uint8_t* row = pixels.data + y * pixels.stride;
        for (uint32_t x = 0; x < pixels.extent.x; ++x) {
            const uint8_t* p = row + x * 4;
            icon.push(uint32_t(p[3]) << 24 | uint32_t(p[0]) << 16 | uint32_t(p[1]) << 8 | uint32_t(p[2]));
        }
    }
    setProperty(window, app->atoms[X11Atom_NetWmIcon], XCB_ATOM_CARDINAL, 32, icon.count, icon.data);
    icon.reset();
}

PrStatus surface(const PrAppWindow* base, PrSurface* out) {
    const X11Window* window = windowOf(base);
    if (!hasWindow(window))
        return PrStatus_NotSupported;
    *out = PrSurface{.kind = PrSurfaceKind_Xcb, .handle = const_cast<PrSurfaceXcb*>(&window->surface)};
    return PrStatus_Ok;
}

void requestUnpacedFrame(PrAppWindow* base) {
    X11Window* window = windowOf(base);
    if (!appOf(window)->running)
        return;
    window->frameRequested = true;
    window->fallbackAt = appLinuxSecondsNow();
}

// Reads _NET_WM_STATE, which the window manager keeps, into the window's state.
void readState(X11Window* window) {
    X11App* app = appOf(window);
    xcb_get_property_reply_t* reply = xcb_get_property_reply(app->connection,
        xcb_get_property(app->connection, 0, window->window, app->atoms[X11Atom_NetWmState], XCB_ATOM_ATOM, 0, 64), nullptr);
    bool maximizedVert = false;
    bool maximizedHorz = false;
    bool fullscreen = false;
    bool hidden = false;
    if (reply != nullptr) {
        const xcb_atom_t* atoms = static_cast<const xcb_atom_t*>(xcb_get_property_value(reply));
        int count = xcb_get_property_value_length(reply) / int(sizeof(xcb_atom_t));
        for (int i = 0; i < count; ++i) {
            maximizedVert |= atoms[i] == app->atoms[X11Atom_NetWmStateMaximizedVert];
            maximizedHorz |= atoms[i] == app->atoms[X11Atom_NetWmStateMaximizedHorz];
            fullscreen |= atoms[i] == app->atoms[X11Atom_NetWmStateFullscreen];
            hidden |= atoms[i] == app->atoms[X11Atom_NetWmStateHidden];
        }
        free(reply);
    }
    bool changed = window->maximized != (maximizedVert && maximizedHorz) || window->fullscreen != fullscreen ||
        window->minimized != hidden;
    window->maximized = maximizedVert && maximizedHorz;
    window->fullscreen = fullscreen;
    window->minimized = hidden;
    if (changed) {
        x11RequestFrame(window);
        x11LifecycleMayChange(app);
    }
}

} // namespace

PrStatus x11WindowCreate(PrApp* base, const PrAppWindowDesc* desc, PrAppWindow* PR_NULLABLE* PR_NONNULL out) {
    X11App* app = x11AppOf(base);
    if (!app->running)
        return PrStatus_InvalidState;
    if (app->windowModel == PrAppWindowModel_Single && app->windows.count != 0)
        return PrStatus_NotSupported;
    X11Window* window = allocZeroed<X11Window>();
    appLinuxWindowInit(app, window, desc);
    window->destroyFn = x11WindowDestroy;
    window->requestFrameFn = x11RequestFrame;
    window->requestUnpacedFrameFn = requestUnpacedFrame;
    window->setTitleFn = setTitle;
    window->setExtentFn = setExtent;
    window->setExtentLimitsFn = setExtentLimits;
    window->setAspectRatioFn = setAspectRatio;
    window->positionFn = position;
    window->setPositionFn = setPosition;
    window->pointToDisplayFn = pointToDisplay;
    window->pointFromDisplayFn = pointFromDisplay;
    window->setPopupPlacementFn = setPopupPlacement;
    window->setStateFn = x11SetState;
    window->stateFn = x11State;
    window->setVisibleFn = setVisible;
    window->isVisibleFn = isVisible;
    window->isOccludedFn = isOccluded;
    window->isActiveFn = isActive;
    window->focusFn = focus;
    window->requestAttentionFn = requestAttention;
    window->setBackdropFn = setBackdrop;
    window->setOpacityFn = setOpacity;
    window->setKeepAboveFn = setKeepAbove;
    window->setPointerPassthroughFn = setPointerPassthrough;
    window->setPointerModeFn = x11SetPointerMode;
    window->pointerModeFn = x11PointerMode;
    window->setIconFn = setIcon;
    window->surfaceFn = surface;
    window->applyCursorFn = x11ApplyCursor;
    bool popup = desc->role == PrAppWindowRole_Popup;
    bool dialog = desc->role == PrAppWindowRole_Dialog;
    if (desc->parent != nullptr && (popup || dialog))
        window->parent = windowOf(desc->parent);
    window->modal = dialog && desc->modal && window->parent != nullptr;
    window->popup = desc->popup;
    window->shown = !desc->hidden;
    window->overrideRedirect = popup || desc->role == PrAppWindowRole_Overlay;
    window->decoration = window->overrideRedirect ? PrAppWindowDecoration_None : desc->decoration;
    window->backdrop = desc->backdrop;
    window->transparent = desc->transparent || desc->backdrop != PrAppWindowBackdrop_Opaque;
    window->opacity = 1;
    window->pressedRegion = PrAppTitleBarRegionKind_Client;
    // The extent, in the screen's pixels, within the limits.
    PrUVec2 extent = desc->extent;
    if (extent.x == 0)
        extent.x = 640;
    if (extent.y == 0)
        extent.y = 480;
    if (desc->minExtent.x != 0 && extent.x < desc->minExtent.x)
        extent.x = desc->minExtent.x;
    if (desc->minExtent.y != 0 && extent.y < desc->minExtent.y)
        extent.y = desc->minExtent.y;
    if (desc->maxExtent.x != 0 && extent.x > desc->maxExtent.x)
        extent.x = desc->maxExtent.x;
    if (desc->maxExtent.y != 0 && extent.y > desc->maxExtent.y)
        extent.y = desc->maxExtent.y;
    window->width = devicePixels(float(extent.x), app->scale);
    window->height = devicePixels(float(extent.y), app->scale);
    if (app->connection != nullptr) {
        xcb_connection_t* c = app->connection;
        x11RefreshMonitors(app);
        // The window fits on the screen.
        if (app->monitors.count != 0) {
            int32_t x = 0;
            int32_t y = 0;
            uint32_t width = 0;
            uint32_t height = 0;
            x11WorkArea(app, app->monitors.data[0], &x, &y, &width, &height);
            window->width = window->width < width ? window->width : width;
            window->height = window->height < height ? window->height : height;
        }
        window->window = xcb_generate_id(c);
        window->surface = PrSurfaceXcb{.connection = c, .window = window->window};
        bool alpha = window->transparent && app->alphaVisual != 0;
        uint32_t mask = XCB_CW_BACK_PIXMAP | XCB_CW_BORDER_PIXEL | XCB_CW_BIT_GRAVITY | XCB_CW_OVERRIDE_REDIRECT |
            XCB_CW_EVENT_MASK;
        uint32_t values[6] = {
            XCB_BACK_PIXMAP_NONE,
            0,
            XCB_GRAVITY_NORTH_WEST,
            window->overrideRedirect ? 1u : 0u,
            XCB_EVENT_MASK_KEY_PRESS | XCB_EVENT_MASK_KEY_RELEASE | XCB_EVENT_MASK_BUTTON_PRESS |
                XCB_EVENT_MASK_BUTTON_RELEASE | XCB_EVENT_MASK_ENTER_WINDOW | XCB_EVENT_MASK_LEAVE_WINDOW |
                XCB_EVENT_MASK_POINTER_MOTION | XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_STRUCTURE_NOTIFY |
                XCB_EVENT_MASK_FOCUS_CHANGE | XCB_EVENT_MASK_PROPERTY_CHANGE,
            0,
        };
        uint32_t count = 5;
        if (alpha) {
            mask |= XCB_CW_COLORMAP;
            values[count++] = app->alphaColormap;
        }
        xcb_create_window(c, alpha ? 32 : XCB_COPY_FROM_PARENT, window->window, app->screen->root, 0, 0,
            uint16_t(window->width), uint16_t(window->height), 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
            alpha ? app->alphaVisual : XCB_COPY_FROM_PARENT, mask, values);
        window->transparent = alpha;
        xcb_atom_t protocols[2] = {app->atoms[X11Atom_WmDeleteWindow], app->atoms[X11Atom_NetWmPing]};
        setProperty(window, app->atoms[X11Atom_WmProtocols], XCB_ATOM_ATOM, 32, 2, protocols);
        uint32_t pid = uint32_t(getpid());
        setProperty(window, app->atoms[X11Atom_NetWmPid], XCB_ATOM_CARDINAL, 32, 1, &pid);
        writeTitle(window);
        writeClass(window);
        writeWmHints(window, false);
        writeMotifHints(window);
        xcb_atom_t type = app->atoms[X11Atom_NetWmWindowTypeNormal];
        if (dialog)
            type = app->atoms[X11Atom_NetWmWindowTypeDialog];
        else if (popup)
            type = app->atoms[X11Atom_NetWmWindowTypePopupMenu];
        else if (desc->role == PrAppWindowRole_Overlay)
            type = app->atoms[X11Atom_NetWmWindowTypeUtility];
        setProperty(window, app->atoms[X11Atom_NetWmWindowType], XCB_ATOM_ATOM, 32, 1, &type);
        if (window->parent != nullptr && hasWindow(window->parent))
            setProperty(window, XCB_ATOM_WM_TRANSIENT_FOR, XCB_ATOM_WINDOW, 32, 1, &window->parent->window);
        window->above = desc->role == PrAppWindowRole_Overlay;
        writeInitialState(window, desc->state);
        if (desc->state == PrAppWindowState_Maximized)
            window->maximized = true;
        writeSizeHints(window, false);
        x11SelectPointer(app, window->window);
        if (app->present) {
            window->presentEvent = xcb_generate_id(c);
            xcb_present_select_input(c, window->presentEvent, window->window, XCB_PRESENT_EVENT_MASK_COMPLETE_NOTIFY);
        }
    }
    appLinuxWindowAdded(window);
    updateBlocking(app);
    if (hasWindow(window) && !app->headless) {
        if (popup)
            placePopup(window);
        else
            placeNew(window, desc);
        if (desc->pointerPassthrough)
            setPointerPassthrough(window, true);
        if (window->shown)
            mapWindow(window);
        if (window->shown && desc->state == PrAppWindowState_Minimized)
            x11SendRootMessage(app, window->window, app->atoms[X11Atom_WmChangeState], kIconicState);
        xcb_flush(app->connection);
    } else if (hasWindow(window) && desc->pointerPassthrough) {
        setPointerPassthrough(window, true);
    }
    x11RequestFrame(window);
    *out = window;
    return PrStatus_Ok;
}

void x11WindowDestroy(PrAppWindow* base) {
    X11Window* window = windowOf(base);
    if (appWindowDeliveryDeferDestroy(window->delivery))
        return;
    X11App* app = appOf(window);
    appLinuxWindowForget(window);
    if (app->focused == window)
        app->focused = nullptr;
    // A window's dialogs and popups lose their parent, and stay open until the program destroys them.
    for (uint32_t i = 0; i < app->windows.count; ++i) {
        X11Window* child = static_cast<X11Window*>(app->windows.data[i]);
        if (child->parent == window)
            child->parent = nullptr;
    }
    updateBlocking(app);
    if (hasWindow(window)) {
        x11Ungrab(window);
        xcb_destroy_window(app->connection, window->window);
        xcb_flush(app->connection);
    }
    appLinuxWindowReset(window);
    prMemoryFree(window);
    x11LifecycleMayChange(app);
}

PrAppFrame x11FrameState(PrAppWindow* base) {
    return frameAt(windowOf(base), appLinuxSecondsNow());
}

void x11RequestFrame(PrAppWindow* base) {
    X11Window* window = windowOf(base);
    if (!appOf(window)->running)
        return;
    window->frameRequested = true;
    scheduleFrame(window);
}

PrAppWindowState x11State(const PrAppWindow* base) {
    const X11Window* window = windowOf(base);
    if (appOf(window)->headless)
        return PrAppWindowState_Normal;
    if (window->fullscreen)
        return PrAppWindowState_Fullscreen;
    if (window->minimized)
        return PrAppWindowState_Minimized;
    return window->maximized ? PrAppWindowState_Maximized : PrAppWindowState_Normal;
}

void x11SetState(PrAppWindow* base, PrAppWindowState wanted) {
    X11Window* window = windowOf(base);
    X11App* app = appOf(window);
    if (!hasWindow(window) || app->headless || x11State(window) == wanted)
        return;
    const xcb_atom_t vert = app->atoms[X11Atom_NetWmStateMaximizedVert];
    const xcb_atom_t horz = app->atoms[X11Atom_NetWmStateMaximizedHorz];
    const xcb_atom_t fullscreen = app->atoms[X11Atom_NetWmStateFullscreen];
    bool fixed = window->minExtent.x != 0 && window->minExtent.x == window->maxExtent.x &&
        window->minExtent.y == window->maxExtent.y;
    if (!window->mapped && !window->minimized) {
        writeInitialState(window, wanted == PrAppWindowState_Maximized && fixed ? PrAppWindowState_Normal : wanted);
        return;
    }
    if (window->minimized && wanted != PrAppWindowState_Minimized)
        mapWindow(window);
    switch (wanted) {
        case PrAppWindowState_Normal:
            if (window->fullscreen)
                changeState(window, false, fullscreen);
            if (window->maximized)
                changeState(window, false, vert, horz);
            break;
        case PrAppWindowState_Minimized:
            x11SendRootMessage(app, window->window, app->atoms[X11Atom_WmChangeState], kIconicState);
            break;
        case PrAppWindowState_Maximized:
            if (window->fullscreen)
                changeState(window, false, fullscreen);
            if (!fixed)
                changeState(window, true, vert, horz);
            break;
        case PrAppWindowState_Fullscreen:
            changeState(window, true, fullscreen);
            break;
        default:
            break;
    }
}

void x11SetHidden(PrApp* base, bool hidden) {
    X11App* app = x11AppOf(base);
    if (app->headless || app->hidden == hidden)
        return;
    app->hidden = hidden;
    for (uint32_t i = 0; i < app->windows.count; ++i) {
        X11Window* window = static_cast<X11Window*>(app->windows.data[i]);
        if (!hasWindow(window))
            continue;
        if (hidden && window->shown && window->mapped) {
            window->hiddenByApp = true;
            xcb_unmap_window(app->connection, window->window);
        } else if (!hidden && window->hiddenByApp) {
            window->hiddenByApp = false;
            mapWindow(window);
            x11RequestFrame(window);
        }
    }
}

void x11RunDueFrames(X11App* app) {
    double now = appLinuxSecondsNow();
    RawArray<X11Window*> due;
    RawArray<uint64_t> serials;
    for (uint32_t i = 0; i < app->windows.count; ++i) {
        X11Window* window = static_cast<X11Window*>(app->windows.data[i]);
        if (appLinuxWindowFrameAtDue(window, now)) {
            window->frameAt = 0;
            x11RequestFrame(window);
        }
        if (!window->frameRequested || !window->shown)
            continue;
        bool timedOut = window->presentPending && now >= window->presentSince + kPresentTimeout;
        bool fallback = window->fallbackAt != 0 && now >= window->fallbackAt;
        bool refreshed = !window->presentPending && window->fallbackAt == 0 && window->mapped && app->present;
        if (timedOut)
            window->presentPending = false;
        if (timedOut || fallback || refreshed) {
            due.push(window);
            serials.push(window->serial);
        }
    }
    for (uint32_t i = 0; i < due.count && app->running; ++i) {
        X11Window* window = due.data[i];
        if (!appLinuxWindowIsOpen(app, window, serials.data[i]))
            continue;
        window->fallbackAt = 0;
        appLinuxWindowRunFrame(window, frameAt(window, appLinuxSecondsNow()));
    }
    due.reset();
    serials.reset();
    // A frame that waited for a callback, and frames that the outputs asked for, wait for their next refresh.
    for (uint32_t i = 0; i < app->windows.count; ++i)
        scheduleFrame(static_cast<X11Window*>(app->windows.data[i]));
}

double x11FrameDeadline(const X11App* app) {
    double deadline = -1;
    auto earliest = [&](double time) {
        if (time > 0 && (deadline < 0 || time < deadline))
            deadline = time;
    };
    for (uint32_t i = 0; i < app->windows.count; ++i) {
        const X11Window* window = static_cast<const X11Window*>(app->windows.data[i]);
        earliest(window->frameAt);
        if (!window->frameRequested || !window->shown)
            continue;
        earliest(window->fallbackAt);
        if (window->presentPending)
            earliest(window->presentSince + kPresentTimeout);
    }
    return deadline;
}

void x11PresentEvent(X11App* app, const xcb_ge_generic_event_t* event) {
    if (event->event_type != XCB_PRESENT_EVENT_COMPLETE_NOTIFY)
        return;
    const xcb_present_complete_notify_event_t* complete =
        reinterpret_cast<const xcb_present_complete_notify_event_t*>(event);
    X11Window* window = x11WindowOf(app, complete->window);
    if (window == nullptr)
        return;
    window->msc = complete->msc;
    // The notice's serial is the window's, so a notice for a window whose memory a new window took is not its own.
    if (complete->serial != uint32_t(window->serial))
        return;
    window->presentPending = false;
}

void x11ConfigureNotify(X11App* app, const xcb_configure_notify_event_t* event) {
    X11Window* window = x11WindowOf(app, event->window);
    if (window == nullptr)
        return;
    // A synthetic notice, which the window manager sends, holds the position on the root. The server's own holds it in
    // the parent, which is the root only for a window that the window manager does not reparent.
    if ((event->response_type & 0x80) != 0 || window->overrideRedirect) {
        window->x = event->x;
        window->y = event->y;
        window->placed = true;
    }
    if (event->width == window->width && event->height == window->height)
        return;
    window->width = event->width;
    window->height = event->height;
    // A resize runs a frame at the new extent at once, so that the content follows the window.
    if (window->shown && app->running && !app->inCallback) {
        window->fallbackAt = 0;
        appLinuxWindowRunFrame(window, frameAt(window, appLinuxSecondsNow()));
    } else {
        x11RequestFrame(window);
    }
}

void x11MapChanged(X11App* app, xcb_window_t id, bool mapped) {
    X11Window* window = x11WindowOf(app, id);
    if (window == nullptr || window->mapped == mapped)
        return;
    window->mapped = mapped;
    window->presentPending = false;
    if (mapped && window->role == PrAppWindowRole_Popup)
        placePopup(window);
    x11RequestFrame(window);
    x11LifecycleMayChange(app);
}

void x11Expose(X11App* app, xcb_window_t id) {
    X11Window* window = x11WindowOf(app, id);
    if (window != nullptr)
        x11RequestFrame(window);
}

void x11PropertyNotify(X11App* app, const xcb_property_notify_event_t* event) {
    X11Window* window = x11WindowOf(app, event->window);
    if (window == nullptr)
        return;
    if (event->atom == app->atoms[X11Atom_NetWmState])
        readState(window);
}

void x11ClientMessage(X11App* app, const xcb_client_message_event_t* event) {
    if (event->type != app->atoms[X11Atom_WmProtocols])
        return;
    xcb_atom_t protocol = event->data.data32[0];
    if (protocol == app->atoms[X11Atom_NetWmPing]) {
        // The window manager pings a window to see that its application answers, and the answer goes to the root.
        xcb_client_message_event_t reply = *event;
        reply.window = app->screen->root;
        xcb_send_event(app->connection, 0, app->screen->root,
            XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
            reinterpret_cast<const char*>(&reply));
        return;
    }
    if (protocol != app->atoms[X11Atom_WmDeleteWindow])
        return;
    X11Window* window = x11WindowOf(app, event->window);
    if (window == nullptr || window->blocked)
        return;
    PrAppEvent close{};
    close.kind = PrAppEventKind_CloseRequested;
    close.time = appLinuxSecondsNow();
    appLinuxDeliver(window, close);
}

} // namespace pr_impl
