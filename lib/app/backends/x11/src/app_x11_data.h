// The X11 backend's clipboard and selection: CLIPBOARD and PRIMARY, over X11's selections.

#pragma once

#include "app/backends/x11/src/app_x11.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Asks XFixes for the selections' changes of owner.
void x11ClipboardStart(X11App* app);

// The data functions over X11's selections.
void x11DataRead(PrApp* base, const PrAppDataRead* read);
PrStatus x11DataWrite(PrApp* base, PrAppDataSource source, const PrAppDataContent* content);

// Handles the selections' events: a request for this application's content, the answer to a transfer, the loss of a
// selection, a part of an incremental transfer, and a new owner.
void x11SelectionRequest(X11App* app, const xcb_selection_request_event_t* event);
void x11SelectionNotify(X11App* app, const xcb_selection_notify_event_t* event);
void x11SelectionClear(X11App* app, const xcb_selection_clear_event_t* event);
void x11SelectionProperty(X11App* app, const xcb_property_notify_event_t* event);
void x11SelectionOwner(X11App* app, const xcb_generic_event_t* event);

// Starts the transfer of the first read that waits, if none runs, and abandons one that the owner never finished.
void x11TransferService(X11App* app, PrClockTime now);

// Returns when the transfer that runs is given up, or the absent time if none runs.
PrClockTime x11TransferDeadline(const X11App* app);

// Frees the reads and the transfer.
void x11ClipboardReset(X11App* app);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
