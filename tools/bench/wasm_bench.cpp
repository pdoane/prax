// wasm_bench: what running WebAssembly costs in lib/wasm's interpreter, beside wasm3's on the same modules. ./dev.sh
// bench wasm-engines runs it.
//
// A case is a module whose exported run(n) runs a kernel over n steps, the compute cases of
// tools/bench/scripts/wasm.js, encoded the same way: loops of i32, f64 and memory operations, and recursive and
// indirect calls. wasm3 has no GC, exceptions or SIMD, so the cases are the ones that both run. Each engine
// instantiates the module once, and a case measures one call of run(n) through the engine's C API. Before a case is
// measured, the two engines' answers must agree, and a mismatch fails the run. A row is one engine's cost of one call:
// {"engine", "name", "time", "counts"}, written as a JSON array. lib/wasm's rows are filed as prax, and wasm3's as
// wasm3.
//
// Usage: wasm_bench [--repeat NAME [--engine NAME]] [NAME...]
//
// --repeat runs the case named NAME on the named engine, prax by default, over and over for kHarnessRepeatSeconds, so
// that a profiler can sample it. It prints nothing. Names, if given, choose the cases to run.

#include "pr/text_buffer.h"
#include "pr/wasm.h"

#include "tools/harness/harness.h"

#include "wasm3.h"

#include <cstdio>
#include <cstring>
#include <vector>

using namespace harness;

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Encoding

typedef std::vector<uint8_t> Bytes;

void append(Bytes* out, const Bytes& more) {
    out->insert(out->end(), more.begin(), more.end());
}

Bytes uleb(uint64_t n) {
    Bytes out;
    do {
        uint8_t byte = uint8_t(n & 0x7f);
        n >>= 7;
        if (n != 0)
            byte |= 0x80;
        out.push_back(byte);
    } while (n != 0);
    return out;
}

Bytes sleb(int64_t n) {
    Bytes out;
    for (;;) {
        uint8_t byte = uint8_t(n & 0x7f);
        n >>= 7;
        if ((n == 0 && (byte & 0x40) == 0) || (n == -1 && (byte & 0x40) != 0)) {
            out.push_back(byte);
            return out;
        }
        out.push_back(byte | 0x80);
    }
}

Bytes float64(double value) {
    Bytes out(8);
    memcpy(out.data(), &value, 8);
    return out;
}

Bytes vec(const std::vector<Bytes>& items) {
    Bytes out = uleb(items.size());
    for (const Bytes& item : items)
        append(&out, item);
    return out;
}

Bytes section(uint8_t id, const Bytes& body) {
    Bytes out = {id};
    append(&out, uleb(body.size()));
    append(&out, body);
    return out;
}

Bytes name(const char* text) {
    Bytes out = uleb(strlen(text));
    out.insert(out.end(), text, text + strlen(text));
    return out;
}

Bytes concat(std::initializer_list<Bytes> parts) {
    Bytes out;
    for (const Bytes& part : parts)
        append(&out, part);
    return out;
}

constexpr uint8_t kI32 = 0x7f;
constexpr uint8_t kF64 = 0x7c;

// A function's body: its local declarations, [count, type] each, then its instructions and end.
Bytes code(const std::vector<Bytes>& locals, const Bytes& instructions) {
    Bytes entry = vec(locals);
    append(&entry, instructions);
    entry.push_back(0x0b);
    Bytes out = uleb(entry.size());
    append(&out, entry);
    return out;
}

// A module of one function type, the functions of `bodies`, the first exported as run, and optionally one page of
// memory and a table of the other functions.
Bytes module(const Bytes& type, const std::vector<Bytes>& bodies, bool memory, bool table) {
    Bytes out = {0x00, 0x61, 0x73, 0x6d, 1, 0, 0, 0};
    append(&out, section(1, vec({type})));
    std::vector<Bytes> functions(bodies.size(), Bytes{0});
    append(&out, section(3, vec(functions)));
    if (table)
        append(&out, section(4, vec({Bytes{0x70, 0, uint8_t(bodies.size() - 1)}})));
    if (memory)
        append(&out, section(5, vec({Bytes{0, 1}})));
    append(&out, section(7, vec({concat({name("run"), Bytes{0, 0}})})));
    if (table) {
        Bytes element = {0, 0x41, 0, 0x0b};
        std::vector<Bytes> indices;
        for (uint32_t i = 1; i < bodies.size(); ++i)
            indices.push_back(uleb(i));
        append(&element, vec(indices));
        append(&out, section(9, vec({element})));
    }
    append(&out, section(10, vec(bodies)));
    return out;
}

// The tail of a loop over local 1 from its value up to local 0: i += 1, and again while i < n.
Bytes loopTail() {
    return {0x20, 1, 0x41, 1, 0x6a, 0x22, 1, 0x20, 0, 0x48, 0x0d, 0, 0x0b};
}

// ---------------------------------------------------------------------------------------------------------------------
// Cases

struct Case {
    const char* name;
    uint32_t n;
    bool real;              // run returns an f64, or else an i32
    Bytes bytes;
};

std::vector<Case> cases() {
    Bytes i32ToI32 = {0x60, 1, kI32, 1, kI32};
    std::vector<Case> out;
    out.push_back({
        "integer loop", 100000, false, module(i32ToI32, {
            code({{2, kI32}}, concat({
                Bytes{0x03, 0x40, 0x20, 2, 0x20, 1, 0x20, 1, 0x6c, 0x41}, sleb(255), Bytes{0x71, 0x6a, 0x21, 2},
                loopTail(),
                Bytes{0x20, 2},
            })),
        }, false, false),
    });
    out.push_back({
        "float loop", 100000, true, module({0x60, 1, kI32, 1, kF64}, {
            code({{1, kI32}, {1, kF64}}, concat({
                Bytes{0x03, 0x40, 0x20, 2, 0x44}, float64(0.999), Bytes{0xa2, 0x20, 1, 0xb7, 0x44}, float64(0.5),
                Bytes{0xa2, 0xa0, 0x21, 2}, loopTail(), Bytes{0x20, 2},
            })),
        }, false, false),
    });
    out.push_back({
        "memory loop", 100000, false, module(i32ToI32, {
            code({{2, kI32}}, concat({
                Bytes{0x03, 0x40, 0x20, 1, 0x41}, sleb(0xffff), Bytes{0x71, 0x20, 1, 0x3a, 0, 0},
                Bytes{0x20, 2, 0x20, 1, 0x41, 7, 0x6c, 0x41}, sleb(0xffff), Bytes{0x71, 0x2d, 0, 0, 0x6a, 0x21, 2},
                loopTail(),
                Bytes{0x20, 2},
            })),
        }, true, false),
    });
    out.push_back({
        "recursive calls", 20, false, module(i32ToI32, {
            code({}, {
                0x20, 0, 0x41, 2, 0x48, 0x04, kI32, 0x20, 0, 0x05, 0x20, 0, 0x41, 1, 0x6b, 0x10, 0,
                0x20, 0, 0x41, 2, 0x6b, 0x10, 0, 0x6a, 0x0b,
            }),
        }, false, false),
    });
    out.push_back({
        "indirect calls", 20000, false, module(i32ToI32, {
            code({{2, kI32}}, concat({
                Bytes{0x03, 0x40, 0x20, 2, 0x20, 1, 0x41, 3, 0x71, 0x11, 0, 0, 0x21, 2}, loopTail(),
                Bytes{0x20, 2},
            })),
            code({}, {0x20, 0, 0x41, 1, 0x6a}), code({}, {0x20, 0, 0x41, 2, 0x6a}), code({}, {0x20, 0, 0x41, 3, 0x6c}),
            code({}, {0x20, 0, 0x41, 5, 0x73}),
        }, false, true),
    });
    return out;
}

// ---------------------------------------------------------------------------------------------------------------------
// Engines

// lib/wasm: an engine, a store and an instance of the case's module, through the C API.
struct Prax {
    PrWasmEngine* engine = prWasmEngineCreate();
    const PrWasmModule* module = nullptr;
    PrWasmStore* store = nullptr;
    PrWasmFunction* run = nullptr;
    bool real = false;
    uint32_t n = 0;

    bool load(const Case& c) {
        PrRawString error = prRawStringNull();
        if (prWasmModuleCreate(engine, {c.bytes.data(), c.bytes.size()}, &module, &error) != PrStatus_Ok) {
            fprintf(stderr, "%s: lib/wasm does not compile it: %s\n", c.name, prRawStringView(&error).data);
            prRawStringReset(&error);
            return false;
        }
        store = prWasmStoreCreate(engine, nullptr);
        PrWasmInstance* instance = nullptr;
        if (prWasmInstanceCreate(store, module, nullptr, 0, &instance, nullptr) != PrStatus_Ok)
            return false;
        run = prWasmInstanceExport(instance, 0).function;
        real = c.real;
        n = c.n;
        return true;
    }

    double call() {
        PrWasmValue values[1] = {};
        values[0].int32 = int32_t(n);
        if (prWasmFunctionCall(store, run, values) != PrWasmTrap_None)
            return -1;
        return real ? values[0].float64 : double(values[0].int32);
    }

    ~Prax() {
        prWasmStoreDestroy(store);
        prWasmModuleRelease(module);
        prWasmEngineRelease(engine);
    }
};

// wasm3: an environment, a runtime and the case's module loaded into it. The runtime holds the module's bytes.
struct Wasm3 {
    IM3Environment environment = m3_NewEnvironment();
    IM3Runtime runtime = nullptr;
    IM3Function run = nullptr;
    bool real = false;
    uint32_t n = 0;

    bool load(const Case& c) {
        runtime = m3_NewRuntime(environment, 64 * 1024, nullptr);
        IM3Module module = nullptr;
        M3Result result = m3_ParseModule(environment, &module, c.bytes.data(), uint32_t(c.bytes.size()));
        if (result == m3Err_none)
            result = m3_LoadModule(runtime, module);
        if (result == m3Err_none)
            result = m3_FindFunction(&run, runtime, "run");
        if (result != m3Err_none) {
            fprintf(stderr, "%s: wasm3 does not run it: %s\n", c.name, result);
            return false;
        }
        real = c.real;
        n = c.n;
        return true;
    }

    double call() {
        if (m3_CallV(run, n) != m3Err_none)
            return -1;
        if (real) {
            double value = 0;
            m3_GetResultsV(run, &value);
            return value;
        }
        int32_t value = 0;
        m3_GetResultsV(run, &value);
        return double(value);
    }

    ~Wasm3() {
        if (runtime != nullptr)
            m3_FreeRuntime(runtime);
        m3_FreeEnvironment(environment);
    }
};

void writeRow(bool first, const char* engine, const char* name, const HarnessCounters& cost) {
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

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    const char* repeated = nullptr;
    const char* repeatedEngine = "prax";
    std::vector<const char*> chosen;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--repeat") == 0 && i + 1 < argc)
            repeated = argv[++i];
        else if (strcmp(argv[i], "--engine") == 0 && i + 1 < argc)
            repeatedEngine = argv[++i];
        else
            chosen.push_back(argv[i]);
    }
    bool failed = false;
    bool first = true;
    printf(repeated != nullptr ? "" : "[");
    for (const Case& c : cases()) {
        bool named = chosen.empty();
        for (const char* name : chosen)
            named = named || strncmp(c.name, name, strlen(name)) == 0;
        if (!named || (repeated != nullptr && strcmp(c.name, repeated) != 0))
            continue;
        Prax prax;
        Wasm3 wasm3;
        if (!prax.load(c) || !wasm3.load(c)) {
            failed = true;
            continue;
        }
        double ours = prax.call();
        double theirs = wasm3.call();
        if (!(ours == theirs)) {
            fprintf(stderr, "%s: lib/wasm returns %.17g and wasm3 %.17g\n", c.name, ours, theirs);
            failed = true;
            continue;
        }
        if (repeated != nullptr) {
            if (strcmp(repeatedEngine, "wasm3") == 0)
                harnessRepeat([&] { wasm3.call(); });
            else
                harnessRepeat([&] { prax.call(); });
            return 0;
        }
        writeRow(first, "prax", c.name, harnessMeasure([&] { prax.call(); }));
        writeRow(false, "wasm3", c.name, harnessMeasure([&] { wasm3.call(); }));
        first = false;
    }
    if (repeated != nullptr) {
        fprintf(stderr, "no case named %s\n", repeated);
        return 1;
    }
    printf("\n]\n");
    return failed ? 1 : 0;
}
