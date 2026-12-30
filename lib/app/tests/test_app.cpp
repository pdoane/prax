#include "pr/app.h"
#include "pr/app_backend.h"
#include "pr/array.h"
#include "pr/environment.h"
#include "pr/string.h"
#include "pr/vec.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

extern "C" int prTestAppCApi(void);

namespace pr_impl {

namespace {

// A fake application's window, which records the calls made to it.
struct FakeWindow : PrAppWindow {
    Array<String>* calls;
    PrApp* app;
    bool active;
    PrAppWindowHandler handler;     // the handler that the window was created with
};

// An application whose run calls the handler's start, event and shutdown once each, and which records the calls made to
// it and its window.
struct FakeApp : PrApp {
    Array<String> calls;
    FakeWindow window;
    bool running;
    Array<String> posted;
};

FakeApp& fakeOf(PrApp* app) {
    return *static_cast<FakeApp*>(app);
}

FakeWindow& windowOf(PrAppWindow* window) {
    return *static_cast<FakeWindow*>(window);
}

void call(PrAppWindow* window, const char* name) {
    windowOf(window).calls->push(name);
}

void createFakeWindow(FakeApp& fake) {
    FakeWindow& w = fake.window;
    w.calls = &fake.calls;
    w.app = &fake;
    w.destroyFn = [](PrAppWindow* window) { call(window, "destroy window"); };
    w.appFn = [](const PrAppWindow* window) { return static_cast<const FakeWindow*>(window)->app; };
    w.requestFrameFn = [](PrAppWindow* window) { call(window, "frame"); };
    w.setTitleFn = [](PrAppWindow* window, PrStringView) { call(window, "title"); };
    w.titleFn = [](const PrAppWindow*) -> PrStringView { return "Fake"; };
    w.requestAttentionFn = [](PrAppWindow* window) { call(window, "attention"); };
    w.surfaceFn = [](const PrAppWindow*) { return PrSurface{.kind = PrSurfaceKind_NsView}; };
}

void createFake(FakeApp& fake) {
    fake.destroyFn = [](PrApp* app) { fakeOf(app).calls.push("destroy"); };
    fake.runFn = [](PrApp* app, PrAppHandler handler) {
        FakeApp& fake = fakeOf(app);
        fake.calls.push("run");
        fake.running = true;
        if (handler.start(handler.context, app)) {
            PrAppEvent wake{.kind = PrAppEventKind_Wake};
            handler.event(handler.context, app, &wake);
        }
        handler.shutdown(handler.context, app);
        fake.running = false;
    };
    fake.stopFn = [](PrApp* app) { fakeOf(app).calls.push("stop"); };
    fake.wakeFn = [](PrApp* app) { fakeOf(app).calls.push("wake"); };
    fake.openUrlFn = [](PrApp*, PrStringView) -> PrStatus { return PrStatus_Ok; };
    // A read of text answers at once, which a backend never does, and a read of an image never answers.
    fake.dataReadFn = [](PrApp* app, const PrAppDataRead* read) {
        if (read->kind == PrAppDataReadKind_Text) {
            fakeOf(app).calls.push("read text");
            reinterpret_cast<PrAppDataTextFn>(read->done)(read->context, PrStatus_Ok, "text");
        } else if (read->kind == PrAppDataReadKind_Image) {
            fakeOf(app).calls.push("read image");
        }
    };
    fake.cancelFn = [](PrApp* app, void* PR_NULLABLE) { fakeOf(app).calls.push("cancel"); };
    fake.clock = manualClock();
    fake.dataWriteFn = [](PrApp* app, PrAppDataSource, const PrAppDataContent* content) -> PrStatus {
        fakeOf(app).calls.push(format("write {}", content->text));
        return PrStatus_Ok;
    };
    fake.windowCreateFn = [](PrApp* app, const PrAppWindowDesc* desc, PrAppWindow** out) -> PrStatus {
        FakeApp& fake = fakeOf(app);
        *out = nullptr;
        if (!fake.running)
            return PrStatus_InvalidState;
        fake.window.handler = desc->handler;
        *out = &fake.window;
        return PrStatus_Ok;
    };
    fake.displaysFn = [](const PrApp*, PrAppDisplayInfo* PR_NULLABLE out, uint32_t capacity) -> uint32_t {
        if (capacity != 0)
            out[0] = PrAppDisplayInfo{.id = 7, .display = prAppDisplayDefault(), .extent = {800, 600}, .main = true};
        return 1;
    };
    fake.displayInfoFn = [](const PrApp*, PrAppDisplayId id, PrAppDisplayInfo* out) {
        if (id != 7)
            return false;
        *out = PrAppDisplayInfo{.id = 7, .display = prAppDisplayDefault(), .extent = {800, 600}, .main = true};
        return true;
    };
    createFakeWindow(fake);
}

// A window handler whose callbacks do nothing.
PrAppWindowHandler idleHandler() {
    return PrAppWindowHandler{
        .open = [](void*, PrAppWindow*, const PrAppFrame*) { return true; },
        .frame = [](void*, PrAppWindow*, const PrAppFrame*) { return PrAppOutput{}; },
        .event = [](void*, PrAppWindow*, const PrAppEvent*) {},
    };
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the public header compiles as C") {
    CHECK(prTestAppCApi() == 0);
}

TEST_CASE("a run passes the handler to the backend, and a window created during it belongs to the application") {
    FakeApp fake{};
    createFake(fake);
    struct Run {
        Array<String> seen;
        PrAppWindow* window = nullptr;
    } run;
    int status = prAppRun(&fake, {
        .context = &run,
        .start = [](void* context, PrApp* app) {
            Run& r = *static_cast<Run*>(context);
            r.seen.push("start");
            PrAppWindowDesc desc{.title = "Window", .extent = {100, 50}, .handler = idleHandler()};
            CHECK(prAppWindowCreate(app, &desc, &r.window) == PrStatus_Ok);
            CHECK(prAppWindowApp(r.window) == app);
            return true;
        },
        .event = [](void* context, PrApp*, const PrAppEvent* event) {
            if (event->kind == PrAppEventKind_Wake)
                static_cast<Run*>(context)->seen.push("wake");
        },
        .shutdown = [](void* context, PrApp*) { static_cast<Run*>(context)->seen.push("shutdown"); },
    });
    CHECK(run.seen == Array<String>({"start", "wake", "shutdown"}));
    CHECK(run.window == &fake.window);
    // The run frees the application once it stops, and returns 0 when nothing set another status.
    CHECK(status == 0);
    CHECK(fake.calls.last() == "destroy");
}

TEST_CASE("an observer stands between each window and its handler, and sees the window created and destroyed") {
    FakeApp fake{};
    createFake(fake);
    struct Run {
        Array<String> seen;
        PrAppWindowHandler inner;
        PrAppWindow* window = nullptr;
    } run;
    prAppRun(&fake, {
        .context = &run,
        .start = [](void* PR_NULLABLE context, PrApp* app) {
            Run& r = *static_cast<Run*>(context);
            PrAppWindowObserver observer{
                .context = &r,
                .wrap = [](void* PR_NULLABLE context, PrAppWindowHandler handler) {
                    Run& r = *static_cast<Run*>(context);
                    r.seen.push("wrap");
                    r.inner = handler;
                    return PrAppWindowHandler{
                        .context = &r,
                        .open = [](void* PR_NULLABLE context, PrAppWindow* window, const PrAppFrame* frame) {
                            Run& r = *static_cast<Run*>(context);
                            r.seen.push("observed open");
                            return r.inner.open(r.inner.context, window, frame);
                        },
                        .frame = [](void* PR_NULLABLE, PrAppWindow*, const PrAppFrame*) { return PrAppOutput{}; },
                        .event = [](void* PR_NULLABLE, PrAppWindow*, const PrAppEvent*) {},
                    };
                },
                .created = [](void* PR_NULLABLE context, PrAppWindowHandler wrapped, PrAppWindow* PR_NULLABLE window) {
                    Run& r = *static_cast<Run*>(context);
                    r.seen.push(window != nullptr && wrapped.context == &r ? "created" : "failed");
                },
                .destroyed = [](void* PR_NULLABLE context, PrAppWindow*) {
                    static_cast<Run*>(context)->seen.push("destroyed");
                },
            };
            prAppSetWindowObserver(app, &observer);
            PrAppWindowDesc desc{
                .title = "Window",
                .handler = {
                    .context = &r,
                    .open = [](void* PR_NULLABLE context, PrAppWindow*, const PrAppFrame*) {
                        static_cast<Run*>(context)->seen.push("open");
                        return true;
                    },
                    .frame = [](void* PR_NULLABLE, PrAppWindow*, const PrAppFrame*) { return PrAppOutput{}; },
                    .event = [](void* PR_NULLABLE, PrAppWindow*, const PrAppEvent*) {},
                },
            };
            REQUIRE(prAppWindowCreate(app, &desc, &r.window) == PrStatus_Ok);
            // The backend calls the handler that the observer returned, which calls the window's own.
            FakeWindow& window = windowOf(r.window);
            PrAppFrame frame{};
            CHECK(window.handler.open(window.handler.context, r.window, &frame));
            prAppWindowDestroy(r.window);
            prAppSetWindowObserver(app, nullptr);
            return false;
        },
        .event = [](void* PR_NULLABLE, PrApp*, const PrAppEvent*) {},
        .shutdown = [](void* PR_NULLABLE, PrApp*) {},
    });
    CHECK(run.seen == Array<String>({"wrap", "created", "observed open", "open", "destroyed"}));
}

TEST_CASE("a window's frames are captured through what presents into it, once that is set") {
    FakeApp fake{};
    createFake(fake);
    createFakeWindow(fake);
    PrAppWindow* window = &fake.window;
    auto captured = [](void* PR_NULLABLE context, PrPixelView rgba) { *static_cast<PrUVec2*>(context) = rgba.extent; };
    PrUVec2 extent{};
    CHECK_FALSE(prAppWindowRequestCapture(window, captured, &extent));
    uint8_t pixel[4] = {1, 2, 3, 4};
    prAppWindowSetCapture(window, [](void* PR_NULLABLE context, PrAppCapturedFn done, void* PR_NULLABLE doneContext) {
        done(doneContext, PrPixelView{static_cast<const uint8_t*>(context), 4, {1, 1}});
    }, pixel);
    CHECK(prAppWindowRequestCapture(window, captured, &extent));
    CHECK(extent == PrUVec2{1, 1});
    prAppWindowSetCapture(window, nullptr, nullptr);
    CHECK_FALSE(prAppWindowRequestCapture(window, captured, &extent));
}

TEST_CASE("a window's semantic tree is made and acted on by whoever composes the window, once that is set") {
    FakeApp fake{};
    createFake(fake);
    createFakeWindow(fake);
    PrAppWindow* window = &fake.window;
    auto received = [](void* PR_NULLABLE context, const PrSemanticTree* PR_NULLABLE tree) {
        *static_cast<uint32_t*>(context) = tree != nullptr ? prSemanticTreeNodeCount(tree) : 0;
    };
    uint32_t nodes = 0;
    PrSemanticAddress address{.key = 1};
    auto acted = [](void* PR_NULLABLE context, bool did) { *static_cast<bool*>(context) = did; };
    bool did = false;
    CHECK_FALSE(prAppWindowRequestSemantics(window, received, &nodes));
    CHECK_FALSE(prAppWindowAct(window, &address, PrSemanticActionFlag_Press, "", acted, &did));
    uint64_t pressed = 0;
    auto semantics = [](void* PR_NULLABLE, PrAppSemanticsFn done, void* PR_NULLABLE doneContext) {
        PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
        done(doneContext, tree);
        prSemanticTreeDestroy(tree);
    };
    auto act = [](void* PR_NULLABLE context, const PrSemanticAddress* at, PrSemanticActionFlags, PrStringView,
            PrAppActedFn done, void* PR_NULLABLE doneContext) {
        *static_cast<uint64_t*>(context) = at->key;
        done(doneContext, true);
    };
    prAppWindowSetSemantics(window, semantics, act, &pressed);
    CHECK(prAppWindowRequestSemantics(window, received, &nodes));
    CHECK(nodes == 1);
    CHECK(prAppWindowAct(window, &address, PrSemanticActionFlag_Press, "", acted, &did));
    CHECK(pressed == 1);
    CHECK(did);
    prAppWindowSetSemantics(window, nullptr, nullptr, nullptr);
    CHECK_FALSE(prAppWindowRequestSemantics(window, received, &nodes));
    CHECK_FALSE(prAppWindowAct(window, &address, PrSemanticActionFlag_Press, "", acted, &did));
}

TEST_CASE("an application that exits with a status stops, and its run returns the status") {
    FakeApp fake{};
    createFake(fake);
    int status = prAppRun(&fake, {
        .start = [](void* PR_NULLABLE, PrApp* app) {
            prAppExit(app, 3);
            return false;
        },
        .event = [](void* PR_NULLABLE, PrApp*, const PrAppEvent*) {},
        .shutdown = [](void* PR_NULLABLE, PrApp*) {},
    });
    CHECK(status == 3);
    CHECK(fake.calls == Array<String>({"run", "stop", "destroy"}));
}

TEST_CASE("the default options make a no-activate application when PR_APP_NO_ACTIVATE is 1") {
    PrRawString saved = prEnvironmentVariable("PR_APP_NO_ACTIVATE");
    String before(prRawStringView(&saved));
    prRawStringReset(&saved);
    REQUIRE(prEnvironmentSetVariable("PR_APP_NO_ACTIVATE", "1"));
    CHECK(prAppOptionsDefault().noActivate);
    REQUIRE(prEnvironmentSetVariable("PR_APP_NO_ACTIVATE", "0"));
    CHECK_FALSE(prAppOptionsDefault().noActivate);
    REQUIRE(prEnvironmentRemoveVariable("PR_APP_NO_ACTIVATE"));
    PrAppOptions options = prAppOptionsDefault();
    CHECK_FALSE(options.noActivate);
    CHECK_FALSE(options.headless);
    CHECK(options.presence == PrAppPresence_Regular);
    if (before.count() != 0)
        REQUIRE(prEnvironmentSetVariable("PR_APP_NO_ACTIVATE", before));
}

TEST_CASE("an application's clock is the one that its backend gives") {
    TestClock clock;
    FakeApp fake{};
    createFake(fake);
    fake.clock = clock.get();
    CHECK(prAppClock(&fake) == clock.get());
}

TEST_CASE("a frame's extent in target pixels is its extent at its display's pixel ratio, rounded") {
    PrAppFrame frame{.extent = PrVec2{100.4f, 50.2f}, .display = {.pixelRatio = 1.5f}};
    PrUVec2 extent = prAppFrameTargetExtent(&frame);
    CHECK(extent.x == 151);
    CHECK(extent.y == 75);
}

TEST_CASE("a window is created only while its application runs") {
    FakeApp fake{};
    createFake(fake);
    PrAppWindowDesc desc{.handler = idleHandler()};
    PrAppWindow* window = &fake.window;
    CHECK(prAppWindowCreate(&fake, &desc, &window) == PrStatus_InvalidState);
    CHECK(window == nullptr);
}

TEST_CASE("the interface passes calls through") {
    FakeApp fake{};
    createFake(fake);
    PrApp* app = &fake;
    PrAppWindow* window = &fake.window;
    prAppWindowRequestFrame(window);
    prAppWake(app);
    prAppWindowSetTitle(window, "Title");
    prAppWindowRequestAttention(window);
    prAppWindowSetExtent(window, PrUVec2{10, 10});
    prAppWindowFocus(window);
    prAppStop(app);
    CHECK(prAppWindowTitle(window) == "Fake");
    CHECK(prAppWindowSurface(window).kind == PrSurfaceKind_NsView);
    prAppWindowDestroy(window);
    prAppWindowDestroy(nullptr);
    prAppDestroy(app);
    prAppDestroy(nullptr);
    CHECK(fake.calls == Array<String>({"frame", "wake", "title", "attention", "stop", "destroy window", "destroy"}));
}

TEST_CASE("the user's languages come from the backend, and a backend that names none appends nothing") {
    FakeApp fake{};
    createFake(fake);
    PrTextBuffer languages = {};
    prAppLanguages(&fake, &languages);
    CHECK(languages.size == 0);
    fake.languagesFn = [](const PrApp*, PrTextBuffer* out) { prTextBufferAppend(out, "fr-CA,en-US"); };
    prAppLanguages(&fake, &languages);
    CHECK(prTextBufferView(&languages) == "fr-CA,en-US");
    prTextBufferReset(&languages);
}

TEST_CASE("the system's time zone comes from the backend, and a backend that names none appends nothing") {
    FakeApp fake{};
    createFake(fake);
    PrTextBuffer zone = {};
    prAppTimeZone(&fake, &zone);
    CHECK(zone.size == 0);
    fake.timeZoneFn = [](const PrApp*, PrTextBuffer* out) { prTextBufferAppend(out, "America/New_York"); };
    prAppTimeZone(&fake, &zone);
    CHECK(prTextBufferView(&zone) == "America/New_York");
    prTextBufferReset(&zone);
}

TEST_CASE("the clipboard's reads, cancels and writes reach the backend") {
    FakeApp fake{};
    createFake(fake);
    String read;
    prAppDataReadText(&fake, kPrAppDataSourceClipboard, [](void* context, PrStatus status, PrStringView text) {
        CHECK(status == PrStatus_Ok);
        *static_cast<String*>(context) = String(text);
    }, &read);
    prAppDataReadImage(&fake, kPrAppDataSourceClipboard, [](void*, PrStatus, PrPixelView) {}, nullptr);
    prAppCancel(&fake, &read);
    CHECK(prAppDataWriteText(&fake, kPrAppDataSourceClipboard, "copied") == PrStatus_Ok);
    CHECK(read == "text");
    CHECK(fake.calls == Array<String>({"read text", "read image", "cancel", "write copied"}));
}

TEST_CASE("an enumerator's name is the enumerator without its prefix, and a flag's name is that of one flag") {
    CHECK(prAppEventKindName(PrAppEventKind_PointerMove) == "PointerMove");
    CHECK(prAppEventKindName(PrAppEventKind_Sensor) == "Sensor");
    CHECK(prAppEventKindName(PrAppEventKind(PrAppEventKind_Sensor + 1)).isNull());
    CHECK(prAppCursorName(PrAppCursor_ZoomOut) == "ZoomOut");
    CHECK(prAppWindowStateName(PrAppWindowState_Maximized) == "Maximized");
    CHECK(prAppModifierName(PrAppModifierFlag_Alt) == "Alt");
    CHECK(prAppModifierName(PrAppModifierFlag_Alt | PrAppModifierFlag_Shift).isNull());
    CHECK(prAppModifierName(0).isNull());
    CHECK(prAppDataFormName(PrAppDataFormFlag_Payload) == "Payload");
}

TEST_CASE("the displays come from the backend, and a window without positions reports none and stays Normal") {
    FakeApp fake{};
    createFake(fake);
    CHECK(prAppDisplays(&fake, nullptr, 0) == 1);
    PrAppDisplayInfo info{};
    CHECK(prAppDisplays(&fake, &info, 1) == 1);
    CHECK(info.id == 7);
    CHECK(info.main);
    PrAppDisplayInfo found{};
    CHECK(prAppDisplayInfoFromId(&fake, 7, &found));
    CHECK(found.extent.x == 800);
    CHECK_FALSE(prAppDisplayInfoFromId(&fake, 3, &found));
    PrAppDisplayPosition position{.display = 3};
    CHECK_FALSE(prAppWindowPosition(&fake.window, &position));
    CHECK(position.display == kPrAppDisplayNone);
    CHECK_FALSE(prAppWindowPointToDisplay(&fake.window, PrVec2{1, 2}, &position));
    PrVec2 point{3, 4};
    CHECK_FALSE(prAppWindowPointFromDisplay(&fake.window, &position, &point));
    CHECK(point.x == 0);
    CHECK(point.y == 0);
    prAppWindowSetPosition(&fake.window, &position);
    prAppWindowSetState(&fake.window, PrAppWindowState_Fullscreen);
    CHECK(prAppWindowState(&fake.window) == PrAppWindowState_Normal);
}

TEST_CASE("only the clipboard and the selection take writes") {
    FakeApp fake{};
    createFake(fake);
    CHECK(prAppDataWriteText(&fake, kPrAppDataSourceNone, "lost") == PrStatus_InvalidData);
    CHECK(prAppDataWriteText(&fake, kPrAppDataSourceSelection, "selected") == PrStatus_Ok);
    CHECK(fake.calls == Array<String>({"write selected"}));
}

TEST_CASE("an application without notifications posts none, and a window that cannot tell is active") {
    FakeApp fake{};
    createFake(fake);
    PrAppNotificationDesc desc{.title = "Title", .body = "Body", .tag = 7};
    CHECK(prAppNotificationPost(&fake, &desc) == PrStatus_NotSupported);
    CHECK(prAppWindowIsActive(&fake.window));
}

TEST_CASE("a notification reaches the backend, and the backend says whether the window is active") {
    FakeApp fake{};
    createFake(fake);
    PrApp* app = &fake;
    PrAppWindow* window = &fake.window;
    window->isActiveFn = [](const PrAppWindow* window) { return static_cast<const FakeWindow*>(window)->active; };
    app->notificationPostFn = [](PrApp* app, const PrAppNotificationDesc* desc) -> PrStatus {
        fakeOf(app).posted.push(format("{}|{}|{}", desc->title, desc->body, desc->tag));
        return PrStatus_Ok;
    };
    CHECK_FALSE(prAppWindowIsActive(window));
    fake.window.active = true;
    CHECK(prAppWindowIsActive(window));
    PrAppNotificationDesc desc{.title = "Build", .body = "done", .tag = 42};
    CHECK(prAppNotificationPost(app, &desc) == PrStatus_Ok);
    PrAppNotificationDesc untitled{.body = "only a body"};
    CHECK(prAppNotificationPost(app, &untitled) == PrStatus_Ok);
    CHECK(fake.posted == Array<String>({"Build|done|42", "|only a body|0"}));
}

TEST_CASE("named keys and codes take the names of UI Events") {
    CHECK(prAppKeyName(PrAppKey_Left) == "ArrowLeft");
    CHECK(prAppKeyName(PrAppKey_Dead) == "Dead");
    CHECK(prAppKeyName(PrAppKey_F20) == "F20");
    CHECK(prAppKeyName('A') == "");
    CHECK(prAppKeyName(PrAppKey_Unknown) == "");
    CHECK(prAppKeyCodeName(PrAppKeyCode_Unidentified) == "Unidentified");
    CHECK(prAppKeyCodeName(PrAppKeyCode_KeyQ) == "KeyQ");
    CHECK(prAppKeyCodeName(PrAppKeyCode_NumpadEnter) == "NumpadEnter");
    CHECK(prAppKeyCodeName(PrAppKeyCode_Pause) == "Pause");
    CHECK(prAppKeyCodeName(PrAppKeyCode_Count) == "Unidentified");
}

TEST_CASE("a scroll resolves to pixels by its unit") {
    PrAppEvent pixels{.kind = PrAppEventKind_Scroll, .scroll = {.delta = PrVec2{3, -4}}};
    PrVec2 resolved = prAppEventScrollPixels(&pixels, 20);
    CHECK(resolved.x == 3.0f);
    CHECK(resolved.y == -4.0f);
    PrAppEvent lines{.kind = PrAppEventKind_Scroll, .scroll = {.delta = PrVec2{1, -2}, .unit = PrAppScrollUnit_Line}};
    resolved = prAppEventScrollPixels(&lines, 20);
    CHECK(resolved.x == 20.0f);
    CHECK(resolved.y == -40.0f);
}

TEST_CASE("the back and forward mouse buttons and a horizontal swipe map to back and forward navigation") {
    auto pressed = [](uint8_t button, PrAppEventKind kind = PrAppEventKind_PointerDown) {
        PrAppEvent event{.kind = kind, .pointer = {.button = button}};
        return prAppEventNavigation(&event);
    };
    CHECK(pressed(kPrAppPointerButtonBack) == PrAppNavigation_Back);
    CHECK(pressed(kPrAppPointerButtonForward) == PrAppNavigation_Forward);
    CHECK(pressed(0) == PrAppNavigation_None);
    CHECK(pressed(kPrAppPointerButtonBack, PrAppEventKind_PointerUp) == PrAppNavigation_None);
    auto swiped = [](PrVec2 swipe, PrAppGesturePhase phase = PrAppGesturePhase_Begin) {
        PrAppEvent event{.kind = PrAppEventKind_Gesture};
        event.gesture = {.kind = PrAppGestureKind_Swipe, .phase = phase, .swipe = swipe};
        return prAppEventNavigation(&event);
    };
    CHECK(swiped(PrVec2{1, 0}) == PrAppNavigation_Back);
    CHECK(swiped(PrVec2{-1, 0}) == PrAppNavigation_Forward);
    CHECK(swiped(PrVec2{0, 1}) == PrAppNavigation_None);
    CHECK(swiped(PrVec2{1, 0}, PrAppGesturePhase_Cancel) == PrAppNavigation_None);
    PrAppEvent magnify{.kind = PrAppEventKind_Gesture};
    magnify.gesture = {.kind = PrAppGestureKind_Magnify, .swipe = PrVec2{1, 0}};
    CHECK(prAppEventNavigation(&magnify) == PrAppNavigation_None);
}

TEST_CASE("an event placed in a view has the view's position and lengths, and a scroll by lines keeps its delta") {
    PrAppEvent move{
        .kind = PrAppEventKind_PointerMove,
        .pointer = {.position = {30, 50}, .button = 2, .contactSize = {8, 8}, .movement = {4, -2}},
    };
    PrAppEvent placed = prAppEventPlaced(&move, PrVec2{10, 20}, 2);
    CHECK(placed.pointer.position.x == 10);
    CHECK(placed.pointer.position.y == 15);
    CHECK(placed.pointer.movement.x == 2);
    CHECK(placed.pointer.movement.y == -1);
    CHECK(placed.pointer.contactSize.x == 4);
    CHECK(placed.pointer.button == 2);
    PrAppEvent pixels{.kind = PrAppEventKind_Scroll, .scroll = {.position = {10, 20}, .delta = {0, 40}}};
    CHECK(prAppEventPlaced(&pixels, PrVec2{10, 20}, 2).scroll.delta.y == 20);
    PrAppEvent lines{.kind = PrAppEventKind_Scroll, .scroll = {.delta = {0, 3}, .unit = PrAppScrollUnit_Line}};
    CHECK(prAppEventPlaced(&lines, PrVec2{10, 20}, 2).scroll.delta.y == 3);
    PrAppEvent key{.kind = PrAppEventKind_KeyDown, .keyboard = {.key = 'A'}};
    CHECK(prAppEventPlaced(&key, PrVec2{10, 20}, 2).keyboard.key == 'A');
}

TEST_CASE("an event's text and position are those of the member that its kind uses") {
    PrAppEvent key{.kind = PrAppEventKind_KeyDown, .keyboard = {.key = 'A', .text = "a"}};
    PrAppEvent paste{.kind = PrAppEventKind_Paste, .input = {.text = "pasted"}};
    PrAppEvent press{.kind = PrAppEventKind_PointerDown, .pointer = {.position = {1, 2}, .button = 1}};
    PrAppEvent wheel{.kind = PrAppEventKind_Scroll, .scroll = {.position = {3, 4}, .delta = {0, 5}}};
    PrAppEvent wake{.kind = PrAppEventKind_Wake};
    CHECK(prAppEventText(&key) == "a");
    CHECK(prAppEventText(&paste) == "pasted");
    CHECK(prAppEventText(&press) == "");
    prAppEventSetText(&key, "b");
    prAppEventSetText(&paste, "c");
    prAppEventSetText(&press, "ignored");
    CHECK(key.keyboard.text == "b");
    CHECK(key.keyboard.key == 'A');
    CHECK(paste.input.text == "c");
    CHECK(press.pointer.button == 1);

    PrVec2 at{9, 9};
    CHECK(prAppEventPosition(&press, &at));
    CHECK(at.x == 1);
    CHECK(prAppEventPosition(&wheel, &at));
    CHECK(at.y == 4);
    CHECK_FALSE(prAppEventPosition(&wake, &at));
    CHECK(at.x == 0);
    // Moving a scroll keeps its delta.
    prAppEventSetPosition(&wheel, PrVec2{6, 7});
    prAppEventSetPosition(&key, PrVec2{6, 7});
    CHECK(wheel.scroll.position.x == 6);
    CHECK(wheel.scroll.delta.y == 5);
    CHECK(key.keyboard.key == 'A');
}

TEST_CASE("an event's source is a drop's content or an open's files, which retain and release keep") {
    PrAppEvent drop{.kind = PrAppEventKind_Drop, .drag = {.drop = 7}};
    PrAppEvent open{.kind = PrAppEventKind_Open, .open = {.source = 8}};
    PrAppEvent over{.kind = PrAppEventKind_DragOver, .drag = {.drop = 9}};
    CHECK(prAppEventSource(&drop) == 7);
    CHECK(prAppEventSource(&open) == 8);
    CHECK(prAppEventSource(&over) == kPrAppDataSourceNone);

    // The backend sees the retains and releases of the sources.
    static Array<PrAppDataSource> retained;
    static Array<PrAppDataSource> released;
    PrApp app{};
    app.dataRetainFn = [](PrApp*, PrAppDataSource source) { retained.push(source); };
    app.dataReleaseFn = [](PrApp*, PrAppDataSource source) { released.push(source); };
    prAppEventRetain(&app, &drop);
    prAppEventRetain(&app, &open);
    prAppEventRelease(&app, &drop);
    CHECK(retained == Array<PrAppDataSource>({7, 8}));
    CHECK(released == Array<PrAppDataSource>({7}));
}

TEST_CASE("two views' outputs take the earlier frame time") {
    PrAppOutput none{};
    PrAppOutput early{.frameTime = manualTime(1)};
    PrAppOutput late{.frameTime = manualTime(2)};
    CHECK(prAppOutputMerge(early, late, false).frameTime == manualTime(1));
    CHECK(prAppOutputMerge(late, early, false).frameTime == manualTime(1));
    CHECK(prAppOutputMerge(none, late, false).frameTime == manualTime(2));
    CHECK(prAppOutputMerge(late, none, false).frameTime == manualTime(2));
    CHECK(prClockTimeIsNone(prAppOutputMerge(none, none, false).frameTime));
}

TEST_CASE("a view's output is placed in the window, and two views' outputs merge") {
    PrAppOutput page{.cursor = PrAppCursor_Hand, .hasTextInput = true, .textInput = {1, 2, 3, 4}};
    PrAppOutput placed = prAppOutputPlaced(page, PrVec2{10, 20}, 2);
    CHECK(placed.textInput.left == 12);
    CHECK(placed.textInput.top == 24);
    CHECK(placed.textInput.right == 16);
    CHECK(placed.textInput.bottom == 28);

    PrAppOutput chrome{.cursor = PrAppCursor_Arrow, .wantsFrame = true};
    PrAppOutput overPage = prAppOutputMerge(chrome, placed, true);
    CHECK(overPage.cursor == PrAppCursor_Hand);
    CHECK(overPage.wantsFrame);
    CHECK(overPage.hasTextInput);
    CHECK(overPage.textInput.left == 12);
    CHECK(prAppOutputMerge(chrome, placed, false).cursor == PrAppCursor_Arrow);
    CHECK(!prAppOutputMerge(chrome, PrAppOutput{}, false).hasTextInput);
}

TEST_CASE("a caret in another window stays as it is when its output is placed, and goes with it when outputs merge") {
    FakeApp fake{};
    createFake(fake);
    PrAppOutput page{.hasTextInput = true, .textInput = {1, 2, 3, 4}, .textInputWindow = &fake.window};
    PrAppOutput placed = prAppOutputPlaced(page, PrVec2{10, 20}, 2);
    CHECK(placed.textInput.left == 1);
    CHECK(placed.textInput.bottom == 4);
    CHECK(placed.textInputWindow == &fake.window);
    CHECK(prAppOutputMerge(PrAppOutput{}, placed, false).textInputWindow == &fake.window);
}

TEST_CASE("merged outputs go back if either view does") {
    PrAppOutput still{};
    PrAppOutput goes{.goesBack = true};
    CHECK(prAppOutputMerge(still, goes, false).goesBack);
    CHECK(prAppOutputMerge(goes, still, true).goesBack);
    CHECK(!prAppOutputMerge(still, still, false).goesBack);
}

TEST_CASE("merged outputs take the drop operation of the view under the pointer") {
    PrAppOutput chrome{.dropOperation = PrAppDragOperation_None};
    PrAppOutput page{.dropOperation = PrAppDragOperation_Copy};
    CHECK(prAppOutputMerge(chrome, page, true).dropOperation == PrAppDragOperation_Copy);
    CHECK(prAppOutputMerge(chrome, page, false).dropOperation == PrAppDragOperation_None);
    CHECK(prAppOutputPlaced(page, PrVec2{10, 20}, 2).dropOperation == PrAppDragOperation_Copy);
}
