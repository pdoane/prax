// What the Linux backends share: the application's run, the delivery of its callbacks, its timers and wakes, the
// answers that wait for the loop, and the part of a window that does not depend on the window system. X11 and Wayland
// each make their application and windows over these, and each runs a loop that waits on its display's connection and
// on the wake descriptor (appLinuxPoll).

#pragma once

#include "pr/alloc.h"
#include "pr/app_backend.h"
#include "pr/app_pointers.h"
#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/clock_backend.h"
#include "pr/mem.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/vec.h"

#include "app/backends/shared/src/app_shared_data.h"
#include "app/backends/shared/src/app_shared_delivery.h"
#include "app/backends/shared/src/app_shared_displays.h"
#include "app/backends/shared/src/app_shared_drag.h"
#include "app/backends/shared/src/app_shared_events.h"
#include "app/backends/shared/src/app_shared_title_bar.h"
#include "app/backends/shared/src/app_shared_xkb.h"

#include <poll.h>

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct AppLinuxWindow;

// A timer of the program: its tag, when it fires next, on the application's clock, and the interval of its repeats, or
// zero.
struct AppLinuxTimer {
    uint64_t tag;
    PrClockTime due;
    double interval;
};

// The pointer buttons that a window reports down, by PrAppPointerEvent::button.
constexpr uint8_t kLinuxPointerButtons = 5;

// How close in time, in milliseconds, and in place, in logical pixels, a press must be to the one before to continue a
// multi-click. X11 and Wayland leave both to the client, and these are the values that GTK takes by default.
constexpr double kLinuxDoubleClickMilliseconds = 400;
constexpr float kLinuxDoubleClickDistance = 5.0f;

// A finger on a window, by the number that the server or the compositor gives it, and the id that the program knows it
// by. `titleBar` is true if it pressed the title bar, whose finger the program does not see.
struct AppLinuxFinger {
    uint32_t number;
    uint32_t id;
    AppLinuxWindow* window;
    uint64_t serial;            // the serial of the window
    PrVec2 position;
    PrVec2 contactSize;
    bool primary;
    bool titleBar;
};

// The application's state that both backends share, after the function table (pr/app_backend.h). A backend's state
// begins with it.
struct AppLinux : PrApp {
    PrClock eventClock;         // the application's clock (prAppClock): the clock of its events and frames
    PrAppHandler handler;
    AppDataSources sources;
    AppDataRequests requests;

    bool headless;
    bool running;
    bool inCallback;            // a callback is running, and no other may start
    bool hidden;                // the application hid its windows (prAppSetHidden)

    PrAppPresence presence;
    PrAppWindowModel windowModel;
    PrAppLifecycle lifecycle;   // the lifecycle that the last LifecycleChanged event reported

    // A QuitRequested event is being delivered, and the program cancelled it (prAppQuitCancel).
    bool quitDelivering;
    bool quitCancelled;

    // The windows, in the order they opened, and the serial of the window made last (AppLinuxWindow::serial).
    RawArray<AppLinuxWindow*> windows;
    uint64_t lastSerial;

    RawArray<AppLinuxTimer> timers;

    // The eventfd that prAppWake and the answers of other threads signal, which the loop waits on, and the wake that
    // waits for its delivery.
    int wakeFd;
    Atomic<bool> wakePending;
    Atomic<bool> quitPending;   // prAppRequestQuit asked for a QuitRequested event

    // The answers that wait for the loop, which any thread may add. `soonLock` guards them.
    PrMutex soonLock;
    RawArray<AppAnswer*> soon;

    // The events and answers that arrived during the running callback, in order.
    AppEventQueue held;

    // The displays that queries reported, with their names, which stay valid until the next DisplaysChanged event.
    mutable AppDisplayList displays;

    AppLinuxKeyboard keyboard;

    // The user's preferences, which every window's frames report.
    PrAppUserPreferences preferences;
    PrAppPointers pointers;

    // The fingers that are down, and the id of the last.
    RawArray<AppLinuxFinger> fingers;
    uint32_t lastFinger;

    // The content of the clipboard and of the selection while this application owns them, as it wrote them.
    AppDataStore clipboard;
    AppDataStore selection;

    // The backend's frame parameters of a window, which a window that opens on an event opens with.
    AppWindowFrameStateFn frameState;
};

// A window's state that both backends share, after the function table (pr/app_backend.h). A backend's window begins
// with it.
struct AppLinuxWindow : PrAppWindow {
    AppLinux* app;

    // The window's number among those that the application made, which no other window ever has. A callback may free
    // the window and another may take its memory, so code that holds a window across a callback checks its serial.
    uint64_t serial;
    AppWindowDelivery delivery;
    PrAppWindowRole role;
    PrRawString title;
    PrUVec2 minExtent;
    PrUVec2 maxExtent;

    // Frames: a frame is requested, a frame ran and when, and the time that the latest output asked a frame for, if it
    // did.
    bool frameRequested;
    bool framed;
    PrClockTime lastFrame;
    PrClockTime frameAt;

    // The latest output: the cursor, the text being edited, the title bar's regions and the drop operation.
    PrAppCursor cursor;
    PrAppWindow* PR_NULLABLE textInputWindow;
    PrAppTextInputKind textInputKind;
    PrRect textInput;
    AppTitleBarRegions titleBar;
    PrAppDragOperation dropOperation;

    // The pointer: whether it is over the content, where it was last, the buttons that are down, and the last press,
    // which the next continues as a multi-click.
    bool pointerInside;
    bool leavePending;          // the pointer left with a button down, and leaves once the buttons are up
    PrVec2 pointer;
    uint8_t buttons;
    PrClockTime clickTime;
    PrVec2 clickPoint;
    uint8_t clickButton;
    uint32_t clicks;

    // The keys that are down, by evdev code, with what their KeyDown reported, so that the window releases them when it
    // loses the keyboard.
    RawArray<uint32_t> keysDown;
    RawArray<PrAppKey> keysDownMeaning;

    // The backend's hook that shows the output's cursor.
    void (*applyCursorFn)(AppLinuxWindow* window, PrAppCursor cursor);
};

// ---------------------------------------------------------------------------------------------------------------------
// The application

// The time on the application's clock, which PrAppFrame::time and PrAppEvent::time are of.
PrClockTime appLinuxNow();

// Fills the shared part of the function table and of the state, for an application of `options`. The backend sets its
// own functions after.
void appLinuxAppInit(AppLinux* app, const PrAppOptions* options, AppWindowFrameStateFn frameState);

// Frees the shared state. The backend calls it from its destroyFn, before it frees the application.
void appLinuxAppReset(AppLinux* app);

// Starts the run with `handler`: calls `start` and delivers what it held. Returns false if `start` stopped the run.
bool appLinuxRunStart(AppLinux* app, PrAppHandler handler);

// Ends the run: calls `shutdown` and destroys the windows that the program left open.
void appLinuxRunFinish(AppLinux* app);

// Waits until a descriptor of `fds` is ready, or the wake descriptor is signalled, or `deadline` on the application's
// clock passes, or the next timer is due, and then delivers the wakes, the answers and the timers that are due. An
// absent deadline waits for the descriptors and timers alone. `fds` may be empty.
void appLinuxPoll(AppLinux* app, struct pollfd* PR_NULLABLE fds, uint32_t count, PrClockTime deadline);

// The two halves of appLinuxPoll, for a loop that must read its descriptors before any callback runs: the wait, which
// returns true if the wake descriptor was signalled, and the delivery of the wakes, the answers and the timers.
bool appLinuxWait(AppLinux* app, struct pollfd* PR_NULLABLE fds, uint32_t count, PrClockTime deadline);
void appLinuxService(AppLinux* app, bool woken);

// Signals the wake descriptor, so that the loop's wait returns. Any thread may call it.
void appLinuxSignal(AppLinux* app);

// The shared functions of the function table, which a backend may keep.
void appLinuxStop(PrApp* base);
void appLinuxWake(PrApp* base);
void appLinuxCancel(PrApp* base, void* PR_NULLABLE context);
void appLinuxQuitCancel(PrApp* base);
void appLinuxRequestQuit(PrApp* base);
void appLinuxSetPresence(PrApp* base, PrAppPresence presence);
PrAppWindowModel appLinuxWindowModel(const PrApp* base);
PrAppLifecycle appLinuxLifecycle(const PrApp* base);
bool appLinuxIsHidden(const PrApp* base);
void appLinuxTimerSet(PrApp* base, uint64_t tag, double delay, double interval);
void appLinuxTimerCancel(PrApp* base, uint64_t tag);
PrStringView appLinuxKeyCodeLabel(const PrApp* base, PrAppKeyCode code);

// ---------------------------------------------------------------------------------------------------------------------
// Delivery

// Delivers an event to `window`, or to the application if it is null, now if no callback runs, and otherwise after the
// callback.
void appLinuxDeliver(AppLinux* app, AppLinuxWindow* PR_NULLABLE window, const PrAppEvent& event);
void appLinuxDeliver(AppLinuxWindow* window, const PrAppEvent& event);

// Delivers an event of `kind`, without details, to the application.
void appLinuxDeliverKind(AppLinux* app, PrAppEventKind kind);

// Marks the running callback ended, and delivers what it held.
void appLinuxEndCallback(AppLinux* app);

// Delivers an answer on the loop's thread, now if no callback runs, and otherwise after the callback. Takes the answer.
void appLinuxAnswerDeliver(AppLinux* app, AppAnswer* answer);

// Hands an answer to the loop, which delivers it soon. Takes the answer. Any thread may call it.
void appLinuxAnswerSoon(AppLinux* app, AppAnswer* answer);

// Answers the request `id` with `status` alone, soon.
void appLinuxAnswerStatusSoon(AppLinux* app, uint32_t id, PrStatus status);

// Sets the lifecycle to `lifecycle`, and delivers LifecycleChanged if it changed.
void appLinuxSetLifecycle(AppLinux* app, PrAppLifecycle lifecycle);

// ---------------------------------------------------------------------------------------------------------------------
// Data

// The data functions of the function table. The clipboard and the selection hold what this application wrote to them; a
// backend that reads the system's replaces the read and write functions.
void appLinuxDataRetain(PrApp* base, PrAppDataSource source);
void appLinuxDataRelease(PrApp* base, PrAppDataSource source);
void appLinuxDataRead(PrApp* base, const PrAppDataRead* read);
PrStatus appLinuxDataWrite(PrApp* base, PrAppDataSource source, const PrAppDataContent* content);
void appLinuxDataWriteFile(PrApp* base, PrAppDataSource source, uint32_t index, uint64_t offset, PrByteView bytes,
    PrAppDataStatusFn done, void* PR_NULLABLE context);
void appLinuxFileDialog(PrApp* base, const PrAppFileDialogDesc* desc, PrAppFileDialogFn done, void* PR_NULLABLE context);

// Answers the read `id` of `kind` from `store`, soon, as a read of the clipboard or of the selection that this
// application holds answers.
void appLinuxAnswerFromStoreSoon(AppLinux* app, uint32_t id, AppDataStore* PR_NULLABLE store);

// ---------------------------------------------------------------------------------------------------------------------
// Windows

// Fills the shared part of a new window's function table and state, from `desc`. The backend sets its own functions
// after, and adds the window to the application once it is made (appLinuxWindowAdded).
void appLinuxWindowInit(AppLinux* app, AppLinuxWindow* window, const PrAppWindowDesc* desc);

// Adds the window to the application's windows.
void appLinuxWindowAdded(AppLinuxWindow* window);

// Removes the window from the application and drops what waits for it. The backend calls it from its destroyFn, once
// appWindowDeliveryDeferDestroy returns false, and then frees the shared state (appLinuxWindowReset).
void appLinuxWindowForget(AppLinuxWindow* window);
void appLinuxWindowReset(AppLinuxWindow* window);

// Returns true if `window` is still the open window of `serial`.
bool appLinuxWindowIsOpen(const AppLinux* app, const AppLinuxWindow* window, uint64_t serial);

// The shared functions of a window's table.
PrApp* appLinuxWindowApp(const PrAppWindow* base);
PrStringView appLinuxWindowTitle(const PrAppWindow* base);
void appLinuxWindowDragStart(PrAppWindow* base, const PrAppDragDesc* desc);
void appLinuxWindowShare(PrAppWindow* base, const PrAppDataContent* content, PrRect anchor, PrAppShareFn done,
    void* PR_NULLABLE context);

// Stores the window's new title, which the backend then shows.
void appLinuxWindowStoreTitle(AppLinuxWindow* window, PrStringView title);

// Runs a frame of the window with `frame` and applies its output. Returns false if the program destroyed the window
// during the frame, which is then freed. Does nothing, and returns true, while a callback runs.
bool appLinuxWindowRunFrame(AppLinuxWindow* window, const PrAppFrame& frame);

// Returns when a window that nothing paces runs its next frame: a period of a common display after its last, or `now`
// if that has passed.
PrClockTime appLinuxFallbackFrameTime(const AppLinuxWindow* window, PrClockTime now);

// Returns true if the window's latest output asked for a frame at a time that has come.
bool appLinuxWindowFrameAtDue(const AppLinuxWindow* window, PrClockTime now);

// ---------------------------------------------------------------------------------------------------------------------
// Input

// Delivers a pointer event of `kind` at `position`, in logical px, with `button` for a press or a release. A press
// counts its clicks, and a press or a release updates the buttons that are down. The pointer enters first if it was not
// over the window, and leaves after a release that ends the last press if it left meanwhile.
void appLinuxPointer(AppLinuxWindow* window, PrAppEventKind kind, PrVec2 position, uint8_t button, PrClockTime time,
    PrVec2 movement = PrVec2{0, 0});

// Delivers PointerEnter or PointerLeave. A leave while a button is down waits for the release.
void appLinuxPointerEnter(AppLinuxWindow* window, PrVec2 position, PrClockTime time);
void appLinuxPointerLeave(AppLinuxWindow* window, PrClockTime time);

// Sets the pointers that the device has, and requests a frame of each window if they changed.
void appLinuxSetPointers(AppLinux* app, PrAppPointers pointers);

// Notes the finger `number` down on `window` at `position`, in logical px, and delivers its PointerEnter and
// PointerDown, unless it pressed the title bar.
void appLinuxFingerDown(AppLinuxWindow* window, uint32_t number, PrVec2 position, bool titleBar, PrClockTime time);

// Returns the finger `number`, or null if it is on no window of the application that is open.
AppLinuxFinger* PR_NULLABLE appLinuxFingerOf(AppLinux* app, uint32_t number);

// Moves the finger `number` to `position`, if it is on a window.
void appLinuxFingerMove(AppLinux* app, uint32_t number, PrVec2 position, PrClockTime time);

// Lifts the finger `number`, and delivers its PointerUp, or its PointerCancel if the system took it, and PointerLeave.
void appLinuxFingerUp(AppLinux* app, uint32_t number, bool canceled, PrClockTime time);

// Delivers a Scroll event of `delta` in `unit`, positive to the right and down, at the pointer.
void appLinuxScroll(AppLinuxWindow* window, PrVec2 delta, PrAppScrollUnit unit, PrClockTime time);

// Delivers the press or release of the key with evdev code `code`: KeyDown or KeyUp, and the Text that a press types. A
// lock key reports its state, KeyDown when it turns on and KeyUp when it turns off. The keyboard's state is updated by
// the caller before.
void appLinuxKey(AppLinuxWindow* window, uint32_t code, bool pressed, bool repeat, PrClockTime time);

// Releases the keys and the buttons that are down, as the window loses the keyboard or the pointer.
void appLinuxReleaseKeys(AppLinuxWindow* window, PrClockTime time);
void appLinuxReleaseButtons(AppLinuxWindow* window, PrClockTime time);

// The name of a cursor in a freedesktop.org cursor theme, which is its CSS name, and the name of the X11 core cursor
// that older themes have in its place, or null.
const char* appLinuxCursorName(PrAppCursor cursor);
const char* PR_NULLABLE appLinuxCursorFallback(PrAppCursor cursor);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
