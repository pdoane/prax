// The X11 application backend: X11 windows over xcb, and a loop that waits on the server's connection.
//
// A window's surface is a PrSurfaceXcb. Its frames are paced by Present's notices of the display's refresh, and timed
// where nothing paces them, as for a window that does not show. Displays are RandR's monitors, which share the one
// scale that Xft.dpi sets. The clipboard and the selection are X11's CLIPBOARD and PRIMARY. The application has a
// hidden window of its own, which owns them while the program's content is on them.
//
// A headless application makes windows that it never maps, and runs without a server if it has none.

#pragma once

#include "pr/app.h"
#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates an application whose windows are X11 windows of the server that DISPLAY names. Returns null if the server
// cannot be reached, unless the application is headless.
PrApp* PR_NULLABLE prAppX11Create(const PrAppOptions* options);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
