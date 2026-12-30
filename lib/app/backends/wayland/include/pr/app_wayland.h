// The Wayland application backend: Wayland surfaces in xdg-shell's roles, and a loop that waits on the compositor's
// connection.
//
// A window's surface is a PrSurfaceWayland. Its frames are paced by the compositor's frame callbacks. A Normal or
// Dialog window is a toplevel that libdecor decorates, where the compositor draws no decoration of its own, and a Popup
// is an xdg_popup of its parent. Wayland does not tell a client where its windows are on the displays, so windows
// report no position, and the pointer's position is known only over a window.

#pragma once

#include "pr/app.h"
#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates an application whose windows are Wayland surfaces of the compositor that WAYLAND_DISPLAY names. Returns null
// if the compositor cannot be reached, or lacks xdg-shell.
PrApp* PR_NULLABLE prAppWaylandCreate(const PrAppOptions* options);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
