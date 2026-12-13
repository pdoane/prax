// Application hosts (pr/app_host.h): the application's handlers, wrapped, its built-in commands, and its automation.
//
// Three threads meet here. The application's thread runs the handlers and every command. The network's loop runs the
// MCP endpoint: a tool call there becomes a job, which the application's thread takes as it wakes, and whose outcome it
// posts back to the loop. A device's thread hands over the pixels of a capture, which the application's thread encodes.

#include "pr/app_host.h"

#include "pr/alloc.h"
#include "pr/app_keymap.h"
#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/compress.h"
#include "pr/count_of.h"
#include "pr/environment.h"
#include "pr/file.h"
#include "pr/file_path.h"
#include "pr/float.h"
#include "pr/mcp.h"
#include "pr/mcp_http.h"
#include "pr/mem.h"
#include "pr/net.h"
#include "pr/png.h"
#include "pr/random.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/semantic.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/thread.h"
#include "pr/time.h"

// C opaque types, which the host's own types extend.
struct PrAppHost {};

namespace pr_impl {

namespace {

// The time that a step of the clock moves it by, in seconds.
constexpr double kFrameStep = 1.0 / 60.0;

// The longest that a tool call runs before the host cancels it, in seconds.
constexpr double kCallLimitSeconds = 60;

// The longest that a screenshot waits for a window that presents nothing yet, in milliseconds.
constexpr double kCaptureWaitMilliseconds = 10000;

// The tags of the host's timers, which the application's own timers do not use: the high bits mark them, and the low
// bits number them.
constexpr uint64_t kTimerTag = 0x7072617800000000ull;
constexpr uint64_t kTimerTagMask = 0xffffffff00000000ull;

struct Host;
struct HostWindow;

// A window of the application, which the host observes: its own handler, and what its last frame reported.
struct HostWindow {
    Host* host;
    PrAppWindow* window;
    PrAppWindowHandler inner;

    // The window's commands, and their generation, that `tools` was made from.
    PrCommandRegistry* PR_NULLABLE commands;
    uint64_t commandsGeneration;

    PrVec2 extent;
    bool wantsFrame;
    double frameTime;
    uint32_t frames;                // the frames that began
    bool settling;                  // the window's last frame was settling (PrAppOutput::settling)
    PrVec2 pointer;                 // where the injected pointer is
    double lastTime;                // the time of the frame before, on the host's clock
    bool framed;                    // the window had a frame
    bool shown;                     // a frame of the window was not settling, so the window shows the application
};

// A capture that a window was asked for. The application's thread and the thread that hands over the pixels share it,
// under the host's mutex.
struct Capture {
    Host* host;
    HostWindow* PR_NULLABLE window;     // null once the window is destroyed
    PrCommandCall* PR_NULLABLE call;    // null once the call is cancelled
    bool delivered;
    RawArray<uint8_t> rgba;             // rows of 4 bytes a pixel, without padding
    PrUVec2 extent;
    double deadline;                    // until when an empty capture asks again, on the monotonic clock, in ms
};

// A tool call of the endpoint. The loop owns `mcp`, and the application's thread the rest until the job's outcome is
// posted to the loop, which frees it.
struct Job {
    Host* host;
    uint32_t id;
    PrMcpCall* PR_NULLABLE mcp;         // null once the client cancelled it
    PrRawString tool;
    PrRawString arguments;              // JSON text, or the null string for none
    PrJson* PR_NULLABLE document;
    PrCommandCall* PR_NULLABLE call;    // while the command runs, deferred
    bool started;
    bool cancelled;                     // under the host's mutex
    PrStatus status;
    PrRawString message;
    PrRawString result;
    PrRawString text;
    RawArray<uint8_t> image;
    bool structured;                    // the command declares a result, which is the call's structured content
    bool known;                         // the registry has the command

    // The window that receives what the command did, and whether the answer waits for it to: a command that changes the
    // application is answered once a frame that began after it ended, which drains (PrAppFrame::drain), has run.
    HostWindow* PR_NULLABLE window;
    bool shows;
    uint32_t endedAt;                   // the window's frames when the command ended
};

struct Host : PrAppHost {
    PrApp* app;
    PrRawString name;
    PrRawString version;
    PrCommandRegistry* commands;
    RawArray<HostWindow*> windows;
    uint64_t nextTimer;
    struct BuiltInContext* builtIns;    // the contexts of the built-in commands, by their index in kBuiltIns

    // The clock of the frames. While it runs, it is the system's time plus `offset`. While it is paused, it is
    // `pausedTime`, which steps move.
    bool paused;
    double pausedTime;
    double offset;
    uint32_t stepsOwed;

    // Automation, while it is on.
    PrNet* PR_NULLABLE net;
    PrFileSystem* PR_NULLABLE files;
    PrMcpServer* PR_NULLABLE server;
    PrMcpHttp* PR_NULLABLE endpoint;
    uint16_t port;
    PrRawString record;                 // the path of the discovery record, or the null string
    const PrCompressCodecSet* compress;
    PrCompressCodecSet* PR_NULLABLE stored; // the set of no codecs, which stores, if the application gave none
    uint64_t toolsGeneration;               // the registry's generation that `tools` was made from
    bool windowsChanged;                    // a window came or went since `tools` was made
    RawArray<Job*> running;                 // the jobs whose commands run, on the application's thread
    RawArray<Job*> showing;                 // the jobs whose commands ended, until their windows receive what they did
    RawArray<Job*> held;                    // the jobs that came while a window showed nothing yet
    uint32_t nextJob;

    // `mutex` guards the fields after it, which other threads reach.
    PrMutex mutex;
    RawArray<PrRawString> tools;        // each tool's JSON, which the loop lists
    RawArray<Job*> incoming;
    RawArray<uint32_t> cancels;         // the ids of the jobs that clients cancelled
    RawArray<Capture*> captures;        // every capture until the host is freed
};

// Returns the time of the host's clock for a frame whose system time is `time`.
double clockTime(const Host* host, double time) {
    return host->paused ? host->pausedTime : time + host->offset;
}

void requestFrames(Host* host) {
    for (HostWindow* window : host->windows)
        prAppWindowRequestFrame(window->window);
}

// Returns the window that the call's `window` argument numbers, or else the active window, or else the first. Fails the
// call and returns null if the host has no such window.
HostWindow* PR_NULLABLE windowOf(Host* host, PrCommandCall* call) {
    if (prCommandCallHas(call, "window")) {
        int64_t index = prCommandCallInteger(call, "window", -1);
        if (index >= 0 && uint64_t(index) < host->windows.count)
            return host->windows.data[index];
        prCommandCallFail(call, PrStatus_NotFound, "No window has that index.");
        return nullptr;
    }
    for (HostWindow* window : host->windows) {
        if (prAppWindowIsActive(window->window))
            return window;
    }
    if (host->windows.count != 0)
        return host->windows.data[0];
    prCommandCallFail(call, PrStatus_NotFound, "The application has no window.");
    return nullptr;
}

// Input

// Delivers `event`, which the host made, to the window as the system delivers its events, and asks for the frame that
// handles it.
void inject(HostWindow* window, PrAppEvent event) {
    event.time = prAppNow(window->host->app);
    window->inner.event(window->inner.context, window->window, &event);
    prAppWindowRequestFrame(window->window);
}

PrAppEvent pointerEvent(PrAppEventKind kind, PrVec2 position, uint8_t button, uint32_t clicks, PrVec2 movement) {
    PrAppEvent event{.kind = kind};
    event.pointer = PrAppPointerEvent{
        .position = position,
        .button = button,
        .type = PrAppPointerType_Mouse,
        .primary = true,
        .clicks = clicks,
        .id = 1,
        .pressure = kind == PrAppEventKind_PointerDown ? 0.5f : 0,
        .movement = movement,
    };
    return event;
}

void movePointer(HostWindow* window, PrVec2 position) {
    PrVec2 movement{position.x - window->pointer.x, position.y - window->pointer.y};
    window->pointer = position;
    inject(window, pointerEvent(PrAppEventKind_PointerMove, position, 0, 0, movement));
}

PrVec2 positionOf(PrCommandCall* call, PrStringView x, PrStringView y) {
    return PrVec2{float(prCommandCallNumber(call, x, 0)), float(prCommandCallNumber(call, y, 0))};
}

// The text that a key types with the modifiers of `chord`, or the null view if it types none: a printable character,
// with Shift for its upper case, and no other modifier.
PrStringView typedText(PrAppChord chord, char* out) {
    PrAppModifierFlags others = PrAppModifierFlag_Control | PrAppModifierFlag_Alt | PrAppModifierFlag_Super;
    if ((chord.modifiers & others) != 0 || chord.key < ' ' || chord.key >= 0x7f)
        return PrStringView{};
    char c = char(chord.key);
    if (c >= 'A' && c <= 'Z' && (chord.modifiers & PrAppModifierFlag_Shift) == 0)
        c = char(c - 'A' + 'a');
    out[0] = c;
    return PrStringView{out, 1};
}

void runKey(Host* host, PrCommandCall* call) {
    HostWindow* window = windowOf(host, call);
    if (window == nullptr)
        return;
    PrAppChord chord{};
    if (!prAppChordParse(prCommandCallString(call, "chord", ""), &chord)) {
        prCommandCallFail(call, PrStatus_InvalidData, "The chord is not one: write modifiers and a key, as Cmd Shift P.");
        return;
    }
    char typed[1];
    PrStringView text = typedText(chord, typed);
    PrAppEvent down{.kind = PrAppEventKind_KeyDown, .modifiers = chord.modifiers};
    down.keyboard = PrAppKeyboardEvent{.key = chord.key, .text = text};
    inject(window, down);
    if (text.size != 0) {
        PrAppEvent typedEvent{.kind = PrAppEventKind_Text, .modifiers = chord.modifiers};
        typedEvent.input = PrAppInputEvent{.text = text};
        inject(window, typedEvent);
    }
    PrAppEvent up{.kind = PrAppEventKind_KeyUp, .modifiers = chord.modifiers};
    up.keyboard = PrAppKeyboardEvent{.key = chord.key};
    inject(window, up);
}

void runText(Host* host, PrCommandCall* call) {
    HostWindow* window = windowOf(host, call);
    if (window == nullptr)
        return;
    PrAppEvent event{.kind = PrAppEventKind_Text};
    event.input = PrAppInputEvent{.text = prCommandCallString(call, "text", "")};
    inject(window, event);
}

void runMove(Host* host, PrCommandCall* call) {
    HostWindow* window = windowOf(host, call);
    if (window != nullptr)
        movePointer(window, positionOf(call, "x", "y"));
}

void runClick(Host* host, PrCommandCall* call) {
    HostWindow* window = windowOf(host, call);
    if (window == nullptr)
        return;
    PrVec2 position = positionOf(call, "x", "y");
    uint8_t button = uint8_t(prCommandCallInteger(call, "button", 0));
    int64_t count = prCommandCallInteger(call, "count", 1);
    movePointer(window, position);
    for (int64_t i = 1; i <= count; ++i) {
        inject(window, pointerEvent(PrAppEventKind_PointerDown, position, button, uint32_t(i), {}));
        inject(window, pointerEvent(PrAppEventKind_PointerUp, position, button, uint32_t(i), {}));
    }
}

void runDrag(Host* host, PrCommandCall* call) {
    HostWindow* window = windowOf(host, call);
    if (window == nullptr)
        return;
    PrVec2 from = positionOf(call, "x", "y");
    PrVec2 to = positionOf(call, "toX", "toY");
    int64_t steps = prCommandCallInteger(call, "steps", 8);
    if (steps < 1)
        steps = 1;
    movePointer(window, from);
    inject(window, pointerEvent(PrAppEventKind_PointerDown, from, 0, 1, {}));
    for (int64_t i = 1; i <= steps; ++i) {
        float t = float(i) / float(steps);
        movePointer(window, PrVec2{from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t});
    }
    inject(window, pointerEvent(PrAppEventKind_PointerUp, to, 0, 1, {}));
}

void runScroll(Host* host, PrCommandCall* call) {
    HostWindow* window = windowOf(host, call);
    if (window == nullptr)
        return;
    PrVec2 position = positionOf(call, "x", "y");
    movePointer(window, position);
    PrAppEvent event{.kind = PrAppEventKind_Scroll};
    event.scroll = PrAppScrollEvent{
        .position = position,
        .delta = positionOf(call, "dx", "dy"),
        .unit = PrAppScrollUnit_Pixel,
    };
    inject(window, event);
}

// The clock

// Stops the clock at the time of the latest frame, so that the frames after it see only the steps that move it.
void pause(Host* host) {
    if (host->paused)
        return;
    bool framed = false;
    double latest = 0;
    for (const HostWindow* window : host->windows) {
        if (window->framed && (!framed || window->lastTime > latest))
            latest = window->lastTime;
        framed = framed || window->framed;
    }
    host->pausedTime = framed ? latest : prAppNow(host->app) + host->offset;
    host->paused = true;
}

void runPause(Host* host, PrCommandCall*) {
    pause(host);
}

void runResume(Host* host, PrCommandCall*) {
    if (!host->paused)
        return;
    host->offset = host->pausedTime - prAppNow(host->app);
    host->paused = false;
    requestFrames(host);
}

// Pauses the clock, and owes `frames` steps, one at each frame. The call is answered once the steps are shown, as each
// command that changes the application is.
void stepFrames(Host* host, PrCommandCall* call, int64_t frames) {
    if (host->windows.count == 0) {
        prCommandCallFail(call, PrStatus_NotFound, "The application has no window to step.");
        return;
    }
    pause(host);
    host->stepsOwed += frames > 0 ? uint32_t(frames) : 1;
    requestFrames(host);
}

void runStep(Host* host, PrCommandCall* call) {
    stepFrames(host, call, prCommandCallInteger(call, "frames", 1));
}

void runAdvance(Host* host, PrCommandCall* call) {
    double seconds = prCommandCallNumber(call, "seconds", 0);
    stepFrames(host, call, int64_t(prF64Ceil(seconds / kFrameStep - 1e-9)));
}

// Windows and pictures

constexpr PrCommandField kWindowListItemFields[] = {
    {.name = "index", .kind = PrCommandValueKind_Integer, .required = true},
    {.name = "title", .kind = PrCommandValueKind_String, .required = true},
    {.name = "width", .kind = PrCommandValueKind_Number, .required = true, .description = "In logical pixels"},
    {.name = "height", .kind = PrCommandValueKind_Number, .required = true, .description = "In logical pixels"},
    {.name = "active", .kind = PrCommandValueKind_Bool, .required = true},
};
constexpr PrCommandField kWindowListItem = {
    .kind = PrCommandValueKind_Object,
    .fields = kWindowListItemFields,
    .fieldCount = countOf(kWindowListItemFields),
};
constexpr PrCommandField kWindowListFields[] = {
    {.name = "windows", .kind = PrCommandValueKind_Array, .required = true, .fields = &kWindowListItem, .fieldCount = 1},
};
constexpr PrCommandField kWindowList = {
    .kind = PrCommandValueKind_Object,
    .fields = kWindowListFields,
    .fieldCount = countOf(kWindowListFields),
};

void runWindows(Host* host, PrCommandCall* call) {
    PrJsonWriter* writer = prCommandCallResult(call);
    if (writer == nullptr)
        return;
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "windows");
    prJsonWriterBeginArray(writer);
    for (uint32_t i = 0; i < host->windows.count; ++i) {
        const HostWindow* window = host->windows.data[i];
        prJsonWriterBeginObject(writer);
        prJsonWriterKey(writer, "index");
        prJsonWriterNumber(writer, i);
        prJsonWriterKey(writer, "title");
        prJsonWriterString(writer, prAppWindowTitle(window->window));
        prJsonWriterKey(writer, "width");
        prJsonWriterNumber(writer, double(window->extent.x));
        prJsonWriterKey(writer, "height");
        prJsonWriterNumber(writer, double(window->extent.y));
        prJsonWriterKey(writer, "active");
        prJsonWriterBool(writer, prAppWindowIsActive(window->window));
        prJsonWriterEndObject(writer);
    }
    prJsonWriterEndArray(writer);
    prJsonWriterEndObject(writer);
}

// Takes the pixels of a capture, on any thread, and wakes the application to encode them.
void captured(void* PR_NULLABLE context, PrPixelView rgba) {
    Capture* state = static_cast<Capture*>(context);
    Host* host = state->host;
    prMutexLock(&host->mutex);
    state->extent = rgba.data != nullptr ? rgba.extent : PrUVec2{};
    size_t row = size_t(state->extent.x) * 4;
    for (uint32_t y = 0; y < state->extent.y; ++y)
        state->rgba.append(rgba.data + size_t(y) * rgba.stride, uint32_t(row));
    state->delivered = true;
    prMutexUnlock(&host->mutex);
    prAppWake(host->app);
}

void runScreenshot(Host* host, PrCommandCall* call) {
    HostWindow* window = windowOf(host, call);
    if (window == nullptr)
        return;
    Capture* capture = allocZeroed<Capture>();
    capture->host = host;
    capture->window = window;
    capture->call = call;
    capture->deadline = prTimeMonotonicMilliseconds() + kCaptureWaitMilliseconds;
    // The pixels arrive no sooner than the window's next frame, after this call returns, and the wake that they send
    // finds the capture among the host's.
    if (!prAppWindowRequestCapture(window->window, captured, capture)) {
        prMemoryFree(capture);
        prCommandCallFail(call, PrStatus_NotSupported, "The window cannot be captured.");
        return;
    }
    prMutexLock(&host->mutex);
    host->captures.push(capture);
    prMutexUnlock(&host->mutex);
    prCommandCallDefer(call, [](void* PR_NULLABLE context, PrCommandCall*) {
        Capture* c = static_cast<Capture*>(context);
        c->call = nullptr;
    }, capture);
    prAppWindowRequestUnpacedFrame(window->window);
}

// Encodes the pixels of each capture that arrived, and completes its call.
void finishCaptures(Host* host) {
    RawArray<Capture*> again;
    prMutexLock(&host->mutex);
    for (uint32_t i = 0; i < host->captures.count;) {
        Capture* capture = host->captures.data[i];
        if (!capture->delivered) {
            ++i;
            continue;
        }
        // A window that presents nothing yet, as while its device is made, answers with no pixels, and the capture asks
        // again at the next frame, until its deadline. A window whose frame was settling is not ready to draw, and the
        // capture asks again until it is, within the call's limit.
        bool empty = capture->rgba.count == 0 && prTimeMonotonicMilliseconds() < capture->deadline;
        if (capture->call != nullptr && capture->window != nullptr && (empty || capture->window->settling)) {
            capture->delivered = false;
            again.push(capture);
            ++i;
            continue;
        }
        host->captures.erase(i);
        prMutexUnlock(&host->mutex);
        PrCommandCall* call = capture->call;
        if (call != nullptr && capture->rgba.count == 0) {
            prCommandCallFail(call, PrStatus_Io, "The window's frame could not be read.");
        } else if (call != nullptr) {
            PrPixelView pixels{capture->rgba.data, size_t(capture->extent.x) * 4, capture->extent};
            size_t size = prPngEncode(pixels, 0, host->compress, nullptr, 0);
            RawArray<uint8_t> png;
            png.resize(uint32_t(size));
            prPngEncode(pixels, 0, host->compress, png.data, size);
            prCommandCallImage(call, PrByteView{png.data, png.count});
            png.reset();
            if (PrJsonWriter* result = prCommandCallResult(call)) {
                prJsonWriterBeginObject(result);
                prJsonWriterKey(result, "width");
                prJsonWriterNumber(result, capture->extent.x);
                prJsonWriterKey(result, "height");
                prJsonWriterNumber(result, capture->extent.y);
                prJsonWriterEndObject(result);
            }
        }
        if (call != nullptr)
            prCommandCallComplete(call);
        capture->rgba.reset();
        prMemoryFree(capture);
        prMutexLock(&host->mutex);
    }
    prMutexUnlock(&host->mutex);
    for (Capture* capture : again) {
        HostWindow* window = capture->window;
        prAppWindowRequestCapture(window->window, captured, capture);
        prAppWindowRequestUnpacedFrame(window->window);
    }
    again.reset();
}

// Semantics

// A node of a window's tree that a call names: by its address, which app.inspect gives, or by what it means, its role
// and its name, as a person finds it; or else the root.
struct Locator {
    PrSemanticAddress address;
    bool addressed;
    PrSemanticQuery query;
    bool queried;
    PrRawString name;                   // the query's name, which the locator owns
};

// Reads the node that the call's address, role and name arguments name. Fails the call and returns false if they do not
// read, or name a node both ways.
bool readLocator(PrCommandCall* call, Locator* out) {
    *out = Locator{.query = {.role = PrSemanticRole_Count}, .name = prRawStringNull()};
    if (prCommandCallHas(call, "address")) {
        out->addressed = true;
        if (!prSemanticAddressParse(prCommandCallString(call, "address", ""), &out->address)) {
            prCommandCallFail(call, PrStatus_InvalidData, "The address is not one: give a node's address from app.inspect.");
            return false;
        }
    }
    if (prCommandCallHas(call, "role")) {
        out->queried = true;
        out->query.role = prSemanticRoleFromName(prCommandCallString(call, "role", ""));
        if (out->query.role == PrSemanticRole_Count) {
            prCommandCallFail(call, PrStatus_InvalidData, "The role is not one of WAI-ARIA's, as app.inspect writes them.");
            return false;
        }
    }
    if (prCommandCallHas(call, "name")) {
        out->queried = true;
        out->name = prRawStringCopy(prCommandCallString(call, "name", ""));
    }
    if (out->addressed && out->queried) {
        prRawStringReset(&out->name);
        prCommandCallFail(call, PrStatus_InvalidData, "Name a node by its address or by its role and name, not both.");
        return false;
    }
    return true;
}

// Returns the node of the tree that the locator names, or the root if it names none. Fails the call and returns
// kPrSemanticNodeNone if no node, or more than one, is what it names.
PrSemanticNode locate(const PrSemanticTree* tree, Locator* locator, PrCommandCall* call) {
    if (locator->addressed) {
        PrSemanticNode node = prSemanticTreeFindAddress(tree, &locator->address);
        if (node == kPrSemanticNodeNone)
            prCommandCallFail(call, PrStatus_NotFound, "No node of the window's tree is at the address.");
        return node;
    }
    if (!locator->queried)
        return kPrSemanticRoot;
    if (!prRawStringIsNull(&locator->name))
        locator->query.name = prRawStringView(&locator->name);
    PrSemanticNode node = kPrSemanticNodeNone;
    uint32_t count = prSemanticTreeFind(tree, kPrSemanticRoot, &locator->query, &node);
    if (count == 0) {
        prCommandCallFail(call, PrStatus_NotFound, "No node of the window's tree has the role and the name.");
        return kPrSemanticNodeNone;
    }
    if (count > 1) {
        prCommandCallFail(call, PrStatus_InvalidData,
            "More than one node of the window's tree has the role and the name; name one by its address.");
        return kPrSemanticNodeNone;
    }
    return node;
}

// Answers a call of app.inspect with the window's semantic tree, once whoever makes the tree has made it. Frees the
// request, whose call is null if it was cancelled. A call of app.inspect, until the window's tree arrives: what to
// write of the tree, the node to write from, and the call, which is null once it is cancelled.
struct Inspection {
    PrCommandCall* PR_NULLABLE call;
    PrSemanticWriteDesc desc;
    Locator from;
    bool json;
};

void inspected(void* PR_NULLABLE context, const PrSemanticTree* PR_NULLABLE tree) {
    Inspection* inspection = static_cast<Inspection*>(context);
    PrCommandCall* call = inspection->call;
    Inspection taken = *inspection;
    prMemoryFree(inspection);
    if (call == nullptr) {
        prRawStringReset(&taken.from.name);
        return;
    }
    if (tree != nullptr)
        taken.desc.root = locate(tree, &taken.from, call);
    prRawStringReset(&taken.from.name);
    if (tree == nullptr) {
        prCommandCallFail(call, PrStatus_InvalidState, "The window's semantic tree could not be made.");
    } else if (taken.desc.root == kPrSemanticNodeNone) {
        // locate said why.
    } else if (taken.json) {
        if (PrJsonWriter* result = prCommandCallResult(call))
            prSemanticTreeWriteJson(tree, &taken.desc, result);
    } else {
        PrRawString outline = prRawStringEmpty();
        prSemanticTreeWriteOutline(tree, &taken.desc, &outline);
        prCommandCallText(call, prRawStringView(&outline));
        prRawStringReset(&outline);
    }
    prCommandCallComplete(call);
}

void runInspect(Host* host, PrCommandCall* call) {
    HostWindow* window = windowOf(host, call);
    if (window == nullptr)
        return;
    Inspection* request = allocZeroed<Inspection>();
    request->call = call;
    request->desc.root = kPrSemanticRoot;
    int64_t depth = prCommandCallInteger(call, "depth", 0);
    request->desc.depth = depth > 0 ? uint32_t(depth) : 0;
    if (prCommandCallBool(call, "actionable", false))
        request->desc.flags |= PrSemanticWriteFlag_Actionable;
    if (prCommandCallBool(call, "shown", false))
        request->desc.flags |= PrSemanticWriteFlag_Shown;
    request->json = prCommandCallString(call, "format", "outline") == "json";
    if (!readLocator(call, &request->from)) {
        prMemoryFree(request);
        return;
    }
    // The tree may come before the request returns, or later, as content on another thread answers.
    prCommandCallDefer(call, [](void* PR_NULLABLE context, PrCommandCall*) {
        static_cast<Inspection*>(context)->call = nullptr;
    }, request);
    if (!prAppWindowRequestSemantics(window->window, inspected, request)) {
        prRawStringReset(&request->from.name);
        prMemoryFree(request);
        prCommandCallFail(call, PrStatus_NotSupported, "The window does not describe what it shows.");
        prCommandCallComplete(call);
    }
}

// A call of app.act, until its node acts: the window, the node, what it does, and the call, which is null once it is
// cancelled. A node that the call names by what it means is found in the window's tree first.
struct Acting {
    PrCommandCall* PR_NULLABLE call;
    PrAppWindow* window;
    Locator node;
    PrSemanticActionFlags action;
    PrRawString value;
};

// Frees the act.
void actingFree(Acting* acting) {
    prRawStringReset(&acting->node.name);
    prRawStringReset(&acting->value);
    prMemoryFree(acting);
}

// Answers the act's call with whether its node acted. Frees the act.
void acted(void* PR_NULLABLE context, bool did) {
    Acting* acting = static_cast<Acting*>(context);
    PrCommandCall* call = acting->call;
    actingFree(acting);
    if (call == nullptr)
        return;
    if (!did)
        prCommandCallFail(call, PrStatus_NotFound,
            "No node at the address does the action where it shows; scroll it into view first if it is hidden.");
    prCommandCallComplete(call);
}

// Has the node at the act's address act. Answers and frees the act if the window cannot.
void act(Acting* acting) {
    PrCommandCall* call = acting->call;
    PrAppWindow* window = acting->window;
    PrSemanticAddress address = acting->node.address;
    PrSemanticActionFlags action = acting->action;
    PrStringView value = prRawStringView(&acting->value);
    if (!prAppWindowAct(window, &address, action, value, acted, acting)) {
        actingFree(acting);
        if (call != nullptr) {
            prCommandCallFail(call, PrStatus_NotSupported, "The window does not describe what it shows.");
            prCommandCallComplete(call);
        }
    }
}

// Finds the node that the act names by what it means in the window's tree, and has it act.
void actLocated(void* PR_NULLABLE context, const PrSemanticTree* PR_NULLABLE tree) {
    Acting* acting = static_cast<Acting*>(context);
    PrCommandCall* call = acting->call;
    if (call == nullptr) {
        actingFree(acting);
        return;
    }
    PrSemanticNode node = kPrSemanticNodeNone;
    if (tree == nullptr)
        prCommandCallFail(call, PrStatus_InvalidState, "The window's semantic tree could not be made.");
    else
        node = locate(tree, &acting->node, call);
    if (node != kPrSemanticNodeNone) {
        acting->node.address = prSemanticTreeNodeAddress(tree, node);
        if (acting->node.address.key == 0) {
            prCommandCallFail(call, PrStatus_InvalidData, "The node has no address, so nothing acts for it.");
            node = kPrSemanticNodeNone;
        }
    }
    if (node == kPrSemanticNodeNone) {
        actingFree(acting);
        prCommandCallComplete(call);
        return;
    }
    act(acting);
}

void runAct(Host* host, PrCommandCall* call) {
    HostWindow* window = windowOf(host, call);
    if (window == nullptr)
        return;
    Locator node{};
    if (!readLocator(call, &node))
        return;
    if (!node.addressed && !node.queried) {
        prCommandCallFail(call, PrStatus_InvalidData, "Name the node by its address, or by its role and name.");
        return;
    }
    PrSemanticActionFlags action = prSemanticActionFromName(prCommandCallString(call, "action", ""));
    if (action == 0) {
        prRawStringReset(&node.name);
        prCommandCallFail(call, PrStatus_InvalidData, "The action is not one of a node's actions.");
        return;
    }
    // The node acts as the user's input would, which a frame handles. It may answer before the request returns, or
    // later, as content on another thread does.
    Acting* acting = allocZeroed<Acting>();
    *acting = Acting{
        .call = call,
        .window = window->window,
        .node = node,
        .action = action,
        .value = prRawStringCopy(prCommandCallString(call, "value", "")),
    };
    prCommandCallDefer(call, [](void* PR_NULLABLE context, PrCommandCall*) {
        static_cast<Acting*>(context)->call = nullptr;
    }, acting);
    if (node.addressed) {
        act(acting);
        return;
    }
    if (!prAppWindowRequestSemantics(window->window, actLocated, acting)) {
        actingFree(acting);
        prCommandCallFail(call, PrStatus_NotSupported, "The window does not describe what it shows.");
        prCommandCallComplete(call);
    }
}

void runQuit(Host* host, PrCommandCall*) {
    prAppRequestQuit(host->app);
}

// The built-in commands

constexpr PrCommandField kWindowParam = {
    .name = "window",
    .kind = PrCommandValueKind_Integer,
    .description = "The index of the window (app.windows), or else the active window",
};
constexpr PrCommandField kKeyParams[] = {
    {.name = "chord", .kind = PrCommandValueKind_String, .required = true, .description = "Modifiers and a key, as Cmd Shift P or Enter"},
    kWindowParam,
};
constexpr PrCommandField kTextParams[] = {
    {.name = "text", .kind = PrCommandValueKind_String, .required = true, .description = "The text to type"},
    kWindowParam,
};
constexpr PrCommandField kPointParams[] = {
    {.name = "x", .kind = PrCommandValueKind_Number, .required = true, .description = "In logical pixels from the window's left"},
    {.name = "y", .kind = PrCommandValueKind_Number, .required = true, .description = "In logical pixels from the window's top"},
    kWindowParam,
};
constexpr PrCommandField kClickParams[] = {
    kPointParams[0],
    kPointParams[1],
    {.name = "button", .kind = PrCommandValueKind_Integer, .description = "0 for the primary button, 1 for the middle, 2 for the secondary"},
    {.name = "count", .kind = PrCommandValueKind_Integer, .description = "The presses, as 2 for a double click"},
    kWindowParam,
};
constexpr PrCommandField kDragParams[] = {
    kPointParams[0],
    kPointParams[1],
    {.name = "toX", .kind = PrCommandValueKind_Number, .required = true},
    {.name = "toY", .kind = PrCommandValueKind_Number, .required = true},
    {.name = "steps", .kind = PrCommandValueKind_Integer, .description = "The moves between the press and the release"},
    kWindowParam,
};
constexpr PrCommandField kScrollParams[] = {
    kPointParams[0],
    kPointParams[1],
    {.name = "dx", .kind = PrCommandValueKind_Number, .description = "Pixels to the right"},
    {.name = "dy", .kind = PrCommandValueKind_Number, .description = "Pixels down"},
    kWindowParam,
};
constexpr PrStringView kInspectFormats[] = {"outline", "json"};
constexpr PrCommandField kInspectParams[] = {
    {.name = "address", .kind = PrCommandValueKind_String, .description = "The node to describe from, or the window's root"},
    {.name = "role", .kind = PrCommandValueKind_String, .description = "The role of the node to describe from, in place of its address"},
    {.name = "name", .kind = PrCommandValueKind_String, .description = "The name of the node to describe from, in place of its address"},
    {.name = "depth", .kind = PrCommandValueKind_Integer, .description = "The levels of nodes below it, or all if none is given"},
    {.name = "actionable", .kind = PrCommandValueKind_Bool, .description = "Only the nodes that have actions, without text"},
    {.name = "shown", .kind = PrCommandValueKind_Bool, .description = "Leave out what shows nowhere, as content out of view"},
    {
        .name = "format",
        .kind = PrCommandValueKind_Enum,
        .description = "outline, a line a node, if none is given, or json",
        .values = kInspectFormats,
        .valueCount = countOf(kInspectFormats),
    },
    kWindowParam,
};
constexpr PrStringView kActions[] = {
    "press", "focus", "setValue", "increment", "decrement", "expand", "collapse", "select", "scrollIntoView",
};
constexpr PrCommandField kActParams[] = {
    {.name = "address", .kind = PrCommandValueKind_String, .description = "The node's address, from app.inspect"},
    {.name = "role", .kind = PrCommandValueKind_String, .description = "The node's role, which with its name finds it in place of an address"},
    {.name = "name", .kind = PrCommandValueKind_String, .description = "The node's name, which with its role finds it in place of an address"},
    {
        .name = "action",
        .kind = PrCommandValueKind_Enum,
        .required = true,
        .description = "What the node does, as a user would have it do; one of the node's actions",
        .values = kActions,
        .valueCount = countOf(kActions),
    },
    {.name = "value", .kind = PrCommandValueKind_String, .description = "The text or the number that setValue sets"},
    kWindowParam,
};
constexpr PrCommandField kStepParams[] = {
    {.name = "frames", .kind = PrCommandValueKind_Integer, .description = "The frames to step, 1 if none is given"},
};
constexpr PrCommandField kAdvanceParams[] = {
    {.name = "seconds", .kind = PrCommandValueKind_Number, .required = true, .description = "The time to advance by"},
};
constexpr PrCommandField kSize[] = {
    {.name = "width", .kind = PrCommandValueKind_Integer, .required = true, .description = "In pixels"},
    {.name = "height", .kind = PrCommandValueKind_Integer, .required = true, .description = "In pixels"},
};
constexpr PrCommandField kScreenshotResult = {.kind = PrCommandValueKind_Object, .fields = kSize, .fieldCount = 2};

typedef void (*HostRunFn)(Host* host, PrCommandCall* call);

// A built-in command, and its implementation.
struct BuiltIn {
    PrStringView id;
    PrStringView title;
    PrStringView description;
    PrCommandFlags flags;
    const PrCommandField* PR_NULLABLE params;
    uint32_t paramCount;
    const PrCommandField* PR_NULLABLE result;
    HostRunFn run;
};

constexpr BuiltIn kBuiltIns[] = {
    {
        "app.quit", "Quit", "Asks the application to quit, which it may first ask the user about, as about unsaved work.",
        PrCommandFlag_Danger, nullptr, 0, nullptr, runQuit,
    },
    {
        "app.windows", "Windows", "Lists the application's windows.",
        PrCommandFlags(PrCommandFlag_Hidden | PrCommandFlag_Query), nullptr, 0, &kWindowList, runWindows,
    },
    {
        "app.screenshot", "Screenshot", "Answers with a PNG of the window's next frame.",
        PrCommandFlags(PrCommandFlag_Hidden | PrCommandFlag_Query | PrCommandFlag_Image), &kWindowParam, 1,
        &kScreenshotResult, runScreenshot,
    },
    {
        "app.inspect", "Inspect",
        "Answers with what the window shows, as a tree of nodes and their text: each node has a role, a name, a value, "
            "states, actions, an @address that app.act takes, and bounds in logical pixels as x,y wxh. A role and a name "
            "find a node as an address does.",
        PrCommandFlags(PrCommandFlag_Hidden | PrCommandFlag_Query), kInspectParams, countOf(kInspectParams), nullptr,
        runInspect,
    },
    {
        "app.act", "Act", "Has a node of the window's tree (app.inspect) do one of its actions, as the user's input would.",
        PrCommandFlags(PrCommandFlag_Hidden | PrCommandFlag_Input), kActParams, countOf(kActParams), nullptr, runAct,
    },
    {
        "app.clock.pause", "Pause Clock", "Stops the frames' clock: time stands still.", PrCommandFlag_Hidden, nullptr, 0,
        nullptr, runPause,
    },
    {
        "app.clock.resume", "Resume Clock", "Runs the frames' clock again.", PrCommandFlag_Hidden, nullptr, 0, nullptr,
        runResume,
    },
    {
        "app.clock.step", "Step Clock", "Pauses the clock, and steps it by frames of 1/60 s.",
        PrCommandFlag_Hidden, kStepParams, countOf(kStepParams), nullptr, runStep,
    },
    {
        "app.clock.advance", "Advance Clock", "Pauses the clock, and advances it by a time, in frames of 1/60 s.",
        PrCommandFlag_Hidden, kAdvanceParams, countOf(kAdvanceParams), nullptr, runAdvance,
    },
    {
        "app.input.key", "Press Key", "Presses and releases a key with modifiers.",
        PrCommandFlags(PrCommandFlag_Hidden | PrCommandFlag_Input), kKeyParams, countOf(kKeyParams), nullptr, runKey,
    },
    {
        "app.input.text", "Type Text", "Types text, as an input method commits it.",
        PrCommandFlags(PrCommandFlag_Hidden | PrCommandFlag_Input), kTextParams, countOf(kTextParams), nullptr, runText,
    },
    {
        "app.input.move", "Move Pointer", "Moves the pointer.",
        PrCommandFlags(PrCommandFlag_Hidden | PrCommandFlag_Input),
        kPointParams, countOf(kPointParams), nullptr, runMove,
    },
    {
        "app.input.click", "Click", "Moves the pointer, and presses and releases a button.",
        PrCommandFlags(PrCommandFlag_Hidden | PrCommandFlag_Input), kClickParams, countOf(kClickParams), nullptr, runClick,
    },
    {
        "app.input.drag", "Drag", "Presses the primary button, moves, and releases it.",
        PrCommandFlags(PrCommandFlag_Hidden | PrCommandFlag_Input), kDragParams, countOf(kDragParams), nullptr, runDrag,
    },
    {
        "app.input.scroll", "Scroll", "Scrolls by pixels at a point.",
        PrCommandFlags(PrCommandFlag_Hidden | PrCommandFlag_Input), kScrollParams, countOf(kScrollParams), nullptr, runScroll,
    },
};

// The context of a built-in command: the host, and the command's implementation.
struct BuiltInContext {
    Host* host;
    HostRunFn run;
};

// Automation: the endpoint on the loop, and the jobs that its calls become.

// Writes a command as a tool. A command of a window's registry takes the window to run on, unless it names a parameter
// so itself.
void writeTool(PrJsonWriter* writer, const PrCommandDesc& desc, bool ofWindow) {
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "name");
    prJsonWriterString(writer, desc.id);
    if (desc.title.size != 0) {
        prJsonWriterKey(writer, "title");
        prJsonWriterString(writer, desc.title);
    }
    prJsonWriterKey(writer, "description");
    prJsonWriterString(writer, desc.description.size != 0 ? desc.description : desc.title);
    prJsonWriterKey(writer, "inputSchema");
    bool named = false;
    for (uint32_t i = 0; i < desc.paramCount; ++i)
        named = named || desc.params[i].name == kWindowParam.name;
    if (ofWindow && !named) {
        RawArray<PrCommandField> params;
        params.append(desc.params, desc.paramCount);
        params.push(kWindowParam);
        prCommandFieldsWriteSchema(params.data, params.count, writer);
        params.reset();
    } else {
        prCommandFieldsWriteSchema(desc.params, desc.paramCount, writer);
    }
    // MCP takes an object's schema as the output's.
    if (desc.result != nullptr && desc.result->kind == PrCommandValueKind_Object) {
        prJsonWriterKey(writer, "outputSchema");
        prCommandFieldWriteSchema(desc.result, writer);
    }
    prJsonWriterKey(writer, "annotations");
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "readOnlyHint");
    prJsonWriterBool(writer, (desc.flags & PrCommandFlag_Query) != 0);
    prJsonWriterKey(writer, "destructiveHint");
    prJsonWriterBool(writer, (desc.flags & PrCommandFlag_Danger) != 0);
    prJsonWriterEndObject(writer);
    prJsonWriterEndObject(writer);
}

// Returns true if the application's registry, a window's registry, or the set of windows changed since the tools were
// made, and remembers what it saw.
bool toolsChanged(Host* host) {
    bool changed = host->windowsChanged;
    host->windowsChanged = false;
    uint64_t generation = prCommandRegistryGeneration(host->commands);
    changed = changed || generation != host->toolsGeneration;
    host->toolsGeneration = generation;
    for (HostWindow* window : host->windows) {
        PrCommandRegistry* commands = prAppWindowCommands(window->window);
        uint64_t windowGeneration = commands != nullptr ? prCommandRegistryGeneration(commands) : 0;
        changed = changed || commands != window->commands || windowGeneration != window->commandsGeneration;
        window->commands = commands;
        window->commandsGeneration = windowGeneration;
    }
    return changed;
}

// Writes the tools: each command of the application's registry, then each command of the windows' registries that the
// application's lacks, once whatever windows have it. Called on the application's thread at each wake.
void refreshTools(Host* host) {
    if (host->server == nullptr || !toolsChanged(host))
        return;
    RawArray<PrRawString> tools;
    RawArray<PrStringView> written;     // the windows' commands so far, whose ids live as long as their registries
    PrJsonWriter* writer = prJsonWriterCreate();
    for (PrCommandIndex i = 0; i < prCommandRegistryCount(host->commands); ++i) {
        prJsonWriterClear(writer);
        writeTool(writer, prCommandRegistryCommand(host->commands, i), false);
        tools.push(prRawStringCopy(prJsonWriterText(writer)));
    }
    for (HostWindow* window : host->windows) {
        if (window->commands == nullptr)
            continue;
        for (PrCommandIndex i = 0; i < prCommandRegistryCount(window->commands); ++i) {
            PrCommandDesc desc = prCommandRegistryCommand(window->commands, i);
            bool seen = prCommandRegistryFind(host->commands, desc.id) != kPrCommandMissing;
            for (PrStringView id : written)
                seen = seen || id == desc.id;
            if (seen)
                continue;
            written.push(desc.id);
            prJsonWriterClear(writer);
            writeTool(writer, desc, true);
            tools.push(prRawStringCopy(prJsonWriterText(writer)));
        }
    }
    written.reset();
    prJsonWriterDestroy(writer);
    prMutexLock(&host->mutex);
    RawArray<PrRawString> old = host->tools;
    host->tools = tools;
    prMutexUnlock(&host->mutex);
    for (PrRawString& tool : old)
        prRawStringReset(&tool);
    old.reset();
    prNetPost(host->net, [](void* PR_NULLABLE context) {
        Host* h = static_cast<Host*>(context);
        if (h->server != nullptr)
            prMcpServerToolsChanged(h->server);
    }, host);
}

void listTools(void* PR_NULLABLE context, PrJsonWriter* writer) {
    Host* host = static_cast<Host*>(context);
    prMutexLock(&host->mutex);
    for (const PrRawString& tool : host->tools)
        prJsonWriterRaw(writer, prRawStringView(&tool));
    prMutexUnlock(&host->mutex);
}

void freeJob(Job* job) {
    prRawStringReset(&job->tool);
    prRawStringReset(&job->arguments);
    prRawStringReset(&job->message);
    prRawStringReset(&job->result);
    prJsonDestroy(job->document);
    prRawStringReset(&job->text);
    job->image.reset();
    prMemoryFree(job);
}

// Answers the job's MCP call with its command's outcome, on the loop, and frees it.
void completeJob(void* PR_NULLABLE context) {
    Job* job = static_cast<Job*>(context);
    PrMcpCall* call = job->mcp;
    if (call != nullptr) {
        PrStringView message = prRawStringView(&job->message);
        // A tool that the registry lacks, or arguments that do not fit, is the caller's error, not the tool's.
        if (!job->known || job->status == PrStatus_InvalidData) {
            prMcpCallReject(call, message);
        } else if (job->status != PrStatus_Ok) {
            prMcpCallFail(call, message);
        } else {
            if (job->image.count != 0)
                prMcpCallImage(call, PrByteView{job->image.data, job->image.count}, "image/png");
            PrStringView result = prRawStringView(&job->result);
            PrStringView text = prRawStringView(&job->text);
            if (text.size != 0)
                prMcpCallText(call, text);
            if (job->structured && result.size != 0)
                prMcpCallStructured(call, result);
            else if (result.size != 0)
                prMcpCallText(call, result);
        }
        prMcpCallComplete(call);
    }
    freeJob(job);
}

// Ends a job on the application's thread: its outcome goes to the loop, which answers the call and frees the job.
void endJob(Host* host, Job* job) {
    host->running.removeFirst(job);
    host->showing.removeFirst(job);
    prAppTimerCancel(host->app, kTimerTag | job->id);
    prNetPost(host->net, completeJob, job);
}

// Ends a job whose command ended: at once, or, for a command that changed the application, once a frame of its window
// has received what it did, which the window is asked for. The job's limit runs on until then.
void finishJob(Host* host, Job* job) {
    if (!job->shows || job->window == nullptr || job->status != PrStatus_Ok) {
        endJob(host, job);
        return;
    }
    host->running.removeFirst(job);
    job->endedAt = job->window->frames;
    host->showing.push(job);
    prAppTimerSet(host->app, kTimerTag | job->id, kCallLimitSeconds, 0);
    prAppWindowRequestFrame(job->window->window);
}

// Ends the jobs that wait for `window` to receive what they did, once a frame that began after them has run and the
// clock owes no step, or once the window is gone, for a false `framed`.
void showJobs(Host* host, const HostWindow* window, bool framed) {
    for (uint32_t i = 0; i < host->showing.count;) {
        Job* job = host->showing.data[i];
        if (job->window != window || (framed && (job->endedAt >= window->frames || host->stepsOwed != 0))) {
            ++i;
            continue;
        }
        endJob(host, job);
    }
}

void jobDone(void* PR_NULLABLE context, const PrCommandOutcome* outcome) {
    Job* job = static_cast<Job*>(context);
    Host* host = job->host;
    job->call = nullptr;
    job->status = outcome->status;
    job->message = prRawStringCopy(outcome->message);
    job->result = prRawStringCopy(outcome->result);
    job->text = prRawStringCopy(outcome->text);
    job->image.append(outcome->image.data, uint32_t(outcome->image.size));
    if (job->started)
        finishJob(host, job);
}

// Returns the window that a job of the application's commands shows what it did in: the window that its arguments name,
// or else the active window, or else the first, or null for none.
HostWindow* PR_NULLABLE jobWindow(Host* host, const Job* job) {
    const PrJson* document = job->document;
    PrJsonValueIndex named = document != nullptr ? prJsonMember(document, 0, kWindowParam.name) : kPrJsonMissing;
    if (named != kPrJsonMissing) {
        double at = prJsonNumber(document, named, -1);
        return at >= 0 && at < host->windows.count ? host->windows.data[uint32_t(at)] : nullptr;
    }
    for (HostWindow* window : host->windows) {
        if (prAppWindowIsActive(window->window))
            return window;
    }
    return host->windows.count != 0 ? host->windows.data[0] : nullptr;
}

// Finds the job's command among a window's: the window that the arguments name, or else the active window, or else the
// first window that has it. Takes the window's own argument out of the arguments, unless the command takes it. Returns
// the window's registry, with the command's index in `*index` and the window in `*found`, or null if no such window has
// the command.
PrCommandRegistry* PR_NULLABLE windowCommands(Host* host, Job* job, PrCommandIndex* index, HostWindow** found) {
    PrStringView id = prRawStringView(&job->tool);
    const PrJson* document = job->document;
    PrJsonValueIndex named = document != nullptr ? prJsonMember(document, 0, kWindowParam.name) : kPrJsonMissing;
    HostWindow* target = nullptr;
    if (named != kPrJsonMissing) {
        double at = prJsonNumber(document, named, -1);
        if (at >= 0 && at < host->windows.count)
            target = host->windows.data[uint32_t(at)];
    } else {
        for (HostWindow* window : host->windows) {
            PrCommandRegistry* commands = prAppWindowCommands(window->window);
            if (commands != nullptr && prCommandRegistryFind(commands, id) != kPrCommandMissing &&
                    (target == nullptr || prAppWindowIsActive(window->window)))
                target = window;
        }
    }
    PrCommandRegistry* commands = target != nullptr ? prAppWindowCommands(target->window) : nullptr;
    *index = commands != nullptr ? prCommandRegistryFind(commands, id) : kPrCommandMissing;
    if (*index == kPrCommandMissing)
        return nullptr;
    *found = target;
    PrCommandDesc desc = prCommandRegistryCommand(commands, *index);
    bool takes = false;
    for (uint32_t i = 0; i < desc.paramCount; ++i)
        takes = takes || desc.params[i].name == kWindowParam.name;
    if (named != kPrJsonMissing && !takes) {
        PrJsonWriter* writer = prJsonWriterCreate();
        prJsonWriterBeginObject(writer);
        for (PrJsonValueIndex key = prJsonFirst(document, 0); key != kPrJsonMissing; key = prJsonAfter(document, 0, key)) {
            if (prJsonString(document, key) == kWindowParam.name)
                continue;
            prJsonWriterKey(writer, prJsonString(document, key));
            prJsonWriterValue(writer, document, key + 1);
        }
        prJsonWriterEndObject(writer);
        PrJson* stripped = prJsonCreate();
        prJsonParse(stripped, prJsonWriterText(writer), nullptr);
        prJsonWriterDestroy(writer);
        prJsonDestroy(job->document);
        job->document = stripped;
    }
    return commands;
}

// Runs the jobs that arrived and the cancellations of the ones that run, on the application's thread.
void runJobs(Host* host) {
    prMutexLock(&host->mutex);
    RawArray<Job*> incoming = host->incoming;
    host->incoming = RawArray<Job*>{};
    RawArray<uint32_t> cancels = host->cancels;
    host->cancels = RawArray<uint32_t>{};
    prMutexUnlock(&host->mutex);
    for (uint32_t id : cancels) {
        for (Job* job : host->running) {
            if (job->id == id && job->call != nullptr) {
                prCommandCallCancel(job->call);
                break;
            }
        }
    }
    // A window shows nothing of the application until a frame of it is not settling, as while its device is made, so a
    // command waits until each window shows the application.
    bool unshown = false;
    for (const HostWindow* window : host->windows)
        unshown = unshown || !window->shown;
    if (!unshown) {
        for (Job* job : host->held)
            prAppTimerCancel(host->app, kTimerTag | job->id);
        RawArray<Job*> held = host->held;
        host->held = RawArray<Job*>{};
        held.append(incoming.data, incoming.count);
        incoming.reset();
        incoming = held;
    }
    for (Job* job : incoming) {
        prMutexLock(&host->mutex);
        bool cancelled = job->cancelled;
        prMutexUnlock(&host->mutex);
        if (cancelled) {
            prNetPost(host->net, completeJob, job);
            continue;
        }
        if (unshown) {
            host->held.push(job);
            prAppTimerSet(host->app, kTimerTag | job->id, kCallLimitSeconds, 0);
            continue;
        }
        PrJsonValueIndex object = 0;
        if (!prRawStringIsNull(&job->arguments)) {
            job->document = prJsonCreate();
            prJsonParse(job->document, prRawStringView(&job->arguments), nullptr);
        }
        PrCommandRegistry* commands = host->commands;
        PrCommandIndex index = prCommandRegistryFind(commands, prRawStringView(&job->tool));
        job->window = index != kPrCommandMissing ? jobWindow(host, job) : nullptr;
        if (index == kPrCommandMissing) {
            commands = windowCommands(host, job, &index, &job->window);
            if (commands == nullptr)
                commands = host->commands;
        }
        job->known = index != kPrCommandMissing;
        job->structured = job->known && prCommandRegistryCommand(commands, index).result != nullptr;
        job->shows = job->known && (prCommandRegistryCommand(commands, index).flags & PrCommandFlag_Query) == 0;
        host->running.push(job);
        PrCommandRequest request{
            .id = prRawStringView(&job->tool),
            .args = job->document,
            .object = object,
            .wantsResult = true,
            .done = jobDone,
            .context = job,
        };
        PrCommandCall* call = prCommandRegistryRun(commands, &request);
        // A call that ended at once was answered before it was started; a deferred one runs until its limit.
        job->started = true;
        if (call == nullptr) {
            finishJob(host, job);
        } else {
            job->call = call;
            prAppTimerSet(host->app, kTimerTag | job->id, kCallLimitSeconds, 0);
        }
    }
    incoming.reset();
    cancels.reset();
}

// Cancels the job whose timer fired, which ran past its limit, or fails the one whose window did not show what it did
// in time.
void expireJob(Host* host, uint64_t timer) {
    for (Job* job : host->running) {
        if ((kTimerTag | job->id) == timer && job->call != nullptr) {
            prCommandCallCancel(job->call);
            return;
        }
    }
    for (Job* job : host->showing) {
        if ((kTimerTag | job->id) != timer)
            continue;
        job->status = PrStatus_Limit;
        prRawStringReset(&job->message);
        job->message = prRawStringCopy("The window had no frame in time to receive what the command did.");
        endJob(host, job);
        return;
    }
    for (Job* job : host->held) {
        if ((kTimerTag | job->id) != timer)
            continue;
        host->held.removeFirst(job);
        job->status = PrStatus_Limit;
        job->message = prRawStringCopy("A window showed nothing of the application in time for the command to run.");
        prNetPost(host->net, completeJob, job);
        return;
    }
}

void callTool(void* PR_NULLABLE context, PrMcpCall* call) {
    Host* host = static_cast<Host*>(context);
    Job* job = allocZeroed<Job>();
    job->host = host;
    job->mcp = call;
    job->tool = prRawStringCopy(prMcpCallTool(call));
    PrJsonValueIndex object = kPrJsonMissing;
    if (const PrJson* arguments = prMcpCallArguments(call, &object)) {
        PrJsonWriter* writer = prJsonWriterCreate();
        prJsonWriterValue(writer, arguments, object);
        job->arguments = prRawStringCopy(prJsonWriterText(writer));
        prJsonWriterDestroy(writer);
    } else {
        job->arguments = prRawStringNull();
    }
    prMcpCallDefer(call, [](void* PR_NULLABLE context, PrMcpCall*) {
        Job* cancelled = static_cast<Job*>(context);
        Host* h = cancelled->host;
        cancelled->mcp = nullptr;
        prMutexLock(&h->mutex);
        cancelled->cancelled = true;
        h->cancels.push(cancelled->id);
        prMutexUnlock(&h->mutex);
        prAppWake(h->app);
    }, job);
    prMutexLock(&host->mutex);
    job->id = ++host->nextJob;
    host->incoming.push(job);
    prMutexUnlock(&host->mutex);
    prAppWake(host->app);
}

// Writes the discovery record, which names the endpoint to the tools of the user that launch the application.
void writeRecord(Host* host, PrStringView token) {
    PrRawString directory = prEnvironmentVariable("PR_AUTOMATION_DIRECTORY");
    PrTextBuffer path{};
    if (prRawStringIsEmpty(&directory)) {
        PrRawString temporary = prFileLocationPath(host->files, PrFileLocation_Temporary);
        prTextBufferAppend(&path, prRawStringView(&temporary));
        prFilePathAppend(&path, "prax");
        prFilePathAppend(&path, "automation");
        prRawStringReset(&temporary);
    } else {
        prTextBufferAppend(&path, prRawStringView(&directory));
    }
    prRawStringReset(&directory);
    // The directory holds the records of every application of the user's, which hold their tokens.
    prFileDirectoryCreate(host->files, prTextBufferView(&path), PrFileDirectoryMode_Private);
    char digits[kPrU64TextMaxBytes];
    uint32_t pid = prEnvironmentProcessId();
    PrRawString file = prRawStringCopy(PrStringView{digits, prU64Format(pid, digits, 10)});
    prRawStringAppend(&file, ".json");
    prFilePathAppend(&path, prRawStringView(&file));
    prRawStringReset(&file);

    PrRawString session = prEnvironmentVariable("PR_AUTOMATION_SESSION");
    PrJsonWriter* writer = prJsonWriterCreate();
    prJsonWriterSetIndent(writer, "  ");
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "name");
    prJsonWriterString(writer, prRawStringView(&host->name));
    prJsonWriterKey(writer, "version");
    prJsonWriterString(writer, prRawStringView(&host->version));
    prJsonWriterKey(writer, "pid");
    prJsonWriterNumber(writer, pid);
    prJsonWriterKey(writer, "url");
    PrRawString url = prRawStringCopy("http://127.0.0.1:");
    prRawStringAppendU64(&url, host->port, 10);
    prRawStringAppend(&url, "/mcp");
    prJsonWriterString(writer, prRawStringView(&url));
    prRawStringReset(&url);
    prJsonWriterKey(writer, "token");
    prJsonWriterString(writer, token);
    prJsonWriterKey(writer, "session");
    prJsonWriterString(writer, prRawStringView(&session));
    prJsonWriterKey(writer, "started");
    prJsonWriterNumber(writer, double(prTimeSystemToUnixSeconds(prTimeSystemNow())));
    prJsonWriterEndObject(writer);
    PrStringView text = prJsonWriterText(writer);
    host->record = prRawStringCopy(prTextBufferView(&path));
    if (!prFileWritePrivate(host->files, prRawStringView(&host->record), PrByteView{
            reinterpret_cast<const uint8_t*>(text.data),
            text.size,
    })) {
        prRawStringReset(&host->record);
        host->record = prRawStringNull();
    }
    prJsonWriterDestroy(writer);
    prRawStringReset(&session);
    prTextBufferReset(&path);
}

// Starts automation if the environment asks for it and the application gave a network and a file system.
void startAutomation(Host* host) {
    if (host->net == nullptr || host->files == nullptr || !prAppHostAutomationRequested())
        return;
    // The token is random, and only the record that the user may read holds it.
    uint8_t bytes[16];
    prRandomBytes(bytes, sizeof(bytes));
    char token[sizeof(bytes) * 2];
    for (uint32_t i = 0; i < sizeof(bytes); ++i) {
        token[2 * i] = "0123456789abcdef"[bytes[i] >> 4];
        token[2 * i + 1] = "0123456789abcdef"[bytes[i] & 15];
    }
    PrMcpServerDesc desc{
        .name = prRawStringView(&host->name),
        .version = prRawStringView(&host->version),
        .instructions = "The application's commands, which its menus and keys also run. app.inspect and app.screenshot "
            "show a window, and app.act and the app.input commands drive it as a user does. A command that changes the "
            "application answers once its window shows what it did. app.clock.pause holds time still, so that the "
            "application changes only through the commands and the steps of app.clock.step.",
        .listTools = listTools,
        .callTool = callTool,
        .context = host,
    };
    host->server = prMcpServerCreate(&desc);
    struct Start {
        Host* host;
        PrStringView token;
        PrStatus status;
    };
    Start start{host, PrStringView{token, sizeof(token)}, PrStatus_Ok};
    prNetPostBlocking(host->net, [](void* PR_NULLABLE context) {
        Start* s = static_cast<Start*>(context);
        PrMcpHttpDesc http{
            .server = s->host->server,
            .net = s->host->net,
            .host = "127.0.0.1",
            .path = "/mcp",
            .token = s->token,
        };
        s->status = prMcpHttpCreate(&http, &s->host->endpoint);
        if (s->status == PrStatus_Ok)
            s->host->port = prMcpHttpPort(s->host->endpoint);
    }, &start);
    if (start.status != PrStatus_Ok)
        return;
    refreshTools(host);
    writeRecord(host, start.token);
}

void stopAutomation(Host* host) {
    if (host->server == nullptr)
        return;
    if (!prRawStringIsNull(&host->record))
        prFileRemove(host->files, prRawStringView(&host->record));
    prRawStringReset(&host->record);
    // The calls that wait are cancelled, and their jobs' outcomes reach the loop before it stops.
    prNetPostBlocking(host->net, [](void* PR_NULLABLE context) {
        Host* h = static_cast<Host*>(context);
        prMcpHttpDestroy(h->endpoint);
        h->endpoint = nullptr;
    }, host);
    runJobs(host);
    for (Job* job : host->held) {
        prAppTimerCancel(host->app, kTimerTag | job->id);
        prNetPost(host->net, completeJob, job);
    }
    host->held.clear();
    while (host->showing.count != 0)
        endJob(host, host->showing.data[0]);
    while (host->running.count != 0)
        prCommandCallCancel(host->running.data[0]->call);
    // The outcomes that the cancellations posted reach the loop, which frees their jobs.
    prNetPostBlocking(host->net, [](void* PR_NULLABLE) {}, nullptr);
    prMcpServerDestroy(host->server);
    host->server = nullptr;
    host->port = 0;
}

// The wrapped window handlers

bool windowOpen(void* PR_NULLABLE context, PrAppWindow* window, const PrAppFrame* frame) {
    HostWindow* hostWindow = static_cast<HostWindow*>(context);
    hostWindow->extent = frame->extent;
    return hostWindow->inner.open(hostWindow->inner.context, window, frame);
}

PrAppOutput windowFrame(void* PR_NULLABLE context, PrAppWindow* window, const PrAppFrame* frame) {
    HostWindow* hostWindow = static_cast<HostWindow*>(context);
    Host* host = hostWindow->host;
    // A paused clock moves by a step at each frame that owes one, and stands still otherwise.
    bool stepped = host->paused && host->stepsOwed != 0;
    if (stepped) {
        host->pausedTime += kFrameStep;
        --host->stepsOwed;
    }
    PrAppFrame timed = *frame;
    timed.time = clockTime(host, frame->time);
    timed.delta = hostWindow->framed ? timed.time - hostWindow->lastTime : 0;
    hostWindow->lastTime = timed.time;
    hostWindow->framed = true;
    hostWindow->extent = frame->extent;
    // A frame after a command that waits for it resolves all that the window received.
    for (const Job* job : host->showing)
        timed.drain = timed.drain || job->window == hostWindow;
    ++hostWindow->frames;
    PrAppOutput output = hostWindow->inner.frame(hostWindow->inner.context, window, &timed);
    hostWindow->wantsFrame = output.wantsFrame;
    // The time of a scheduled frame is on the host's clock, which the window's own clock differs from by `offset`.
    hostWindow->frameTime = output.frameTime;
    if (output.frameTime > 0 && !host->paused)
        output.frameTime -= host->offset;
    // A paused clock runs no frame for time, which stands still, but runs those that finish what a frame left settling,
    // and those that it owes steps to.
    if (host->paused) {
        output.frameTime = 0;
        output.wantsFrame = (output.wantsFrame && output.settling) || host->stepsOwed != 0;
    }
    hostWindow->settling = output.settling;
    showJobs(host, hostWindow, true);
    if (!output.settling && !hostWindow->shown) {
        hostWindow->shown = true;
        if (host->held.count != 0)
            prAppWake(host->app);
    }
    return output;
}

void windowEvent(void* PR_NULLABLE context, PrAppWindow* window, const PrAppEvent* event) {
    HostWindow* hostWindow = static_cast<HostWindow*>(context);
    hostWindow->inner.event(hostWindow->inner.context, window, event);
}

// The observer of the application's windows

PrAppWindowHandler wrapWindow(void* PR_NULLABLE context, PrAppWindowHandler handler) {
    HostWindow* window = allocZeroed<HostWindow>();
    window->host = static_cast<Host*>(context);
    window->inner = handler;
    return PrAppWindowHandler{.context = window, .open = windowOpen, .frame = windowFrame, .event = windowEvent};
}

void windowCreated(void* PR_NULLABLE context, PrAppWindowHandler wrapped, PrAppWindow* PR_NULLABLE window) {
    HostWindow* hostWindow = static_cast<HostWindow*>(wrapped.context);
    if (window == nullptr) {
        prMemoryFree(hostWindow);
        return;
    }
    hostWindow->window = window;
    Host* host = static_cast<Host*>(context);
    host->windows.push(hostWindow);
    host->windowsChanged = true;
    prAppWake(host->app);
}

// Forgets a window as it is destroyed. A capture that waits for the window's frame fails, as no frame comes.
void windowDestroyed(void* PR_NULLABLE context, PrAppWindow* window) {
    Host* host = static_cast<Host*>(context);
    for (uint32_t i = 0; i < host->windows.count; ++i) {
        HostWindow* hostWindow = host->windows.data[i];
        if (hostWindow->window != window)
            continue;
        prMutexLock(&host->mutex);
        for (Capture* capture : host->captures) {
            if (capture->window == hostWindow && !capture->delivered) {
                capture->window = nullptr;
                capture->delivered = true;
            }
        }
        prMutexUnlock(&host->mutex);
        // A command whose window is gone did what it did.
        showJobs(host, hostWindow, false);
        host->windows.erase(i);
        prMemoryFree(hostWindow);
        host->windowsChanged = true;
        prAppWake(host->app);
        return;
    }
}

void runBuiltIn(void* PR_NULLABLE context, PrCommandCall* call) {
    const BuiltInContext* builtIn = static_cast<const BuiltInContext*>(context);
    builtIn->run(builtIn->host, call);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

bool prAppHostAutomationRequested(void) {
    PrRawString asked = prEnvironmentVariable("PR_AUTOMATION");
    bool requested = prRawStringView(&asked) == "1";
    prRawStringReset(&asked);
    return requested;
}

PrAppHost* prAppHostCreate(const PrAppHostDesc* desc) {
    Host* host = allocZeroed<Host>();
    host->app = desc->app;
    host->name = prRawStringCopy(desc->name);
    host->version = prRawStringCopy(desc->version);
    host->commands = desc->commands;
    host->net = desc->net;
    host->files = desc->files;
    host->stored = desc->compress == nullptr ? prCompressCodecSetCreate(nullptr, 0) : nullptr;
    host->compress = desc->compress != nullptr ? desc->compress : host->stored;
    host->record = prRawStringNull();
    prMutexInit(&host->mutex);
    host->builtIns = static_cast<BuiltInContext*>(prMemoryAlloc(sizeof(BuiltInContext) * countOf(kBuiltIns)));
    for (uint32_t i = 0; i < countOf(kBuiltIns); ++i) {
        const BuiltIn& builtIn = kBuiltIns[i];
        host->builtIns[i] = BuiltInContext{host, builtIn.run};
        PrCommandDesc command{
            .id = builtIn.id,
            .title = builtIn.title,
            .category = "Application",
            .description = builtIn.description,
            .flags = builtIn.flags,
            .params = builtIn.params,
            .paramCount = builtIn.paramCount,
            .result = builtIn.result,
            .run = runBuiltIn,
            .context = &host->builtIns[i],
        };
        prCommandRegistryAdd(host->commands, &command);
    }
    PrAppWindowObserver observer{
        .context = host,
        .wrap = wrapWindow,
        .created = windowCreated,
        .destroyed = windowDestroyed,
    };
    prAppSetWindowObserver(host->app, &observer);
    startAutomation(host);
    return host;
}

void prAppHostDestroy(PrAppHost* PR_NULLABLE host) {
    if (host == nullptr)
        return;
    Host* state = static_cast<Host*>(host);
    stopAutomation(state);
    prAppSetWindowObserver(state->app, nullptr);
    prCompressCodecSetDestroy(state->stored);
    for (const BuiltIn& builtIn : kBuiltIns)
        prCommandRegistryRemove(state->commands, builtIn.id);
    for (HostWindow* window : state->windows)
        prMemoryFree(window);
    state->windows.reset();
    state->showing.reset();
    state->held.reset();
    state->running.reset();
    for (PrRawString& tool : state->tools)
        prRawStringReset(&tool);
    state->tools.reset();
    state->incoming.reset();
    state->cancels.reset();
    for (Capture* capture : state->captures) {
        capture->rgba.reset();
        prMemoryFree(capture);
    }
    state->captures.reset();
    prMutexReset(&state->mutex);
    prMemoryFree(state->builtIns);
    prRawStringReset(&state->name);
    prRawStringReset(&state->version);
    prMemoryFree(state);
}

bool prAppHostEvent(PrAppHost* host, const PrAppEvent* event) {
    Host* state = static_cast<Host*>(host);
    if (event->kind == PrAppEventKind_Timer && (event->tag & kTimerTagMask) == kTimerTag) {
        expireJob(state, event->tag);
        return true;
    }
    if (event->kind == PrAppEventKind_Wake) {
        refreshTools(state);
        finishCaptures(state);
        runJobs(state);
    }
    return false;
}

uint16_t prAppHostAutomationPort(const PrAppHost* host) {
    return static_cast<const Host*>(host)->port;
}

