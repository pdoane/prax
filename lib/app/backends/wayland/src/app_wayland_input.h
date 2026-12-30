// The Wayland backend's input: the seat's pointer and keyboard, the keys' repeats, the cursors, the pointer's
// constraints, and a custom title bar's regions.

#pragma once

#include "app/backends/wayland/src/app_wayland.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Takes or drops the seat's pointer and keyboard as its capabilities change.
void waylandSeatCapabilities(WaylandApp* app, uint32_t capabilities);
void waylandInputReset(WaylandApp* app);

// Repeats the key that is held, if its next repeat is due, and returns when the next is, or a negative time.
void waylandRepeatKeys(WaylandApp* app);
PrClockTime waylandRepeatDeadline(const WaylandApp* app);

// Shows the window's cursor where the pointer is over it.
void waylandApplyCursor(AppLinuxWindow* base, PrAppCursor cursor);

// The pointer mode's functions of a window's function table.
void waylandSetPointerMode(PrAppWindow* base, PrAppPointerMode mode);
PrAppPointerMode waylandPointerMode(const PrAppWindow* base);

// Releases the pointer's constraint of the window, as it closes or loses the keyboard.
void waylandUnconstrain(WaylandWindow* window);

// Deactivates the window that lost the keyboard in the events just dispatched, unless the keyboard only moved to a
// popup that it owns.
void waylandInputSettle(WaylandApp* app);

// Forgets a window that closes in the input's state.
void waylandInputForget(WaylandApp* app, WaylandWindow* window);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
