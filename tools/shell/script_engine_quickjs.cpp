// The page host's engine on QuickJS (script_engine.h), with the bindings that lib/html/quickjs runs pages with. The
// engine keeps itself in its runtime's data, where the shell's functions find it.

#include "tools/shell/script_engine_quickjs.h"

#include "pr/charset_quickjs.h"
#include "pr/count_of.h"
#include "pr/html_quickjs.h"
#include "pr/mathml_quickjs.h"
#include "pr/quickjs_binding.h"
#include "pr/svg_quickjs.h"
#include "pr/text_buffer.h"
#include "pr/url_quickjs.h"
#include "pr/wasm_quickjs.h"
#include "pr/xhr_quickjs.h"

#include "tools/harness/harness.h"

#include "quickjs.h"

#include <deque>
#include <map>
#include <string>

using namespace harness;
using namespace pr;

namespace page_host {

namespace {

constexpr char kEngineKey = 0;

class QuickJsEngine final : public ScriptEngine {
public:
    explicit QuickJsEngine(ScriptShell* shell);
    ~QuickJsEngine() override;

    PrHtmlHost host(const PrHtmlHost& host, bool scripting) override;
    bool checkpoint() override;
    bool run(ScriptRealm PR_NULLABLE realm, PrStringView source, PrStringView name) override;
    void resolveInput(Page* page) override;
    void dropInput(Page* page) override;
    void collectAlways() override {}

    ScriptShell* shell;
    PrJsHtmlEngine* engine = nullptr;

    // The resolve functions of each page's pending sendInputs, oldest first.
    std::map<Page*, std::deque<JSValue>> inputs;
};

QuickJsEngine* engineOf(JSContext* ctx) {
    return static_cast<QuickJsEngine*>(const_cast<void*>(jsRuntimeData(JS_GetRuntime(ctx), &kEngineKey)));
}

// print(...): writes its arguments to stdout, on one line, apart by spaces.
JSValue print(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    for (int i = 0; i < argc; ++i) {
        const char* text = JS_ToCString(ctx, argv[i]);
        if (text == nullptr)
            return JS_EXCEPTION;
        fputs(i != 0 ? " " : "", stdout);
        fputs(text, stdout);
        JS_FreeCString(ctx, text);
    }
    fputc('\n', stdout);
    fflush(stdout);
    return JS_UNDEFINED;
}

// The console's printer. Writes each message on a line of stderr, indented by its group's depth.
void printConsole(JSContext*, PrJsHtmlConsoleLevel, uint32_t depth, PrStringView text) {
    for (uint32_t i = 0; i < depth; ++i)
        fputs("  ", stderr);
    fwrite(text.data, 1, text.size, stderr);
    fputc('\n', stderr);
}

constexpr PrJsHtmlConsolePrinter kConsolePrinter = {printConsole};

// readFile(path): returns the text of the file, or null if it cannot be read.
JSValue readFile(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_NULL;
    const char* path = JS_ToCString(ctx, argv[0]);
    if (path == nullptr)
        return JS_EXCEPTION;
    PrTextBuffer text = {};
    bool read = harnessReadFile(&text, path);
    JS_FreeCString(ctx, path);
    JSValue value = read ? jsNewStringView(ctx, prTextBufferView(&text)) : JS_NULL;
    prTextBufferReset(&text);
    return value;
}

// counters(): returns what the process has spent so far, as harnessCounters counts it: {instructions, cycles,
// performanceInstructions, performanceCycles, energy, time, cpu}. A benchmark measures with it if it is defined.
JSValue counters(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    HarnessCounters counted = harnessCounters();
    JSValue value = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, value, "instructions", JS_NewFloat64(ctx, counted.instructions));
    JS_SetPropertyStr(ctx, value, "cycles", JS_NewFloat64(ctx, counted.cycles));
    JS_SetPropertyStr(ctx, value, "performanceInstructions", JS_NewFloat64(ctx, counted.performanceInstructions));
    JS_SetPropertyStr(ctx, value, "performanceCycles", JS_NewFloat64(ctx, counted.performanceCycles));
    JS_SetPropertyStr(ctx, value, "energy", JS_NewFloat64(ctx, counted.energy));
    JS_SetPropertyStr(ctx, value, "time", JS_NewFloat64(ctx, counted.millis));
    JS_SetPropertyStr(ctx, value, "cpu", JS_NewFloat64(ctx, counted.cpu));
    return value;
}

// stopRun(): marks the page as done.
JSValue stopRun(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    if (Page* page = static_cast<Page*>(prJsHtmlEngineHostContext(ctx)))
        engineOf(ctx)->shell->stopPage(page);
    return JS_UNDEFINED;
}

// sendInput(events): passes the events to the shell as JSON, and returns a promise that it resolves once the shell has
// dispatched them.
JSValue sendInput(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    Page* page = static_cast<Page*>(prJsHtmlEngineHostContext(ctx));
    if (argc < 1 || page == nullptr)
        return JS_ThrowTypeError(ctx, "sendInput takes a list of events in a page");
    JSValue json = JS_JSONStringify(ctx, argv[0], JS_UNDEFINED, JS_UNDEFINED);
    if (JS_IsException(json))
        return json;
    const char* text = JS_IsString(json) ? JS_ToCString(ctx, json) : nullptr;
    JS_FreeValue(ctx, json);
    std::string error = "sendInput takes a list of events";
    QuickJsEngine* engine = engineOf(ctx);
    bool sent = text != nullptr && engine->shell->sendInput(page, text, &error);
    JS_FreeCString(ctx, text);
    if (!sent)
        return JS_ThrowTypeError(ctx, "%s", error.c_str());
    JSValue functions[2];
    JSValue promise = JS_NewPromiseCapability(ctx, functions);
    JS_FreeValue(ctx, functions[1]);
    engine->inputs[page].push_back(functions[0]);
    return promise;
}

// Gives a realm the shell's functions, and tells the shell.
void realmOpened(void* context, JSContext* ctx, PrHtmlPage* PR_NULLABLE htmlPage) {
    JSValue global = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, global, "print", JS_NewCFunction(ctx, JsCallScoped<print>::call, "print", 1));
    JS_SetPropertyStr(ctx, global, "readFile", JS_NewCFunction(ctx, JsCallScoped<readFile>::call, "readFile", 1));
    JS_SetPropertyStr(ctx, global, "stopRun", JS_NewCFunction(ctx, JsCallScoped<stopRun>::call, "stopRun", 0));
    JS_SetPropertyStr(ctx, global, "sendInput", JS_NewCFunction(ctx, JsCallScoped<sendInput>::call, "sendInput", 1));
    JS_SetPropertyStr(ctx, global, "counters", JS_NewCFunction(ctx, JsCallScoped<counters>::call, "counters", 0));
    JS_FreeValue(ctx, global);
    Page* page = static_cast<Page*>(prJsHtmlEngineHostContext(ctx));
    static_cast<QuickJsEngine*>(context)->shell->realmOpened(page, ctx, htmlPage);
}

// QuickJS asks every so many operations, and throws an uncatchable error out of the running script once it answers
// true.
int interrupt(JSContext*, void* opaque) {
    return static_cast<QuickJsEngine*>(opaque)->shell->pastDeadline() ? 1 : 0;
}

bool waitForModule(void* context, double delay) {
    return static_cast<QuickJsEngine*>(context)->shell->waitForModule(delay);
}

QuickJsEngine::QuickJsEngine(ScriptShell* shell) : shell(shell) {
    PrJsHtmlBind* const binds[] = {
        prJsSvgBind, prJsMathMlBind, prJsUrlBind, prJsCharsetBind, prJsXhrBind,
        prJsWasmBind,
    };
    PrJsHtmlEngineDesc desc = {
        .binds = binds,
        .bindCount = uint32_t(countOf(binds)),
        .console = &kConsolePrinter,
        .context = this,
        .realmOpened = realmOpened,
        .wait = page_host::waitForModule,
    };
    engine = prJsHtmlEngineCreate(&desc);
    JSRuntime* runtime = JS_GetRuntime(prJsHtmlEngineContext(engine));
    jsSetRuntimeData(runtime, &kEngineKey, this);
    JS_SetInterruptHandler(runtime, interrupt, this);
}

// The pages' pending input is dropped before the engine, which the pages' objects are destroyed with, before the pages.
QuickJsEngine::~QuickJsEngine() {
    JSContext* ctx = prJsHtmlEngineContext(engine);
    for (auto& [page, resolves] : inputs) {
        for (JSValue resolve : resolves)
            JS_FreeValue(ctx, resolve);
    }
    inputs.clear();
    prJsHtmlEngineDestroy(engine);
}

PrHtmlHost QuickJsEngine::host(const PrHtmlHost& host, bool scripting) {
    PrJsHtmlScripting mode = scripting ? PrJsHtmlScripting_Enabled : PrJsHtmlScripting_Disabled;
    return prJsHtmlEngineHost(engine, &host, mode);
}

bool QuickJsEngine::checkpoint() {
    return prJsHtmlEngineCheckpoint(engine);
}

bool QuickJsEngine::run(ScriptRealm PR_NULLABLE realm, PrStringView source, PrStringView name) {
    JSContext* ctx = realm != nullptr ? static_cast<JSContext*>(realm) : prJsHtmlEngineContext(engine);
    return prJsHtmlEngineRun(ctx, source, name, 1, 1);
}

void QuickJsEngine::resolveInput(Page* page) {
    std::map<Page*, std::deque<JSValue>>::iterator found = inputs.find(page);
    if (found == inputs.end() || found->second.empty())
        return;
    JSValue resolve = found->second.front();
    found->second.pop_front();
    JSContext* ctx = prJsHtmlEngineContext(engine);
    JS_FreeValue(ctx, JS_Call(ctx, resolve, JS_UNDEFINED, 0, nullptr));
    JS_FreeValue(ctx, resolve);
}

void QuickJsEngine::dropInput(Page* page) {
    std::map<Page*, std::deque<JSValue>>::iterator found = inputs.find(page);
    if (found == inputs.end())
        return;
    JSContext* ctx = prJsHtmlEngineContext(engine);
    for (JSValue resolve : found->second)
        JS_FreeValue(ctx, resolve);
    inputs.erase(found);
}

} // namespace

std::unique_ptr<ScriptEngine> scriptEngineQuickJsCreate(ScriptShell* shell) {
    return std::make_unique<QuickJsEngine>(shell);
}

} // namespace page_host
