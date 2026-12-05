// js_bench: what running JavaScript costs in lib/js, beside QuickJS on the same scripts. ./dev.sh bench js runs it.
//
// A case is a script under tools/bench/js that defines run(), which returns a checksum. Each engine evaluates the
// script once, then a case measures one call of run() through the engine's C API. lib/js's measure spans its
// collections (harnessMeasure), so that its cost includes the collector's work, as QuickJS's includes the frees of its
// counted references. Before a case is measured, the two engines' checksums must agree, and a mismatch fails the run. A
// row is one engine's cost of one call: {"engine", "name", "time", "counts"}, written as a JSON array. lib/js's rows
// are filed as prax, and QuickJS's as quickjs.
//
// Usage: js_bench [--repeat NAME [--engine NAME]] SCRIPT...
//
// --repeat runs the case of the script named NAME on the named engine, prax by default, over and over for
// kHarnessRepeatSeconds, so that a profiler can sample it. It prints nothing.

#include "pr/assert.h"
#include "pr/float.h"
#include "pr/js.h"
#include "pr/raw_string.h"
#include "pr/text_buffer.h"

#include "tools/harness/harness.h"

#include "quickjs.h"

#include <cstdio>
#include <cstring>
#include <string>

using namespace harness;

namespace {

bool failed = false;

// A script's run() in lib/js.
struct Prax {
    PrJsHeap* heap = nullptr;
    PrJsRealm* realm = nullptr;
    PrJsRoot* run = nullptr;

    // Evaluates the script, and returns false with a message if it throws or defines no run().
    bool load(PrStringView source, const char* name) {
        heap = prJsHeapCreate();
        realm = prJsRealmCreate(heap, nullptr);
        uint32_t scope = prJsScopeBegin(heap);
        PrJsValue function = prJsUndefined();
        bool ok = prJsEvaluate(realm, source, name, 1, nullptr) &&
            prJsValueProperty(realm, prJsObjectValue(prJsRealmGlobal(realm)), "run", &function);
        if (ok)
            run = prJsRootCreate(heap, function);
        else
            report(name);
        prJsScopeEnd(heap, scope);
        return ok;
    }

    void report(const char* name) {
        PrStringView text = {};
        if (!prJsValueToString(realm, prJsExceptionTake(heap), &text))
            prJsExceptionTake(heap);
        PrStringView view = text;
        fprintf(stderr, "%s: lib/js threw %.*s\n", name, int(view.size), view.data);
    }

    // Calls run(), and returns its checksum, or NaN if it throws.
    double call() {
        uint32_t scope = prJsScopeBegin(heap);
        PrJsValue result = prJsUndefined();
        double checksum = kPrF64Nan;
        if (prJsCall(realm, prJsRootValue(run), prJsUndefined(), nullptr, 0, &result) && prJsValueIsNumber(result))
            checksum = prJsValueNumber(result);
        else if (prJsExceptionPending(heap))
            prJsExceptionTake(heap);
        prJsScopeEnd(heap, scope);
        return checksum;
    }

    ~Prax() {
        prJsRootDestroy(run);
        prJsHeapDestroy(heap);
    }
};

// What the collector of a Prax's heap has done so far.
HarnessCollections praxCollections(void* PR_NULLABLE context) {
    PrJsHeapStats stats = prJsHeapStats(static_cast<Prax*>(context)->heap);
    return {double(stats.collections), double(stats.collectionNanoseconds) / 1e6};
}

// A script's run() in QuickJS.
struct Quick {
    JSRuntime* runtime = nullptr;
    JSContext* ctx = nullptr;
    JSValue run = JS_UNDEFINED;

    bool load(const std::string& source, const char* name) {
        runtime = JS_NewRuntime();
        ctx = JS_NewContext(runtime);
        JSValue result = JS_Eval(ctx, source.c_str(), source.size(), name, JS_EVAL_TYPE_GLOBAL);
        bool ok = !JS_IsException(result);
        JS_FreeValue(ctx, result);
        if (ok) {
            JSValue global = JS_GetGlobalObject(ctx);
            run = JS_GetPropertyStr(ctx, global, "run");
            JS_FreeValue(ctx, global);
            ok = JS_IsFunction(ctx, run);
        }
        if (!ok)
            fprintf(stderr, "%s: QuickJS threw, or the script defines no run()\n", name);
        return ok;
    }

    double call() {
        JSValue result = JS_Call(ctx, run, JS_UNDEFINED, 0, nullptr);
        double checksum = kPrF64Nan;
        if (!JS_IsException(result))
            JS_ToFloat64(ctx, &checksum, result);
        JS_FreeValue(ctx, result);
        return checksum;
    }

    ~Quick() {
        JS_FreeValue(ctx, run);
        if (ctx != nullptr)
            JS_FreeContext(ctx);
        if (runtime != nullptr)
            JS_FreeRuntime(runtime);
    }
};

void writeRow(bool first, const char* engine, PrStringView name, const HarnessCounters& cost) {
    PrTextBuffer row{};
    prTextBufferAppend(&row, first ? "\n  {\"engine\": " : ",\n  {\"engine\": ");
    harnessWriteString(&row, engine);
    prTextBufferAppend(&row, ", \"name\": ");
    harnessWriteString(&row, name);
    harnessAppendFormat(&row, ", \"time\": %.9g", cost.millis);
    HarnessCounts counts{};
    harnessCountsAdd(&counts, "time", cost);
    harnessCountsWrite(&counts, &row);
    prTextBufferAppend(&row, "}");
    printf("%.*s", int(row.size), row.data);
    prTextBufferReset(&row);
}

// The case's name: the script's file name without its extension.
PrStringView caseName(const char* path) {
    PrStringView name = harnessFileName(path);
    for (size_t i = name.size; i-- > 0;) {
        if (name.data[i] == '.')
            return {name.data, i};
    }
    return name;
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    const char* repeated = nullptr;
    const char* repeatedEngine = "prax";
    bool first = true;
    bool printed = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--repeat") == 0 && i + 1 < argc) {
            repeated = argv[++i];
            continue;
        }
        if (strcmp(argv[i], "--engine") == 0 && i + 1 < argc) {
            repeatedEngine = argv[++i];
            continue;
        }
        const char* path = argv[i];
        PrStringView name = caseName(path);
        if (repeated != nullptr && name != PrStringView(repeated))
            continue;
        PrTextBuffer bytes{};
        if (!harnessReadFile(&bytes, path)) {
            fprintf(stderr, "cannot read %s\n", path);
            return 1;
        }
        std::string source(bytes.data, bytes.size);
        prTextBufferReset(&bytes);
        std::string label(name.data, name.size);
        Prax prax;
        Quick quick;
        if (!prax.load({source.data(), uint32_t(source.size())}, label.c_str()) || !quick.load(source, label.c_str())) {
            failed = true;
            continue;
        }
        double ours = prax.call();
        double theirs = quick.call();
        if (!(ours == theirs)) {
            fprintf(stderr, "%s: lib/js returns %.17g and QuickJS %.17g\n", label.c_str(), ours, theirs);
            failed = true;
            continue;
        }
        if (repeated != nullptr) {
            if (strcmp(repeatedEngine, "quickjs") == 0)
                harnessRepeat([&] { quick.call(); });
            else
                harnessRepeat([&] { prax.call(); });
            return 0;
        }
        if (!printed)
            printf("[");
        printed = true;
        writeRow(first, "prax", name, harnessMeasure([&] { prax.call(); }, praxCollections, &prax));
        writeRow(false, "quickjs", name, harnessMeasure([&] { quick.call(); }));
        first = false;
    }
    if (repeated != nullptr) {
        fprintf(stderr, "no case named %s\n", repeated);
        return 1;
    }
    printf(printed ? "\n]\n" : "[]\n");
    return failed ? 1 : 0;
}
