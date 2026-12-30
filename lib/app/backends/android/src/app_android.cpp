// The Android application backend: the application's run, on the thread that runs the program's main().
//
// The run polls the thread's looper, which the activity's messages (android_host.h), the choreographer's refreshes and
// the backend's own wakes wake. android_lifecycle.cpp decides what the activity's commands make of the lifecycle, the
// surface and the frames, and android_input.cpp translates the input. No callback runs during another: what arrives
// during one waits for it to return.

#include "pr/app_android.h"

#include "pr/alloc.h"
#include "pr/android_java.h"
#include "pr/app_backend.h"
#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/clock_backend.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/text_buffer.h"

#include "app/backends/android/src/android_host.h"
#include "app/backends/android/src/android_input.h"
#include "app/backends/android/src/android_lifecycle.h"
#include "app/backends/shared/src/app_shared_data.h"
#include "app/backends/shared/src/app_shared_delivery.h"
#include "app/backends/shared/src/app_shared_events.h"

#include <android/choreographer.h>
#include <android/input.h>
#include <android/looper.h>
#include <android/native_window.h>
#include <time.h>

namespace pr_impl {

namespace {

// The id of the only display, the device's screen.
constexpr PrAppDisplayId kAndroidScreen = 1;

// The orientations that an activity asks for (ActivityInfo.SCREEN_ORIENTATION_*).
enum {
    AndroidOrientation_Unspecified = -1,
    AndroidOrientation_Landscape = 0,
    AndroidOrientation_Portrait = 1,
    AndroidOrientation_SensorLandscape = 6,
    AndroidOrientation_SensorPortrait = 7,
    AndroidOrientation_ReverseLandscape = 8,
    AndroidOrientation_ReversePortrait = 9,
    AndroidOrientation_FullUser = 13,
};
typedef jint AndroidOrientation;

// A timer of the program: its tag, when it fires next, and the interval of its repeats in milliseconds, or zero.
struct AndroidTimer {
    uint64_t tag;
    PrClockTime due;
    double interval;
};

struct AndroidWindow;

// The application. A process runs one at a time.
struct AndroidApp : PrApp {
    PrClock eventClock;                     // the application's clock (prAppClock), the system's uptime
    PrAppHandler handler;
    AppDataSources sources;
    AppDataRequests requests;
    AndroidLifecycle lifecycle;
    bool inCallback;                        // a callback is running, and no other may start
    AndroidWindow* PR_NULLABLE window;

    // A QuitRequested event is being delivered, and the program cancelled it (prAppQuitCancel).
    bool quitDelivering;
    bool quitCancelled;

    // The activity's surface, a reference, and its extent in pixels, while it has one.
    ANativeWindow* PR_NULLABLE native;
    PrVec2 nativeExtent;

    AndroidConfiguration configuration;
    PrRawString languages;
    PrRawString timeZone;
    AndroidInsets insets;
    float headroomLimit;                    // the most that the program asks for, or 0 for all of the display's

    ALooper* PR_NULLABLE looper;
    AChoreographer* PR_NULLABLE choreographer;
    bool vsync;                             // the choreographer called back for a frame

    AndroidPointers pointers;
    bool capsLock;
    RawArray<AndroidTimer> timers;

    // The events and answers that arrived during the running callback, in order.
    AppEventQueue held;

    // What other threads ask of the loop: a wake, a quit, and answers, which `soonLock` guards.
    Atomic<bool> wakePending;
    Atomic<bool> quitPending;
    PrMutex soonLock;
    RawArray<AppAnswer*> soon;
};

// The window, which fills the activity.
struct AndroidWindow : PrAppWindow {
    AndroidApp* app;
    AppWindowDelivery delivery;
    PrRawString title;
    PrClockTime lastFrame;
    PrClockTime frameAt;                    // the time that the latest output asked a frame for, if it did

    // The text input of the latest output, as the activity was told.
    bool editing;
    PrAppTextInputKind textInputKind;
    PrRect textInput;

    // What the surface's layer was last told of its brightness, and for which surface.
    ANativeWindow* PR_NULLABLE headroomSurface;
    float headroomDrawn;
    float headroomAsked;

    bool goesBack;    // whether the window goes back, as the activity was told
};

AndroidApp* runningApp = nullptr;

AndroidApp* appOf(PrApp* app) {
    return static_cast<AndroidApp*>(app);
}

const AndroidApp* appOf(const PrApp* app) {
    return static_cast<const AndroidApp*>(app);
}

AndroidWindow* windowOf(PrAppWindow* window) {
    return static_cast<AndroidWindow*>(window);
}

const AndroidWindow* windowOf(const PrAppWindow* window) {
    return static_cast<const AndroidWindow*>(window);
}

// Returns the time `milliseconds` of the system's uptime, which the activity's events carry, on the application's
// clock. The clock's identity is one for the process.
PrClockTime timeOf(double milliseconds) {
    static const PrClockId clock = prClockIdNew();
    return PrClockTime{milliseconds, clock};
}

PrClockTime now() {
    timespec time{};
    if (clock_gettime(CLOCK_MONOTONIC, &time) != 0)
        PR_FAIL_AT("the monotonic clock is unavailable");
    return timeOf(double(time.tv_sec) * 1e3 + double(time.tv_nsec) / 1e6);
}

// ---------------------------------------------------------------------------------------------------------------------
// The activity's methods

// The activity, for the calling thread, while it lasts: null once it is destroyed.
struct Activity {
    JNIEnv* PR_NULLABLE env;
    jobject PR_NULLABLE object;
};

Activity activityOpen() {
    JNIEnv* env = prAndroidJavaEnv();
    return Activity{env, env != nullptr ? androidHostActivity(env) : nullptr};
}

// Ends the use of the activity. An exception that a call left goes with it. Returns true if there was none.
bool activityClose(Activity& activity) {
    if (activity.object == nullptr)
        return false;
    bool clean = activity.env->ExceptionCheck() == JNI_FALSE;
    activity.env->ExceptionClear();
    activity.env->DeleteLocalRef(activity.object);
    activity = Activity{};
    return clean;
}

// Calls a method of the activity that returns nothing.
template <typename... Args>
void activityCall(jmethodID method, Args... args) {
    Activity activity = activityOpen();
    if (activity.object != nullptr)
        activity.env->CallVoidMethod(activity.object, method, args...);
    activityClose(activity);
}

// ---------------------------------------------------------------------------------------------------------------------
// The display

PrAppOrientation orientationOf(const AndroidConfiguration& configuration) {
    bool landscape = configuration.screen.x > configuration.screen.y;
    bool flipped = configuration.rotation >= 2;
    if (landscape)
        return flipped ? PrAppOrientation_LandscapeFlipped : PrAppOrientation_Landscape;
    return flipped ? PrAppOrientation_PortraitFlipped : PrAppOrientation_Portrait;
}

PrAppDisplay displayOf(const AndroidConfiguration& configuration) {
    PrAppDisplay display = prAppDisplayDefault();
    display.pixelRatio = configuration.density;
    display.color.headroom = configuration.headroom;
    display.color.potentialHeadroom = configuration.potentialHeadroom;
    display.color.gamut = configuration.wideGamut ? PrColorSpace_DisplayP3 : PrColorSpace_Srgb;
    return display;
}

PrAppDisplayInfo screenInfo(const AndroidApp* app) {
    const AndroidConfiguration& configuration = app->configuration;
    PrAppDisplayInfo info{};
    info.id = kAndroidScreen;
    info.name = "Screen";
    info.display = displayOf(configuration);
    info.extent = configuration.screen;
    info.workArea = PrRect{0, 0, configuration.screen.x, configuration.screen.y};
    info.refreshRate = configuration.refreshRate;
    info.orientation = orientationOf(configuration);
    info.main = true;
    return info;
}

// ---------------------------------------------------------------------------------------------------------------------
// Delivery

void endCallback(AndroidApp* app);
void command(AndroidApp* app, AndroidCommand command);

// Returns the frame as the window is now.
PrAppFrame frameNow(AndroidWindow* window) {
    AndroidApp* app = window->app;
    float ratio = app->configuration.density;
    AndroidFrameInsets insets = androidFrameInsets(app->insets, app->nativeExtent, ratio);
    PrAppFrame frame{};
    frame.time = now();
    frame.delta = prClockTimeIsNone(window->lastFrame) ? 0 : frame.time - window->lastFrame;
    frame.extent = PrVec2{app->nativeExtent.x / ratio, app->nativeExtent.y / ratio};
    frame.display = displayOf(app->configuration);
    frame.preferences = prAppUserPreferencesDefault();
    frame.preferences.colorScheme = app->configuration.night ? PrAppColorScheme_Dark : PrAppColorScheme_Light;
    frame.preferences.textScale = app->configuration.fontScale;
    frame.preferences.scrollbarsTakeSpace = false;
    frame.preferences.scrollbarVisibility = PrAppScrollbarVisibility_WhileActive;
    frame.pointers = app->configuration.pointers;
    frame.safeArea = insets.safeArea;
    frame.keyboard = insets.keyboard;
    return frame;
}

PrAppFrame frameState(PrAppWindow* window) {
    return frameNow(windowOf(window));
}

// Calls the program with an event, as no other callback runs. A window that the program destroyed during the call is
// freed.
void callEvent(AndroidApp* app, AndroidWindow* PR_NULLABLE window, const PrAppEvent& event) {
    app->inCallback = true;
    if (window == nullptr)
        app->handler.event(app->handler.context, app, &event);
    else if (!appWindowDeliverEvent(window->delivery, window, &event, frameState))
        window->destroyFn(window);
    app->inCallback = false;
}

void callAnswer(AndroidApp* app, AppAnswer& answer) {
    app->inCallback = true;
    appAnswerCall(answer, app->requests, app->sources);
    app->inCallback = false;
}

// Delivers an event to `window`, or to the application if it is null, now if no callback runs, and otherwise after the
// callback.
void deliver(AndroidApp* app, AndroidWindow* PR_NULLABLE window, const PrAppEvent& event) {
    if (!app->lifecycle.running) {
        appDataSourceRelease(app->sources, prAppEventSource(&event));
        return;
    }
    if (app->inCallback) {
        appEventQueueHold(app->held, window, event);
        return;
    }
    callEvent(app, window, event);
    appDataSourceRelease(app->sources, prAppEventSource(&event));
    endCallback(app);
}

void deliverKind(AndroidApp* app, PrAppEventKind kind) {
    PrAppEvent event{};
    event.kind = kind;
    event.time = now();
    deliver(app, nullptr, event);
}

// Delivers an event to the window while it has a surface. The window has no input without one, and opens only with it.
void deliverToWindow(AndroidApp* app, const PrAppEvent& event) {
    if (app->window != nullptr && app->lifecycle.surface)
        deliver(app, app->window, event);
}

void endCallback(AndroidApp* app) {
    app->inCallback = false;
    uint32_t at = 0;
    PrAppWindow* window = nullptr;
    PrAppEvent event{};
    AppAnswer* answer = nullptr;
    while (app->lifecycle.running && appEventQueueNext(app->held, &at, &window, &event, &answer)) {
        if (answer != nullptr)
            callAnswer(app, *answer);
        else
            callEvent(app, static_cast<AndroidWindow*>(window), event);
    }
    appEventQueueClear(app->held, &app->sources);
}

void answerDeliver(AndroidApp* app, AppAnswer* answer) {
    if (!app->lifecycle.running) {
        appAnswerDestroy(answer, &app->sources);
        return;
    }
    if (app->inCallback) {
        appEventQueueHoldAnswer(app->held, answer);
        return;
    }
    callAnswer(app, *answer);
    appAnswerDestroy(answer, &app->sources);
    endCallback(app);
}

// Hands an answer to the loop, which delivers it soon. Any thread may call it.
void answerSoon(AndroidApp* app, AppAnswer* answer) {
    prMutexLock(&app->soonLock);
    app->soon.push(answer);
    prMutexUnlock(&app->soonLock);
    ALooper_wake(app->looper);
}

// ---------------------------------------------------------------------------------------------------------------------
// Frames and the surface

void vsync(int64_t, void*) {
    if (runningApp != nullptr)
        runningApp->vsync = true;
}

// Tells the activity of the window's text input, as its latest output gives it, in the window's pixels.
void textInputChanged(AndroidWindow* window, bool editing, PrAppTextInputKind kind, PrRect caret) {
    bool same =
        editing == window->editing && (!editing || (kind == window->textInputKind && caret == window->textInput));
    if (same)
        return;
    window->editing = editing;
    window->textInputKind = kind;
    window->textInput = caret;
    // A variadic call takes a Java float as a double.
    double ratio = double(window->app->configuration.density);
    activityCall(androidActivityMethods().textInput, jboolean(editing), jint(kind), double(caret.left) * ratio,
        double(caret.top) * ratio, double(caret.right) * ratio, double(caret.bottom) * ratio);
}

// Tells the activity whether the window or the system goes back.
void goesBackChanged(AndroidWindow* window, bool goesBack) {
    if (goesBack == window->goesBack)
        return;
    window->goesBack = goesBack;
    activityCall(androidActivityMethods().setGoesBack, jboolean(goesBack));
}

// Tells the surface's layer the headroom that a frame is about to be drawn for, and what the program asks for.
void headroomChanged(AndroidWindow* window, float drawn) {
    AndroidApp* app = window->app;
    if (!app->configuration.extendedRange)
        return;
    float asked = app->configuration.potentialHeadroom;
    if (app->headroomLimit >= 1 && app->headroomLimit < asked)
        asked = app->headroomLimit;
    if (window->headroomSurface == app->native && window->headroomDrawn == drawn && window->headroomAsked == asked)
        return;
    window->headroomSurface = app->native;
    window->headroomDrawn = drawn;
    window->headroomAsked = asked;
    activityCall(androidActivityMethods().setHeadroom, double(drawn), double(asked));
}

void applyOutput(AndroidWindow* window, const PrAppOutput& output) {
    if (output.wantsFrame)
        command(window->app, AndroidCommand_RequestFrame);
    window->frameAt = output.frameTime;
    bool editing = output.hasTextInput && (output.textInputWindow == nullptr || output.textInputWindow == window);
    textInputChanged(window, editing, output.textInputKind, output.textInput);
    goesBackChanged(window, output.goesBack);
}

// Runs the window's frame, which the lifecycle allows only while the window has a surface.
void runFrame(AndroidApp* app) {
    AndroidWindow* window = app->window;
    if (window == nullptr || app->inCallback)
        return;
    PrAppFrame frame = frameNow(window);
    window->lastFrame = frame.time;
    headroomChanged(window, frame.display.color.headroom);
    PrAppOutput output{};
    app->inCallback = true;
    bool open = appWindowDeliverFrame(window->delivery, window, &frame, &output);
    app->inCallback = false;
    if (open)
        applyOutput(window, output);
    else
        window->destroyFn(window);
    endCallback(app);
}

// Applies a command to the lifecycle, and does what it says. The window's CloseRequested comes as the activity ends,
// before the run does, if the window opened.
void command(AndroidApp* app, AndroidCommand which) {
    AndroidLifecycleEffects effects = androidLifecycleApply(app->lifecycle, which);
    if (effects.scheduleFrame && app->choreographer != nullptr)
        AChoreographer_postFrameCallback64(app->choreographer, vsync, nullptr);
    if (effects.lifecycleChanged)
        deliverKind(app, PrAppEventKind_LifecycleChanged);
    if (effects.runFrame)
        runFrame(app);
    if (effects.closeRequested && app->window != nullptr && app->window->delivery.opened && !app->inCallback) {
        PrAppEvent event{};
        event.kind = PrAppEventKind_CloseRequested;
        event.time = now();
        callEvent(app, app->window, event);
    }
}

void setNative(AndroidApp* app, ANativeWindow* PR_NULLABLE native, PrVec2 extent) {
    if (app->native != nullptr)
        ANativeWindow_release(app->native);
    app->native = native;
    app->nativeExtent = extent;
}

// Takes the activity's surface, or its loss. A surface that takes the place of another is a new one to the program, and
// one that only changed its size asks for a frame of it.
void surfaceChanged(AndroidApp* app, AndroidMessage& message) {
    ANativeWindow* native = message.surface.window;
    message.surface.window = nullptr;
    if (native == nullptr) {
        command(app, AndroidCommand_TermWindow);
        setNative(app, nullptr, PrVec2{0, 0});
        return;
    }
    bool same = native == app->native;
    if (!same && app->native != nullptr)
        command(app, AndroidCommand_TermWindow);
    setNative(app, native, message.surface.extent);
    command(app, same ? AndroidCommand_RequestFrame : AndroidCommand_InitWindow);
}

// ---------------------------------------------------------------------------------------------------------------------
// The activity's messages

// Takes the activity's configuration, and reports what changed.
void configurationChanged(AndroidApp* app, AndroidMessage& message) {
    AndroidConfiguration old = app->configuration;
    app->configuration = message.configuration;
    app->pointers.pixelRatio = message.configuration.density;
    bool first = old.density == 0;
    const AndroidConfiguration& configuration = app->configuration;
    bool display = configuration.density != old.density || configuration.screen != old.screen ||
        configuration.rotation != old.rotation || configuration.refreshRate != old.refreshRate;
    bool locale = prRawStringView(&message.text) != prRawStringView(&app->languages);
    bool zone = prRawStringView(&message.more) != prRawStringView(&app->timeZone);
    prRawStringReset(&app->languages);
    prRawStringReset(&app->timeZone);
    app->languages = message.text;
    app->timeZone = message.more;
    message.text = prRawStringNull();
    message.more = prRawStringNull();
    if (first)
        return;
    if (display)
        deliverKind(app, PrAppEventKind_DisplaysChanged);
    if (locale)
        deliverKind(app, PrAppEventKind_LocaleChanged);
    if (zone)
        deliverKind(app, PrAppEventKind_TimeZoneChanged);
    // The frame reports the preferences, such as the dark mode.
    command(app, AndroidCommand_RequestFrame);
}

// Delivers a key, with the text that it types after it. A key's meaning is the character that it types without
// modifiers, or for a key that types none, what the table says. A lock key sends KeyDown as it turns on and KeyUp as it
// turns off.
void key(AndroidApp* app, const AndroidMessage& message) {
    const AndroidKeyPress& press = message.key;
    AndroidKey known{};
    bool named = androidKeyOf(press.keycode, &known);
    bool prints = press.character >= 0x20 && press.character != 0x7f;
    if (!named && !prints)
        return;
    PrAppEvent event{};
    event.kind = press.down ? PrAppEventKind_KeyDown : PrAppEventKind_KeyUp;
    event.time = timeOf(press.time);
    event.modifiers = androidModifiersOf(press.meta);
    event.keyboard.key = prints ? PrAppKey(press.character) : known.key;
    event.keyboard.code = known.code;
    event.keyboard.repeat = press.down && press.repeat;
    event.keyboard.text = prRawStringView(&message.text);
    if (known.code == PrAppKeyCode_CapsLock) {
        if (!press.down || press.repeat)
            return;
        app->capsLock = !app->capsLock;
        event.kind = app->capsLock ? PrAppEventKind_KeyDown : PrAppEventKind_KeyUp;
    } else {
        app->capsLock = (press.meta & AMETA_CAPS_LOCK_ON) != 0;
    }
    deliverToWindow(app, event);
    if (!press.types)
        return;
    PrAppEvent text{};
    text.kind = PrAppEventKind_Text;
    text.time = event.time;
    text.modifiers = event.modifiers;
    text.input.text = prRawStringView(&message.text);
    deliverToWindow(app, text);
}

void motion(AndroidApp* app, AndroidMessage& message) {
    message.motion.motion.time = timeOf(message.motion.time);
    PrAppEvent events[kAndroidMotionEvents];
    uint32_t made = androidMotionEvents(app->pointers, message.motion.motion, events);
    for (uint32_t i = 0; i < made; ++i)
        deliverToWindow(app, events[i]);
}

void text(AndroidApp* app, const AndroidMessage& message) {
    PrAppEvent event{};
    switch (message.input.kind) {
        case AndroidText_Composition: event.kind = PrAppEventKind_CompositionUpdate; break;
        case AndroidText_CompositionEnd: event.kind = PrAppEventKind_CompositionEnd; break;
        default: event.kind = PrAppEventKind_Text; break;
    }
    event.time = now();
    event.input.text = prRawStringView(&message.text);
    event.input.selection = message.input.selection;
    deliverToWindow(app, event);
}

void receive(AndroidApp* app, AndroidMessage& message) {
    switch (message.kind) {
        case AndroidMessageKind_Command: command(app, message.command); break;
        case AndroidMessageKind_Surface: surfaceChanged(app, message); break;
        case AndroidMessageKind_Redraw: command(app, AndroidCommand_RequestFrame); break;
        case AndroidMessageKind_Configuration: configurationChanged(app, message); break;
        case AndroidMessageKind_Insets:
            if (!(message.insets == app->insets)) {
                app->insets = message.insets;
                command(app, AndroidCommand_RequestFrame);
            }
            break;
        case AndroidMessageKind_LowMemory: deliverKind(app, PrAppEventKind_LowMemory); break;
        case AndroidMessageKind_Motion: motion(app, message); break;
        case AndroidMessageKind_Key: key(app, message); break;
        case AndroidMessageKind_Text: text(app, message); break;
        default: break;
    }
}

// Takes what the activity sent, in order.
void receiveAll(AndroidApp* app) {
    RawArray<AndroidMessage> messages = androidHostTake();
    for (uint32_t i = 0; i < messages.count; ++i) {
        receive(app, messages.data[i]);
        androidMessageReset(messages.data[i]);
    }
    messages.reset();
    androidHostDone();
}

// ---------------------------------------------------------------------------------------------------------------------
// The loop

// Returns the wait of the loop, in milliseconds: until the next timer, or the frame that the output asked a time for,
// or -1 for none.
int waitOf(AndroidApp* app) {
    PrClockTime until = app->window != nullptr ? app->window->frameAt : prClockTimeNone();
    for (uint32_t i = 0; i < app->timers.count; ++i)
        until = prClockTimeEarliest(until, app->timers.data[i].due);
    if (prClockTimeIsNone(until))
        return -1;
    double milliseconds = until - now();
    // The wait rounds up, so that what it waits for has come when it returns.
    return milliseconds <= 0 ? 0 : milliseconds > 1e9 ? 1000000000 : int(milliseconds) + 1;
}

// Delivers the timers that are due. A timer that repeats is due again an interval later. The program may set or cancel
// timers during each event, so the timers that are due are taken first, and each fires if it is still due.
void serviceTimers(AndroidApp* app) {
    PrClockTime time = now();
    RawArray<uint64_t> due;
    for (uint32_t i = 0; i < app->timers.count; ++i) {
        if (app->timers.data[i].due <= time)
            due.push(app->timers.data[i].tag);
    }
    for (uint32_t i = 0; i < due.count && app->lifecycle.running; ++i) {
        for (uint32_t j = 0; j < app->timers.count; ++j) {
            AndroidTimer& timer = app->timers.data[j];
            if (timer.tag != due.data[i] || timer.due > time)
                continue;
            PrAppEvent event{};
            event.kind = PrAppEventKind_Timer;
            event.time = time;
            event.tag = timer.tag;
            if (timer.interval == 0)
                app->timers.erase(j);
            else
                timer.due = time + timer.interval;
            deliver(app, nullptr, event);
            break;
        }
    }
    due.reset();
}

// Asks the program to quit, and stops the run unless it cancels.
void requestedQuit(AndroidApp* app) {
    app->quitCancelled = false;
    app->quitDelivering = true;
    deliverKind(app, PrAppEventKind_QuitRequested);
    app->quitDelivering = false;
    if (!app->quitCancelled)
        app->stopFn(app);
}

// Delivers what came since the last pass: the activity's messages, the frame of a refresh, the answers, the wake, the
// quit, the timers, and the frame that the output asked a time for.
void service(AndroidApp* app) {
    receiveAll(app);
    if (app->vsync) {
        app->vsync = false;
        command(app, AndroidCommand_Vsync);
    }
    prMutexLock(&app->soonLock);
    RawArray<AppAnswer*> answers = app->soon;
    app->soon = RawArray<AppAnswer*>{};
    prMutexUnlock(&app->soonLock);
    for (uint32_t i = 0; i < answers.count; ++i)
        answerDeliver(app, answers.data[i]);
    answers.reset();
    if (app->lifecycle.running && app->wakePending.exchange(false))
        deliverKind(app, PrAppEventKind_Wake);
    if (app->lifecycle.running && app->quitPending.exchange(false))
        requestedQuit(app);
    if (app->lifecycle.running)
        serviceTimers(app);
    AndroidWindow* window = app->window;
    if (window != nullptr && !prClockTimeIsNone(window->frameAt) && window->frameAt <= now()) {
        window->frameAt = prClockTimeNone();
        command(app, AndroidCommand_RequestFrame);
    }
}

// Frees the answers that wait for the loop, as the run ends or the application goes.
void discardSoon(AndroidApp* app) {
    prMutexLock(&app->soonLock);
    for (uint32_t i = 0; i < app->soon.count; ++i)
        appAnswerDestroy(app->soon.data[i], &app->sources);
    app->soon.count = 0;
    prMutexUnlock(&app->soonLock);
}

// ---------------------------------------------------------------------------------------------------------------------
// The application's functions

void run(PrApp* base, PrAppHandler handler) {
    AndroidApp* app = appOf(base);
    app->handler = handler;
    app->lifecycle = androidLifecycleStart();
    runningApp = app;
    app->choreographer = AChoreographer_getInstance();
    app->inCallback = true;
    androidHostOpen(app->looper);
    // What has come is delivered after `start` returns.
    receiveAll(app);
    if (!handler.start(handler.context, app))
        app->stopFn(app);
    endCallback(app);
    while (app->lifecycle.running) {
        void* source = nullptr;
        ALooper_pollOnce(waitOf(app), nullptr, nullptr, &source);
        service(app);
    }
    app->inCallback = true;
    handler.shutdown(handler.context, app);
    app->inCallback = false;
    // The window that the program left open closes with the run.
    if (app->window != nullptr)
        prAppWindowDestroy(app->window);
    appEventQueueClear(app->held, &app->sources);
    discardSoon(app);
    app->timers.reset();
    setNative(app, nullptr, PrVec2{0, 0});
    app->choreographer = nullptr;
    runningApp = nullptr;
    androidHostClose();
}

void stop(PrApp* base) {
    AndroidApp* app = appOf(base);
    if (!app->lifecycle.running)
        return;
    command(app, AndroidCommand_RunStop);
    ALooper_wake(app->looper);
}

void destroy(PrApp* base) {
    AndroidApp* app = appOf(base);
    discardSoon(app);
    appDataRequestsReset(app->requests);
    appEventQueueReset(app->held, &app->sources);
    appDataSourcesReset(app->sources);
    prMutexReset(&app->soonLock);
    app->soon.reset();
    app->timers.reset();
    prRawStringReset(&app->languages);
    prRawStringReset(&app->timeZone);
    ALooper_release(app->looper);
    prMemoryFree(app);
}

void wake(PrApp* base) {
    AndroidApp* app = appOf(base);
    if (!app->wakePending.exchange(true))
        ALooper_wake(app->looper);
}

void cancel(PrApp* base, void* PR_NULLABLE context) {
    appDataRequestsCancel(appOf(base)->requests, context);
}

void quitCancel(PrApp* base) {
    AndroidApp* app = appOf(base);
    if (app->quitDelivering)
        app->quitCancelled = true;
}

void requestQuit(PrApp* base) {
    AndroidApp* app = appOf(base);
    app->quitPending.store(true);
    ALooper_wake(app->looper);
}

PrAppWindowModel windowModel(const PrApp*) {
    return PrAppWindowModel_Single;
}

PrAppLifecycle lifecycle(const PrApp* base) {
    return appOf(base)->lifecycle.reported;
}

void languages(const PrApp* base, PrTextBuffer* out) {
    prTextBufferAppend(out, prRawStringView(&appOf(base)->languages));
}

void timeZone(const PrApp* base, PrTextBuffer* out) {
    prTextBufferAppend(out, prRawStringView(&appOf(base)->timeZone));
}

void timerCancel(PrApp* base, uint64_t tag) {
    AndroidApp* app = appOf(base);
    for (uint32_t i = 0; i < app->timers.count; ++i) {
        if (app->timers.data[i].tag == tag) {
            app->timers.erase(i);
            return;
        }
    }
}

void timerSet(PrApp* base, uint64_t tag, double delay, double interval) {
    AndroidApp* app = appOf(base);
    if (!app->lifecycle.running)
        return;
    timerCancel(base, tag);
    app->timers.push(AndroidTimer{
        .tag = tag,
        .due = now() + (delay > 0 ? delay : 0),
        .interval = interval > 0 ? interval : 0,
    });
}

uint32_t displays(const PrApp* base, PrAppDisplayInfo* PR_NULLABLE out, uint32_t capacity) {
    if (capacity != 0)
        out[0] = screenInfo(appOf(base));
    return 1;
}

bool displayInfo(const PrApp* base, PrAppDisplayId id, PrAppDisplayInfo* out) {
    if (id != kAndroidScreen)
        return false;
    *out = screenInfo(appOf(base));
    return true;
}

void setOrientations(PrApp*, PrAppOrientationFlags orientations) {
    constexpr PrAppOrientationFlags kLandscape = PrAppOrientationFlag_Landscape | PrAppOrientationFlag_LandscapeFlipped;
    constexpr PrAppOrientationFlags kPortrait = PrAppOrientationFlag_Portrait | PrAppOrientationFlag_PortraitFlipped;
    AndroidOrientation asked = AndroidOrientation_FullUser;
    switch (orientations & PrAppOrientationFlag_All) {
        case 0: asked = AndroidOrientation_Unspecified; break;
        case PrAppOrientationFlag_Landscape: asked = AndroidOrientation_Landscape; break;
        case PrAppOrientationFlag_Portrait: asked = AndroidOrientation_Portrait; break;
        case PrAppOrientationFlag_LandscapeFlipped: asked = AndroidOrientation_ReverseLandscape; break;
        case PrAppOrientationFlag_PortraitFlipped: asked = AndroidOrientation_ReversePortrait; break;
        case kLandscape: asked = AndroidOrientation_SensorLandscape; break;
        case kPortrait: asked = AndroidOrientation_SensorPortrait; break;
        default: break;
    }
    activityCall(androidActivityMethods().setOrientation, asked);
}

PrStatus openUrl(PrApp*, PrStringView url) {
    Activity activity = activityOpen();
    if (activity.object == nullptr)
        return PrStatus_InvalidState;
    jstring string = prAndroidStringTo(activity.env, url);
    jboolean opened = activity.env->CallBooleanMethod(activity.object, androidActivityMethods().openUrl, string);
    activity.env->DeleteLocalRef(string);
    return activityClose(activity) && opened != JNI_FALSE ? PrStatus_Ok : PrStatus_Io;
}

// Android keeps the system awake with the display.
void setAwake(PrApp*, PrAppAwakeFlags flags) {
    activityCall(androidActivityMethods().setAwake, jboolean(flags != 0));
}

void hapticPlay(PrApp*, PrAppHaptic haptic) {
    // HapticFeedbackConstants, of those that Android 10 has.
    enum { LongPress = 0, VirtualKey = 1, KeyboardTap = 3, ClockTick = 4, ContextClick = 6 };
    jint constant = VirtualKey;
    switch (haptic) {
        case PrAppHaptic_Selection: constant = ClockTick; break;
        case PrAppHaptic_Light: constant = KeyboardTap; break;
        case PrAppHaptic_Medium: constant = VirtualKey; break;
        case PrAppHaptic_Success: constant = ContextClick; break;
        case PrAppHaptic_Heavy:
        case PrAppHaptic_Warning:
        case PrAppHaptic_Error: constant = LongPress; break;
        default: break;
    }
    activityCall(androidActivityMethods().haptic, constant);
}

// ---------------------------------------------------------------------------------------------------------------------
// Data

void dataRetain(PrApp* base, PrAppDataSource source) {
    appDataSourceRetain(appOf(base)->sources, source);
}

void dataRelease(PrApp* base, PrAppDataSource source) {
    appDataSourceRelease(appOf(base)->sources, source);
}

// Reads the clipboard's text and HTML into `store`.
void readClipboard(AppDataStore& store) {
    Activity activity = activityOpen();
    if (activity.object == nullptr)
        return;
    jobject array = activity.env->CallObjectMethod(activity.object, androidActivityMethods().clipboard);
    bool read = activity.env->ExceptionCheck() == JNI_FALSE;
    activity.env->ExceptionClear();
    for (jsize i = 0; read && i < 2; ++i) {
        jobject element = activity.env->GetObjectArrayElement(static_cast<jobjectArray>(array), i);
        PrRawString string = prAndroidStringFrom(activity.env, static_cast<jstring>(element));
        PrStringView view = prRawStringView(&string);
        if (view.data != nullptr && i == 0)
            appDataStoreSetText(store, view);
        else if (view.data != nullptr)
            appDataStoreSetHtml(store, view);
        prRawStringReset(&string);
        activity.env->DeleteLocalRef(element);
    }
    activity.env->DeleteLocalRef(array);
    activityClose(activity);
}

void dataRead(PrApp* base, const PrAppDataRead* read) {
    AndroidApp* app = appOf(base);
    uint32_t id = appDataRequestsAdd(app->requests, read->source, read->kind, read->done, read->context, read->type);
    if (read->kind == PrAppDataReadKind_File) {
        answerSoon(app, appAnswerCreate(AppAnswerKind_Bytes, id, PrStatus_NotSupported));
        return;
    }
    // The other sources are the program's own, or empty, as the selection is.
    AppAnswer* answer = appAnswerCreate(AppAnswerKind_Store, id, PrStatus_Ok);
    if (read->source == kPrAppDataSourceClipboard)
        readClipboard(answer->store);
    answerSoon(app, answer);
}

PrStatus dataWrite(PrApp*, PrAppDataSource source, const PrAppDataContent* content) {
    if (source != kPrAppDataSourceClipboard)
        return PrStatus_NotSupported;
    PrStringView plain = content->text;
    if (plain.data == nullptr && content->urlCount != 0)
        plain = content->urls[0];
    if (plain.data == nullptr && content->html.data == nullptr)
        return PrStatus_NotSupported;
    Activity activity = activityOpen();
    if (activity.object == nullptr)
        return PrStatus_InvalidState;
    jstring text = prAndroidStringTo(activity.env, plain);
    jstring html = prAndroidStringTo(activity.env, content->html);
    activity.env->CallVoidMethod(activity.object, androidActivityMethods().setClipboard, text, html);
    bool written = activity.env->ExceptionCheck() == JNI_FALSE;
    activity.env->ExceptionClear();
    activity.env->DeleteLocalRef(text);
    activity.env->DeleteLocalRef(html);
    activityClose(activity);
    return written ? PrStatus_Ok : PrStatus_Io;
}

void answerNotSupported(AndroidApp* app, PrAppDataSource source, AppDataAnswer answer, AppAnswerKind kind,
        void (*done)(void), void* PR_NULLABLE context) {
    uint32_t id = appDataRequestsAdd(app->requests, source, answer, done, context);
    answerSoon(app, appAnswerCreate(kind, id, PrStatus_NotSupported));
}

void dataWriteFile(PrApp* base, PrAppDataSource source, uint32_t, uint64_t, PrByteView, PrAppDataStatusFn done,
        void* PR_NULLABLE context) {
    answerNotSupported(appOf(base), source, AppDataAnswer_Status, AppAnswerKind_Status, (void (*)(void))done, context);
}

void fileDialog(PrApp* base, const PrAppFileDialogDesc*, PrAppFileDialogFn done, void* PR_NULLABLE context) {
    answerNotSupported(appOf(base), kPrAppDataSourceNone, AppDataAnswer_Source, AppAnswerKind_Source,
        (void (*)(void))done, context);
}

// ---------------------------------------------------------------------------------------------------------------------
// The window's functions

void windowDestroy(PrAppWindow* base) {
    AndroidWindow* window = windowOf(base);
    if (appWindowDeliveryDeferDestroy(window->delivery))
        return;
    AndroidApp* app = window->app;
    textInputChanged(window, false, PrAppTextInputKind_Text, PrRect{});
    if (app->window == window)
        app->window = nullptr;
    appEventQueueForget(app->held, window);
    prRawStringReset(&window->title);
    prMemoryFree(window);
}

PrApp* windowApp(const PrAppWindow* base) {
    return windowOf(base)->app;
}

void requestFrame(PrAppWindow* base) {
    command(windowOf(base)->app, AndroidCommand_RequestFrame);
}

// The activity's title is the application's label, so the window keeps its title for itself.
void setTitle(PrAppWindow* base, PrStringView title) {
    prRawStringReplace(&windowOf(base)->title, title);
}

PrStringView title(const PrAppWindow* base) {
    return prRawStringView(&windowOf(base)->title);
}

bool isActive(const PrAppWindow* base) {
    return windowOf(base)->app->lifecycle.reported == PrAppLifecycle_Active;
}

bool isOccluded(const PrAppWindow* base) {
    const AndroidLifecycle& state = windowOf(base)->app->lifecycle;
    return !state.surface || state.reported == PrAppLifecycle_Background;
}

void setHiddenSystemBars(PrAppWindow*, PrAppSystemBarFlags hidden) {
    // Android's home indicator is its navigation bar.
    constexpr PrAppSystemBarFlags kNavigation = PrAppSystemBarFlag_Navigation | PrAppSystemBarFlag_HomeIndicator;
    activityCall(androidActivityMethods().setHiddenBars, jboolean((hidden & PrAppSystemBarFlag_Status) != 0),
        jboolean((hidden & kNavigation) != 0));
}

// The window starts no drags, so a drag ends at once, after the callback that asked for it.
void dragStart(PrAppWindow* base, const PrAppDragDesc*) {
    AndroidWindow* window = windowOf(base);
    PrAppEvent event{};
    event.kind = PrAppEventKind_DragEnd;
    event.time = now();
    event.drag.operation = PrAppDragOperation_None;
    deliver(window->app, window, event);
}

void share(PrAppWindow* base, const PrAppDataContent*, PrRect, PrAppShareFn done, void* PR_NULLABLE context) {
    answerNotSupported(windowOf(base)->app, kPrAppDataSourceNone, AppDataAnswer_Status, AppAnswerKind_Status,
        (void (*)(void))done, context);
}

PrSurface surface(const PrAppWindow* base) {
    const AndroidApp* app = windowOf(base)->app;
    if (app->native == nullptr)
        return PrSurface{};
    return PrSurface{
        .kind = PrSurfaceKind_AndroidWindow,
        .handle = app->native,
        .extendedRange = app->configuration.extendedRange,
    };
}

PrStatus windowCreate(PrApp* base, const PrAppWindowDesc* desc, PrAppWindow* PR_NULLABLE* PR_NONNULL out) {
    AndroidApp* app = appOf(base);
    if (!app->lifecycle.running)
        return PrStatus_InvalidState;
    if (app->window != nullptr || desc->role != PrAppWindowRole_Normal)
        return PrStatus_NotSupported;
    AndroidWindow* window = allocZeroed<AndroidWindow>();
    window->destroyFn = windowDestroy;
    window->appFn = windowApp;
    window->requestFrameFn = requestFrame;
    window->setTitleFn = setTitle;
    window->titleFn = title;
    window->isActiveFn = isActive;
    window->isOccludedFn = isOccluded;
    window->setHiddenSystemBarsFn = setHiddenSystemBars;
    window->dragStartFn = dragStart;
    window->shareFn = share;
    window->surfaceFn = surface;
    window->app = app;
    window->delivery.handler = desc->handler;
    window->title = prRawStringCopy(desc->title);
    app->window = window;
    command(app, AndroidCommand_RequestFrame);
    *out = window;
    return PrStatus_Ok;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrApp* PR_NULLABLE prAppAndroidCreate(const PrAppOptions*) {
    if (!androidHostPresent())
        return nullptr;
    AndroidApp* app = allocZeroed<AndroidApp>();
    app->eventClock = PrClock{
        .destroyFn = [](PrClock*) { PR_FATAL("an application frees its own clock"); },
        .nowFn = [](const PrClock*) { return now(); },
        .systemNowFn = [](const PrClock*) {
            timespec time{};
            if (clock_gettime(CLOCK_REALTIME, &time) != 0)
                PR_FAIL_AT("the system time is unavailable");
            return prTimeSystemFromUnix(int64_t(time.tv_sec), uint32_t(time.tv_nsec));
        },
    };
    app->clock = &app->eventClock;
    app->destroyFn = destroy;
    app->runFn = run;
    app->stopFn = stop;
    app->wakeFn = wake;
    app->cancelFn = cancel;
    app->windowModelFn = windowModel;
    app->lifecycleFn = lifecycle;
    app->languagesFn = languages;
    app->timeZoneFn = timeZone;
    app->quitCancelFn = quitCancel;
    app->requestQuitFn = requestQuit;
    app->timerSetFn = timerSet;
    app->timerCancelFn = timerCancel;
    app->displaysFn = displays;
    app->displayInfoFn = displayInfo;
    app->setOrientationsFn = setOrientations;
    app->dataRetainFn = dataRetain;
    app->dataReleaseFn = dataRelease;
    app->dataReadFn = dataRead;
    app->dataWriteFn = dataWrite;
    app->dataWriteFileFn = dataWriteFile;
    app->fileDialogFn = fileDialog;
    app->openUrlFn = openUrl;
    app->setAwakeFn = setAwake;
    app->hapticPlayFn = hapticPlay;
    app->windowCreateFn = windowCreate;
    app->lifecycle.reported = PrAppLifecycle_Background;
    app->pointers = androidPointersStart(1.0f);
    AndroidMessage configuration = androidHostConfiguration();
    configurationChanged(app, configuration);
    androidMessageReset(configuration);
    app->looper = ALooper_prepare(0);
    ALooper_acquire(app->looper);
    appDataSourcesInit(app->sources);
    appDataRequestsInit(app->requests, app->sources);
    prMutexInit(&app->soonLock);
    return app;
}

void prAppAndroidSetHeadroom(PrApp* app, float headroom) {
    AndroidApp* android = appOf(app);
    android->headroomLimit = headroom;
    command(android, AndroidCommand_RequestFrame);
}
