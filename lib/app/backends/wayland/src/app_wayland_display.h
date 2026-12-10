// The Wayland backend's displays: the compositor's outputs, as wl_output and xdg-output describe them.

#pragma once

#include "app/backends/wayland/src/app_wayland.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Starts tracking an output that the registry announced, or stops tracking one that it removed.
void waylandOutputAdded(WaylandApp* app, uint32_t name, uint32_t version);
void waylandOutputRemoved(WaylandApp* app, uint32_t name);

// Binds xdg-output for the outputs, once its manager is known.
void waylandOutputsDescribe(WaylandApp* app);

// Returns the output of a wl_output, or null.
WaylandOutput* PR_NULLABLE waylandOutputOf(WaylandApp* app, wl_output* output);

// Frees the outputs, as the application disconnects.
void waylandOutputsReset(WaylandApp* app);

// The display functions of the application's function table.
uint32_t waylandDisplays(const PrApp* base, PrAppDisplayInfo* PR_NULLABLE out, uint32_t capacity);
bool waylandDisplayInfo(const PrApp* base, PrAppDisplayId id, PrAppDisplayInfo* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
