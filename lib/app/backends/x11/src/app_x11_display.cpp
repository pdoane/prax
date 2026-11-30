// The X11 backend's displays: RandR's monitors, and the scale of Xft.dpi, which every display shares.

#include "app/backends/x11/src/app_x11_display.h"

#include "pr/hash.h"

#include "app/backends/x11/src/app_x11_data.h"
#include "app/backends/x11/src/app_x11_input.h"
#include "app/backends/x11/src/app_x11_window.h"

#include <stdlib.h>
#include <string.h>

namespace pr_impl {

namespace {

// The id of a monitor, which its name gives, so that it stays the same across reconnections. Zero means no display.
PrAppDisplayId idOfName(PrStringView name) {
    uint64_t hash = prHashString(name, 0);
    return hash != kPrAppDisplayNone ? hash : 1;
}

// The refresh rate of a mode, in hertz.
float rateOf(const xcb_randr_mode_info_t& mode) {
    double vtotal = mode.vtotal;
    if ((mode.mode_flags & XCB_RANDR_MODE_FLAG_DOUBLE_SCAN) != 0)
        vtotal *= 2;
    if ((mode.mode_flags & XCB_RANDR_MODE_FLAG_INTERLACE) != 0)
        vtotal /= 2;
    if (mode.htotal == 0 || vtotal == 0)
        return 0;
    return float(double(mode.dot_clock) / (double(mode.htotal) * vtotal));
}

// Reads the refresh rate and the rotation of the CRTC that shows a monitor's first output.
void readCrtc(X11App* app, X11Monitor& monitor, xcb_randr_output_t output,
        const xcb_randr_get_screen_resources_current_reply_t* resources) {
    xcb_connection_t* c = app->connection;
    xcb_randr_get_output_info_reply_t* info = xcb_randr_get_output_info_reply(c,
        xcb_randr_get_output_info(c, output, resources->config_timestamp), nullptr);
    if (info == nullptr)
        return;
    xcb_randr_crtc_t crtc = info->crtc;
    free(info);
    if (crtc == XCB_NONE)
        return;
    xcb_randr_get_crtc_info_reply_t* crtcInfo = xcb_randr_get_crtc_info_reply(c,
        xcb_randr_get_crtc_info(c, crtc, resources->config_timestamp), nullptr);
    if (crtcInfo == nullptr)
        return;
    switch (crtcInfo->rotation & 0xF) {
        case XCB_RANDR_ROTATION_ROTATE_90: monitor.orientation = PrAppOrientation_Portrait; break;
        case XCB_RANDR_ROTATION_ROTATE_180: monitor.orientation = PrAppOrientation_LandscapeFlipped; break;
        case XCB_RANDR_ROTATION_ROTATE_270: monitor.orientation = PrAppOrientation_PortraitFlipped; break;
        default: monitor.orientation = PrAppOrientation_Landscape; break;
    }
    const xcb_randr_mode_info_t* modes = xcb_randr_get_screen_resources_current_modes(resources);
    int modeCount = xcb_randr_get_screen_resources_current_modes_length(resources);
    for (int i = 0; i < modeCount; ++i) {
        if (modes[i].id == crtcInfo->mode)
            monitor.refreshRate = rateOf(modes[i]);
    }
    free(crtcInfo);
}

void clearMonitors(X11App* app) {
    for (uint32_t i = 0; i < app->monitors.count; ++i)
        prRawStringReset(&app->monitors.data[i].name);
    app->monitors.clear();
}

// The screen as one display, where RandR reports no monitors.
void addScreen(X11App* app) {
    X11Monitor monitor{};
    monitor.name = prRawStringCopy("Screen");
    monitor.id = idOfName("Screen");
    monitor.width = app->screen->width_in_pixels;
    monitor.height = app->screen->height_in_pixels;
    monitor.refreshRate = 60;
    monitor.primary = true;
    app->monitors.push(monitor);
}

void readMonitors(X11App* app) {
    clearMonitors(app);
    if (app->connection == nullptr)
        return;
    xcb_connection_t* c = app->connection;
    xcb_randr_get_monitors_reply_t* reply = nullptr;
    xcb_randr_get_screen_resources_current_reply_t* resources = nullptr;
    if (app->randr) {
        reply = xcb_randr_get_monitors_reply(c, xcb_randr_get_monitors(c, app->screen->root, 1), nullptr);
        resources = xcb_randr_get_screen_resources_current_reply(c,
            xcb_randr_get_screen_resources_current(c, app->screen->root), nullptr);
    }
    if (reply != nullptr) {
        xcb_randr_monitor_info_iterator_t it = xcb_randr_get_monitors_monitors_iterator(reply);
        for (; it.rem != 0; xcb_randr_monitor_info_next(&it)) {
            const xcb_randr_monitor_info_t* info = it.data;
            X11Monitor monitor{};
            xcb_get_atom_name_reply_t* name = xcb_get_atom_name_reply(c, xcb_get_atom_name(c, info->name), nullptr);
            PrStringView text = "Monitor";
            if (name != nullptr)
                text = PrStringView(xcb_get_atom_name_name(name), size_t(xcb_get_atom_name_name_length(name)));
            monitor.name = prRawStringCopy(text);
            monitor.id = idOfName(text);
            free(name);
            monitor.x = info->x;
            monitor.y = info->y;
            monitor.width = info->width;
            monitor.height = info->height;
            monitor.primary = info->primary != 0;
            monitor.refreshRate = 60;
            if (resources != nullptr && xcb_randr_monitor_info_outputs_length(info) > 0)
                readCrtc(app, monitor, xcb_randr_monitor_info_outputs(info)[0], resources);
            if (monitor.refreshRate <= 0)
                monitor.refreshRate = 60;
            app->monitors.push(monitor);
        }
    }
    free(resources);
    free(reply);
    if (app->monitors.count == 0)
        addScreen(app);
    // The main display comes first: the primary monitor, or the first.
    for (uint32_t i = 1; i < app->monitors.count; ++i) {
        if (app->monitors.data[i].primary) {
            X11Monitor primary = app->monitors.data[i];
            app->monitors.erase(i);
            app->monitors.insert(0, primary);
            break;
        }
    }
}

PrAppDisplayInfo infoOf(X11App* app, const X11Monitor& monitor, bool main) {
    PrAppDisplayInfo info{};
    info.id = monitor.id;
    info.name = appDisplayListAdd(app->displays, monitor.id, prRawStringView(&monitor.name));
    info.display = x11DisplayOf(app);
    float scale = app->scale;
    info.extent = PrVec2{float(monitor.width) / scale, float(monitor.height) / scale};
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    x11WorkArea(app, monitor, &x, &y, &width, &height);
    info.workArea = prRectAt(PrVec2{float(x - monitor.x) / scale, float(y - monitor.y) / scale},
        PrVec2{float(width) / scale, float(height) / scale});
    info.refreshRate = monitor.refreshRate;
    info.orientation = monitor.orientation;
    info.main = main;
    return info;
}

} // namespace

void x11RefreshMonitors(X11App* app) {
    if (!app->monitorsStale && app->monitors.count != 0)
        return;
    app->monitorsStale = false;
    readMonitors(app);
}

void x11ReadScale(X11App* app) {
    app->scale = 1;
    if (app->connection == nullptr)
        return;
    xcb_get_property_reply_t* reply = xcb_get_property_reply(app->connection,
        xcb_get_property(app->connection, 0, app->screen->root, app->atoms[X11Atom_ResourceManager],
            XCB_ATOM_STRING, 0, 1 << 20), nullptr);
    if (reply == nullptr)
        return;
    int length = xcb_get_property_value_length(reply);
    const char* text = static_cast<const char*>(xcb_get_property_value(reply));
    // The resources are lines of `name:\tvalue`.
    const char kName[] = "Xft.dpi:";
    for (int i = 0; i + int(sizeof(kName)) - 1 <= length; ++i) {
        if ((i != 0 && text[i - 1] != '\n') || memcmp(text + i, kName, sizeof(kName) - 1) != 0)
            continue;
        int at = i + int(sizeof(kName)) - 1;
        while (at < length && (text[at] == ' ' || text[at] == '\t'))
            ++at;
        double dpi = 0;
        double fraction = 0;
        double place = 1;
        for (; at < length && ((text[at] >= '0' && text[at] <= '9') || text[at] == '.'); ++at) {
            if (text[at] == '.') {
                place = 0.1;
                continue;
            }
            if (place < 1) {
                fraction += (text[at] - '0') * place;
                place /= 10;
            } else {
                dpi = dpi * 10 + (text[at] - '0');
            }
        }
        dpi += fraction;
        if (dpi >= 48 && dpi <= 960)
            app->scale = float(dpi / 96.0);
        break;
    }
    free(reply);
}

const X11Monitor* PR_NULLABLE x11MonitorAt(X11App* app, int32_t x, int32_t y) {
    x11RefreshMonitors(app);
    const X11Monitor* nearest = nullptr;
    int64_t best = INT64_MAX;
    for (uint32_t i = 0; i < app->monitors.count; ++i) {
        const X11Monitor& monitor = app->monitors.data[i];
        int64_t right = int64_t(monitor.x) + monitor.width;
        int64_t bottom = int64_t(monitor.y) + monitor.height;
        int64_t dx = x < monitor.x ? monitor.x - x : x >= right ? x - right + 1 : 0;
        int64_t dy = y < monitor.y ? monitor.y - y : y >= bottom ? y - bottom + 1 : 0;
        int64_t distance = dx * dx + dy * dy;
        if (distance < best) {
            best = distance;
            nearest = &monitor;
        }
    }
    return nearest;
}

const X11Monitor* PR_NULLABLE x11MonitorOf(X11App* app, PrAppDisplayId id) {
    x11RefreshMonitors(app);
    for (uint32_t i = 0; i < app->monitors.count; ++i) {
        if (app->monitors.data[i].id == id)
            return &app->monitors.data[i];
    }
    return nullptr;
}

void x11WorkArea(X11App* app, const X11Monitor& monitor, int32_t* x, int32_t* y, uint32_t* width, uint32_t* height) {
    *x = monitor.x;
    *y = monitor.y;
    *width = monitor.width;
    *height = monitor.height;
    if (app->connection == nullptr)
        return;
    xcb_get_property_reply_t* reply = xcb_get_property_reply(app->connection,
        xcb_get_property(app->connection, 0, app->screen->root, app->atoms[X11Atom_NetWorkarea], XCB_ATOM_CARDINAL,
            0, 4), nullptr);
    if (reply == nullptr)
        return;
    if (xcb_get_property_value_length(reply) >= int(4 * sizeof(uint32_t))) {
        // The work area of the first desktop spans the screen. A monitor's is its part of it.
        const uint32_t* area = static_cast<const uint32_t*>(xcb_get_property_value(reply));
        int64_t left = int64_t(area[0]) > monitor.x ? int64_t(area[0]) : monitor.x;
        int64_t top = int64_t(area[1]) > monitor.y ? int64_t(area[1]) : monitor.y;
        int64_t right = int64_t(area[0]) + area[2];
        int64_t bottom = int64_t(area[1]) + area[3];
        int64_t monitorRight = int64_t(monitor.x) + monitor.width;
        int64_t monitorBottom = int64_t(monitor.y) + monitor.height;
        right = right < monitorRight ? right : monitorRight;
        bottom = bottom < monitorBottom ? bottom : monitorBottom;
        if (right > left && bottom > top) {
            *x = int32_t(left);
            *y = int32_t(top);
            *width = uint32_t(right - left);
            *height = uint32_t(bottom - top);
        }
    }
    free(reply);
}

PrAppDisplay x11DisplayOf(const X11App* app) {
    PrAppDisplay display = prAppDisplayDefault();
    display.pixelRatio = app->scale;
    return display;
}

uint32_t x11Displays(const PrApp* base, PrAppDisplayInfo* PR_NULLABLE out, uint32_t capacity) {
    X11App* app = const_cast<X11App*>(x11AppOf(base));
    if (app->connection == nullptr)
        return 0;
    x11RefreshMonitors(app);
    for (uint32_t i = 0; i < app->monitors.count && out != nullptr && i < capacity; ++i)
        out[i] = infoOf(app, app->monitors.data[i], i == 0);
    return app->monitors.count;
}

bool x11DisplayInfo(const PrApp* base, PrAppDisplayId id, PrAppDisplayInfo* out) {
    X11App* app = const_cast<X11App*>(x11AppOf(base));
    if (app->connection == nullptr)
        return false;
    x11RefreshMonitors(app);
    for (uint32_t i = 0; i < app->monitors.count; ++i) {
        if (app->monitors.data[i].id == id) {
            *out = infoOf(app, app->monitors.data[i], i == 0);
            return true;
        }
    }
    return false;
}

bool x11PointerPosition(const PrApp* base, PrAppDisplayPosition* out) {
    X11App* app = const_cast<X11App*>(x11AppOf(base));
    if (app->connection == nullptr || app->headless)
        return false;
    xcb_query_pointer_reply_t* reply = xcb_query_pointer_reply(app->connection,
        xcb_query_pointer(app->connection, app->screen->root), nullptr);
    if (reply == nullptr)
        return false;
    *out = x11PositionOfRoot(app, reply->root_x, reply->root_y);
    free(reply);
    return out->display != kPrAppDisplayNone;
}

PrAppDisplayPosition x11PositionOfRoot(X11App* app, int32_t x, int32_t y) {
    const X11Monitor* monitor = x11MonitorAt(app, x, y);
    if (monitor == nullptr)
        return PrAppDisplayPosition{};
    return PrAppDisplayPosition{
        .display = monitor->id,
        .position = PrVec2{float(x - monitor->x) / app->scale, float(y - monitor->y) / app->scale},
    };
}

bool x11RootOfPosition(X11App* app, const PrAppDisplayPosition& position, int32_t* x, int32_t* y) {
    const X11Monitor* monitor = x11MonitorOf(app, position.display);
    if (monitor == nullptr)
        return false;
    *x = monitor->x + int32_t(position.position.x * app->scale + 0.5f);
    *y = monitor->y + int32_t(position.position.y * app->scale + 0.5f);
    return true;
}

} // namespace pr_impl
