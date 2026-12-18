// js_bench: what running JavaScript costs in lib/js. ./dev.sh bench js runs it.
//
// A case is a script under tools/bench/js that defines run(), which returns a checksum, and `checksum`, the value that
// run() must return. The script is evaluated once, then a case measures one call of run() through the C API. The
// measure spans the heap's collections (harnessMeasure), so that its cost includes the collector's work. Before a case
// is measured, run() must return the script's checksum, and a mismatch fails the run. A row is the cost of one call:
// {"engine", "name", "time", "counts"}, filed as prax, written as a JSON array.
//
// Usage: js_bench [--repeat NAME] SCRIPT...
//
// --repeat runs the case of the script named NAME over and over for kHarnessRepeatSeconds, so that a profiler can
// sample it. It prints nothing.

#include "pr/assert.h"
#include "pr/float.h"
#include "pr/js.h"
#include "pr/raw_string.h"
#include "pr/text_buffer.h"

#include "tools/harness/harness.h"
#include "tools/harness/harness_clock.h"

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
    double checksum = kPrF64Nan;    // what run() must return

    // Evaluates the script, and returns false with a message if it throws, or defines no run() or no checksum.
    bool load(PrStringView source, const char* name) {
        heap = prJsHeapCreate(systemClock());
        realm = prJsRealmCreate(heap, nullptr);
        uint32_t scope = prJsScopeBegin(heap);
        PrJsValue function = prJsUndefined();
        PrJsValue expected = prJsUndefined();
        PrJsValue global = prJsObjectValue(prJsRealmGlobal(realm));
        bool ok = prJsEvaluate(realm, source, name, 1, nullptr) && prJsValueProperty(realm, global, "run", &function) &&
            prJsValueProperty(realm, global, "checksum", &expected);
        if (ok && prJsValueIsNumber(expected)) {
            run = prJsRootCreate(heap, function);
            checksum = prJsValueNumber(expected);
        } else if (ok) {
            fprintf(stderr, "%s: the script defines no checksum\n", name);
            ok = false;
        } else {
            report(name);
        }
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
        double returned = kPrF64Nan;
        if (prJsCall(realm, prJsRootValue(run), prJsUndefined(), nullptr, 0, &result) && prJsValueIsNumber(result))
            returned = prJsValueNumber(result);
        else if (prJsExceptionPending(heap))
            prJsExceptionTake(heap);
        prJsScopeEnd(heap, scope);
        return returned;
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
    bool first = true;
    bool printed = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--repeat") == 0 && i + 1 < argc) {
            repeated = argv[++i];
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
        std::string label(name.data, name.size);
        Prax prax;
        bool loaded = prax.load(prTextBufferView(&bytes), label.c_str());
        prTextBufferReset(&bytes);
        if (!loaded) {
            failed = true;
            continue;
        }
        double returned = prax.call();
        if (!(returned == prax.checksum)) {
            fprintf(stderr, "%s: run() returns %.17g, not %.17g\n", label.c_str(), returned, prax.checksum);
            failed = true;
            continue;
        }
        if (repeated != nullptr) {
            harnessRepeat([&] { prax.call(); });
            return 0;
        }
        if (!printed)
            printf("[");
        printed = true;
        writeRow(first, "prax", name, harnessMeasure([&] { prax.call(); }, praxCollections, &prax));
        first = false;
    }
    if (repeated != nullptr) {
        fprintf(stderr, "no case named %s\n", repeated);
        return 1;
    }
    printf(printed ? "\n]\n" : "[]\n");
    return failed ? 1 : 0;
}
