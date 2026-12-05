// The page host's engine on lib/js (script_engine.h), with the bindings that lib/html/js runs pages with. Each realm's
// functions have a Binding of their realm as their context.

#include "tools/shell/script_engine_js.h"

#include "pr/count_of.h"
#include "pr/html_js.h"
#include "pr/raw_string.h"
#include "pr/text_buffer.h"

#include "tools/harness/harness.h"

#include <deque>
#include <map>
#include <string>
#include <vector>

using namespace harness;
using namespace pr;

namespace page_host {

namespace {

class JsEngine;

// What a realm's functions are called with: the engine, and the page whose window the realm has, if any.
struct Binding {
    JsEngine* engine;
    Page* PR_NULLABLE page;
};

class JsEngine final : public ScriptEngine {
public:
    explicit JsEngine(ScriptShell* shell);
    ~JsEngine() override;

    PrHtmlHost host(const PrHtmlHost& host, bool scripting) override;
    bool checkpoint() override;
    bool run(ScriptRealm PR_NULLABLE realm, PrStringView source, PrStringView name) override;
    void resolveInput(Page* page) override;
    void dropInput(Page* page) override;
    void collectAlways() override;

    ScriptShell* shell;
    PrHtmlJsEngine* engine = nullptr;
    std::vector<std::unique_ptr<Binding>> bindings;
    std::map<Page*, std::deque<PrJsRoot*>> inputs;  // the promises of each page's pending sendInputs, oldest first
};

Binding* bindingOf(void* PR_NULLABLE context) {
    return static_cast<Binding*>(context);
}

// Reads argument `index` as text, as prJsValueToString does.
bool argText(PrJsCall* call, uint32_t index, PrStringView* out) {
    return prJsValueToString(prJsCallRealm(call), prJsCallArg(call, index), out);
}

// print(...): writes its arguments to stdout, on one line, apart by spaces.
bool print(void* PR_NULLABLE, PrJsCall* call) {
    for (uint32_t i = 0; i < prJsCallArgCount(call); ++i) {
        PrStringView text = {};
        if (!argText(call, i, &text))
            return false;
        PrStringView view = text;
        fputs(i != 0 ? " " : "", stdout);
        fwrite(view.data, 1, view.size, stdout);
    }
    fputc('\n', stdout);
    fflush(stdout);
    return true;
}

// readFile(path): returns the text of the file, or null if it cannot be read.
bool readFile(void* PR_NULLABLE, PrJsCall* call) {
    PrStringView path = {};
    if (prJsCallArgCount(call) < 1) {
        return prJsCallReturn(call, prJsNull());
    }
    if (!argText(call, 0, &path))
        return false;
    PrTextBuffer text = {};
    std::string file(path.data, path.size);
    PrJsHeap* heap = prJsRealmHeap(prJsCallRealm(call));
    bool read = harnessReadFile(&text, file.c_str());
    prJsCallReturn(call, read ? prJsString(heap, prTextBufferView(&text)) : prJsNull());
    prTextBufferReset(&text);
    return true;
}

// counters(): returns what the process has spent so far, as harnessCounters counts it: {instructions, cycles,
// performanceInstructions, performanceCycles, energy, time, cpu}. It also returns the number of collections of the
// realm's heap, the full ones among them, and their total time in milliseconds, as `collections`, `fullCollections` and
// `collectionTime`.
bool counters(void* PR_NULLABLE, PrJsCall* call) {
    HarnessCounters counted = harnessCounters();
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrJsObject* value = prJsObjectCreateInheriting(heap, prJsRealmObjectPrototype(realm));
    struct Field {
        PrStringView name;
        double value;
    };
    const Field fields[] = {
        {"instructions", counted.instructions}, {"cycles", counted.cycles},
        {"performanceInstructions", counted.performanceInstructions},
        {"performanceCycles", counted.performanceCycles}, {"energy", counted.energy}, {"time", counted.millis},
        {"cpu", counted.cpu},
        {"collections", double(prJsHeapStats(heap).collections)},
        {"fullCollections", double(prJsHeapStats(heap).fullCollections)},
        {"collectionTime", double(prJsHeapStats(heap).collectionNanoseconds) / 1e6},
    };
    for (const Field& field : fields) {
        prJsObjectDefine(heap, value, field.name, prJsNumber(field.value),
            PrJsAttribute_Writable | PrJsAttribute_Enumerable | PrJsAttribute_Configurable);
    }
    return prJsCallReturn(call, prJsObjectValue(value));
}

// stopRun(): marks the page as done.
bool stopRun(void* PR_NULLABLE context, PrJsCall*) {
    Binding* binding = bindingOf(context);
    if (binding->page != nullptr)
        binding->engine->shell->stopPage(binding->page);
    return true;
}

// sendInput(events): passes the events to the shell as JSON, and returns a promise that it resolves once the shell has
// dispatched them.
bool sendInput(void* PR_NULLABLE context, PrJsCall* call) {
    Binding* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    if (prJsCallArgCount(call) < 1 || binding->page == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "sendInput takes a list of events in a page");
    PrJsValue json = prJsUndefined();
    PrJsValue stringify = prJsUndefined();
    PrJsValue text = prJsUndefined();
    PrJsValue events = prJsCallArg(call, 0);
    if (!prJsValueProperty(realm, prJsObjectValue(prJsRealmGlobal(realm)), "JSON", &json) ||
            !prJsValueProperty(realm, json, "stringify", &stringify) || !prJsCall(realm, stringify, json, &events, 1, &text))
        return false;
    std::string error = "sendInput takes a list of events";
    bool sent = false;
    if (prJsValueIsString(text)) {
        sent = binding->engine->shell->sendInput(binding->page, prJsStringView(text), &error);
    }
    if (!sent)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, {error.data(), error.size()});
    PrJsObject* promise = prJsObjectCreatePromise(realm);
    binding->engine->inputs[binding->page].push_back(prJsRootCreate(prJsRealmHeap(realm), prJsObjectValue(promise)));
    return prJsCallReturn(call, prJsObjectValue(promise));
}

// The shell's functions, which every realm's global object has, as its own builtins are. print takes the place of
// Window's print() (html/#dom-print), and has an operation's attributes, as that does.
constexpr PrJsMember kShellFunctions[] = {
    {.kind = PrJsMemberKind_Method, .attributes = PrJsAttribute_All, .name = "print", .function = print, .length = 1},
    {
        .kind = PrJsMemberKind_Method,
        .attributes = PrJsAttribute_Hidden,
        .name = "readFile",
        .function = readFile,
        .length = 1,
    },
    {.kind = PrJsMemberKind_Method, .attributes = PrJsAttribute_Hidden, .name = "counters", .function = counters},
    {.kind = PrJsMemberKind_Method, .attributes = PrJsAttribute_Hidden, .name = "stopRun", .function = stopRun},
    {
        .kind = PrJsMemberKind_Method,
        .attributes = PrJsAttribute_Hidden,
        .name = "sendInput",
        .function = sendInput,
        .length = 1,
    },
};

bool waitForModule(void* PR_NULLABLE context, double delay) {
    return static_cast<JsEngine*>(context)->shell->waitForModule(delay);
}

// Gives a realm the shell's functions, and tells the shell.
void realmOpened(void* PR_NULLABLE context, PrJsRealm* realm, PrHtmlPage* PR_NULLABLE htmlPage,
        void* PR_NULLABLE hostContext) {
    JsEngine* engine = static_cast<JsEngine*>(context);
    Page* page = static_cast<Page*>(hostContext);
    engine->bindings.push_back(std::make_unique<Binding>(Binding{.engine = engine, .page = page}));
    Binding* binding = engine->bindings.back().get();
    PrJsHeap* heap = prJsRealmHeap(realm);
    uint32_t scope = prJsScopeBegin(heap);
    prJsObjectDefineMembers(realm, prJsRealmGlobal(realm), kShellFunctions, uint32_t(countOf(kShellFunctions)), binding);
    prJsScopeEnd(heap, scope);
    engine->shell->realmOpened(page, realm, htmlPage);
}

// Writes an exception that no script caught to stderr.
void report(void* PR_NULLABLE, PrJsRealm*, PrStringView text) {
    fwrite(text.data, 1, text.size, stderr);
    fputc('\n', stderr);
}

// The console's printer. Writes each message on a line of stderr, indented by its group's depth.
void printConsole(void* PR_NULLABLE, PrJsRealm*, PrHtmlJsConsoleLevel, uint32_t depth, PrStringView text) {
    for (uint32_t i = 0; i < depth; ++i)
        fputs("  ", stderr);
    fwrite(text.data, 1, text.size, stderr);
    fputc('\n', stderr);
}

bool interrupt(void* PR_NULLABLE context) {
    return static_cast<JsEngine*>(context)->shell->pastDeadline();
}

JsEngine::JsEngine(ScriptShell* shell) : shell(shell) {
    PrHtmlJsEngineDesc desc = {
        .context = this,
        .realmOpened = realmOpened,
        .report = report,
        .console = printConsole,
        .wait = waitForModule,
    };
    engine = prHtmlJsEngineCreate(&desc);
    prJsHeapSetInterrupt(prHtmlJsEngineHeap(engine), interrupt, this);
}

JsEngine::~JsEngine() {
    for (auto& [page, promises] : inputs) {
        for (PrJsRoot* promise : promises)
            prJsRootDestroy(promise);
    }
    inputs.clear();
    prHtmlJsEngineDestroy(engine);
}

PrHtmlHost JsEngine::host(const PrHtmlHost& host, bool scripting) {
    return prHtmlJsEngineHost(engine, &host, scripting);
}

bool JsEngine::checkpoint() {
    return prHtmlJsEngineCheckpoint(engine);
}

bool JsEngine::run(ScriptRealm PR_NULLABLE realm, PrStringView source, PrStringView name) {
    PrJsRealm* target = realm != nullptr ? static_cast<PrJsRealm*>(realm) : prHtmlJsEngineRealm(engine);
    return prHtmlJsEngineRun(engine, target, source, name);
}

void JsEngine::resolveInput(Page* page) {
    std::map<Page*, std::deque<PrJsRoot*>>::iterator found = inputs.find(page);
    if (found == inputs.end() || found->second.empty())
        return;
    PrJsRoot* root = found->second.front();
    found->second.pop_front();
    PrJsHeap* heap = prHtmlJsEngineHeap(engine);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsObject* promise = prJsValueObject(prJsRootValue(root));
    prJsRootDestroy(root);
    prJsPromiseResolve(prHtmlJsEngineRealm(engine), promise, prJsUndefined());
    prJsScopeEnd(heap, scope);
}

void JsEngine::dropInput(Page* page) {
    std::map<Page*, std::deque<PrJsRoot*>>::iterator found = inputs.find(page);
    if (found == inputs.end())
        return;
    for (PrJsRoot* root : found->second)
        prJsRootDestroy(root);
    inputs.erase(found);
}

void JsEngine::collectAlways() {
    prJsHeapSetCollectAlways(prHtmlJsEngineHeap(engine), true);
}

} // namespace

std::unique_ptr<ScriptEngine> scriptEngineJsCreate(ScriptShell* shell) {
    return std::make_unique<JsEngine>(shell);
}

} // namespace page_host
