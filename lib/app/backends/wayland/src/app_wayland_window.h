// The Wayland backend's windows: their surfaces and roles, their scale, their frames, and what the compositor
// configures of them.

#pragma once

#include "app/backends/wayland/src/app_wayland.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The window functions of the application's and the windows' function tables.
PrStatus waylandWindowCreate(PrApp* base, const PrAppWindowDesc* desc, PrAppWindow* PR_NULLABLE* PR_NONNULL out);
void waylandWindowDestroy(PrAppWindow* base);
PrAppFrame waylandFrameState(PrAppWindow* base);
void waylandRequestFrame(PrAppWindow* base);
void waylandSetHidden(PrApp* base, bool hidden);
PrAppWindowState waylandState(const PrAppWindow* base);
void waylandSetState(PrAppWindow* base, PrAppWindowState wanted);

// The scale of the window's content, from the compositor's preference or its outputs.
float waylandScaleOf(const WaylandWindow* window);

// Runs the frames that are due, and returns the earliest time that a frame is due without the compositor, or a negative
// time if none is.
void waylandRunDueFrames(WaylandApp* app);
PrClockTime waylandFrameDeadline(const WaylandApp* app);

// Delivers CloseRequested to the popups that show, but for `except` and the windows that it belongs to.
void waylandClosePopups(WaylandApp* app, WaylandWindow* PR_NULLABLE except);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
