// The X11 backend's windows: their creation and properties, their frames, and what the server and the window manager
// report of them.

#pragma once

#include "app/backends/x11/src/app_x11.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The window functions of the application's and the windows' function tables.
PrStatus x11WindowCreate(PrApp* base, const PrAppWindowDesc* desc, PrAppWindow* PR_NULLABLE* PR_NONNULL out);
void x11WindowDestroy(PrAppWindow* base);
PrAppFrame x11FrameState(PrAppWindow* base);
void x11RequestFrame(PrAppWindow* base);
PrAppWindowState x11State(const PrAppWindow* base);
void x11SetState(PrAppWindow* base, PrAppWindowState wanted);
void x11SetHidden(PrApp* base, bool hidden);

// Runs the frames that are due: those that a refresh completed, and those that the fallback times.
void x11RunDueFrames(X11App* app);

// The earliest time that a window's frame is due without a refresh, or a negative time if none is.
PrClockTime x11FrameDeadline(const X11App* app);

// Handles a Present event, the window's configuration, its mapping, its exposure, its properties and the window
// manager's messages.
void x11PresentEvent(X11App* app, const xcb_ge_generic_event_t* event);
void x11ConfigureNotify(X11App* app, const xcb_configure_notify_event_t* event);
void x11MapChanged(X11App* app, xcb_window_t id, bool mapped);
void x11Expose(X11App* app, xcb_window_t id);
void x11PropertyNotify(X11App* app, const xcb_property_notify_event_t* event);
void x11ClientMessage(X11App* app, const xcb_client_message_event_t* event);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
