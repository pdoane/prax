// What the Linux backends share (app_shared_linux.h).

#include "app/backends/shared/src/app_shared_linux.h"

#include "pr/posix_string.h"
#include "pr/string_ops.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

namespace pr_impl {

namespace {

AppLinux* appOf(PrApp* app) {
    return static_cast<AppLinux*>(app);
}

const AppLinux* appOf(const PrApp* app) {
    return static_cast<const AppLinux*>(app);
}

// Calls the program with an event, as no other callback runs. A window that the program destroyed during the call is
// freed. The run stops after a QuitRequested event that the program did not cancel.
void callEvent(AppLinux* app, AppLinuxWindow* PR_NULLABLE window, const PrAppEvent& event) {
    app->inCallback = true;
    bool quit = event.kind == PrAppEventKind_QuitRequested;
    app->quitDelivering = quit;
    app->quitCancelled = false;
    if (window == nullptr)
        app->handler.event(app->handler.context, app, &event);
    else if (!appWindowDeliverEvent(window->delivery, window, &event, app->frameState))
        window->destroyFn(window);
    app->quitDelivering = false;
    app->inCallback = false;
    if (quit && !app->quitCancelled)
        app->stopFn(app);
}

void callAnswer(AppLinux* app, AppAnswer& answer) {
    app->inCallback = true;
    appAnswerCall(answer, app->requests, app->sources);
    app->inCallback = false;
}

// Delivers the wake that prAppWake asked for, the answers that wait for the loop, and the clipboard's change.
void serviceWake(AppLinux* app) {
    uint64_t count = 0;
    while (read(app->wakeFd, &count, sizeof(count)) > 0) {
    }
    prMutexLock(&app->soonLock);
    RawArray<AppAnswer*> answers = app->soon;
    app->soon = RawArray<AppAnswer*>{};
    prMutexUnlock(&app->soonLock);
    for (uint32_t i = 0; i < answers.count; ++i)
        appLinuxAnswerDeliver(app, answers.data[i]);
    answers.reset();
    if (app->running && app->wakePending.exchange(false)) {
        PrAppEvent event{};
        event.kind = PrAppEventKind_Wake;
        event.time = appLinuxNow();
        appLinuxDeliver(app, nullptr, event);
    }
    if (app->running && app->quitPending.exchange(false))
        appLinuxDeliverKind(app, PrAppEventKind_QuitRequested);
}

// Delivers the timers that are due. A timer that repeats is due again an interval later. The program may set or cancel
// timers during each event, so the timers that are due are taken first, and each fires if it is still due.
void serviceTimers(AppLinux* app) {
    PrClockTime now = appLinuxNow();
    RawArray<uint64_t> due;
    for (uint32_t i = 0; i < app->timers.count; ++i) {
        if (app->timers.data[i].due <= now)
            due.push(app->timers.data[i].tag);
    }
    for (uint32_t i = 0; i < due.count && app->running; ++i) {
        for (uint32_t j = 0; j < app->timers.count; ++j) {
            AppLinuxTimer& timer = app->timers.data[j];
            if (timer.tag != due.data[i] || timer.due > now)
                continue;
            uint64_t tag = timer.tag;
            if (timer.interval == 0)
                app->timers.erase(j);
            else
                timer.due = now + timer.interval;
            PrAppEvent event{};
            event.kind = PrAppEventKind_Timer;
            event.time = now;
            event.tag = tag;
            appLinuxDeliver(app, nullptr, event);
            break;
        }
    }
    due.reset();
}

bool isOpen(const AppLinux* app, const AppLinuxWindow* window, uint64_t serial) {
    return appLinuxWindowIsOpen(app, window, serial);
}

// Delivers an event to the window, and returns true if the window is still open after it.
bool deliverChecked(AppLinuxWindow* window, const PrAppEvent& event) {
    AppLinux* app = window->app;
    uint64_t serial = window->serial;
    appLinuxDeliver(window, event);
    return isOpen(app, window, serial);
}

PrAppEvent pointerEvent(AppLinuxWindow* window, PrAppEventKind kind, PrVec2 position, uint8_t button, PrClockTime time) {
    PrAppEvent event{};
    event.kind = kind;
    event.time = time;
    event.modifiers = appLinuxKeyboardModifiers(window->app->keyboard);
    event.pointer.position = position;
    event.pointer.button = button;
    event.pointer.type = PrAppPointerType_Mouse;
    event.pointer.primary = true;
    event.pointer.id = kPrAppPointerMouse;
    event.pointer.pressure = window->buttons != 0 ? 0.5f : 0.0f;
    return event;
}

// The id that the program knows the first finger by.
constexpr uint32_t kFirstFinger = kPrAppPointerMouse + 1;

// Returns the event of `kind` of `finger`, whose button is down until it lifts.
PrAppEvent fingerEvent(const AppLinuxFinger& finger, PrAppEventKind kind, PrClockTime time) {
    bool down = kind == PrAppEventKind_PointerDown || kind == PrAppEventKind_PointerMove;
    PrAppEvent event{};
    event.kind = kind;
    event.time = time;
    event.modifiers = appLinuxKeyboardModifiers(finger.window->app->keyboard);
    event.pointer.position = finger.position;
    event.pointer.type = PrAppPointerType_Touch;
    event.pointer.primary = finger.primary;
    event.pointer.id = finger.id;
    event.pointer.pressure = down ? 0.5f : 0.0f;
    event.pointer.contactSize = finger.contactSize;
    return event;
}

// Counts a press of `button` at `position`, which continues a multi-click if it is near the one before in time and
// place. Returns the number of presses.
uint32_t countPress(AppLinuxWindow* window, PrVec2 position, uint8_t button, PrClockTime time) {
    PrVec2 offset = position - window->clickPoint;
    bool near = offset.x * offset.x + offset.y * offset.y <= kLinuxDoubleClickDistance * kLinuxDoubleClickDistance;
    bool continues = window->clicks != 0 && button == window->clickButton && near &&
        !prClockTimeIsNone(window->clickTime) && time - window->clickTime <= kLinuxDoubleClickMilliseconds;
    window->clicks = continues ? window->clicks + 1 : 1;
    window->clickTime = time;
    window->clickPoint = position;
    window->clickButton = button;
    return window->clicks;
}

// Returns true if the lock modifier `name` is on.
bool lockOn(const AppLinuxKeyboard& keyboard, const char* name) {
    return keyboard.state != nullptr && xkb_state_mod_name_is_active(keyboard.state, name, XKB_STATE_MODS_LOCKED) > 0;
}

int32_t keyDownIndex(const AppLinuxWindow* window, uint32_t code) {
    for (uint32_t i = 0; i < window->keysDown.count; ++i) {
        if (window->keysDown.data[i] == code)
            return int32_t(i);
    }
    return -1;
}

// Reads `size` bytes at `offset` of the file at `index` of a source's store, which names the file by its path.
void readFileSoon(AppLinux* app, uint32_t id, AppDataStore* PR_NULLABLE store, uint32_t index, uint64_t offset, uint64_t size) {
    const PrStringView* paths = store != nullptr ? appStringsViews(store->filePaths) : nullptr;
    if (paths == nullptr || index >= store->filePaths.ends.count) {
        appLinuxAnswerStatusSoon(app, id, PrStatus_NotFound);
        return;
    }
    char* path = prPosixStringCopy(paths[index]);
    int file = path != nullptr ? open(path, O_RDONLY | O_CLOEXEC) : -1;
    prMemoryFree(path);
    if (file < 0) {
        appLinuxAnswerStatusSoon(app, id, errno == ENOENT ? PrStatus_NotFound : PrStatus_Io);
        return;
    }
    AppAnswer* answer = appAnswerCreate(AppAnswerKind_Bytes, id, PrStatus_Ok);
    answer->bytes.resize(uint32_t(size));
    uint64_t done = 0;
    while (done < size) {
        ssize_t got = pread(file, answer->bytes.data + done, size_t(size - done), off_t(offset + done));
        if (got < 0 && errno == EINTR)
            continue;
        if (got < 0)
            answer->status = PrStatus_Io;
        if (got <= 0)
            break;
        done += uint64_t(got);
    }
    answer->bytes.count = uint32_t(done);
    close(file);
    appLinuxAnswerSoon(app, answer);
}

// The cursors' names in a theme, by PrAppCursor, which are CSS's, and the core cursors that older themes name.
struct CursorNames {
    const char* name;
    const char* PR_NULLABLE fallback;
};

constexpr CursorNames kCursorNames[PrAppCursor_Count] = {
    {"default", "left_ptr"},
    {"none", nullptr},
    {"context-menu", "left_ptr"},
    {"help", "question_arrow"},
    {"pointer", "hand2"},
    {"progress", "left_ptr_watch"},
    {"wait", "watch"},
    {"cell", "plus"},
    {"crosshair", "cross"},
    {"text", "xterm"},
    {"vertical-text", "xterm"},
    {"alias", "dnd-link"},
    {"copy", "dnd-copy"},
    {"move", "fleur"},
    {"no-drop", "dnd-none"},
    {"not-allowed", "crossed_circle"},
    {"grab", "hand1"},
    {"grabbing", "fleur"},
    {"n-resize", "top_side"},
    {"e-resize", "right_side"},
    {"s-resize", "bottom_side"},
    {"w-resize", "left_side"},
    {"ne-resize", "top_right_corner"},
    {"nw-resize", "top_left_corner"},
    {"se-resize", "bottom_right_corner"},
    {"sw-resize", "bottom_left_corner"},
    {"ew-resize", "sb_h_double_arrow"},
    {"ns-resize", "sb_v_double_arrow"},
    {"nesw-resize", "fd_double_arrow"},
    {"nwse-resize", "bd_double_arrow"},
    {"col-resize", "sb_h_double_arrow"},
    {"row-resize", "sb_v_double_arrow"},
    {"all-scroll", "fleur"},
    {"zoom-in", "left_ptr"},
    {"zoom-out", "left_ptr"},
};

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// The application

PrClockTime appLinuxNow() {
    // The monotonic clock, which X's Present, Wayland's compositors and poll's timeouts run on. Its identity is one for
    // the process.
    static const PrClockId clock = prClockIdNew();
    timespec now{};
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        PR_FAIL_AT("the monotonic clock is unavailable");
    return PrClockTime{double(now.tv_sec) * 1e3 + double(now.tv_nsec) / 1e6, clock};
}

void appLinuxAppInit(AppLinux* app, const PrAppOptions* options, AppWindowFrameStateFn frameState) {
    app->eventClock = PrClock{
        .destroyFn = [](PrClock*) { PR_FATAL("an application frees its own clock"); },
        .nowFn = [](const PrClock*) { return appLinuxNow(); },
        .systemNowFn = [](const PrClock*) {
            timespec now{};
            if (clock_gettime(CLOCK_REALTIME, &now) != 0)
                PR_FAIL_AT("the system time is unavailable");
            return prTimeSystemFromUnix(int64_t(now.tv_sec), uint32_t(now.tv_nsec));
        },
    };
    app->clock = &app->eventClock;
    app->stopFn = appLinuxStop;
    app->wakeFn = appLinuxWake;
    app->cancelFn = appLinuxCancel;
    app->quitCancelFn = appLinuxQuitCancel;
    app->requestQuitFn = appLinuxRequestQuit;
    app->setPresenceFn = appLinuxSetPresence;
    app->windowModelFn = appLinuxWindowModel;
    app->lifecycleFn = appLinuxLifecycle;
    app->isHiddenFn = appLinuxIsHidden;
    app->timerSetFn = appLinuxTimerSet;
    app->timerCancelFn = appLinuxTimerCancel;
    app->keyCodeLabelFn = appLinuxKeyCodeLabel;
    app->dataRetainFn = appLinuxDataRetain;
    app->dataReleaseFn = appLinuxDataRelease;
    app->dataReadFn = appLinuxDataRead;
    app->dataWriteFn = appLinuxDataWrite;
    app->dataWriteFileFn = appLinuxDataWriteFile;
    app->fileDialogFn = appLinuxFileDialog;
    appDataSourcesInit(app->sources);
    appDataRequestsInit(app->requests, app->sources);
    prMutexInit(&app->soonLock);
    app->wakeFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    app->headless = options->headless;
    app->presence = options->presence;
    app->windowModel = options->windowModel;
    app->lifecycle = PrAppLifecycle_Background;
    app->preferences = prAppUserPreferencesDefault();
    app->pointers = prAppPointersDefault();
    app->frameState = frameState;
    appLinuxKeyboardInit(app->keyboard);
}

void appLinuxAppReset(AppLinux* app) {
    for (uint32_t i = 0; i < app->soon.count; ++i)
        appAnswerDestroy(app->soon.data[i], &app->sources);
    app->soon.reset();
    prMutexReset(&app->soonLock);
    appDisplayListReset(app->displays);
    appDataStoreReset(app->clipboard);
    appDataStoreReset(app->selection);
    appDataRequestsReset(app->requests);
    appEventQueueReset(app->held, &app->sources);
    appDataSourcesReset(app->sources);
    appLinuxKeyboardReset(app->keyboard);
    app->windows.reset();
    app->fingers.reset();
    app->timers.reset();
    if (app->wakeFd >= 0)
        close(app->wakeFd);
    app->wakeFd = -1;
}

bool appLinuxRunStart(AppLinux* app, PrAppHandler handler) {
    app->handler = handler;
    app->wakePending.store(false);
    app->quitPending.store(false);
    app->running = true;
    app->inCallback = true;
    if (!handler.start(handler.context, app))
        app->stopFn(app);
    appLinuxEndCallback(app);
    return app->running;
}

void appLinuxRunFinish(AppLinux* app) {
    app->running = false;
    app->inCallback = true;
    app->handler.shutdown(app->handler.context, app);
    appLinuxEndCallback(app);
    // The windows that the program left open close with the run.
    while (app->windows.count != 0)
        prAppWindowDestroy(app->windows.data[app->windows.count - 1]);
    app->timers.reset();
    prMutexLock(&app->soonLock);
    for (uint32_t i = 0; i < app->soon.count; ++i)
        appAnswerDestroy(app->soon.data[i], &app->sources);
    app->soon.count = 0;
    prMutexUnlock(&app->soonLock);
}

void appLinuxPoll(AppLinux* app, struct pollfd* PR_NULLABLE fds, uint32_t count, PrClockTime deadline) {
    appLinuxService(app, appLinuxWait(app, fds, count, deadline));
}

bool appLinuxWait(AppLinux* app, struct pollfd* PR_NULLABLE fds, uint32_t count, PrClockTime deadline) {
    PrClockTime now = appLinuxNow();
    PrClockTime until = deadline;
    for (uint32_t i = 0; i < app->timers.count; ++i)
        until = prClockTimeEarliest(until, app->timers.data[i].due);
    int timeout = -1;
    if (!prClockTimeIsNone(until)) {
        double milliseconds = until - now;
        // The wait rounds up, so that what it waits for has come when it returns.
        timeout = milliseconds <= 0 ? 0 : milliseconds > 1e9 ? 1000000000 : int(milliseconds) + 1;
    }
    RawArray<struct pollfd> all;
    all.push(pollfd{.fd = app->wakeFd, .events = POLLIN, .revents = 0});
    for (uint32_t i = 0; i < count; ++i)
        all.push(fds[i]);
    int ready = poll(all.data, nfds_t(all.count), timeout);
    if (ready < 0 && errno != EINTR)
        ready = 0;
    for (uint32_t i = 0; i < count; ++i)
        fds[i].revents = ready > 0 ? all.data[i + 1].revents : 0;
    bool woken = ready > 0 && (all.data[0].revents & POLLIN) != 0;
    all.reset();
    return woken;
}

void appLinuxService(AppLinux* app, bool woken) {
    if (woken)
        serviceWake(app);
    if (app->running)
        serviceTimers(app);
}

void appLinuxSignal(AppLinux* app) {
    uint64_t one = 1;
    if (app->wakeFd >= 0)
        (void)!write(app->wakeFd, &one, sizeof(one));
}

void appLinuxStop(PrApp* base) {
    AppLinux* app = appOf(base);
    if (!app->running)
        return;
    app->running = false;
    appLinuxSignal(app);
}

void appLinuxWake(PrApp* base) {
    AppLinux* app = appOf(base);
    if (app->wakePending.exchange(true))
        return;
    appLinuxSignal(app);
}

void appLinuxCancel(PrApp* base, void* PR_NULLABLE context) {
    appDataRequestsCancel(appOf(base)->requests, context);
}

void appLinuxQuitCancel(PrApp* base) {
    AppLinux* app = appOf(base);
    if (app->quitDelivering)
        app->quitCancelled = true;
}

void appLinuxRequestQuit(PrApp* base) {
    AppLinux* app = appOf(base);
    app->quitPending.store(true);
    appLinuxSignal(app);
}

void appLinuxSetPresence(PrApp* base, PrAppPresence presence) {
    appOf(base)->presence = presence;
}

PrAppWindowModel appLinuxWindowModel(const PrApp* base) {
    return appOf(base)->windowModel;
}

PrAppLifecycle appLinuxLifecycle(const PrApp* base) {
    return appOf(base)->lifecycle;
}

bool appLinuxIsHidden(const PrApp* base) {
    return appOf(base)->hidden;
}

void appLinuxTimerSet(PrApp* base, uint64_t tag, double delay, double interval) {
    AppLinux* app = appOf(base);
    if (!app->running)
        return;
    appLinuxTimerCancel(base, tag);
    PrClockTime due = appLinuxNow() + (delay > 0 ? delay : 0);
    app->timers.push(AppLinuxTimer{.tag = tag, .due = due, .interval = interval > 0 ? interval : 0});
}

void appLinuxTimerCancel(PrApp* base, uint64_t tag) {
    AppLinux* app = appOf(base);
    for (uint32_t i = 0; i < app->timers.count; ++i) {
        if (app->timers.data[i].tag == tag) {
            app->timers.erase(i);
            return;
        }
    }
}

PrStringView appLinuxKeyCodeLabel(const PrApp* base, PrAppKeyCode code) {
    return appLinuxKeyboardLabel(appOf(base)->keyboard, code);
}

// ---------------------------------------------------------------------------------------------------------------------
// Delivery

void appLinuxDeliver(AppLinux* app, AppLinuxWindow* PR_NULLABLE window, const PrAppEvent& event) {
    if (app->running && app->inCallback) {
        appEventQueueHold(app->held, window, event);
        return;
    }
    if (app->running)
        callEvent(app, window, event);
    appDataSourceRelease(app->sources, prAppEventSource(&event));
    if (app->running)
        appLinuxEndCallback(app);
}

void appLinuxDeliver(AppLinuxWindow* window, const PrAppEvent& event) {
    appLinuxDeliver(window->app, window, event);
}

void appLinuxDeliverKind(AppLinux* app, PrAppEventKind kind) {
    if (!app->running)
        return;
    PrAppEvent event{};
    event.kind = kind;
    event.time = appLinuxNow();
    appLinuxDeliver(app, nullptr, event);
}

void appLinuxEndCallback(AppLinux* app) {
    app->inCallback = false;
    uint32_t at = 0;
    PrAppWindow* window = nullptr;
    PrAppEvent event{};
    AppAnswer* answer = nullptr;
    while (app->running && appEventQueueNext(app->held, &at, &window, &event, &answer)) {
        if (answer != nullptr)
            callAnswer(app, *answer);
        else
            callEvent(app, static_cast<AppLinuxWindow*>(window), event);
    }
    appEventQueueClear(app->held, &app->sources);
}

void appLinuxAnswerDeliver(AppLinux* app, AppAnswer* answer) {
    if (!app->running) {
        appAnswerDestroy(answer, &app->sources);
        return;
    }
    if (app->inCallback) {
        appEventQueueHoldAnswer(app->held, answer);
        return;
    }
    callAnswer(app, *answer);
    appAnswerDestroy(answer, &app->sources);
    appLinuxEndCallback(app);
}

void appLinuxAnswerSoon(AppLinux* app, AppAnswer* answer) {
    prMutexLock(&app->soonLock);
    app->soon.push(answer);
    prMutexUnlock(&app->soonLock);
    appLinuxSignal(app);
}

void appLinuxAnswerStatusSoon(AppLinux* app, uint32_t id, PrStatus status) {
    appLinuxAnswerSoon(app, appAnswerCreate(AppAnswerKind_Status, id, status));
}

void appLinuxSetLifecycle(AppLinux* app, PrAppLifecycle lifecycle) {
    if (app->lifecycle == lifecycle)
        return;
    app->lifecycle = lifecycle;
    appLinuxDeliverKind(app, PrAppEventKind_LifecycleChanged);
}

// ---------------------------------------------------------------------------------------------------------------------
// Data

void appLinuxDataRetain(PrApp* base, PrAppDataSource source) {
    appDataSourceRetain(appOf(base)->sources, source);
}

void appLinuxDataRelease(PrApp* base, PrAppDataSource source) {
    appDataSourceRelease(appOf(base)->sources, source);
}

void appLinuxDataRead(PrApp* base, const PrAppDataRead* read) {
    AppLinux* app = appOf(base);
    uint32_t id = appDataRequestsAdd(app->requests, read->source, read->kind, read->done, read->context, read->type);
    if (read->source == kPrAppDataSourceClipboard || read->source == kPrAppDataSourceSelection) {
        if (read->kind == PrAppDataReadKind_File) {
            appLinuxAnswerStatusSoon(app, id, PrStatus_NotSupported);
            return;
        }
        prMutexLock(&app->soonLock);
        AppDataStore* store = read->source == kPrAppDataSourceClipboard ? &app->clipboard : &app->selection;
        AppAnswer* answer = appAnswerCreate(AppAnswerKind_Store, id, PrStatus_Ok);
        appDataStoreSet(answer->store, appDataStoreContent(*store));
        app->soon.push(answer);
        prMutexUnlock(&app->soonLock);
        appLinuxSignal(app);
        return;
    }
    AppDataStore* store = appDataSourceStore(app->sources, read->source);
    if (read->kind == PrAppDataReadKind_File) {
        readFileSoon(app, id, store, read->index, read->offset, read->size);
        return;
    }
    if (store == nullptr) {
        appLinuxAnswerStatusSoon(app, id, PrStatus_NotFound);
        return;
    }
    // The request's reference keeps the source's store until the answer is delivered.
    AppAnswer* answer = appAnswerCreate(AppAnswerKind_Store, id, PrStatus_Ok);
    answer->external = store;
    appLinuxAnswerSoon(app, answer);
}

PrStatus appLinuxDataWrite(PrApp* base, PrAppDataSource source, const PrAppDataContent* content) {
    AppLinux* app = appOf(base);
    if (source != kPrAppDataSourceClipboard && source != kPrAppDataSourceSelection)
        return PrStatus_NotSupported;
    prMutexLock(&app->soonLock);
    appDataStoreSet(source == kPrAppDataSourceClipboard ? app->clipboard : app->selection, *content);
    prMutexUnlock(&app->soonLock);
    return PrStatus_Ok;
}

void appLinuxDataWriteFile(PrApp* base, PrAppDataSource source, uint32_t, uint64_t, PrByteView, PrAppDataStatusFn done,
        void* PR_NULLABLE context) {
    AppLinux* app = appOf(base);
    uint32_t id = appDataRequestsAdd(app->requests, source, AppDataAnswer_Status, (void (*)(void))done, context);
    appLinuxAnswerStatusSoon(app, id, PrStatus_NotSupported);
}

void appLinuxFileDialog(PrApp* base, const PrAppFileDialogDesc*, PrAppFileDialogFn done, void* PR_NULLABLE context) {
    AppLinux* app = appOf(base);
    uint32_t id = appDataRequestsAdd(app->requests, kPrAppDataSourceNone, AppDataAnswer_Source, (void (*)(void))done, context);
    appLinuxAnswerSoon(app, appAnswerCreate(AppAnswerKind_Source, id, PrStatus_NotSupported));
}

void appLinuxAnswerFromStoreSoon(AppLinux* app, uint32_t id, AppDataStore* PR_NULLABLE store) {
    AppAnswer* answer = appAnswerCreate(AppAnswerKind_Store, id, PrStatus_Ok);
    if (store != nullptr)
        appDataStoreSet(answer->store, appDataStoreContent(*store));
    appLinuxAnswerSoon(app, answer);
}

// ---------------------------------------------------------------------------------------------------------------------
// Windows

void appLinuxWindowInit(AppLinux* app, AppLinuxWindow* window, const PrAppWindowDesc* desc) {
    window->appFn = appLinuxWindowApp;
    window->titleFn = appLinuxWindowTitle;
    window->dragStartFn = appLinuxWindowDragStart;
    window->shareFn = appLinuxWindowShare;
    window->app = app;
    window->serial = ++app->lastSerial;
    window->delivery.handler = desc->handler;
    window->role = desc->role;
    window->title = prRawStringCopy(desc->title);
    window->minExtent = desc->minExtent;
    window->maxExtent = desc->maxExtent;
    window->cursor = PrAppCursor_Arrow;
}

void appLinuxWindowAdded(AppLinuxWindow* window) {
    window->app->windows.push(window);
}

void appLinuxWindowForget(AppLinuxWindow* window) {
    AppLinux* app = window->app;
    appEventQueueForget(app->held, window);
    for (uint32_t i = 0; i < app->windows.count; ++i) {
        if (app->windows.data[i] == window) {
            app->windows.erase(i);
            break;
        }
    }
    // A window that names this one for its text input names none.
    for (uint32_t i = 0; i < app->windows.count; ++i) {
        if (app->windows.data[i]->textInputWindow == window)
            app->windows.data[i]->textInputWindow = nullptr;
    }
}

void appLinuxWindowReset(AppLinuxWindow* window) {
    appTitleBarRegionsReset(window->titleBar);
    prRawStringReset(&window->title);
    window->keysDown.reset();
    window->keysDownMeaning.reset();
}

bool appLinuxWindowIsOpen(const AppLinux* app, const AppLinuxWindow* window, uint64_t serial) {
    for (uint32_t i = 0; i < app->windows.count; ++i) {
        if (app->windows.data[i] == window)
            return app->windows.data[i]->serial == serial;
    }
    return false;
}

PrApp* appLinuxWindowApp(const PrAppWindow* base) {
    return static_cast<const AppLinuxWindow*>(base)->app;
}

PrStringView appLinuxWindowTitle(const PrAppWindow* base) {
    return prRawStringView(&static_cast<const AppLinuxWindow*>(base)->title);
}

// A Linux window starts no drags of its own yet, so a drag ends at once, after the callback that asked for it.
void appLinuxWindowDragStart(PrAppWindow* base, const PrAppDragDesc*) {
    AppLinuxWindow* window = static_cast<AppLinuxWindow*>(base);
    PrAppEvent event{};
    event.kind = PrAppEventKind_DragEnd;
    event.time = appLinuxNow();
    event.drag.operation = PrAppDragOperation_None;
    appLinuxDeliver(window, event);
}

void appLinuxWindowShare(PrAppWindow* base, const PrAppDataContent*, PrRect, PrAppShareFn done, void* PR_NULLABLE context) {
    AppLinux* app = static_cast<AppLinuxWindow*>(base)->app;
    uint32_t id = appDataRequestsAdd(app->requests, kPrAppDataSourceNone, AppDataAnswer_Status, (void (*)(void))done, context);
    appLinuxAnswerStatusSoon(app, id, PrStatus_NotSupported);
}

void appLinuxWindowStoreTitle(AppLinuxWindow* window, PrStringView title) {
    prRawStringReset(&window->title);
    window->title = prRawStringCopy(title);
}

bool appLinuxWindowRunFrame(AppLinuxWindow* window, const PrAppFrame& frame) {
    AppLinux* app = window->app;
    if (!app->running)
        return true;
    if (app->inCallback) {
        window->frameRequested = true;
        return true;
    }
    window->frameRequested = false;
    window->framed = true;
    window->lastFrame = frame.time;
    uint64_t serial = window->serial;
    app->inCallback = true;
    PrAppOutput output{};
    bool open = appWindowDeliverFrame(window->delivery, window, &frame, &output);
    if (open) {
        if (output.cursor != window->cursor) {
            window->cursor = output.cursor;
            if (window->applyCursorFn != nullptr)
                window->applyCursorFn(window, output.cursor);
        }
        PrAppWindow* named = output.textInputWindow != nullptr ? output.textInputWindow : window;
        window->textInputWindow = output.hasTextInput ? named : nullptr;
        window->textInputKind = output.textInputKind;
        window->textInput = output.textInput;
        window->frameAt = output.frameTime;
        appTitleBarRegionsSet(window->titleBar, output);
        window->dropOperation = output.dropOperation;
        if (output.wantsFrame)
            window->requestFrameFn(window);
    } else {
        window->destroyFn(window);
    }
    appLinuxEndCallback(app);
    return open && appLinuxWindowIsOpen(app, window, serial);
}

PrClockTime appLinuxFallbackFrameTime(const AppLinuxWindow* window, PrClockTime now) {
    constexpr double kPeriod = 1000.0 / 60.0;
    if (!window->framed)
        return now;
    PrClockTime next = window->lastFrame + kPeriod;
    return next > now ? next : now;
}

bool appLinuxWindowFrameAtDue(const AppLinuxWindow* window, PrClockTime now) {
    return !prClockTimeIsNone(window->frameAt) && window->frameAt <= now;
}

void appLinuxPointer(AppLinuxWindow* window, PrAppEventKind kind, PrVec2 position, uint8_t button, PrClockTime time,
        PrVec2 movement) {
    AppLinux* app = window->app;
    uint64_t serial = window->serial;
    if (!window->pointerInside) {
        appLinuxPointerEnter(window, position, time);
        if (!isOpen(app, window, serial))
            return;
    }
    if (kind == PrAppEventKind_PointerDown) {
        countPress(window, position, button, time);
        if (button < kLinuxPointerButtons)
            window->buttons |= uint8_t(1u << button);
    } else if (kind == PrAppEventKind_PointerUp) {
        if (button >= kLinuxPointerButtons || (window->buttons & (1u << button)) == 0)
            return;
        window->buttons &= uint8_t(~(1u << button));
    }
    window->pointer = position;
    PrAppEvent event = pointerEvent(window, kind, position, button, time);
    if (kind == PrAppEventKind_PointerDown)
        event.pointer.clicks = window->clicks;
    if (kind == PrAppEventKind_PointerMove)
        event.pointer.movement = movement;
    if (!deliverChecked(window, event))
        return;
    if (kind == PrAppEventKind_PointerUp && window->buttons == 0 && window->leavePending)
        appLinuxPointerLeave(window, time);
}

// ---------------------------------------------------------------------------------------------------------------------
// Input

void appLinuxPointerEnter(AppLinuxWindow* window, PrVec2 position, PrClockTime time) {
    window->leavePending = false;
    if (window->pointerInside)
        return;
    window->pointerInside = true;
    window->pointer = position;
    appLinuxDeliver(window, pointerEvent(window, PrAppEventKind_PointerEnter, position, 0, time));
}

void appLinuxPointerLeave(AppLinuxWindow* window, PrClockTime time) {
    if (!window->pointerInside)
        return;
    if (window->buttons != 0) {
        window->leavePending = true;
        return;
    }
    window->pointerInside = false;
    window->leavePending = false;
    appLinuxDeliver(window, pointerEvent(window, PrAppEventKind_PointerLeave, window->pointer, 0, time));
}

void appLinuxSetPointers(AppLinux* app, PrAppPointers pointers) {
    if (app->pointers == pointers)
        return;
    app->pointers = pointers;
    for (AppLinuxWindow* window : app->windows)
        window->requestFrameFn(window);
}

void appLinuxFingerDown(AppLinuxWindow* window, uint32_t number, PrVec2 position, bool titleBar, PrClockTime time) {
    AppLinux* app = window->app;
    bool primary = true;
    for (const AppLinuxFinger& other : app->fingers)
        primary = primary && !other.primary;
    if (app->lastFinger < kFirstFinger - 1 || app->lastFinger == UINT32_MAX)
        app->lastFinger = kFirstFinger - 1;
    app->fingers.push(AppLinuxFinger{
        .number = number,
        .id = ++app->lastFinger,
        .window = window,
        .serial = window->serial,
        .position = position,
        .primary = primary,
        .titleBar = titleBar,
    });
    if (titleBar)
        return;
    AppLinuxFinger finger = app->fingers.last();
    if (!deliverChecked(window, fingerEvent(finger, PrAppEventKind_PointerEnter, time)))
        return;
    PrAppEvent event = fingerEvent(finger, PrAppEventKind_PointerDown, time);
    event.pointer.clicks = countPress(window, position, 0, time);
    appLinuxDeliver(window, event);
}

AppLinuxFinger* PR_NULLABLE appLinuxFingerOf(AppLinux* app, uint32_t number) {
    for (uint32_t i = 0; i < app->fingers.count; ++i) {
        AppLinuxFinger& finger = app->fingers.data[i];
        if (finger.number != number)
            continue;
        if (isOpen(app, finger.window, finger.serial))
            return &finger;
        app->fingers.erase(i);
        return nullptr;
    }
    return nullptr;
}

void appLinuxFingerMove(AppLinux* app, uint32_t number, PrVec2 position, PrClockTime time) {
    AppLinuxFinger* finger = appLinuxFingerOf(app, number);
    if (finger == nullptr)
        return;
    PrVec2 movement = position - finger->position;
    finger->position = position;
    if (finger->titleBar)
        return;
    PrAppEvent event = fingerEvent(*finger, PrAppEventKind_PointerMove, time);
    event.pointer.movement = movement;
    appLinuxDeliver(finger->window, event);
}

void appLinuxFingerUp(AppLinux* app, uint32_t number, bool canceled, PrClockTime time) {
    AppLinuxFinger* found = appLinuxFingerOf(app, number);
    if (found == nullptr)
        return;
    AppLinuxFinger finger = *found;
    app->fingers.erase(uint32_t(found - app->fingers.data));
    if (finger.titleBar)
        return;
    PrAppEventKind kind = canceled ? PrAppEventKind_PointerCancel : PrAppEventKind_PointerUp;
    if (deliverChecked(finger.window, fingerEvent(finger, kind, time)))
        appLinuxDeliver(finger.window, fingerEvent(finger, PrAppEventKind_PointerLeave, time));
}

void appLinuxScroll(AppLinuxWindow* window, PrVec2 delta, PrAppScrollUnit unit, PrClockTime time) {
    PrAppEvent event{};
    event.kind = PrAppEventKind_Scroll;
    event.time = time;
    event.modifiers = appLinuxKeyboardModifiers(window->app->keyboard);
    event.scroll.position = window->pointer;
    event.scroll.delta = delta;
    event.scroll.unit = unit;
    appLinuxDeliver(window, event);
}

void appLinuxKey(AppLinuxWindow* window, uint32_t code, bool pressed, bool repeat, PrClockTime time) {
    AppLinux* app = window->app;
    AppLinuxKeyboard& keyboard = app->keyboard;
    PrAppModifierFlags modifiers = appLinuxKeyboardModifiers(keyboard);
    AppLinuxKey key = appLinuxKeyboardKey(keyboard, code, pressed);
    // A lock key reports its state, which its press changes and its release does not.
    bool lock = key.key == PrAppKey_CapsLock || key.key == PrAppKey_NumLock;
    if (lock && !pressed)
        return;
    bool down = pressed;
    if (lock)
        down = !lockOn(keyboard, key.key == PrAppKey_CapsLock ? XKB_MOD_NAME_CAPS : XKB_MOD_NAME_NUM);
    PrAppEvent event{};
    event.kind = down ? PrAppEventKind_KeyDown : PrAppEventKind_KeyUp;
    event.time = time;
    event.modifiers = modifiers;
    event.keyboard.key = key.key;
    event.keyboard.code = key.code;
    event.keyboard.repeat = pressed && repeat;
    event.keyboard.composing = pressed && (key.dead || key.composing);
    event.keyboard.text = PrStringView(key.text);
    int32_t index = keyDownIndex(window, code);
    if (!lock && pressed && index < 0) {
        window->keysDown.push(code);
        window->keysDownMeaning.push(key.key);
    } else if (!lock && !pressed) {
        if (index < 0)
            return;
        event.keyboard.key = window->keysDownMeaning.data[index];
        window->keysDown.erase(uint32_t(index));
        window->keysDownMeaning.erase(uint32_t(index));
    }
    if (!deliverChecked(window, event) || !pressed)
        return;
    // A key that Control, Alt or Super modify is a command, and types nothing.
    constexpr PrAppModifierFlags kCommand = PrAppModifierFlag_Control | PrAppModifierFlag_Alt | PrAppModifierFlag_Super;
    if (key.committed[0] == '\0' || (modifiers & kCommand) != 0)
        return;
    PrAppEvent text{};
    text.kind = PrAppEventKind_Text;
    text.time = time;
    text.modifiers = modifiers;
    text.input.text = PrStringView(key.committed);
    appLinuxDeliver(window, text);
}

void appLinuxReleaseKeys(AppLinuxWindow* window, PrClockTime time) {
    AppLinux* app = window->app;
    uint64_t serial = window->serial;
    while (window->keysDown.count != 0) {
        uint32_t last = window->keysDown.count - 1;
        PrAppEvent event{};
        event.kind = PrAppEventKind_KeyUp;
        event.time = time;
        event.keyboard.key = window->keysDownMeaning.data[last];
        event.keyboard.code = appLinuxKeyCodeOfEvdev(window->keysDown.data[last]);
        window->keysDown.erase(last);
        window->keysDownMeaning.erase(last);
        appLinuxDeliver(window, event);
        if (!isOpen(app, window, serial))
            return;
    }
}

void appLinuxReleaseButtons(AppLinuxWindow* window, PrClockTime time) {
    AppLinux* app = window->app;
    uint64_t serial = window->serial;
    for (uint8_t button = 0; button < kLinuxPointerButtons; ++button) {
        if ((window->buttons & (1u << button)) == 0)
            continue;
        appLinuxPointer(window, PrAppEventKind_PointerUp, window->pointer, button, time);
        if (!isOpen(app, window, serial))
            return;
    }
}

const char* appLinuxCursorName(PrAppCursor cursor) {
    return kCursorNames[cursor < PrAppCursor_Count ? cursor : PrAppCursor_Arrow].name;
}

const char* PR_NULLABLE appLinuxCursorFallback(PrAppCursor cursor) {
    return kCursorNames[cursor < PrAppCursor_Count ? cursor : PrAppCursor_Arrow].fallback;
}

} // namespace pr_impl
