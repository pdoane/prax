// The Wayland backend's clipboard: the seat's selection, which wl_data_device offers, and the program's content, which
// a data source offers while this application owns the selection.

#pragma once

#include "app/backends/wayland/src/app_wayland.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Takes the seat's data device, once the seat and the manager are both known.
void waylandDataStart(WaylandApp* app);

// The data functions of the application's function table.
void waylandDataRead(PrApp* base, const PrAppDataRead* read);
PrStatus waylandDataWrite(PrApp* base, PrAppDataSource source, const PrAppDataContent* content);

// Adds the descriptor of the transfer that runs to `fds`, and returns how many it added, which the loop then reads with
// waylandDataService once it is ready.
uint32_t waylandDataPoll(WaylandApp* app, struct pollfd* fds);
void waylandDataService(WaylandApp* app, bool ready);

// Frees the data device, the selection's offer, the source and the reads that wait.
void waylandDataReset(WaylandApp* app);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
