// The page host's engine (script_engine.h). Each realm's functions have a ScriptBinding of their realm as their
// context.

#include "tools/shell/script_engine.h"

#include "pr/app.h"
#include "pr/app_select.h"
#include "pr/count_of.h"
#include "pr/dom.h"
#include "pr/dom_js.h"
#include "pr/html_semantics.h"
#include "pr/raw_string.h"
#include "pr/semantic.h"
#include "pr/text_buffer.h"
#include "pr/time_zone.h"
#include "pr/time_zones.h"

#include "tools/harness/harness.h"

using namespace harness;
using namespace pr;

namespace page_host {

struct ScriptBinding {
    ScriptEngine* engine;
    Page* PR_NULLABLE page;
};

namespace {

ScriptBinding* bindingOf(void* PR_NULLABLE context) {
    return static_cast<ScriptBinding*>(context);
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
    ScriptBinding* binding = bindingOf(context);
    if (binding->page != nullptr)
        binding->engine->shell->stopPage(binding->page);
    return true;
}

// sendInput(events): passes the events to the shell as JSON, and returns a promise that it resolves once the shell has
// dispatched them.
bool sendInput(void* PR_NULLABLE context, PrJsCall* call) {
    ScriptBinding* binding = bindingOf(context);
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

// Returns the element that a call's first argument wraps, or null after throwing a TypeError for any other value.
PrDomElement* PR_NULLABLE elementArgument(PrJsCall* call, PrStringView function) {
    PrJsValue value = prJsCallArgCount(call) < 1 ? prJsUndefined() : prJsCallArg(call, 0);
    PrDomNode* node = prDomJsNodeFromValue(value);
    PrDomElement* element = node != nullptr ? prDomElementQuery(prDomNodeAsEventTarget(node)) : nullptr;
    if (element == nullptr) {
        std::string message = std::string(function.data, function.size) + " takes an element";
        prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, {message.data(), message.size()});
    }
    return element;
}

// accessibleRole(element): the role of the element in its document's semantic tree, as WAI-ARIA names it, or none for a
// presentational element (prHtmlSemanticsRole), which testdriver's get_computed_role answers with.
bool accessibleRole(void* PR_NULLABLE, PrJsCall* call) {
    PrDomElement* element = elementArgument(call, "accessibleRole");
    if (element == nullptr)
        return false;
    PrSemanticRole role = PrSemanticRole_Generic;
    PrStringView name = prHtmlSemanticsRole(element, &role) ? prSemanticRoleName(role) : PrStringView{"none"};
    return prJsCallReturn(call, prJsString(prJsRealmHeap(prJsCallRealm(call)), name));
}

// accessibleName(element): the element's accessible name (prHtmlSemanticsName), which testdriver's get_computed_label
// answers with.
bool accessibleName(void* PR_NULLABLE, PrJsCall* call) {
    PrDomElement* element = elementArgument(call, "accessibleName");
    if (element == nullptr)
        return false;
    PrRawString name = prHtmlSemanticsName(element);
    bool returned = prJsCallReturn(call, prJsString(prJsRealmHeap(prJsCallRealm(call)), prRawStringView(&name)));
    prRawStringReset(&name);
    return returned;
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
    {
        .kind = PrJsMemberKind_Method,
        .attributes = PrJsAttribute_Hidden,
        .name = "accessibleRole",
        .function = accessibleRole,
        .length = 1,
    },
    {
        .kind = PrJsMemberKind_Method,
        .attributes = PrJsAttribute_Hidden,
        .name = "accessibleName",
        .function = accessibleName,
        .length = 1,
    },
};

bool waitForModule(void* PR_NULLABLE context, double delay) {
    return static_cast<ScriptEngine*>(context)->shell->waitForModule(delay);
}

// Gives a realm the shell's functions, and tells the shell.
void realmOpened(void* PR_NULLABLE context, PrJsRealm* realm, PrHtmlPage* PR_NULLABLE htmlPage,
        void* PR_NULLABLE hostContext) {
    ScriptEngine* engine = static_cast<ScriptEngine*>(context);
    Page* page = static_cast<Page*>(hostContext);
    engine->bindings.push_back(std::make_unique<ScriptBinding>(ScriptBinding{.engine = engine, .page = page}));
    ScriptBinding* binding = engine->bindings.back().get();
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

// The system's time zone, which a headless application asks the platform for: the zone that the platform names, or UTC
// where it names none of the database's, or the build has no platform application.
PrTimeZone systemTimeZone() {
    PrAppOptions options{.headless = true};
    PrApp* app = prAppCreate(PrAppBackend_Default, &options);
    if (app == nullptr)
        return PrTimeZone_UTC;
    PrTextBuffer name = {};
    prAppTimeZone(app, &name);
    prAppDestroy(app);
    PrTimeZone zone = prTimeZoneFromName(prTextBufferView(&name), nullptr);
    prTextBufferReset(&name);
    return zone != kPrTimeZoneMissing ? zone : PrTimeZone(PrTimeZone_UTC);
}

bool interrupt(void* PR_NULLABLE context) {
    return static_cast<ScriptEngine*>(context)->shell->pastDeadline();
}

} // namespace

ScriptEngine::ScriptEngine(ScriptShell* shell, const PrClock* clock) : shell(shell) {
    PrHtmlJsEngineDesc desc = {
        .context = this,
        .clock = clock,
        .realmOpened = realmOpened,
        .report = report,
        .console = printConsole,
        .wait = waitForModule,
    };
    engine = prHtmlJsEngineCreate(&desc);
    prHtmlJsEngineSetTimeZone(engine, systemTimeZone());
    prJsHeapSetInterrupt(prHtmlJsEngineHeap(engine), interrupt, this);
}

ScriptEngine::~ScriptEngine() {
    for (auto& [page, promises] : inputs) {
        for (PrJsRoot* promise : promises)
            prJsRootDestroy(promise);
    }
    inputs.clear();
    prHtmlJsEngineDestroy(engine);
}

PrHtmlHost ScriptEngine::host(const PrHtmlHost& host, bool scripting) {
    return prHtmlJsEngineHost(engine, &host, scripting);
}

bool ScriptEngine::checkpoint() {
    return prHtmlJsEngineCheckpoint(engine);
}

bool ScriptEngine::run(PrJsRealm* PR_NULLABLE realm, PrStringView source, PrStringView name) {
    PrJsRealm* target = realm != nullptr ? realm : prHtmlJsEngineRealm(engine);
    return prHtmlJsEngineRun(engine, target, source, name);
}

void ScriptEngine::resolveInput(Page* page) {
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

void ScriptEngine::dropInput(Page* page) {
    std::map<Page*, std::deque<PrJsRoot*>>::iterator found = inputs.find(page);
    if (found == inputs.end())
        return;
    for (PrJsRoot* root : found->second)
        prJsRootDestroy(root);
    inputs.erase(found);
}

void ScriptEngine::collectAlways() {
    prJsHeapSetCollectAlways(prHtmlJsEngineHeap(engine), true);
}

} // namespace page_host
