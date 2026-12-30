// The X11 application backend: the application, its connection and loop, and the dispatch of the server's events.

#include "app/backends/x11/src/app_x11.h"

#include "app/backends/shared/src/app_shared_freedesktop.h"
#include "app/backends/x11/src/app_x11_data.h"
#include "app/backends/x11/src/app_x11_display.h"
#include "app/backends/x11/src/app_x11_input.h"
#include "app/backends/x11/src/app_x11_window.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

namespace pr_impl {

namespace {

constexpr const char* kAtomNames[X11Atom_Count] = {
    "WM_PROTOCOLS",
    "WM_DELETE_WINDOW",
    "WM_CHANGE_STATE",
    "WM_STATE",
    "UTF8_STRING",
    "_NET_WM_NAME",
    "_NET_WM_ICON_NAME",
    "_NET_WM_PID",
    "_NET_WM_PING",
    "_NET_WM_ICON",
    "_NET_WM_STATE",
    "_NET_WM_STATE_MAXIMIZED_VERT",
    "_NET_WM_STATE_MAXIMIZED_HORZ",
    "_NET_WM_STATE_FULLSCREEN",
    "_NET_WM_STATE_HIDDEN",
    "_NET_WM_STATE_ABOVE",
    "_NET_WM_STATE_MODAL",
    "_NET_WM_STATE_DEMANDS_ATTENTION",
    "_NET_WM_STATE_SKIP_TASKBAR",
    "_NET_WM_STATE_SKIP_PAGER",
    "_NET_WM_STATE_FOCUSED",
    "_NET_WM_WINDOW_TYPE",
    "_NET_WM_WINDOW_TYPE_NORMAL",
    "_NET_WM_WINDOW_TYPE_DIALOG",
    "_NET_WM_WINDOW_TYPE_POPUP_MENU",
    "_NET_WM_WINDOW_TYPE_UTILITY",
    "_NET_WM_WINDOW_OPACITY",
    "_NET_WM_MOVERESIZE",
    "_NET_ACTIVE_WINDOW",
    "_NET_WORKAREA",
    "_NET_FRAME_EXTENTS",
    "_NET_WM_CM_S0",
    "_MOTIF_WM_HINTS",
    "RESOURCE_MANAGER",
    "CLIPBOARD",
    "PRIMARY",
    "TARGETS",
    "INCR",
    "text/plain",
    "text/plain;charset=utf-8",
    "text/html",
    "text/uri-list",
    "PR_SELECTION",
};

void internAtoms(X11App* app) {
    xcb_intern_atom_cookie_t cookies[X11Atom_Count];
    for (uint32_t i = 0; i < X11Atom_Count; ++i)
        cookies[i] = xcb_intern_atom(app->connection, 0, uint16_t(strlen(kAtomNames[i])), kAtomNames[i]);
    for (uint32_t i = 0; i < X11Atom_Count; ++i) {
        xcb_intern_atom_reply_t* reply = xcb_intern_atom_reply(app->connection, cookies[i], nullptr);
        app->atoms[i] = reply != nullptr ? reply->atom : XCB_ATOM_NONE;
        free(reply);
    }
}

// Finds a 32-bit TrueColor visual of the screen, whose alpha a compositing manager composes, and makes its colormap.
void findAlphaVisual(X11App* app) {
    xcb_depth_iterator_t depths = xcb_screen_allowed_depths_iterator(app->screen);
    for (; depths.rem != 0; xcb_depth_next(&depths)) {
        if (depths.data->depth != 32)
            continue;
        xcb_visualtype_iterator_t visuals = xcb_depth_visuals_iterator(depths.data);
        for (; visuals.rem != 0; xcb_visualtype_next(&visuals)) {
            if (visuals.data->_class != XCB_VISUAL_CLASS_TRUE_COLOR)
                continue;
            app->alphaVisual = visuals.data->visual_id;
            app->alphaColormap = xcb_generate_id(app->connection);
            xcb_create_colormap(app->connection, XCB_COLORMAP_ALLOC_NONE, app->alphaColormap, app->screen->root,
                app->alphaVisual);
            return;
        }
    }
}

// Reads whether a compositing manager runs: one owns _NET_WM_CM_S0.
void readComposited(X11App* app) {
    xcb_get_selection_owner_reply_t* reply = xcb_get_selection_owner_reply(app->connection,
        xcb_get_selection_owner(app->connection, app->atoms[X11Atom_NetWmCmS0]), nullptr);
    app->composited = reply != nullptr && reply->owner != XCB_WINDOW_NONE;
    free(reply);
}

void startExtensions(X11App* app) {
    xcb_connection_t* c = app->connection;
    xcb_prefetch_extension_data(c, &xcb_randr_id);
    xcb_prefetch_extension_data(c, &xcb_present_id);
    xcb_prefetch_extension_data(c, &xcb_xfixes_id);
    const xcb_query_extension_reply_t* randr = xcb_get_extension_data(c, &xcb_randr_id);
    if (randr != nullptr && randr->present) {
        xcb_randr_query_version_reply_t* version = xcb_randr_query_version_reply(c, xcb_randr_query_version(c, 1, 5), nullptr);
        // Monitors came with RandR 1.5.
        app->randr = version != nullptr && (version->major_version > 1 || version->minor_version >= 5);
        free(version);
        app->randrEvent = randr->first_event;
        if (app->randr)
            xcb_randr_select_input(c, app->screen->root,
                XCB_RANDR_NOTIFY_MASK_SCREEN_CHANGE | XCB_RANDR_NOTIFY_MASK_OUTPUT_CHANGE |
                    XCB_RANDR_NOTIFY_MASK_CRTC_CHANGE);
    }
    const xcb_query_extension_reply_t* present = xcb_get_extension_data(c, &xcb_present_id);
    if (present != nullptr && present->present) {
        xcb_present_query_version_reply_t* version =
            xcb_present_query_version_reply(c, xcb_present_query_version(c, 1, 0), nullptr);
        app->present = version != nullptr;
        free(version);
        app->presentOpcode = present->major_opcode;
    }
    const xcb_query_extension_reply_t* xfixes = xcb_get_extension_data(c, &xcb_xfixes_id);
    if (xfixes != nullptr && xfixes->present) {
        xcb_xfixes_query_version_reply_t* version = xcb_xfixes_query_version_reply(c, xcb_xfixes_query_version(c, 5, 0), nullptr);
        // XFixes 2 shapes a window's input with a region.
        app->xfixes = version != nullptr && version->major_version >= 2;
        free(version);
        app->xfixesEvent = xfixes->first_event;
    }
}

bool connect(X11App* app) {
    int screenIndex = 0;
    xcb_connection_t* connection = xcb_connect(nullptr, &screenIndex);
    if (xcb_connection_has_error(connection)) {
        xcb_disconnect(connection);
        return false;
    }
    app->connection = connection;
    const xcb_setup_t* setup = xcb_get_setup(connection);
    xcb_screen_iterator_t screens = xcb_setup_roots_iterator(setup);
    for (int i = 0; i < screenIndex && screens.rem != 0; ++i)
        xcb_screen_next(&screens);
    app->screen = screens.data;
    internAtoms(app);
    startExtensions(app);
    findAlphaVisual(app);
    readComposited(app);
    x11ReadScale(app);
    // The root reports changes of its properties: the resources that hold Xft.dpi, and the work area.
    uint32_t rootEvents = XCB_EVENT_MASK_PROPERTY_CHANGE;
    xcb_change_window_attributes(connection, app->screen->root, XCB_CW_EVENT_MASK, &rootEvents);
    app->helper = xcb_generate_id(connection);
    uint32_t helperEvents = XCB_EVENT_MASK_PROPERTY_CHANGE;
    xcb_create_window(connection, XCB_COPY_FROM_PARENT, app->helper, app->screen->root, -1, -1, 1, 1, 0,
        XCB_WINDOW_CLASS_INPUT_ONLY, XCB_COPY_FROM_PARENT, XCB_CW_EVENT_MASK, &helperEvents);
    xcb_cursor_context_new(connection, app->screen, &app->cursors);
    x11KeyboardStart(app);
    x11PointerStart(app);
    x11ClipboardStart(app);
    app->monitorsStale = true;
    xcb_flush(connection);
    return true;
}

void disconnect(X11App* app) {
    if (app->connection == nullptr)
        return;
    x11CursorsReset(app);
    if (app->cursors != nullptr)
        xcb_cursor_context_free(app->cursors);
    app->cursors = nullptr;
    if (app->helper != XCB_WINDOW_NONE)
        xcb_destroy_window(app->connection, app->helper);
    if (app->alphaColormap != 0)
        xcb_free_colormap(app->connection, app->alphaColormap);
    xcb_flush(app->connection);
    xcb_disconnect(app->connection);
    app->connection = nullptr;
}

void handleEvent(X11App* app, xcb_generic_event_t* event) {
    uint8_t type = event->response_type & 0x7F;
    if (app->xkbEvent != 0 && type == app->xkbEvent) {
        x11XkbEvent(app, event);
        return;
    }
    if (app->xfixes && type == app->xfixesEvent + XCB_XFIXES_SELECTION_NOTIFY) {
        x11SelectionOwner(app, event);
        return;
    }
    if (app->randr && (type == app->randrEvent + XCB_RANDR_SCREEN_CHANGE_NOTIFY ||
            type == app->randrEvent + XCB_RANDR_NOTIFY)) {
        if (!app->monitorsStale) {
            app->monitorsStale = true;
            // The names that the last event's displays had stay valid until this event, which may change them.
            appDisplayListReset(app->displays);
            appLinuxDeliverKind(app, PrAppEventKind_DisplaysChanged);
        }
        return;
    }
    switch (type) {
        case XCB_KEY_PRESS:
            x11KeyEvent(app, reinterpret_cast<xcb_key_press_event_t*>(event), true);
            break;
        case XCB_KEY_RELEASE:
            x11KeyEvent(app, reinterpret_cast<xcb_key_press_event_t*>(event), false);
            break;
        case XCB_BUTTON_PRESS:
            x11ButtonEvent(app, reinterpret_cast<xcb_button_press_event_t*>(event), true);
            break;
        case XCB_BUTTON_RELEASE:
            x11ButtonEvent(app, reinterpret_cast<xcb_button_press_event_t*>(event), false);
            break;
        case XCB_MOTION_NOTIFY:
            x11MotionEvent(app, reinterpret_cast<xcb_motion_notify_event_t*>(event));
            break;
        case XCB_ENTER_NOTIFY:
            x11CrossingEvent(app, reinterpret_cast<xcb_enter_notify_event_t*>(event), true);
            break;
        case XCB_LEAVE_NOTIFY:
            x11CrossingEvent(app, reinterpret_cast<xcb_enter_notify_event_t*>(event), false);
            break;
        case XCB_FOCUS_IN:
            x11FocusEvent(app, reinterpret_cast<xcb_focus_in_event_t*>(event), true);
            break;
        case XCB_FOCUS_OUT:
            x11FocusEvent(app, reinterpret_cast<xcb_focus_in_event_t*>(event), false);
            break;
        case XCB_EXPOSE:
            x11Expose(app, reinterpret_cast<xcb_expose_event_t*>(event)->window);
            break;
        case XCB_CONFIGURE_NOTIFY:
            x11ConfigureNotify(app, reinterpret_cast<xcb_configure_notify_event_t*>(event));
            break;
        case XCB_MAP_NOTIFY:
            x11MapChanged(app, reinterpret_cast<xcb_map_notify_event_t*>(event)->window, true);
            break;
        case XCB_UNMAP_NOTIFY:
            x11MapChanged(app, reinterpret_cast<xcb_unmap_notify_event_t*>(event)->window, false);
            break;
        case XCB_PROPERTY_NOTIFY: {
            xcb_property_notify_event_t* property = reinterpret_cast<xcb_property_notify_event_t*>(event);
            if (property->window == app->helper) {
                x11SelectionProperty(app, property);
            } else if (property->window == app->screen->root) {
                if (property->atom == app->atoms[X11Atom_ResourceManager]) {
                    float before = app->scale;
                    x11ReadScale(app);
                    if (before != app->scale) {
                        for (uint32_t i = 0; i < app->windows.count; ++i)
                            x11RequestFrame(app->windows.data[i]);
                    }
                }
            } else {
                x11PropertyNotify(app, property);
            }
            break;
        }
        case XCB_CLIENT_MESSAGE:
            x11ClientMessage(app, reinterpret_cast<xcb_client_message_event_t*>(event));
            break;
        case XCB_SELECTION_REQUEST:
            x11SelectionRequest(app, reinterpret_cast<xcb_selection_request_event_t*>(event));
            break;
        case XCB_SELECTION_NOTIFY:
            x11SelectionNotify(app, reinterpret_cast<xcb_selection_notify_event_t*>(event));
            break;
        case XCB_SELECTION_CLEAR:
            x11SelectionClear(app, reinterpret_cast<xcb_selection_clear_event_t*>(event));
            break;
        case XCB_GE_GENERIC: {
            xcb_ge_generic_event_t* generic = reinterpret_cast<xcb_ge_generic_event_t*>(event);
            if (app->present && generic->extension == app->presentOpcode)
                x11PresentEvent(app, generic);
            else if (app->xinput && generic->extension == app->xinputOpcode)
                x11InputEvent(app, generic);
            break;
        }
        default:
            break;
    }
}

// Handles the events that wait, as the loop takes each.
void drainEvents(X11App* app) {
    while (app->running && app->connection != nullptr) {
        xcb_generic_event_t* event = xcb_poll_for_event(app->connection);
        if (event == nullptr)
            break;
        handleEvent(app, event);
        free(event);
    }
}

void run(PrApp* base, PrAppHandler handler) {
    X11App* app = x11AppOf(base);
    if (!appLinuxRunStart(app, handler)) {
        appLinuxRunFinish(app);
        x11HotkeysReset(app);
        return;
    }
    x11LifecycleMayChange(app);
    while (app->running) {
        drainEvents(app);
        if (!app->running)
            break;
        x11RunDueFrames(app);
        if (!app->running)
            break;
        PrClockTime now = appLinuxNow();
        x11TransferService(app, now);
        struct pollfd fds[1];
        uint32_t count = 0;
        if (app->connection != nullptr) {
            xcb_flush(app->connection);
            if (xcb_connection_has_error(app->connection)) {
                // The server is gone, and with it the windows: the session ends.
                PrAppEvent event{};
                event.kind = PrAppEventKind_QuitRequested;
                event.time = now;
                event.quit.sessionEnding = true;
                appLinuxDeliver(app, nullptr, event);
                appLinuxStop(app);
                break;
            }
            fds[0] = pollfd{.fd = xcb_get_file_descriptor(app->connection), .events = POLLIN, .revents = 0};
            count = 1;
        }
        // An event that a reply's read queued waits in xcb's queue, not on the descriptor.
        PrClockTime deadline = x11FrameDeadline(app);
        if (app->connection != nullptr) {
            xcb_generic_event_t* queued = xcb_poll_for_queued_event(app->connection);
            if (queued != nullptr) {
                handleEvent(app, queued);
                free(queued);
                continue;
            }
        }
        deadline = prClockTimeEarliest(deadline, x11TransferDeadline(app));
        appLinuxPoll(app, count != 0 ? fds : nullptr, count, deadline);
    }
    appLinuxRunFinish(app);
    x11HotkeysReset(app);
    x11LifecycleMayChange(app);
}

void destroy(PrApp* base) {
    X11App* app = x11AppOf(base);
    for (uint32_t i = 0; i < app->monitors.count; ++i)
        prRawStringReset(&app->monitors.data[i].name);
    app->monitors.reset();
    app->scrollAxes.reset();
    x11ClipboardReset(app);
    disconnect(app);
    appLinuxAppReset(app);
    prMemoryFree(app);
}

} // namespace

X11App* x11AppOf(PrApp* app) {
    return static_cast<X11App*>(app);
}

const X11App* x11AppOf(const PrApp* app) {
    return static_cast<const X11App*>(app);
}

X11Window* PR_NULLABLE x11WindowOf(X11App* app, xcb_window_t id) {
    if (id == XCB_WINDOW_NONE)
        return nullptr;
    for (uint32_t i = 0; i < app->windows.count; ++i) {
        X11Window* window = static_cast<X11Window*>(app->windows.data[i]);
        if (window->window == id)
            return window;
    }
    return nullptr;
}

void x11SendRootMessage(X11App* app, xcb_window_t window, xcb_atom_t type, uint32_t d0, uint32_t d1, uint32_t d2,
        uint32_t d3, uint32_t d4) {
    xcb_client_message_event_t message{};
    message.response_type = XCB_CLIENT_MESSAGE;
    message.format = 32;
    message.window = window;
    message.type = type;
    message.data.data32[0] = d0;
    message.data.data32[1] = d1;
    message.data.data32[2] = d2;
    message.data.data32[3] = d3;
    message.data.data32[4] = d4;
    xcb_send_event(app->connection, 0, app->screen->root,
        XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
        reinterpret_cast<const char*>(&message));
}

// Active while one of the windows has the keyboard, Background while none shows, and Inactive otherwise.
void x11LifecycleMayChange(X11App* app) {
    PrAppLifecycle lifecycle = PrAppLifecycle_Background;
    if (app->running && !app->headless) {
        for (uint32_t i = 0; i < app->windows.count; ++i) {
            const X11Window* window = static_cast<const X11Window*>(app->windows.data[i]);
            if (window->active) {
                lifecycle = PrAppLifecycle_Active;
                break;
            }
            if (window->mapped && !window->minimized)
                lifecycle = PrAppLifecycle_Inactive;
        }
    }
    appLinuxSetLifecycle(app, lifecycle);
}

} // namespace pr_impl

using namespace pr_impl;

PrApp* PR_NULLABLE prAppX11Create(const PrAppOptions* options) {
    X11App* app = allocZeroed<X11App>();
    appLinuxAppInit(app, options, x11FrameState);
    app->scale = 1;
    if (!connect(app) && !options->headless) {
        appLinuxAppReset(app);
        prMemoryFree(app);
        return nullptr;
    }
    app->destroyFn = destroy;
    app->runFn = run;
    app->windowCreateFn = x11WindowCreate;
    app->displaysFn = x11Displays;
    app->displayInfoFn = x11DisplayInfo;
    app->pointerPositionFn = x11PointerPosition;
    app->setHiddenFn = x11SetHidden;
    app->openUrlFn = appLinuxOpenUrl;
    app->revealPathFn = appLinuxRevealPath;
    app->trashPathFn = appLinuxTrashPath;
    app->dataReadFn = x11DataRead;
    app->dataWriteFn = x11DataWrite;
    app->hotkeyRegisterFn = x11HotkeyRegister;
    app->hotkeyUnregisterFn = x11HotkeyUnregister;
    return app;
}
