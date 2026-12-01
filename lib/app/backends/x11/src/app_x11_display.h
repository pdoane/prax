// The X11 backend's displays: RandR's monitors, and the scale of Xft.dpi, which every display shares.

#pragma once

#include "app/backends/x11/src/app_x11.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Reads the monitors again if they changed.
void x11RefreshMonitors(X11App* app);

// Reads the scale from Xft.dpi.
void x11ReadScale(X11App* app);

// Returns the monitor that holds the root point, or the nearest one, or null if there are none.
const X11Monitor* PR_NULLABLE x11MonitorAt(X11App* app, int32_t x, int32_t y);
const X11Monitor* PR_NULLABLE x11MonitorOf(X11App* app, PrAppDisplayId id);

// The work area of a monitor in root pixels: its area less what _NET_WORKAREA leaves out.
void x11WorkArea(X11App* app, const X11Monitor& monitor, int32_t* x, int32_t* y, uint32_t* width, uint32_t* height);

// The display parameters of a monitor, for frames.
PrAppDisplay x11DisplayOf(const X11App* app);

// The display functions of the application's function table.
uint32_t x11Displays(const PrApp* base, PrAppDisplayInfo* PR_NULLABLE out, uint32_t capacity);
bool x11DisplayInfo(const PrApp* base, PrAppDisplayId id, PrAppDisplayInfo* out);
bool x11PointerPosition(const PrApp* base, PrAppDisplayPosition* out);

// Converts a root point to a display position, and back.
PrAppDisplayPosition x11PositionOfRoot(X11App* app, int32_t x, int32_t y);
bool x11RootOfPosition(X11App* app, const PrAppDisplayPosition& position, int32_t* x, int32_t* y);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
