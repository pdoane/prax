#include "pr/alloc.h"
#include "pr/app_backend.h"
#include "pr/app_host.h"
#include "pr/array.h"
#include "pr/command.h"
#include "pr/environment.h"
#include "pr/file.h"
#include "pr/http.h"
#include "pr/http_select.h"
#include "pr/json.h"
#include "pr/net_sockets.h"
#include "pr/semantic.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/thread.h"
#include "pr/time.h"

#include "tools/harness/harness_files.h"

#include "tools/harness/test.h"

extern "C" int prTestAppHostCApi(void);

namespace pr_impl {

using namespace harness;
using namespace pr;

namespace {

struct FakeApp;

// A window of the fake application: its handler, and whether a frame was asked for.
struct FakeWindow : PrAppWindow {
    FakeApp* fake;
    PrAppWindowHandler handler;
    bool frameRequested;
    bool opened;
};

// An application whose run loop runs on the caller's thread: it delivers wakes, timers that are due, and the frames
// that its windows asked for, until it is stopped. Other threads wake and stop it under `mutex`.
struct FakeApp : PrApp {
    PrMutex mutex;
    PrCondition changed;
    bool woken;
    bool stopped;
    Array<FakeWindow*> windows;
    struct Timer {
        uint64_t tag;
        double due;
    };
    Array<Timer> timers;
    bool running;
};

FakeApp& fakeOf(PrApp* app) {
    return *static_cast<FakeApp*>(app);
}

void signal(FakeApp& fake, bool stop) {
    prMutexLock(&fake.mutex);
    if (stop)
        fake.stopped = true;
    else
        fake.woken = true;
    prConditionSignal(&fake.changed);
    prMutexUnlock(&fake.mutex);
}

double now() {
    return prTimeMonotonicMilliseconds() / 1000;
}

void runFake(PrApp* app, PrAppHandler handler) {
    FakeApp& fake = fakeOf(app);
    fake.running = true;
    if (handler.start(handler.context, app)) {
        for (;;) {
            prMutexLock(&fake.mutex);
            prConditionWaitFor(&fake.changed, &fake.mutex, 1);
            bool woken = fake.woken;
            bool stopped = fake.stopped;
            fake.woken = false;
            prMutexUnlock(&fake.mutex);
            if (stopped)
                break;
            if (woken) {
                PrAppEvent wake{.kind = PrAppEventKind_Wake};
                handler.event(handler.context, app, &wake);
            }
            for (uint32_t i = 0; i < fake.timers.count();) {
                if (fake.timers[i].due > now()) {
                    ++i;
                    continue;
                }
                PrAppEvent timer{.kind = PrAppEventKind_Timer};
                timer.tag = fake.timers[i].tag;
                fake.timers.erase(i);
                handler.event(handler.context, app, &timer);
            }
            for (uint32_t i = 0; i < fake.windows.count(); ++i) {
                FakeWindow* window = fake.windows[i];
                if (!window->frameRequested)
                    continue;
                window->frameRequested = false;
                PrAppFrame frame{.time = now(), .extent = {800, 600}, .display = prAppDisplayDefault()};
                if (!window->opened) {
                    window->opened = true;
                    window->handler.open(window->handler.context, window, &frame);
                }
                PrAppOutput output = window->handler.frame(window->handler.context, window, &frame);
                if (output.wantsFrame)
                    window->frameRequested = true;
            }
        }
    }
    handler.shutdown(handler.context, app);
    fake.running = false;
}

PrStatus createWindow(PrApp* app, const PrAppWindowDesc* desc, PrAppWindow** out) {
    FakeApp& fake = fakeOf(app);
    FakeWindow* window = allocZeroed<FakeWindow>();
    window->fake = &fake;
    window->handler = desc->handler;
    window->frameRequested = true;
    window->destroyFn = [](PrAppWindow* base) {
        FakeWindow* w = static_cast<FakeWindow*>(base);
        w->fake->windows.removeFirst(w);
        prMemoryFree(w);
    };
    window->appFn = [](const PrAppWindow* base) -> PrApp* { return static_cast<const FakeWindow*>(base)->fake; };
    window->requestFrameFn = [](PrAppWindow* base) { static_cast<FakeWindow*>(base)->frameRequested = true; };
    window->setTitleFn = [](PrAppWindow*, PrStringView) {};
    window->titleFn = [](const PrAppWindow*) -> PrStringView { return "Host Test"; };
    window->shareFn = [](PrAppWindow*, const PrAppDataContent*, PrRect, PrAppShareFn, void* PR_NULLABLE) {};
    window->dragStartFn = [](PrAppWindow*, const PrAppDragDesc*) {};
    window->surfaceFn = [](const PrAppWindow*) { return PrSurface{}; };
    fake.windows.push(window);
    *out = window;
    return PrStatus_Ok;
}

void createFake(FakeApp& fake) {
    prMutexInit(&fake.mutex);
    prConditionInit(&fake.changed);
    fake.destroyFn = [](PrApp*) {};
    fake.runFn = runFake;
    fake.stopFn = [](PrApp* app) { signal(fakeOf(app), true); };
    fake.wakeFn = [](PrApp* app) { signal(fakeOf(app), false); };
    fake.cancelFn = [](PrApp*, void* PR_NULLABLE) {};
    fake.nowFn = [](const PrApp*) { return now(); };
    fake.timerSetFn = [](PrApp* app, uint64_t tag, double delay, double) {
        fakeOf(app).timers.push(FakeApp::Timer{tag, now() + delay});
    };
    fake.timerCancelFn = [](PrApp* app, uint64_t tag) {
        FakeApp& f = fakeOf(app);
        for (uint32_t i = 0; i < f.timers.count(); ++i) {
            if (f.timers[i].tag == tag) {
                f.timers.erase(i);
                return;
            }
        }
    };
    fake.windowCreateFn = createWindow;
    fake.displaysFn = [](const PrApp*, PrAppDisplayInfo* PR_NULLABLE, uint32_t) -> uint32_t { return 0; };
    fake.displayInfoFn = [](const PrApp*, PrAppDisplayId, PrAppDisplayInfo*) { return false; };
    fake.dataRetainFn = [](PrApp*, PrAppDataSource) {};
    fake.dataReleaseFn = [](PrApp*, PrAppDataSource) {};
    fake.dataReadFn = [](PrApp*, const PrAppDataRead*) {};
    fake.dataWriteFn = [](PrApp*, PrAppDataSource, const PrAppDataContent*) -> PrStatus { return PrStatus_Ok; };
    fake.openUrlFn = [](PrApp*, PrStringView) -> PrStatus { return PrStatus_Ok; };
}

// What the application under test saw: its window's events, its frames and the runs of its count command in order, and
// the times of its frames.
struct Seen {
    Array<String> events;
    Array<double> deltas;
    uint32_t counted = 0;
    uint32_t pinged = 0;
    Array<String> acts;             // each action that the window's tree was asked for, as its address and action
};

// The application under test: a window that records what it sees, captures a picture of 4 by 2 red pixels, describes a
// button of key 3 that presses, and has a command of its own that pings, and a command of the application that counts.
struct Test {
    FakeApp fake{};
    PrCommandRegistry* commands = prCommandRegistryCreate();
    PrCommandRegistry* windowCommands = prCommandRegistryCreate();
    PrNet* net = nullptr;
    PrAppHost* host = nullptr;
    PrAppWindow* window = nullptr;
    Seen seen;
    PrThread client{};
    Array<String> replies;          // what the client received, in the order that it called
};

const PrCommandField kCountMember = {.name = "count", .kind = PrCommandValueKind_Integer, .required = true};
const PrCommandField kCount = {.kind = PrCommandValueKind_Object, .fields = &kCountMember, .fieldCount = 1};

void windowEvent(void* PR_NULLABLE context, PrAppWindow*, const PrAppEvent* event) {
    Seen& seen = static_cast<Test*>(context)->seen;
    String line(prAppEventKindName(event->kind));
    if (event->kind == PrAppEventKind_Text)
        formatTo(line, " {}", event->input.text);
    if (event->kind == PrAppEventKind_KeyDown)
        formatTo(line, " {} {}", uint32_t(event->keyboard.key), uint32_t(event->modifiers));
    if (event->kind == PrAppEventKind_PointerDown || event->kind == PrAppEventKind_PointerUp)
        formatTo(line, " {} {}", event->pointer.position.x, event->pointer.position.y);
    seen.events.push(line);
}

PrAppOutput windowFrame(void* PR_NULLABLE context, PrAppWindow*, const PrAppFrame* frame) {
    Seen& seen = static_cast<Test*>(context)->seen;
    seen.deltas.push(frame->delta);
    seen.events.push(String(frame->drain ? "Frame drain" : "Frame"));
    return PrAppOutput{};
}

// Answers MCP calls over HTTP from the client's thread, each waited for.
struct Client {
    PrNet* net = prNetSocketsCreate();
    PrHttp* http = nullptr;
    String url;
    String token;
    PrMutex mutex;
    PrCondition done;
    bool finished = false;
    String received;
};

void clientEvent(void* PR_NULLABLE context, PrHttpExchange* exchange, PrHttpEvent event) {
    Client* client = static_cast<Client*>(context);
    uint8_t chunk[4096];
    for (size_t got; (got = prHttpExchangeRead(exchange, chunk, sizeof(chunk))) != 0;)
        client->received.append(PrStringView{reinterpret_cast<const char*>(chunk), got});
    if (event == PrHttpEvent_End || event == PrHttpEvent_Fail) {
        prHttpExchangeDestroy(exchange);
        prMutexLock(&client->mutex);
        client->finished = true;
        prConditionSignal(&client->done);
        prMutexUnlock(&client->mutex);
    }
}

// Posts a request of the stateless revision for `method`, with `params` before its `_meta`, and returns the body of the
// response.
String post(Client& client, PrStringView method, PrStringView params, PrStringView name = "") {
    String body = concat(R"({"jsonrpc":"2.0","id":1,"method":")", method, R"(","params":{)", params,
        R"("_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientCapabilities":{}}}})");
    String authorization = concat("Bearer ", client.token);
    Array<PrHttpHeader> headers;
    headers.push(PrHttpHeader{"Content-Type", "application/json"});
    headers.push(PrHttpHeader{"Accept", "application/json, text/event-stream"});
    headers.push(PrHttpHeader{"MCP-Protocol-Version", "2026-07-28"});
    headers.push(PrHttpHeader{"Mcp-Method", method});
    headers.push(PrHttpHeader{"Authorization", authorization});
    if (!name.isEmpty())
        headers.push(PrHttpHeader{"Mcp-Name", name});
    client.received = "";
    client.finished = false;
    struct Start {
        Client* client;
        PrHttpRequestDesc desc;
    };
    Start start{
        &client, PrHttpRequestDesc{
            .method = "POST",
            .url = client.url,
            .headers = headers.data(),
            .headerCount = headers.count(),
            .body = prStringBytes(body),
            .event = clientEvent,
            .context = &client,
        },
    };
    prNetPostBlocking(client.net, [](void* PR_NULLABLE context) {
        Start* s = static_cast<Start*>(context);
        PrHttpExchange* exchange = nullptr;
        prHttpExchangeCreate(s->client->http, &s->desc, &exchange);
    }, &start);
    prMutexLock(&client.mutex);
    while (!client.finished)
        prConditionWaitFor(&client.done, &client.mutex, 100);
    prMutexUnlock(&client.mutex);
    return client.received;
}

String callTool(Client& client, PrStringView tool, PrStringView arguments = "{}") {
    return post(client, "tools/call", concat(R"("name":")", tool, R"(","arguments":)", arguments, ","), tool);
}

// The client's script, which runs on a thread of its own once the application started, and quits it at the end.
void runClient(void* PR_NULLABLE context) {
    Test* test = static_cast<Test*>(context);
    Client client;
    prMutexInit(&client.mutex);
    prConditionInit(&client.done);
    // The record names the endpoint and its token.
    PrRawString directory = prEnvironmentVariable("PR_AUTOMATION_DIRECTORY");
    String path = format("{}/{}.json", prRawStringView(&directory), prEnvironmentProcessId());
    prRawStringReset(&directory);
    const PrBlob* blob = prFileOpen(systemFiles(), path);
    PrJson* record = prJsonCreate();
    if (blob != nullptr) {
        PrByteView bytes = prBlobBytes(blob);
        prJsonParse(record, PrStringView{reinterpret_cast<const char*>(bytes.data), bytes.size}, nullptr);
        prBlobRelease(blob);
    }
    client.url = prJsonString(record, prJsonMember(record, 0, "url"));
    client.token = prJsonString(record, prJsonMember(record, 0, "token"));
    test->replies.push(String(prJsonString(record, prJsonMember(record, 0, "name"))));
    prJsonDestroy(record);
    prNetPostBlocking(client.net, [](void* PR_NULLABLE context) {
        Client* c = static_cast<Client*>(context);
        PrHttpDesc desc{.net = c->net};
        c->http = prHttpCreate(PrHttpBackend_Default, &desc);
    }, &client);

    test->replies.push(post(client, "tools/list", ""));
    test->replies.push(callTool(client, "test.count"));
    test->replies.push(callTool(client, "app.input.key", R"({"chord":"Shift A"})"));
    test->replies.push(callTool(client, "app.input.click", R"({"x":10,"y":20})"));
    test->replies.push(callTool(client, "test.count"));
    test->replies.push(callTool(client, "app.clock.step", R"({"frames":3})"));
    test->replies.push(callTool(client, "app.screenshot"));
    test->replies.push(callTool(client, "app.windows"));
    test->replies.push(callTool(client, "nothing.here"));
    test->replies.push(callTool(client, "window.ping", R"({"window":0})"));
    test->replies.push(callTool(client, "app.inspect"));
    test->replies.push(callTool(client, "app.act", R"({"address":"3","action":"press"})"));
    test->replies.push(callTool(client, "app.act", R"({"address":"4","action":"press"})"));
    // By now the tools hold the window's commands too, which arrived after the client began.
    test->replies.push(post(client, "tools/list", ""));
    test->replies.push(callTool(client, "app.quit"));

    prNetPostBlocking(client.net, [](void* PR_NULLABLE context) {
        prHttpDestroy(static_cast<Client*>(context)->http);
    }, &client);
    prNetDestroy(client.net);
    prConditionReset(&client.done);
    prMutexReset(&client.mutex);
}

// As a program's start does: the host first, which observes the window created after it.
bool start(void* PR_NULLABLE context, PrApp* app) {
    Test* test = static_cast<Test*>(context);
    PrAppHostDesc hostCreate{
        .app = app,
        .name = "host test",
        .version = "1",
        .commands = test->commands,
        .net = test->net,
        .files = systemFiles(),
    };
    test->host = prAppHostCreate(&hostCreate);
    PrAppWindowDesc desc{
        .title = "Host Test",
        .handler = {
            .context = test,
            .open = [](void* PR_NULLABLE, PrAppWindow*, const PrAppFrame*) { return true; },
            .frame = windowFrame,
            .event = windowEvent,
        },
    };
    if (prAppWindowCreate(app, &desc, &test->window) != PrStatus_Ok)
        return false;
    prAppWindowSetCommands(test->window, test->windowCommands);
    // As a presenter would, the window's capture hands over a frame of red pixels.
    prAppWindowSetCapture(test->window, [](void* PR_NULLABLE, PrAppCapturedFn captured, void* PR_NULLABLE context) {
        const uint8_t red[4 * 2 * 4] = {
            255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255,
            255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255,
        };
        captured(context, PrPixelView{red, 16, {4, 2}});
    }, nullptr);
    auto semantics = [](void* PR_NULLABLE, PrAppSemanticsFn done, void* PR_NULLABLE doneContext) {
        PrSemanticNodeDesc root = prSemanticNodeDescDefault(PrSemanticRole_Application);
        PrSemanticTree* tree = prSemanticTreeCreate(&root);
        PrSemanticNodeDesc button = prSemanticNodeDescDefault(PrSemanticRole_Button);
        button.name = "Go";
        button.actions = PrSemanticActionFlag_Press;
        button.key = 3;
        prSemanticTreeAppendNode(tree, kPrSemanticRoot, &button);
        done(doneContext, tree);
        prSemanticTreeDestroy(tree);
    };
    auto act = [](void* PR_NULLABLE context, const PrSemanticAddress* address, PrSemanticActionFlags action,
            PrStringView, PrAppActedFn done, void* PR_NULLABLE doneContext) {
        bool found = address->scopeCount == 0 && address->key == 3 && action == PrSemanticActionFlag_Press;
        if (found)
            static_cast<Test*>(context)->seen.acts.push(format("{} {}", address->key, prSemanticActionName(action)));
        done(doneContext, found);
    };
    prAppWindowSetSemantics(test->window, semantics, act, test);
    prThreadStart(&test->client, runClient, test);
    return true;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("app host: the public header compiles as C") {
    CHECK(prTestAppHostCApi() == 0);
}

TEST_CASE("app host: an agent lists the commands as tools, calls them, injects input, steps the clock and captures") {
    PrRawString temporary = prFileLocationPath(systemFiles(), PrFileLocation_Temporary);
    String directory = format("{}/prax_app_host_test", prRawStringView(&temporary));
    prRawStringReset(&temporary);
    REQUIRE(prEnvironmentSetVariable("PR_AUTOMATION", "1"));
    REQUIRE(prEnvironmentSetVariable("PR_AUTOMATION_DIRECTORY", directory));

    Test test;
    createFake(test.fake);
    PrCommandDesc count{
        .id = "test.count",
        .title = "Count",
        .flags = PrCommandFlag_Query,
        .result = &kCount,
        .run = [](void* PR_NULLABLE context, PrCommandCall* call) {
            Test* t = static_cast<Test*>(context);
            ++t->seen.counted;
            t->seen.events.push(String("Count"));
            if (PrJsonWriter* result = prCommandCallResult(call)) {
                prJsonWriterBeginObject(result);
                prJsonWriterKey(result, "count");
                prJsonWriterNumber(result, t->seen.counted);
                prJsonWriterEndObject(result);
            }
        },
        .context = &test,
    };
    prCommandRegistryAdd(test.commands, &count);
    PrCommandDesc ping{
        .id = "window.ping",
        .title = "Ping",
        .run = [](void* PR_NULLABLE context, PrCommandCall*) { ++static_cast<Test*>(context)->seen.pinged; },
        .context = &test,
    };
    prCommandRegistryAdd(test.windowCommands, &ping);
    test.net = prNetSocketsCreate();
    int status = prAppRun(&test.fake, PrAppHandler{
        .context = &test,
        .start = start,
        .event = [](void* PR_NULLABLE context, PrApp*, const PrAppEvent* event) {
            prAppHostEvent(static_cast<Test*>(context)->host, event);
        },
        .shutdown = [](void* PR_NULLABLE context, PrApp*) { prAppHostDestroy(static_cast<Test*>(context)->host); },
    });
    CHECK(status == 0);
    prThreadJoin(&test.client);
    prNetDestroy(test.net);
    CHECK(prCommandRegistryFind(test.commands, "app.quit") == kPrCommandMissing);
    prCommandRegistryDestroy(test.commands);
    prCommandRegistryDestroy(test.windowCommands);
    prEnvironmentRemoveVariable("PR_AUTOMATION");
    prEnvironmentRemoveVariable("PR_AUTOMATION_DIRECTORY");

    const Array<String>& r = test.replies;
    REQUIRE(r.count() == 16);
    auto has = [](const String& text, PrStringView part) { return prStringFind(text, part) < text.count(); };
    CHECK(r[0] == "host test");
    CHECK(has(r[1], R"("name":"app.screenshot")"));
    CHECK(has(r[1], R"("name":"test.count","title":"Count")"));
    CHECK(has(r[1], R"("outputSchema":{"type":"object","properties":{"count":{"type":"integer"}})"));
    CHECK(has(r[2], R"("structuredContent":{"count":1})"));
    CHECK(has(r[3], R"("isError":false)"));
    CHECK(test.seen.events.contains(format("KeyDown {} {}", uint32_t(PrAppKey('A')),
        uint32_t(PrAppModifierFlag_Shift))));
    CHECK(test.seen.events.contains(String("Text A")));
    CHECK(test.seen.events.contains(String("PointerDown 10 20")));
    CHECK(test.seen.events.contains(String("PointerUp 10 20")));
    // Each input was answered once a frame had received it, which drained, so the next call ran after that frame.
    const Array<String>& events = test.seen.events;
    auto after = [&](PrStringView prefix, uint32_t from) {
        while (from < events.count() && !prStringStartsWith(events[from], prefix))
            ++from;
        return from;
    };
    uint32_t keyUp = after("KeyUp", 0);
    uint32_t pointerDown = after("PointerDown", keyUp);
    uint32_t pointerUp = after("PointerUp", pointerDown);
    CHECK(after("Frame drain", keyUp) < pointerDown);
    CHECK(after("Frame drain", pointerUp) < after("Count", pointerUp));
    CHECK(after("Count", pointerUp) < events.count());
    CHECK(has(r[5], R"("structuredContent":{"count":2})"));
    CHECK(has(r[6], R"("isError":false)"));
    // Three frames in a row each moved the paused clock by one step.
    bool stepped = false;
    const Array<double>& deltas = test.seen.deltas;
    for (uint32_t i = 0; i + 3 <= deltas.count() && !stepped; ++i) {
        auto step = [](double delta) { return delta > 0.0166 && delta < 0.0167; };
        stepped = step(deltas[i]) && step(deltas[i + 1]) && step(deltas[i + 2]);
    }
    CHECK(stepped);
    CHECK(has(r[7], R"({"type":"image","data":"iVBORw0KGgo)"));
    CHECK(has(r[7], R"("mimeType":"image/png")"));
    CHECK(has(r[7], R"("structuredContent":{"width":4,"height":2})"));
    CHECK(has(r[8], R"("title":"Host Test")"));
    CHECK(has(r[9], R"("error":{"code":-32602)"));
    // A window's command is a tool too, which takes the window to run on, and runs there.
    CHECK(has(r[10], R"("isError":false)"));
    CHECK(test.seen.pinged == 1);
    // The window's tree, and an action of one of its nodes by its address.
    CHECK(has(r[11], R"("text":"application\n  button \"Go\" [press] @3\n")"));
    CHECK(has(r[12], R"("isError":false)"));
    CHECK(test.seen.acts == Array<String>({"3 press"}));
    CHECK(has(r[13], R"("isError":true)"));
    CHECK(has(r[14], R"("name":"window.ping")"));
    CHECK(has(r[14], R"("window":{"type":"integer")"));
    CHECK(has(r[15], R"("isError":false)"));
}
