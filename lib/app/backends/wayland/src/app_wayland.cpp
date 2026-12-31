// The Wayland application backend: the application, its connection to the compositor and the globals that it binds, and
// its loop.

#include "app/backends/wayland/src/app_wayland.h"

#include "app/backends/shared/src/app_shared_freedesktop.h"
#include "app/backends/wayland/src/app_wayland_data.h"
#include "app/backends/wayland/src/app_wayland_display.h"
#include "app/backends/wayland/src/app_wayland_input.h"
#include "app/backends/wayland/src/app_wayland_window.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace pr_impl {

namespace {

// The highest versions of the globals that the backend speaks.
constexpr uint32_t kCompositorVersion = 6;
constexpr uint32_t kSeatVersion = 7;
constexpr uint32_t kOutputVersion = 4;
constexpr uint32_t kLayerShellVersion = 4;

uint32_t versionOf(uint32_t offered, uint32_t spoken) {
    return offered < spoken ? offered : spoken;
}

void wmBasePing(void*, xdg_wm_base* base, uint32_t serial) {
    xdg_wm_base_pong(base, serial);
}

constexpr xdg_wm_base_listener kWmBaseListener = {.ping = wmBasePing};

void seatCapabilities(void* data, wl_seat*, uint32_t capabilities) {
    waylandSeatCapabilities(static_cast<WaylandApp*>(data), capabilities);
}

void seatName(void*, wl_seat*, const char*) {
}

constexpr wl_seat_listener kSeatListener = {.capabilities = seatCapabilities, .name = seatName};

void registryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    if (strcmp(interface, wl_compositor_interface.name) == 0) {
        app->compositorVersion = versionOf(version, kCompositorVersion);
        app->compositor = static_cast<wl_compositor*>(
            wl_registry_bind(registry, name, &wl_compositor_interface, app->compositorVersion));
    } else if (strcmp(interface, wl_shm_interface.name) == 0) {
        app->shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
    } else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
        app->wmBase = static_cast<xdg_wm_base*>(wl_registry_bind(registry, name, &xdg_wm_base_interface, 1));
        xdg_wm_base_add_listener(app->wmBase, &kWmBaseListener, app);
    } else if (strcmp(interface, wp_viewporter_interface.name) == 0) {
        app->viewporter = static_cast<wp_viewporter*>(wl_registry_bind(registry, name, &wp_viewporter_interface, 1));
    } else if (strcmp(interface, wp_fractional_scale_manager_v1_interface.name) == 0) {
        app->fractionalScale = static_cast<wp_fractional_scale_manager_v1*>(
            wl_registry_bind(registry, name, &wp_fractional_scale_manager_v1_interface, 1));
    } else if (strcmp(interface, zwp_pointer_constraints_v1_interface.name) == 0) {
        app->constraints = static_cast<zwp_pointer_constraints_v1*>(
            wl_registry_bind(registry, name, &zwp_pointer_constraints_v1_interface, 1));
    } else if (strcmp(interface, zwp_relative_pointer_manager_v1_interface.name) == 0) {
        app->relativePointers = static_cast<zwp_relative_pointer_manager_v1*>(
            wl_registry_bind(registry, name, &zwp_relative_pointer_manager_v1_interface, 1));
    } else if (strcmp(interface, xdg_activation_v1_interface.name) == 0) {
        app->activation = static_cast<xdg_activation_v1*>(wl_registry_bind(registry, name, &xdg_activation_v1_interface, 1));
    } else if (strcmp(interface, zxdg_output_manager_v1_interface.name) == 0) {
        app->outputManager = static_cast<zxdg_output_manager_v1*>(
            wl_registry_bind(registry, name, &zxdg_output_manager_v1_interface, versionOf(version, 3)));
        waylandOutputsDescribe(app);
    } else if (strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
        app->layerShellVersion = versionOf(version, kLayerShellVersion);
        app->layerShell = static_cast<zwlr_layer_shell_v1*>(
            wl_registry_bind(registry, name, &zwlr_layer_shell_v1_interface, app->layerShellVersion));
    } else if (strcmp(interface, wl_data_device_manager_interface.name) == 0) {
        app->dataManager = static_cast<wl_data_device_manager*>(
            wl_registry_bind(registry, name, &wl_data_device_manager_interface, versionOf(version, 3)));
        waylandDataStart(app);
    } else if (strcmp(interface, wl_seat_interface.name) == 0 && app->seat == nullptr) {
        app->seatVersion = versionOf(version, kSeatVersion);
        app->seat = static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, app->seatVersion));
        wl_seat_add_listener(app->seat, &kSeatListener, app);
        waylandDataStart(app);
    } else if (strcmp(interface, wl_output_interface.name) == 0) {
        waylandOutputAdded(app, name, versionOf(version, kOutputVersion));
    }
}

void registryGlobalRemove(void* data, wl_registry*, uint32_t name) {
    waylandOutputRemoved(static_cast<WaylandApp*>(data), name);
}

constexpr wl_registry_listener kRegistryListener = {.global = registryGlobal, .global_remove = registryGlobalRemove};

// libdecor reports that the compositor or a frame broke its protocol, after which its frames do not work.
void decorError(libdecor*, libdecor_error, const char* message) {
    fprintf(stderr, "libdecor: %s\n", message);
}

libdecor_interface kDecorInterface = {.error = decorError};

// Returns whether the environment has what names a compositor's socket. wl_display_connect also fails without it, but
// reports an error, and a system that has no Wayland session is no error.
bool environmentNamesDisplay(void) {
    const char* display = getenv("WAYLAND_DISPLAY");
    return getenv("XDG_RUNTIME_DIR") != nullptr || getenv("WAYLAND_SOCKET") != nullptr ||
        (display != nullptr && display[0] == '/');
}

bool connect(WaylandApp* app) {
    if (!environmentNamesDisplay())
        return false;
    app->display = wl_display_connect(nullptr);
    if (app->display == nullptr)
        return false;
    app->registry = wl_display_get_registry(app->display);
    wl_registry_add_listener(app->registry, &kRegistryListener, app);
    // The first roundtrip announces the globals, and the second the first events of those that were bound, such as the
    // outputs' modes and the seat's capabilities.
    wl_display_roundtrip(app->display);
    wl_display_roundtrip(app->display);
    if (app->compositor == nullptr || app->wmBase == nullptr || app->compositorVersion < 3)
        return false;
    // The toplevels are libdecor's frames, which a compositor without decorations of its own needs. A headless
    // application shows no windows, and needs none.
    if (app->headless)
        return true;
    app->decor = libdecor_new(app->display, &kDecorInterface);
    return app->decor != nullptr;
}

void disconnect(WaylandApp* app) {
    if (app->display == nullptr)
        return;
    waylandDataReset(app);
    if (app->dataManager != nullptr)
        wl_data_device_manager_destroy(app->dataManager);
    waylandInputReset(app);
    waylandOutputsReset(app);
    if (app->decor != nullptr)
        libdecor_unref(app->decor);
    if (app->seat != nullptr)
        wl_seat_destroy(app->seat);
    if (app->outputManager != nullptr)
        zxdg_output_manager_v1_destroy(app->outputManager);
    // The layer shell's destroy request came in its version 3; an older one is only forgotten.
    if (app->layerShell != nullptr && app->layerShellVersion >= ZWLR_LAYER_SHELL_V1_DESTROY_SINCE_VERSION)
        zwlr_layer_shell_v1_destroy(app->layerShell);
    else if (app->layerShell != nullptr)
        wl_proxy_destroy(reinterpret_cast<wl_proxy*>(app->layerShell));
    if (app->activation != nullptr)
        xdg_activation_v1_destroy(app->activation);
    if (app->relativePointers != nullptr)
        zwp_relative_pointer_manager_v1_destroy(app->relativePointers);
    if (app->constraints != nullptr)
        zwp_pointer_constraints_v1_destroy(app->constraints);
    if (app->fractionalScale != nullptr)
        wp_fractional_scale_manager_v1_destroy(app->fractionalScale);
    if (app->viewporter != nullptr)
        wp_viewporter_destroy(app->viewporter);
    if (app->wmBase != nullptr)
        xdg_wm_base_destroy(app->wmBase);
    if (app->shm != nullptr)
        wl_shm_destroy(app->shm);
    if (app->compositor != nullptr)
        wl_compositor_destroy(app->compositor);
    if (app->registry != nullptr)
        wl_registry_destroy(app->registry);
    wl_display_flush(app->display);
    wl_display_disconnect(app->display);
    app->display = nullptr;
}

// Waits for the compositor's events, the wake descriptor, the timers and the frames that are due, and dispatches what
// arrived. The events are read before any callback runs, as Wayland's reading of a display that one thread prepared
// waits for that thread.
void waitAndDispatch(WaylandApp* app) {
    wl_display* display = app->display;
    while (wl_display_prepare_read(display) != 0)
        wl_display_dispatch_pending(display);
    // A full socket keeps what is left to send, which goes once the compositor reads.
    if (wl_display_flush(display) < 0 && errno != EAGAIN) {
        wl_display_cancel_read(display);
        PrAppEvent event{};
        event.kind = PrAppEventKind_QuitRequested;
        event.time = appLinuxNow();
        event.quit.sessionEnding = true;
        appLinuxDeliver(app, nullptr, event);
        appLinuxStop(app);
        return;
    }
    PrClockTime deadline = prClockTimeEarliest(waylandFrameDeadline(app), waylandRepeatDeadline(app));
    struct pollfd fds[3];
    uint32_t count = 0;
    fds[count++] = pollfd{.fd = wl_display_get_fd(display), .events = POLLIN, .revents = 0};
    int decorFd = app->decor != nullptr ? libdecor_get_fd(app->decor) : -1;
    if (decorFd >= 0 && decorFd != fds[0].fd)
        fds[count++] = pollfd{.fd = decorFd, .events = POLLIN, .revents = 0};
    uint32_t transfer = count;
    count += waylandDataPoll(app, fds + count);
    bool woken = appLinuxWait(app, fds, count, deadline);
    if ((fds[0].revents & POLLIN) != 0)
        wl_display_read_events(display);
    else
        wl_display_cancel_read(display);
    wl_display_dispatch_pending(display);
    if (app->decor != nullptr)
        libdecor_dispatch(app->decor, 0);
    waylandInputSettle(app);
    waylandDataService(app, transfer < count && (fds[transfer].revents & (POLLIN | POLLHUP)) != 0);
    if (wl_display_get_error(display) != 0) {
        PrAppEvent event{};
        event.kind = PrAppEventKind_QuitRequested;
        event.time = appLinuxNow();
        event.quit.sessionEnding = true;
        appLinuxDeliver(app, nullptr, event);
        appLinuxStop(app);
        return;
    }
    appLinuxService(app, woken);
}

void run(PrApp* base, PrAppHandler handler) {
    WaylandApp* app = waylandAppOf(base);
    if (!appLinuxRunStart(app, handler)) {
        appLinuxRunFinish(app);
        return;
    }
    waylandLifecycleMayChange(app);
    while (app->running) {
        if (app->displaysChanged) {
            app->displaysChanged = false;
            // The names that the last event's displays had stay valid until this event, which may change them.
            appDisplayListReset(app->displays);
            appLinuxDeliverKind(app, PrAppEventKind_DisplaysChanged);
        }
        waylandRepeatKeys(app);
        if (!app->running)
            break;
        waylandRunDueFrames(app);
        if (!app->running)
            break;
        waitAndDispatch(app);
    }
    appLinuxRunFinish(app);
    waylandLifecycleMayChange(app);
    wl_display_flush(app->display);
}

void destroy(PrApp* base) {
    WaylandApp* app = waylandAppOf(base);
    disconnect(app);
    appLinuxAppReset(app);
    prMemoryFree(app);
}

} // namespace

WaylandApp* waylandAppOf(PrApp* app) {
    return static_cast<WaylandApp*>(app);
}

const WaylandApp* waylandAppOf(const PrApp* app) {
    return static_cast<const WaylandApp*>(app);
}

WaylandWindow* PR_NULLABLE waylandWindowOf(WaylandApp* app, wl_surface* PR_NULLABLE surface) {
    if (surface == nullptr)
        return nullptr;
    for (uint32_t i = 0; i < app->windows.count; ++i) {
        WaylandWindow* window = static_cast<WaylandWindow*>(app->windows.data[i]);
        if (window->surface == surface)
            return window;
    }
    return nullptr;
}

// Active while one of the windows has the keyboard, Background while none shows, and Inactive otherwise.
void waylandLifecycleMayChange(WaylandApp* app) {
    PrAppLifecycle lifecycle = PrAppLifecycle_Background;
    if (app->running && !app->headless) {
        for (uint32_t i = 0; i < app->windows.count; ++i) {
            const WaylandWindow* window = static_cast<const WaylandWindow*>(app->windows.data[i]);
            if (window->active) {
                lifecycle = PrAppLifecycle_Active;
                break;
            }
            if (window->shown && window->configured)
                lifecycle = PrAppLifecycle_Inactive;
        }
    }
    appLinuxSetLifecycle(app, lifecycle);
}

} // namespace pr_impl

using namespace pr_impl;

PrApp* PR_NULLABLE prAppWaylandCreate(const PrAppOptions* options) {
    WaylandApp* app = allocZeroed<WaylandApp>();
    appLinuxAppInit(app, options, waylandFrameState);
    app->transferFd = -1;
    if (!connect(app)) {
        disconnect(app);
        appLinuxAppReset(app);
        prMemoryFree(app);
        return nullptr;
    }
    app->destroyFn = destroy;
    app->runFn = run;
    app->windowCreateFn = waylandWindowCreate;
    app->displaysFn = waylandDisplays;
    app->displayInfoFn = waylandDisplayInfo;
    app->setHiddenFn = waylandSetHidden;
    app->openUrlFn = appLinuxOpenUrl;
    app->revealPathFn = appLinuxRevealPath;
    app->trashPathFn = appLinuxTrashPath;
    app->dataReadFn = waylandDataRead;
    app->dataWriteFn = waylandDataWrite;
    return app;
}
