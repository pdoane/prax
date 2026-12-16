// The test262 harness of lib/js, which tools/suite/test262/test262.py drives.
//
// The first argument is test262's harness directory, and the second the seconds that a case may run. A third,
// --gc-stress, makes each case's heap collect at every safepoint (prJsHeapSetCollectAlways). A case's input is a test's
// source. Its fields are the mode, `sloppy`, `strict`, `raw` or `module`, the harness files that the test includes,
// joined by commas, or `-` for none, the error that a negative test expects, or `-` if it expects none, whether it is
// `async`, its path, and whether its agent may block in Atomics.wait, `block` or `noblock`. Each case runs in a heap of
// its own: the includes, then the test, as scripts of one realm, or the test as a module, with test262's host-defined
// functions (INTERPRETING.md). A module's imports, and import(), load the files that their specifiers name relative to
// the module or the script that imports them, as JSON modules for the type "json". A raw test runs without assert.js
// and sta.js. The response is whether the case did what it expects, and if not, what happened instead: {"ok": <bool>,
// "detail": <text>}.
//
// test262 - https://github.com/tc39/test262/blob/main/INTERPRETING.md

#include "pr/app.h"
#include "pr/app_select.h"
#include "pr/assert.h"
#include "pr/float.h"
#include "pr/intl_js.h"
#include "pr/js.h"
#include "pr/js_module.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/thread.h"
#include "pr/time.h"
#include "pr/time_zone.h"
#include "pr/time_zones.h"

#include "tools/harness/harness.h"
#include "tools/harness/harness_clock.h"

using namespace harness;
using namespace pr;

namespace {

// A harness file, read once.
struct Include {
    PrRawString name;
    PrTextBuffer source;
};

// The harness files of test262's harness directory that the cases have read.
struct Includes {
    const char* directory;
    RawArray<Include> files;
};

// Returns the source of a harness file, or null if it cannot be read.
const PrTextBuffer* PR_NULLABLE includeRead(Includes* includes, PrStringView name) {
    for (uint32_t i = 0; i < includes->files.count; ++i) {
        if (prRawStringView(&includes->files.data[i].name) == name)
            return &includes->files.data[i].source;
    }
    // The path, NUL terminated for the file system.
    PrTextBuffer path = {};
    prTextBufferAppend(&path, includes->directory);
    prTextBufferAppendChar(&path, '/');
    prTextBufferAppend(&path, name);
    prTextBufferAppendChar(&path, '\0');
    Include include = {.name = prRawStringCopy(name)};
    bool read = harnessReadFile(&include.source, prTextBufferView(&path).data);
    prTextBufferReset(&path);
    if (!read) {
        prRawStringReset(&include.name);
        prTextBufferReset(&include.source);
        return nullptr;
    }
    includes->files.push(include);
    return &includes->files.last().source;
}

void includesReset(Includes* includes) {
    for (uint32_t i = 0; i < includes->files.count; ++i) {
        prRawStringReset(&includes->files.data[i].name);
        prTextBufferReset(&includes->files.data[i].source);
    }
    includes->files.reset();
}

// A module that a case loaded, by its path. The kinds of module that an import's type attribute names: JavaScript
// without one, and JSON for "json" (html/#creating-a-json-module-script). Any other type is not supported.
enum {
    ModuleKind_JavaScript,
    ModuleKind_Json,
    ModuleKind_Unsupported,
};
typedef uint8_t ModuleKind;

ModuleKind moduleKindOf(PrStringView type) {
    if (type.data == nullptr)
        return ModuleKind_JavaScript;
    return type == "json" ? ModuleKind_Json : ModuleKind_Unsupported;
}

struct Module {
    PrRawString path;
    ModuleKind kind;
    uint32_t number;
};

// An import() that waits until the jobs that are queued have run.
struct PendingImport {
    uint32_t request;
    PrRawString path;
    ModuleKind kind;
};

// A timeout that the heap asked for (PrJsTimeoutFn): its id, and when it passes on the monotonic clock.
struct Timeout {
    uint64_t id;
    PrClockTime due;
};

// What a case's host functions share: its deadline, what print wrote of an async test's completion, its modules, and
// the timeouts that wait to pass.
struct Host {
    PrClockTime deadline;
    bool timedOut;
    PrRawString completion;     // the last line that print wrote that begins with Test262:
    PrStringView testPath;
    RawArray<Module> modules;
    RawArray<PendingImport> imports;
    RawArray<Timeout> timeouts;
};

void hostReset(Host* host) {
    prRawStringReset(&host->completion);
    for (uint32_t i = 0; i < host->modules.count; ++i)
        prRawStringReset(&host->modules.data[i].path);
    host->modules.reset();
    for (uint32_t i = 0; i < host->imports.count; ++i)
        prRawStringReset(&host->imports.data[i].path);
    host->imports.reset();
    host->timeouts.reset();
}

void scheduleTimeout(void* PR_NULLABLE context, PrJsRealm*, uint64_t timeout, double milliseconds) {
    Host* host = static_cast<Host*>(context);
    host->timeouts.push({.id = timeout, .due = prClockNow(systemClock()) + milliseconds});
}

// The path of a module, or the test's for a script.
PrStringView referrerPath(const Host* host, uint32_t referrer) {
    for (uint32_t i = 0; i < host->modules.count; ++i) {
        if (host->modules.data[i].number == referrer)
            return prRawStringView(&host->modules.data[i].path);
    }
    return host->testPath;
}

// The path that a relative specifier names from `referrer`'s directory, with its . and .. segments resolved.
PrRawString resolvePath(PrStringView referrer, PrStringView specifier) {
    size_t slash = referrer.size;
    while (slash > 0 && referrer.data[slash - 1] != '/')
        --slash;
    PrRawString joined = prRawStringCopy(prStringSlice(referrer, 0, slash));
    prRawStringAppend(&joined, specifier);
    PrStringView text = prRawStringView(&joined);
    RawArray<PrStringView> segments{};
    for (PrStringView rest = text; rest.size > 0;) {
        size_t at = prStringFindByte(rest, '/');
        PrStringView segment = prStringSlice(rest, 0, at);
        rest = at >= rest.size ? PrStringView{} : prStringFrom(rest, at + 1);
        if (segment == "." || segment.size == 0)
            continue;
        if (segment == ".." && segments.count > 0)
            segments.pop();
        else
            segments.push(segment);
    }
    PrRawString path = prRawStringCopy("");
    for (uint32_t i = 0; i < segments.count; ++i) {
        prRawStringAppend(&path, "/");
        prRawStringAppend(&path, segments.data[i]);
    }
    segments.reset();
    prRawStringReset(&joined);
    return path;
}

// The module of a kind at a path, which the case loads once: a JSON module's one export is the value of its text.
// Returns kPrJsNoModule after throwing.
uint32_t loadModule(Host* host, PrJsRealm* realm, PrStringView path, ModuleKind kind) {
    if (kind == ModuleKind_Unsupported) {
        prJsThrowError(realm, PrJsErrorKind_TypeError, "the module's type is not supported");
        return kPrJsNoModule;
    }
    for (uint32_t i = 0; i < host->modules.count; ++i) {
        if (prRawStringView(&host->modules.data[i].path) == path && host->modules.data[i].kind == kind)
            return host->modules.data[i].number;
    }
    PrTextBuffer source = {};
    // The path, NUL terminated for the file system.
    PrTextBuffer terminated = {};
    prTextBufferAppend(&terminated, path);
    prTextBufferAppendChar(&terminated, '\0');
    bool read = harnessReadFile(&source, prTextBufferView(&terminated).data);
    prTextBufferReset(&terminated);
    if (!read) {
        prTextBufferReset(&source);
        prJsThrowError(realm, PrJsErrorKind_TypeError, "the module cannot be read");
        return kPrJsNoModule;
    }
    uint32_t number = kPrJsNoModule;
    if (kind == ModuleKind_Json) {
        PrJsValue value = prJsUndefined();
        if (prJsJsonParse(realm, prTextBufferView(&source), &value))
            number = prJsModuleCreateDefault(realm, path, value);
    } else {
        number = prJsModuleParse(realm, prTextBufferView(&source), path, 1);
    }
    prTextBufferReset(&source);
    if (number != kPrJsNoModule)
        host->modules.push({.path = prRawStringCopy(path), .kind = kind, .number = number});
    return number;
}

uint32_t resolveModule(void* context, PrJsRealm* realm, uint32_t referrer, PrStringView specifier, PrStringView type) {
    Host* host = static_cast<Host*>(context);
    PrRawString path = resolvePath(referrerPath(host, referrer), specifier);
    uint32_t number = loadModule(host, realm, prRawStringView(&path), moduleKindOf(type));
    prRawStringReset(&path);
    return number;
}

void importModule(void* context, PrJsRealm* realm, uint32_t referrer, PrStringView referrerName, PrStringView specifier,
        PrStringView type, uint32_t request) {
    (void)realm;
    (void)referrer;
    Host* host = static_cast<Host*>(context);
    host->imports.push({.request = request, .path = resolvePath(referrerName, specifier), .kind = moduleKindOf(type)});
}

// Loads the modules that import() asked for, and finishes each request.
void finishImports(Host* host, PrJsRealm* realm) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    while (host->imports.count != 0) {
        PendingImport pending = host->imports.data[0];
        host->imports.erase(0);
        uint32_t number = loadModule(host, realm, prRawStringView(&pending.path), pending.kind);
        PrJsValue error = number == kPrJsNoModule ? prJsExceptionTake(heap) : prJsUndefined();
        bool finished = prJsImportFinish(realm, pending.request, number, error);
        PR_ASSERT(finished);  // the harness terminates no script
        (void)finished;
        prRawStringReset(&pending.path);
    }
}

// Runs the jobs that are queued, the imports that wait for them, and the timeouts that wait to pass, the earliest first
// once nothing else is left, until none remain. Returns false if a job threw.
bool runJobs(Host* host, PrJsRealm* realm) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    for (;;) {
        while (prJsHeapRunJob(heap, nullptr)) {
            if (prJsExceptionPending(heap))
                return false;
        }
        if (host->imports.count != 0) {
            finishImports(host, realm);
            if (prJsExceptionPending(heap))
                return false;
            continue;
        }
        if (host->timeouts.count == 0)
            return true;
        uint32_t earliest = 0;
        for (uint32_t i = 1; i < host->timeouts.count; ++i) {
            if (host->timeouts.data[i].due < host->timeouts.data[earliest].due)
                earliest = i;
        }
        Timeout timeout = host->timeouts.data[earliest];
        host->timeouts.erase(earliest);
        double wait = timeout.due - prClockNow(systemClock());
        if (wait > 0)
            prThreadSleep(wait);
        prJsHeapRunTimeout(heap, timeout.id);
    }
}

bool pastDeadline(void* context) {
    Host* host = static_cast<Host*>(context);
    host->timedOut = prClockNow(systemClock()) >= host->deadline;
    return host->timedOut;
}

// The text of a value as String(value) gives it, or `fallback` if converting it throws.
PrRawString textOf(PrJsRealm* realm, PrJsValue value, PrStringView fallback) {
    PrStringView text = {};
    if (prJsValueToString(realm, value, &text))
        return prRawStringCopy(text);
    prJsExceptionTake(prJsRealmHeap(realm));
    return prRawStringCopy(fallback);
}

bool print(void* context, PrJsCall* call) {
    Host* host = static_cast<Host*>(context);
    PrRawString text = textOf(prJsCallRealm(call), prJsCallArg(call, 0), "<unprintable>");
    if (prStringStartsWith(prRawStringView(&text), "Test262:"))
        prRawStringReplace(&host->completion, prRawStringView(&text));
    prRawStringReset(&text);
    return true;
}

bool define262(PrJsRealm* realm, Host* host, PrJsValue* out);

// $262.clearKeptObjects(): ClearKeptObjects, as a job's end does.
bool clearKeptObjects(void* context, PrJsCall* call) {
    (void)call;
    prJsHeapClearKeptObjects(static_cast<PrJsHeap*>(context));
    return true;
}

// $262.createRealm(): a new realm with its own $262.
bool createRealm(void* context, PrJsCall* call) {
    PrJsRealm* realm = prJsRealmCreate(prJsRealmHeap(prJsCallRealm(call)), nullptr);
    PrJsValue host = prJsUndefined();
    if (!define262(realm, static_cast<Host*>(context), &host))
        return false;
    return prJsCallReturn(call, host);
}

// $262.evalScript(source): runs source as a script of the $262's realm.
bool evalScript(void* context, PrJsCall* call) {
    PrJsRealm* realm = static_cast<PrJsRealm*>(context);
    PrStringView source = {};
    if (!prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &source))
        return false;
    PrJsValue value = prJsUndefined();
    bool ok = prJsEvaluate(realm, source, "evalScript", 1, &value);
    if (ok)
        prJsCallReturn(call, value);
    return ok;
}

// $262.detachArrayBuffer(buffer): DetachArrayBuffer.
bool detachArrayBuffer(void* context, PrJsCall* call) {
    (void)context;
    if (!prJsArrayBufferDetach(prJsCallArg(call, 0), nullptr))
        return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "the value is not an ArrayBuffer");
    return true;
}

bool collect(void* context, PrJsCall* call) {
    (void)call;
    prJsHeapCollect(static_cast<PrJsHeap*>(context));
    return true;
}

// $262.IsHTMLDDA: an object with [[IsHTMLDDA]], which returns null when it is called with no argument or "".
bool htmlDda(void* context, PrJsCall* call) {
    (void)context;
    return prJsCallReturn(call, prJsNull());
}

// Adds a host function to an object.
bool method(PrJsRealm* realm, PrJsValue object, PrStringView name, uint32_t length, PrJsNativeFn fn, void* PR_NULLABLE context) {
    PrJsObject* function = prJsObjectCreateFunction(realm, name, length, fn, context);
    return prJsValueSetProperty(realm, object, name, prJsObjectValue(function), true);
}

bool defineHtmlDda(PrJsRealm* realm, PrJsValue host) {
    PrJsObject* function = prJsObjectCreateFunction(realm, "IsHTMLDDA", 0, htmlDda, nullptr);
    prJsObjectSetHtmlDda(function);
    return prJsValueSetProperty(realm, host, "IsHTMLDDA", prJsObjectValue(function), true);
}

// Defines Intl, print and $262 on the realm's global object, and writes the $262.
bool define262(PrJsRealm* realm, Host* host262, PrJsValue* out) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    prIntlJsBind(realm);
    PrJsValue global = prJsObjectValue(prJsRealmGlobal(realm));
    PrJsValue host = prJsUndefined();
    if (!prJsEvaluate(realm, "({})", "$262", 1, &host))
        return false;
    bool ok = method(realm, global, "print", 1, print, host262) &&
        method(realm, host, "createRealm", 0, createRealm, host262) &&
        method(realm, host, "evalScript", 1, evalScript, realm) && method(realm, host, "gc", 0, collect, heap) &&
        method(realm, host, "clearKeptObjects", 0, clearKeptObjects, heap) &&
        method(realm, host, "detachArrayBuffer", 1, detachArrayBuffer, nullptr) && defineHtmlDda(realm, host) &&
        prJsValueSetProperty(realm, host, "global", global, true) && prJsValueSetProperty(realm, global, "$262", host, true);
    *out = host;
    return ok;
}

// The name of a thrown value's constructor, or a placeholder for a value that has none.
PrRawString thrownName(PrJsRealm* realm, PrJsValue exception) {
    if (prJsValueObject(exception) == nullptr)
        return prRawStringCopy("<primitive>");
    PrJsValue constructor = prJsUndefined();
    PrJsValue name = prJsUndefined();
    if (!prJsValueProperty(realm, exception, "constructor", &constructor) ||
            !prJsValueProperty(realm, constructor, "name", &name)) {
        prJsExceptionTake(prJsRealmHeap(realm));
        return prRawStringCopy("<unnamed>");
    }
    return textOf(realm, name, "<unnamed>");
}

// Runs a script. Returns false, with what it threw in `thrown` and its text in `detail`, if it throws. What a module's
// evaluation settled with: its promise's reactions, by the context: a PrJsValue that a rejection writes its reason to.
bool moduleFulfilled(void* context, PrJsCall* call) {
    (void)context;
    (void)call;
    return true;
}

bool moduleRejected(void* context, PrJsCall* call) {
    *static_cast<PrJsValue*>(context) = prJsCallArg(call, 0);
    return true;
}

// Reports what a run threw: its constructor's name in `thrown`, and its text in `detail`.
void reportThrown(PrJsRealm* realm, const Host& host, PrJsValue exception, PrStringView name, PrRawString* thrown,
        PrRawString* detail) {
    if (host.timedOut) {
        prRawStringReplace(thrown, "<timeout>");
        prRawStringReplace(detail, "timed out");
        return;
    }
    PrRawString kind = thrownName(realm, exception);
    PrRawString text = textOf(realm, exception, "<unprintable>");
    prRawStringReplace(thrown, prRawStringView(&kind));
    prRawStringReplace(detail, name);
    prRawStringAppend(detail, " threw ");
    prRawStringAppend(detail, prRawStringView(&text));
    prRawStringReset(&kind);
    prRawStringReset(&text);
}

// Runs the test as a module: parses, links and evaluates it, and runs the jobs until its evaluation settles. Returns
// false, as runScript does, if it throws or its evaluation rejects.
bool runModule(PrJsRealm* realm, Host* host, PrStringView source, PrStringView path, PrRawString* thrown, PrRawString* detail) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    uint32_t number = prJsModuleParse(realm, source, path, 1);
    if (number != kPrJsNoModule)
        host->modules.push({.path = prRawStringCopy(path), .number = number});
    bool ok = number != kPrJsNoModule && prJsModuleLink(realm, number);
    PrJsValue rejection = prJsUndefined();
    bool rejected = false;
    if (ok) {
        PrJsObject* promise = prJsModuleEvaluate(realm, number);
        PR_ASSERT(promise != nullptr);  // the harness terminates no script
        PrJsObject* onFulfilled = prJsObjectCreateFunction(realm, "", 1, moduleFulfilled, nullptr);
        PrJsObject* onRejected = prJsObjectCreateFunction(realm, "", 1, moduleRejected, &rejection);
        prJsPromiseThen(realm, promise, prJsObjectValue(onFulfilled), prJsObjectValue(onRejected));
        ok = runJobs(host, realm);
        rejected = ok && !prJsValueIsUndefined(rejection);
    }
    if (ok && !rejected)
        return true;
    PrJsValue exception = rejected ? rejection : prJsExceptionTake(heap);
    reportThrown(realm, *host, exception, "test", thrown, detail);
    return false;
}

bool runScript(PrJsRealm* realm, Host* host, PrStringView source, PrStringView name, PrRawString* thrown, PrRawString* detail) {
    // The script, then the jobs that it queued, as a host's event loop runs them.
    PrJsHeap* heap = prJsRealmHeap(realm);
    bool ok = prJsEvaluate(realm, source, name, 1, nullptr) && runJobs(host, realm);
    if (ok)
        return true;
    PrJsValue exception = prJsExceptionTake(heap);
    reportThrown(realm, *host, exception, name, thrown, detail);
    return false;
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

// Runs one case in a heap whose local time zone is `zone`. Returns true if it did what it expects; otherwise `detail`
// says what it did.
bool runCase(PrTimeZone zone, Includes* includes, double seconds, bool stress, PrStringView source, PrStringView mode,
        PrStringView names, PrStringView negative, bool asynchronous, PrStringView path, bool canBlock, PrRawString* detail) {
    Host host = {.deadline = prClockNow(systemClock()) + seconds * 1000, .testPath = path};
    PrJsHeap* heap = prJsHeapCreate(systemClock());
    prJsHeapSetLocalTimeZone(heap, zone);
    prJsHeapSetCanBlock(heap, canBlock);
    prJsHeapSetCollectAlways(heap, stress);
    prJsHeapSetInterrupt(heap, pastDeadline, &host);
    prJsHeapSetTimeoutFn(heap, scheduleTimeout, &host);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);
    const PrJsModuleHost moduleHost = {.context = &host, .resolve = resolveModule, .import = importModule};
    prJsRealmSetModuleHost(realm, &moduleHost);
    PrJsValue global = prJsUndefined();
    PrRawString thrown = prRawStringNull();
    bool completed = define262(realm, &host, &global);
    if (!completed)
        prRawStringReplace(detail, "cannot define $262");

    RawArray<PrStringView> files{};
    if (mode != "raw") {
        files.push("assert.js");
        files.push("sta.js");
    }
    for (PrStringView rest = names == "-" ? PrStringView{} : names; rest.size > 0;) {
        size_t comma = prStringFindByte(rest, ',');
        files.push(prStringSlice(rest, 0, comma));
        rest = comma >= rest.size ? PrStringView{} : prStringFrom(rest, comma + 1);
    }
    bool harnessFailed = false;
    for (uint32_t i = 0; i < files.count && completed; ++i) {
        const PrTextBuffer* include = includeRead(includes, files.data[i]);
        if (include == nullptr) {
            prRawStringReplace(detail, "no harness file ");
            prRawStringAppend(detail, files.data[i]);
            completed = false;
        } else {
            completed = runScript(realm, &host, prTextBufferView(include), files.data[i], &thrown, detail);
        }
        harnessFailed = !completed;
    }
    files.reset();
    if (completed && mode == "module") {
        completed = runModule(realm, &host, source, path, &thrown, detail);
    } else if (completed) {
        PrRawString test = prRawStringCopy(mode == "strict" ? "\"use strict\";\n" : "");
        prRawStringAppend(&test, source);
        completed = runScript(realm, &host, prRawStringView(&test), path, &thrown, detail);
        prRawStringReset(&test);
    }

    // An async test completes when it prints so, after its jobs have run.
    if (completed && asynchronous && prRawStringView(&host.completion) != "Test262:AsyncTestComplete") {
        completed = false;
        if (prRawStringIsNull(&host.completion))
            prRawStringReplace(detail, "never printed its completion");
        else
            prRawStringReplace(detail, prRawStringView(&host.completion));
    }
    hostReset(&host);
    bool ok = false;
    if (negative == "-" || harnessFailed) {
        ok = completed;
    } else if (completed) {
        prRawStringReplace(detail, "completed, where it should throw ");
        prRawStringAppend(detail, negative);
    } else {
        ok = prRawStringView(&thrown) == negative;
    }
    prRawStringReset(&thrown);
    prJsScopeEnd(heap, scope);
    prJsHeapDestroy(heap);
    return ok;
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    if (argc != 3 && !(argc == 4 && PrStringView(argv[3]) == "--gc-stress"))
        return 1;
    bool stress = argc == 4;
    Includes includes = {.directory = argv[1]};
    PrStringView limit(argv[2]);
    double seconds = prF64Parse(limit.data, limit.size);
    if (!(seconds > 0))
        return 1;
    PrTimeZone zone = systemTimeZone();
    HarnessCase test = {};
    PrTextBuffer out = {};
    PrRawString detail = prRawStringNull();
    while (harnessReadCase(&test)) {
        if (test.fieldCount != 6)
            return 1;
        prRawStringReplace(&detail, "");
        bool ok = runCase(zone, &includes, seconds, stress, prTextBufferView(&test.input), test.fields[0],
            test.fields[1], test.fields[2], test.fields[3] == "async", test.fields[4], test.fields[5] == "block", &detail);
        prTextBufferClear(&out);
        prTextBufferAppend(&out, ok ? "{\"ok\": true" : "{\"ok\": false, \"detail\": ");
        if (!ok)
            harnessWriteString(&out, prRawStringView(&detail));
        prTextBufferAppendChar(&out, '}');
        harnessWriteLine(prTextBufferView(&out));
    }
    prRawStringReset(&detail);
    includesReset(&includes);
    harnessCaseReset(&test);
    prTextBufferReset(&out);
    return 0;
}
