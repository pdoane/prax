// Applications: the process's event loop and its presence in the system.
//
// An application runs the event loop. It receives the events that concern the whole process, such as wakes, timers,
// quit requests, requests to open files and URLs, and lifecycle changes. It owns its windows (pr/app_window.h). The
// other headers of lib/app cover displays (pr/app_display.h), input (pr/app_input.h), data transfer (pr/app_data.h),
// menus (pr/app_menu.h), the shell (pr/app_shell.h) and the device (pr/app_device.h).
//
// An application and its windows are used on the thread that runs the application, unless a function says that any
// thread may call it. A process runs one application at a time.

#pragma once

#include "pr/base.h"
#include "pr/clock.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// An application, created by a backend's own constructor or by prAppCreate (pr/app_select.h).
typedef struct PrApp PrApp;

// A window of an application (pr/app_window.h).
typedef struct PrAppWindow PrAppWindow;

// An event (pr/app_event.h).
typedef struct PrAppEvent PrAppEvent;

// Whether the application appears in the system's lists of running applications: the Dock, the taskbar and the
// application switcher. An Accessory application appears in none of them. It has only its windows and status items,
// like a menu bar utility or a launcher.
enum {
    PrAppPresence_Regular,
    PrAppPresence_Accessory,
};
typedef uint8_t PrAppPresence;

// How many windows an application has, and which roles have windows of their own (PrAppWindowRole). Each model has what
// the one before it has.
//
// A Single application has one window, and a second window answers NotSupported. The desktop sizes and places that
// window as any other, and a phone, a console or a web page shows it filling the display.
//
// A Multiple application has as many Normal windows as it creates, which the system may size and place as it chooses,
// as iPadOS does. The program draws its popups, dialogs and overlays inside its windows, and a window of any other role
// answers NotSupported.
//
// A Desktop application has windows of every role, which the program sizes and places within what the system allows, as
// on macOS, Windows and the web.
enum {
    PrAppWindowModel_Single,
    PrAppWindowModel_Multiple,
    PrAppWindowModel_Desktop,
};
typedef uint8_t PrAppWindowModel;

// Returns the name of a window model, as in "Desktop", or the null view if `model` is not one.
PrStringView prAppWindowModelName(PrAppWindowModel model);

// Options for creating an application.
//
// A headless application never shows its windows, and the system never activates it. A no-activate application shows
// its windows without bringing itself forward: they open behind the active application's, which keeps the keyboard,
// until the user brings it forward. If `singleInstance` is not empty, it names the application within the user's
// session. When a second process with the same name launches, it passes its request to the running process as an Open
// event. Its own prAppRun then returns without calling the handler.
typedef struct PrAppOptions {
    bool headless;
    bool noActivate;
    PrAppPresence presence;
    PrAppWindowModel windowModel;   // the model that the program asks for (prAppWindowModel)
    PrStringView singleInstance;
} PrAppOptions;

// Returns the default options: an application that shows on the screen, with Regular presence, a Single window and no
// single instance. It is a no-activate application if the environment variable PR_APP_NO_ACTIVATE is 1, as tools that
// run applications for a person who works in another set it.
PrAppOptions prAppOptionsDefault(void);

// The callbacks of an application. Each one receives `context`, and every one must be set.
//
// `start` is called when the application begins running, and creates the first windows. If it returns false, the run
// stops. `event` receives the application's events. `shutdown` is called last when the run stops, whether or not
// `start` succeeded. After it returns, the application destroys the remaining windows and makes no further calls.
//
// The callbacks of an application and its windows run on its thread, and never during one another. An event that
// arrives during a callback is delivered after the callback returns.
typedef struct PrAppHandler {
    void* PR_NULLABLE context;
    bool (*start)(void* PR_NULLABLE context, PrApp* app);
    void (*event)(void* PR_NULLABLE context, PrApp* app, const PrAppEvent* event);
    void (*shutdown)(void* PR_NULLABLE context, PrApp* app);
} PrAppHandler;

// ---------------------------------------------------------------------------------------------------------------------
// Running

// Frees an application that never ran. An application that runs is freed by its run.
void prAppDestroy(PrApp* PR_NULLABLE app);

// Runs the application with `handler` until it stops, then frees it, and returns the status that prAppExit gave, or 0.
// On some backends, such as the web's and UIKit's, this call never returns, so a program's `main` does nothing after
// it, `return prAppRun(app, handler);`, and the handler's `shutdown` frees what its `start` made.
int prAppRun(PrApp* app, PrAppHandler handler);

// Stops the run. The application then calls the handler's `shutdown`.
void prAppStop(PrApp* app);

// Stops the run as prAppStop does, and makes `status` the status that prAppRun returns, as a program's exit status. The
// handler's `shutdown` may call it too, which then only sets the status.
void prAppExit(PrApp* app, int status);

// Changes whether the application appears in the system's lists (PrAppOptions::presence).
void prAppSetPresence(PrApp* app, PrAppPresence presence);

// Returns the window model that the application runs with: the one that its options asked for, or the most that the
// platform has below it, such as Multiple on iPadOS and Single on a phone.
PrAppWindowModel prAppWindowModel(const PrApp* app);

// Hides all of the application's windows, or shows the ones that hiding concealed, like the Hide command on macOS. The
// getter returns whether the application is hidden. Hiding activates the next application. Focusing a window shows the
// application again. A window that the program hid itself stays hidden. A change requests a frame of each window.
void prAppSetHidden(PrApp* app, bool hidden);
bool prAppIsHidden(const PrApp* app);

// Delivers a Wake event soon. Several calls before the next delivery produce one event. Any thread may call it.
void prAppWake(PrApp* app);

// Returns the application's clock: the platform's clock of events, whose times the application's events and frames
// carry (PrAppEvent::time, PrAppFrame::time). A program hands it to what times work against the application's frames,
// such as a compositor. The application owns the clock, which lives as long as the application. Any thread may read it.
PrClock* prAppClock(const PrApp* app);

// Cancels the pending requests that were started with `context`: reads (pr/app_data.h), file dialogs and shares. Their
// callbacks are never called, and an open dialog closes. If a callback with `context` is running on another thread,
// this call waits for it to return, so the caller may free the context afterward. Any thread may call it.
void prAppCancel(PrApp* app, void* PR_NULLABLE context);

// ---------------------------------------------------------------------------------------------------------------------
// Lifecycle

// The application's state with the user. An Active application has the user's input. An Inactive application is visible
// but does not have the input, for example behind another application or under the system's interface. A Background
// application is not visible. A mobile system may suspend a Background application, or end it without warning. A
// LifecycleChanged event follows each change.
enum {
    PrAppLifecycle_Active,
    PrAppLifecycle_Inactive,
    PrAppLifecycle_Background,
};
typedef uint8_t PrAppLifecycle;

// Returns the name of a lifecycle state, as in "Background", or the null view if `lifecycle` is not one.
PrStringView prAppLifecycleName(PrAppLifecycle lifecycle);

// Returns the application's lifecycle state.
PrAppLifecycle prAppLifecycle(const PrApp* app);

// ---------------------------------------------------------------------------------------------------------------------
// Languages

// Appends the user's preferred languages to `out`, most preferred first, joined by commas: the tags as the platform
// names them, as in `fr-CA,en_US`, which a program reads with lib/locale (prLocaleIdListCanonicalize). A platform that
// names none appends nothing. A LocaleChanged event follows each change.
void prAppLanguages(const PrApp* app, PrTextBuffer* out);

// ---------------------------------------------------------------------------------------------------------------------
// Time zone

// Appends the name of the system's time zone to `out`, as the platform names it: an identifier of the IANA Time Zone
// Database, such as America/New_York, or an offset of hours and minutes from UTC, such as -05:00, where the system's
// clock keeps one offset all year; a program reads either with lib/date_time (prTimeZoneFromName). A platform that
// names none appends nothing. Each call asks the platform, so a program keeps the zone and asks again for each
// TimeZoneChanged event.
void prAppTimeZone(const PrApp* app, PrTextBuffer* out);

// ---------------------------------------------------------------------------------------------------------------------
// Quitting
//
// The user or the system may ask the application to quit, through the Quit command, the Dock or the taskbar, or because
// the session is ending. The application receives a QuitRequested event, and the run stops as the event returns unless
// the program calls prAppQuitCancel during it. A program that asks the user first, for example about unsaved changes,
// cancels the quit and stops the run itself if the user agrees.

// Keeps the application running past the QuitRequested event that is being delivered. Outside that event, it does
// nothing. A session that is ending may still end, if the user insists.
void prAppQuitCancel(PrApp* app);

// Asks the application to quit, as the user's Quit command does: once no callback runs, the program receives a
// QuitRequested event, and the run stops after it unless the program cancels the quit. On a platform whose applications
// do not quit, as UIKit's and the web's, it stops the run as prAppStop does.
void prAppRequestQuit(PrApp* app);

// ---------------------------------------------------------------------------------------------------------------------
// Immersive spaces
//
// An immersive space surrounds the user of a headset with what the program draws, beside the application's windows. The
// application has one space at most, which lib/surface draws: once the space opens, the application receives an
// ImmersiveOpened event with the native object that a session of lib/surface runs over, and draws the session's frames
// on a thread of its own (pr/surface.h). Once the space closes, by the program's request or the user's, the session
// ends and the application receives ImmersiveClosed. The program then stops using the session and destroys it.

// Asks the system to open the immersive space. ImmersiveOpened follows once it opens, or ImmersiveClosed if it does
// not. Returns NotSupported on a platform without immersive spaces, and InvalidState while the space is open or
// opening.
PrStatus prAppImmersiveOpen(PrApp* app);

// Asks the system to close the immersive space, which ImmersiveClosed follows. Does nothing if no space is open.
void prAppImmersiveClose(PrApp* app);

// ---------------------------------------------------------------------------------------------------------------------
// Timers

// Delivers a Timer event with `tag` after `delay` milliseconds, and then every `interval` milliseconds. If `interval`
// is zero, the timer fires once. Setting a timer with an existing tag replaces that timer.
void prAppTimerSet(PrApp* app, uint64_t tag, double delay, double interval);

// Stops the timer with `tag`, if one is set.
void prAppTimerCancel(PrApp* app, uint64_t tag);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
