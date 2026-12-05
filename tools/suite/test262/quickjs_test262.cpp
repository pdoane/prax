// The test262 harness of QuickJS, which tools/suite/test262/test262.py drives with --engine quickjs, so that lib/js's
// conformance can be read against the engine that it replaces. It speaks js_test262's protocol: the first argument is
// test262's harness directory, and the second the seconds that a case may run. A case's input is a test's source, and
// its fields are the mode, the harness files that it includes, the error that a negative test expects, whether it is
// async, its path, which this harness does not read, and whether its agent may block in Atomics.wait. Each case runs in
// a runtime of its own, with test262's host-defined functions (INTERPRETING.md). The response is {"ok": <bool>,
// "detail": <text>}.
//
// test262 - https://github.com/tc39/test262/blob/main/INTERPRETING.md

#include "pr/float.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/time.h"

#include "tools/harness/harness.h"

#include "quickjs.h"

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

// What a case's host functions share, the runtime's opaque: its deadline, what print wrote of an async test's
// completion, and the realms that $262.createRealm made, which the case frees.
struct Host {
    double deadline;
    bool timedOut;
    PrRawString completion;
    RawArray<JSContext*> realms;
};

Host* hostOf(JSContext* ctx) {
    return static_cast<Host*>(JS_GetRuntimeOpaque(JS_GetRuntime(ctx)));
}

int pastDeadline(JSContext* ctx, void* opaque) {
    (void)ctx;
    Host* host = static_cast<Host*>(opaque);
    host->timedOut = prTimeMonotonicMilliseconds() >= host->deadline;
    return host->timedOut ? 1 : 0;
}

// The text of a value as String(value) gives it, or `fallback` if converting it throws.
PrRawString textOf(JSContext* ctx, JSValueConst value, PrStringView fallback) {
    size_t size = 0;
    const char* text = JS_ToCStringLen(ctx, &size, value);
    if (text == nullptr) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return prRawStringCopy(fallback);
    }
    PrRawString copy = prRawStringCopy({text, size});
    JS_FreeCString(ctx, text);
    return copy;
}

JSValue print(JSContext* ctx, JSValueConst receiver, int argc, JSValueConst* argv) {
    (void)receiver;
    if (argc == 0)
        return JS_UNDEFINED;
    PrRawString text = textOf(ctx, argv[0], "<unprintable>");
    if (prStringStartsWith(prRawStringView(&text), "Test262:"))
        prRawStringReplace(&hostOf(ctx)->completion, prRawStringView(&text));
    prRawStringReset(&text);
    return JS_UNDEFINED;
}

bool define262(JSContext* ctx, JSValue* out);

// $262.createRealm(): a new realm with its own $262.
JSValue createRealm(JSContext* ctx, JSValueConst receiver, int argc, JSValueConst* argv) {
    (void)receiver;
    (void)argc;
    (void)argv;
    JSContext* realm = JS_NewContext(JS_GetRuntime(ctx));
    hostOf(ctx)->realms.push(realm);
    JSValue host = JS_UNDEFINED;
    if (!define262(realm, &host))
        return JS_ThrowInternalError(ctx, "cannot define $262");
    return host;
}

// $262.evalScript(source): runs source as a script of the $262's realm, which is the function's own.
JSValue evalScript(JSContext* ctx, JSValueConst receiver, int argc, JSValueConst* argv) {
    (void)receiver;
    size_t size = 0;
    const char* source = JS_ToCStringLen(ctx, &size, argc > 0 ? argv[0] : JS_UNDEFINED);
    if (source == nullptr)
        return JS_EXCEPTION;
    JSValue result = JS_Eval(ctx, source, size, "evalScript", JS_EVAL_TYPE_GLOBAL);
    JS_FreeCString(ctx, source);
    return result;
}

// $262.detachArrayBuffer(buffer): DetachArrayBuffer.
JSValue detachArrayBuffer(JSContext* ctx, JSValueConst receiver, int argc, JSValueConst* argv) {
    (void)receiver;
    if (argc > 0)
        JS_DetachArrayBuffer(ctx, argv[0]);
    return JS_UNDEFINED;
}

JSValue collect(JSContext* ctx, JSValueConst receiver, int argc, JSValueConst* argv) {
    (void)receiver;
    (void)argc;
    (void)argv;
    JS_RunGC(JS_GetRuntime(ctx));
    return JS_UNDEFINED;
}

// $262.clearKeptObjects(): QuickJS keeps no objects for its WeakRefs past a job, so there is nothing to clear.
JSValue clearKeptObjects(JSContext* ctx, JSValueConst receiver, int argc, JSValueConst* argv) {
    (void)ctx;
    (void)receiver;
    (void)argc;
    (void)argv;
    return JS_UNDEFINED;
}

// Adds a host function to an object.
void method(JSContext* ctx, JSValueConst object, const char* name, int length, JSCFunction* fn) {
    JS_SetPropertyStr(ctx, object, name, JS_NewCFunction(ctx, fn, name, length));
}

// Defines print and $262 on the realm's global object, and writes the $262, which the caller owns.
bool define262(JSContext* ctx, JSValue* out) {
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue host = JS_NewObject(ctx);
    method(ctx, global, "print", 1, print);
    method(ctx, host, "createRealm", 0, createRealm);
    method(ctx, host, "evalScript", 1, evalScript);
    method(ctx, host, "gc", 0, collect);
    method(ctx, host, "clearKeptObjects", 0, clearKeptObjects);
    method(ctx, host, "detachArrayBuffer", 1, detachArrayBuffer);
    JS_SetPropertyStr(ctx, host, "global", JS_DupValue(ctx, global));
    JS_SetPropertyStr(ctx, global, "$262", JS_DupValue(ctx, host));
    JS_FreeValue(ctx, global);
    *out = host;
    return true;
}

// The name of a thrown value's constructor, or a placeholder for a value that has none.
PrRawString thrownName(JSContext* ctx, JSValueConst exception) {
    if (!JS_IsObject(exception))
        return prRawStringCopy("<primitive>");
    JSValue constructor = JS_GetPropertyStr(ctx, exception, "constructor");
    JSValue name = JS_IsException(constructor) ? JS_EXCEPTION : JS_GetPropertyStr(ctx, constructor, "name");
    PrRawString text = prRawStringNull();
    if (JS_IsException(name)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        text = prRawStringCopy("<unnamed>");
    } else {
        text = textOf(ctx, name, "<unnamed>");
    }
    JS_FreeValue(ctx, name);
    JS_FreeValue(ctx, constructor);
    return text;
}

// Runs a script and the jobs that it queues. Returns false, with what it threw in `thrown` and its text in `detail`, if
// it throws.
bool runScript(JSContext* ctx, PrStringView source, PrStringView name, int flags, PrRawString* thrown, PrRawString* detail) {
    // JS_Eval reads a source and a file name that a NUL ends.
    PrTextBuffer file = {};
    prTextBufferAppend(&file, name);
    prTextBufferAppendChar(&file, '\0');
    PrTextBuffer text = {};
    prTextBufferAppend(&text, source);
    prTextBufferAppendChar(&text, '\0');
    JSValue result = JS_Eval(ctx, prTextBufferView(&text).data, source.size, prTextBufferView(&file).data,
        JS_EVAL_TYPE_GLOBAL | flags);
    prTextBufferReset(&text);
    prTextBufferReset(&file);
    bool ok = !JS_IsException(result);
    JS_FreeValue(ctx, result);
    JSContext* failed = ctx;
    while (ok) {
        JSContext* job = nullptr;
        int ran = JS_ExecutePendingJob(JS_GetRuntime(ctx), &job);
        if (ran == 0)
            break;
        if (ran < 0) {
            ok = false;
            failed = job;
        }
    }
    if (ok)
        return true;
    JSValue exception = JS_GetException(failed);
    if (hostOf(ctx)->timedOut) {
        prRawStringReplace(thrown, "<timeout>");
        prRawStringReplace(detail, "timed out");
    } else {
        PrRawString kind = thrownName(failed, exception);
        PrRawString message = textOf(failed, exception, "<unprintable>");
        prRawStringReplace(thrown, prRawStringView(&kind));
        prRawStringReplace(detail, name);
        prRawStringAppend(detail, " threw ");
        prRawStringAppend(detail, prRawStringView(&message));
        prRawStringReset(&kind);
        prRawStringReset(&message);
    }
    JS_FreeValue(failed, exception);
    return false;
}

// Runs one case. Returns true if it did what it expects; otherwise `detail` says what it did.
bool runCase(Includes* includes, double seconds, PrStringView source, PrStringView mode, PrStringView names,
        PrStringView negative, bool asynchronous, bool canBlock, PrRawString* detail) {
    Host host = {.deadline = prTimeMonotonicMilliseconds() + seconds * 1000};
    JSRuntime* runtime = JS_NewRuntime();
    JS_SetCanBlock(runtime, canBlock);
    JS_SetRuntimeOpaque(runtime, &host);
    JS_SetInterruptHandler(runtime, pastDeadline, &host);
    JSContext* ctx = JS_NewContext(runtime);
    JSValue host262 = JS_UNDEFINED;
    define262(ctx, &host262);
    JS_FreeValue(ctx, host262);
    PrRawString thrown = prRawStringNull();
    bool completed = true;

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
            completed = runScript(ctx, prTextBufferView(include), files.data[i], 0, &thrown, detail);
        }
        harnessFailed = !completed;
    }
    files.reset();
    if (completed)
        completed = runScript(ctx, source, "test", mode == "strict" ? JS_EVAL_FLAG_STRICT : 0, &thrown, detail);

    // An async test completes when it prints so, after its jobs have run.
    if (completed && asynchronous && prRawStringView(&host.completion) != "Test262:AsyncTestComplete") {
        completed = false;
        if (prRawStringIsNull(&host.completion))
            prRawStringReplace(detail, "never printed its completion");
        else
            prRawStringReplace(detail, prRawStringView(&host.completion));
    }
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
    prRawStringReset(&host.completion);
    JS_FreeContext(ctx);
    for (uint32_t i = 0; i < host.realms.count; ++i)
        JS_FreeContext(host.realms.data[i]);
    host.realms.reset();
    JS_FreeRuntime(runtime);
    return ok;
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    if (argc != 3)
        return 1;
    Includes includes = {.directory = argv[1]};
    PrStringView limit(argv[2]);
    double seconds = prF64Parse(limit.data, limit.size);
    if (!(seconds > 0))
        return 1;
    HarnessCase test = {};
    PrTextBuffer out = {};
    PrRawString detail = prRawStringNull();
    while (harnessReadCase(&test)) {
        if (test.fieldCount != 6)
            return 1;
        prRawStringReplace(&detail, "");
        bool ok = runCase(&includes, seconds, prTextBufferView(&test.input), test.fields[0], test.fields[1],
            test.fields[2], test.fields[3] == "async", test.fields[5] == "block", &detail);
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
