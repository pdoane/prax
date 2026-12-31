// The Android application backend: an activity of its own, whose window the program draws, with the system's input,
// text input and lifecycle.
//
// An application is a package whose activity is org.prax.app.PraxActivity, which pr_android_package makes of a program
// (cmake/build.cmake). The program is a shared library with an ordinary main(), which the activity loads and the
// backend runs on a thread of its own, the application's thread, with the environment's HOME, XDG_CACHE_HOME and TMPDIR
// in the application's private storage. Its standard output and error go to the system's log under the tag "prax". The
// process ends with the status that main() returns.
//
// The application has a Single window, which fills the activity, under the system's bars and the display's cutout,
// which its frames report as the safe area. Its surface is a PrSurfaceKind_AndroidWindow, which exists only while the
// activity shows: the window opens with its first surface, and its frames and its input come only while it has one.
// Each time that the activity shows again, the surface is another, which the frame that follows presents to. The
// surface that goes is valid until the callback that runs returns. Frames follow the display's refreshes.
//
// The lifecycle is Active while the activity is resumed and has the focus, Inactive while it is visible otherwise, as
// when the notification shade is over it, and Background once it stops. The end of the activity sends the window
// CloseRequested and stops the run, and the end of the run finishes the activity.
//
// The display's headroom is its ratio of HDR to SDR white, from Android 14. It changes with the display's brightness,
// and once the window shows HDR: the window asks for all that the display has, or prAppAndroidSetHeadroom's limit. A
// display that reports no ratio has a headroom of 1.
//
// Keys report what they type in the keyboard's layout. The input method composes and commits text while the window's
// output has text input. The back key and the back gesture come as a key whose meaning is GoBack while the window's
// output goes back (PrAppOutput's goesBack). Otherwise they put the application in the background, where it keeps its
// state.
//
// The clipboard holds text, HTML and URLs. Files, file dialogs, drags and sharing answer NotSupported.

#pragma once

#include "pr/app.h"
#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates an application whose window is the activity's. Returns null in a process that no activity started, such as a
// program that the shell runs. A process has one at a time.
PrApp* PR_NULLABLE prAppAndroidCreate(const PrAppOptions* options);

// Asks the display for at most `headroom` times SDR white for the window's HDR, or for all that it has if `headroom` is
// 0, as before the first call. A bright display costs power and heat, so a program asks for what its picture uses. The
// frames' headroom follows as the display answers. The application's thread calls it.
void prAppAndroidSetHeadroom(PrApp* app, float headroom);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
