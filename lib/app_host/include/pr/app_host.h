// Application hosts: the runtime of an application over lib/app, which every prax application runs in.
//
// A program composes a host like any other object: its `start` creates the host, its handler passes the application's
// events through it (prAppHostEvent), and its `shutdown` destroys it. The host observes every window of the application
// (prAppSetWindowObserver), whoever creates it, so that it sees each of their events and frames, and captures their
// frames through what presents into them (prAppWindowSetCapture). It adds the application's built-in commands to the
// application's registry (pr/command.h), in the `app.` namespace, and, when automation is on, serves the registry's
// commands as the tools of an MCP endpoint (pr/mcp_http.h), so that an agent, a script or a test drives the application
// through the same commands as its menus and keys:
//
// - app.quit stops the application.
// - app.windows lists the windows that the host created.
// - app.screenshot answers with a PNG of a window once it is ready to draw: of its first frame from now on that is not
//   settling (PrAppOutput::settling), whose content shows everything that came before it. The frame is what the
//   application draws in the window. What the system composites with it is not in the frame: a window of its own, as
//   a Desktop application's popup or dialog is (PR_APP_WINDOW_MODEL caps the model so that they draw in the frame),
//   and a native view shown over the window, as a web view's live page is (prWebViewShow).
// - app.inspect answers with what a window shows, its semantic tree (prAppWindowSetSemantics) as an outline or in JSON,
//   whole or from a node, to a depth, and only what acts or what shows, and app.act has a node of the tree do one of
//   its actions, as the user's input would. A call names a node by its address, which holds while the application
//   runs, or by its role and name, which hold from one run to the next, as a person finds a node; a role and a name
//   must match one node.
// - app.input.key, app.input.text, app.input.click, app.input.move, app.input.drag and app.input.scroll inject input
//   into a window through its handler, as the system delivers it, below every library that reads it.
//
// Automation is on when the environment variable PR_AUTOMATION is 1, as the tools that launch an application for an
// agent set it (prAppHostAutomationRequested), and the application gives the host a network to serve it on and a file
// system to record it in. The endpoint then listens on the loopback at a port that the system chooses, and requires a
// token that it chooses. It writes both to a record that only the user may read, <directory>/<process id>.json, where
// the directory is PR_AUTOMATION_DIRECTORY, or prax/automation in the user's temporary directory, and removes the
// record as it stops. The record also holds the application's name and the session that PR_AUTOMATION_SESSION names,
// which the tool that launched the application set.
//
// A tool call runs its command on the application's thread, between events, so that a command reads and changes the
// application's state as its menus do. A window shows nothing of the application until a frame of it is not settling,
// as while its device is made, so a call waits to run until each window shows the application. A command that changes
// the application, which is not a query, is answered once its window has received what it did: once a frame that began
// after the command ended has run. That frame drains (PrAppFrame::drain), so the libraries that spread input over
// frames resolve all of it in the frame, and a query that follows, such as app.inspect, reads its result. The command's
// window is the window whose commands ran it, or the window that its arguments name, or else the active window. What a
// window draws may lag what it received, as a layout on another thread does, which app.screenshot waits for. A call
// that has not been answered after 60 s fails.
//
// A host is used on the application's thread, except where a function says otherwise.

#pragma once

#include "pr/app.h"
#include "pr/base.h"
#include "pr/clock.h"
#include "pr/command.h"
#include "pr/compress.h"
#include "pr/file.h"
#include "pr/net.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The runtime of an application.
typedef struct PrAppHost PrAppHost;

// What a host runs: the application, its name and version as automation reports them, and the registry of its commands,
// which the host adds its own to and serves. Automation runs on the loop of `net` and writes its record to `files`,
// both of which outlive the host, or is off if either is null. Screenshots compress with `compress`, or are stored
// without compression if it is null. The host's waits and the time that its record gives are on `clock`, which outlives
// it.
typedef struct PrAppHostDesc {
    PrApp* app;
    const PrClock* clock;
    PrStringView name;
    PrStringView version;
    PrCommandRegistry* commands;
    PrNet* PR_NULLABLE net;
    PrFileSystem* PR_NULLABLE files;
    const PrCompressCodecSet* PR_NULLABLE compress;
} PrAppHostDesc;

// Returns true if the environment asks for automation (PR_AUTOMATION is 1), so that the application makes a network for
// the host to serve it on. Any thread may call it.
bool prAppHostAutomationRequested(void);

// Creates a host of a running application, as its handler's `start` does, which observes the windows created after it,
// adds its commands to the registry, and starts automation if it is on. Destroys one, as the handler's `shutdown` does,
// which stops automation, removes the host's commands and stops observing the windows. A host is destroyed during
// `shutdown`, or once the windows that it observed are destroyed, as their handlers call into it.
PrAppHost* prAppHostCreate(const PrAppHostDesc* desc);
void prAppHostDestroy(PrAppHost* PR_NULLABLE host);

// Handles an event of the application before its handler does. A wake runs the work that automation queued for the
// application's thread, and the handler handles it too. Returns true if the event was the host's own, as the timers of
// its calls are, which the handler leaves alone.
bool prAppHostEvent(PrAppHost* host, const PrAppEvent* event);

// Returns the port that automation listens on, or zero while it is off.
uint16_t prAppHostAutomationPort(const PrAppHost* host);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
