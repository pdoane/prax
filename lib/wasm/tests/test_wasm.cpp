// WebAssembly: modules built here in the binary format, decoded, instantiated and called.

#include "pr/array.h"
#include "pr/raw_string.h"
#include "pr/wasm.h"

#include "tools/harness/test.h"

extern "C" int prTestWasmCApi(void);

namespace pr_impl {

namespace {

constexpr PrWasmValueType kI32 = PrWasmValueType_I32;
constexpr PrWasmValueType kI64 = PrWasmValueType_I64;
constexpr PrWasmValueType kF32 = PrWasmValueType_F32;
constexpr PrWasmValueType kF64 = PrWasmValueType_F64;

void leb(Array<uint8_t>* out, uint64_t value) {
    do {
        uint8_t byte = uint8_t(value & 0x7f);
        value >>= 7;
        out->push(uint8_t(byte | (value != 0 ? 0x80 : 0)));
    } while (value != 0);
}

void sleb(Array<uint8_t>* out, int64_t value) {
    for (;;) {
        uint8_t byte = uint8_t(value & 0x7f);
        value >>= 7;
        bool done = (value == 0 && (byte & 0x40) == 0) || (value == -1 && (byte & 0x40) != 0);
        out->push(uint8_t(byte | (done ? 0 : 0x80)));
        if (done)
            break;
    }
}

void name(Array<uint8_t>* out, const char* text) {
    PrStringView view = text;
    leb(out, view.size);
    out->append(reinterpret_cast<const uint8_t*>(view.data), uint32_t(view.size));
}

// A module, section by section. Each section holds its entries, and the count is written when the module is built.
struct Builder {
    Array<uint8_t> sections[13];
    uint32_t counts[13] = {};
    uint32_t importedFunctions = 0;
    uint32_t definedFunctions = 0;
    bool hasStart = false;
    uint32_t start = 0;

    // Adds a function type. Each letter of `params` and `results` is a type: i for i32, I for i64, f for f32 and F for
    // f64.
    uint32_t type(const char* params, const char* results) {
        Array<uint8_t>& out = sections[1];
        out.push(0x60);
        types(&out, params);
        types(&out, results);
        return counts[1]++;
    }

    static PrWasmValueType letterType(char letter) {
        switch (letter) {
            case 'i':
                return kI32;
            case 'I':
                return kI64;
            case 'f':
                return kF32;
            default:
                return kF64;
        }
    }

    static void types(Array<uint8_t>* out, const char* letters) {
        PrStringView view = letters;
        leb(out, view.size);
        for (size_t i = 0; i < view.size; ++i)
            out->push(uint8_t(letterType(view.data[i])));
    }

    uint32_t importFunction(const char* module, const char* field, uint32_t typeIndex) {
        Array<uint8_t>& out = sections[2];
        name(&out, module);
        name(&out, field);
        out.push(0x00);
        leb(&out, typeIndex);
        ++counts[2];
        return importedFunctions++;
    }

    // Adds a function whose locals are `locals`, as letters of types, and whose body is `code`, which ends with `end`.
    template <uint32_t N>
    uint32_t function(uint32_t typeIndex, const char* locals, const uint8_t (&code)[N]) {
        leb(&sections[3], typeIndex);
        ++counts[3];
        Array<uint8_t> body;
        PrStringView letters = locals;
        leb(&body, letters.size);
        for (size_t i = 0; i < letters.size; ++i) {
            body.push(1);
            body.push(uint8_t(letterType(letters.data[i])));
        }
        body.append(code, N);
        leb(&sections[10], body.count());
        sections[10].append(body.data(), body.count());
        ++counts[10];
        return importedFunctions + definedFunctions++;
    }

    void memory(uint32_t min, uint32_t max = 0xffffffffu) {
        Array<uint8_t>& out = sections[5];
        out.push(max == 0xffffffffu ? 0x00 : 0x01);
        leb(&out, min);
        if (max != 0xffffffffu)
            leb(&out, max);
        ++counts[5];
    }

    void table(uint32_t min) {
        Array<uint8_t>& out = sections[4];
        // funcref, which the binary format writes as its heap type's code.
        out.push(uint8_t(PrWasmHeapType_Func));
        out.push(0x00);
        leb(&out, min);
        ++counts[4];
    }

    void global(PrWasmValueType type, bool isMutable, int32_t value) {
        Array<uint8_t>& out = sections[6];
        out.push(uint8_t(type));
        out.push(isMutable ? 1 : 0);
        out.push(0x41);
        sleb(&out, value);
        out.push(0x0b);
        ++counts[6];
    }

    void exportItem(const char* field, PrWasmExternKind kind, uint32_t index) {
        Array<uint8_t>& out = sections[7];
        name(&out, field);
        out.push(kind);
        leb(&out, index);
        ++counts[7];
    }

    // An active segment of table 0 at `offset` of `functions`.
    template <uint32_t N>
    void elements(int32_t offset, const uint32_t (&functions)[N]) {
        Array<uint8_t>& out = sections[9];
        out.push(0x00);
        out.push(0x41);
        sleb(&out, offset);
        out.push(0x0b);
        leb(&out, N);
        for (uint32_t f : functions)
            leb(&out, f);
        ++counts[9];
    }

    // An active segment of memory 0 at `offset`.
    void data(int32_t offset, const char* bytes) {
        Array<uint8_t>& out = sections[11];
        out.push(0x00);
        out.push(0x41);
        sleb(&out, offset);
        out.push(0x0b);
        name(&out, bytes);
        ++counts[11];
    }

    Array<uint8_t> build() const {
        Array<uint8_t> out({0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00});
        static const uint8_t kOrder[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
        for (uint8_t id : kOrder) {
            Array<uint8_t> body;
            if (id == 8) {
                if (!hasStart)
                    continue;
                leb(&body, start);
            } else {
                if (counts[id] == 0)
                    continue;
                leb(&body, counts[id]);
                body.append(sections[id].data(), sections[id].count());
            }
            out.push(id);
            leb(&out, body.count());
            out.append(body.data(), body.count());
        }
        return out;
    }
};

// A module compiled from a builder in an engine of its own, and the status of compiling it.
struct Compiled {
    PrWasmEngine* engine = prWasmEngineCreate();
    const PrWasmModule* module = nullptr;
    PrStatus status = PrStatus_Ok;
    String error;

    explicit Compiled(const Array<uint8_t>& bytes) {
        PrRawString message = prRawStringNull();
        status = prWasmModuleCreate(engine, {bytes.data(), bytes.count()}, &module, &message);
        error = String(prRawStringView(&message));
        prRawStringReset(&message);
    }
    ~Compiled() {
        prWasmModuleRelease(module);
        prWasmEngineRelease(engine);
    }
};

// A store of a module's engine with one instance of the module.
struct Instance {
    PrWasmStore* store;
    PrWasmInstance* instance = nullptr;
    PrStatus status = PrStatus_Ok;
    PrWasmInstantiateError error = {};

    Instance(const PrWasmModule* module, const PrWasmExtern* imports = nullptr, uint32_t importCount = 0) {
        store = prWasmStoreCreate(prWasmModuleEngine(module), nullptr);
        status = prWasmInstanceCreate(store, module, imports, importCount, &instance, &error);
    }
    ~Instance() { prWasmStoreDestroy(store); }

    PrWasmExtern exported(const char* field) const {
        const PrWasmModule* module = prWasmInstanceModule(instance);
        for (uint32_t i = 0; i < prWasmModuleExportCount(module); ++i) {
            if (prWasmModuleExport(module, i).name == PrStringView(field))
                return prWasmInstanceExport(instance, i);
        }
        FAIL("no export");
        return {};
    }

    PrWasmTrap call(const char* field, PrWasmValue* values) {
        return prWasmFunctionCall(store, exported(field).function, values);
    }
};

PrWasmValue valueI32(int32_t value) {
    PrWasmValue v = {};
    v.int32 = value;
    return v;
}

PrWasmValue valueI64(int64_t value) {
    PrWasmValue v = {};
    v.int64 = value;
    return v;
}

PrWasmValue valueF64(double value) {
    PrWasmValue v = {};
    v.float64 = value;
    return v;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an empty module decodes, and malformed headers fail") {
    Builder builder;
    Compiled empty(builder.build());
    CHECK(empty.status == PrStatus_Ok);

    Compiled bad(Array<uint8_t>({0x00, 0x61, 0x73, 0x6e, 0x01, 0x00, 0x00, 0x00}));
    CHECK(bad.status == PrStatus_InvalidData);
    CHECK(bad.error.view().size != 0);

    Compiled version(Array<uint8_t>({0x00, 0x61, 0x73, 0x6d, 0x02, 0x00, 0x00, 0x00}));
    CHECK(version.status == PrStatus_InvalidData);
}

TEST_CASE("integer arithmetic") {
    Builder b;
    uint32_t binary = b.type("ii", "i");
    b.exportItem("add", PrWasmExternKind_Function, b.function(binary, "", {0x20, 0, 0x20, 1, 0x6a, 0x0b}));
    b.exportItem("div_s", PrWasmExternKind_Function, b.function(binary, "", {0x20, 0, 0x20, 1, 0x6d, 0x0b}));
    b.exportItem("rotl", PrWasmExternKind_Function, b.function(binary, "", {0x20, 0, 0x20, 1, 0x77, 0x0b}));
    Compiled compiled(b.build());
    REQUIRE(compiled.status == PrStatus_Ok);
    Instance instance(compiled.module);
    REQUIRE(instance.status == PrStatus_Ok);

    PrWasmValue values[2] = {valueI32(40), valueI32(2)};
    CHECK(instance.call("add", values) == PrWasmTrap_None);
    CHECK(values[0].int32 == 42);

    values[0] = valueI32(-7);
    values[1] = valueI32(2);
    CHECK(instance.call("div_s", values) == PrWasmTrap_None);
    CHECK(values[0].int32 == -3);

    values[0] = valueI32(1);
    values[1] = valueI32(0);
    CHECK(instance.call("div_s", values) == PrWasmTrap_DivideByZero);
    values[0] = valueI32(INT32_MIN);
    values[1] = valueI32(-1);
    CHECK(instance.call("div_s", values) == PrWasmTrap_IntegerOverflow);

    values[0] = valueI32(int32_t(0x80000001u));
    values[1] = valueI32(1);
    CHECK(instance.call("rotl", values) == PrWasmTrap_None);
    CHECK(values[0].int32 == 3);
}

TEST_CASE("recursion, loops and branches") {
    Builder b;
    uint32_t unary = b.type("I", "I");
    // fac(n) = n == 0 ? 1 : n * fac(n - 1)
    uint32_t fac = b.function(unary, "", {
        0x20, 0, 0x50, 0x04, kI64,
        0x42, 1,
        0x05,
        0x20, 0, 0x20, 0, 0x42, 1, 0x7d, 0x10, 0, 0x7e,
        0x0b, 0x0b,
    });
    b.exportItem("fac", PrWasmExternKind_Function, fac);
    // sum(n): a loop that adds n, n-1, ... 1 into a local.
    uint32_t sumType = b.type("i", "i");
    uint32_t sum = b.function(sumType, "i", {
        0x02, 0x40,
        0x03, 0x40,
        0x20, 0, 0x45, 0x0d, 1,
        0x20, 1, 0x20, 0, 0x6a, 0x21, 1,
        0x20, 0, 0x41, 1, 0x6b, 0x21, 0,
        0x0c, 0,
        0x0b, 0x0b,
        0x20, 1, 0x0b,
    });
    b.exportItem("sum", PrWasmExternKind_Function, sum);
    // pick(i) = br_table over three blocks, returning 10, 20, or 30 for any other value.
    uint32_t pick = b.function(sumType, "", {
        0x02, 0x40, 0x02, 0x40, 0x02, 0x40,
        0x20, 0, 0x0e, 2, 0, 1, 2,
        0x0b, 0x41, 10, 0x0f,
        0x0b, 0x41, 20, 0x0f,
        0x0b, 0x41, 30, 0x0b,
    });
    b.exportItem("pick", PrWasmExternKind_Function, pick);
    Compiled compiled(b.build());
    REQUIRE_MESSAGE(compiled.status == PrStatus_Ok, compiled.error);
    Instance instance(compiled.module);
    REQUIRE(instance.status == PrStatus_Ok);

    PrWasmValue values[1] = {valueI64(20)};
    CHECK(instance.call("fac", values) == PrWasmTrap_None);
    CHECK(values[0].int64 == 2432902008176640000);

    values[0] = valueI32(100);
    CHECK(instance.call("sum", values) == PrWasmTrap_None);
    CHECK(values[0].int32 == 5050);

    int32_t expected[] = {10, 20, 30, 30};
    for (int32_t i = 0; i < 4; ++i) {
        values[0] = valueI32(i);
        CHECK(instance.call("pick", values) == PrWasmTrap_None);
        CHECK(values[0].int32 == expected[i]);
    }
}

TEST_CASE("multiple values pass through blocks and calls") {
    Builder b;
    uint32_t swapType = b.type("ii", "ii");
    uint32_t swap = b.function(swapType, "", {0x20, 1, 0x20, 0, 0x0b});
    // (a, b) -> block (param i32 i32) (result i32 i32) call swap end
    uint32_t outer = b.function(swapType, "", {
        0x20, 0, 0x20, 1, 0x02, uint8_t(swapType), 0x10, uint8_t(swap), 0x0b,
        0x0b,
    });
    b.exportItem("outer", PrWasmExternKind_Function, outer);
    Compiled compiled(b.build());
    REQUIRE_MESSAGE(compiled.status == PrStatus_Ok, compiled.error);
    Instance instance(compiled.module);
    PrWasmValue values[2] = {valueI32(1), valueI32(2)};
    CHECK(instance.call("outer", values) == PrWasmTrap_None);
    CHECK(values[0].int32 == 2);
    CHECK(values[1].int32 == 1);
}

TEST_CASE("memory loads, stores, growth and data segments") {
    Builder b;
    b.memory(1, 3);
    b.data(8, "hi");
    uint32_t loadType = b.type("i", "i");
    b.exportItem("load8", PrWasmExternKind_Function, b.function(loadType, "", {0x20, 0, 0x2d, 0, 0, 0x0b}));
    uint32_t storeType = b.type("ii", "");
    b.exportItem("store", PrWasmExternKind_Function, b.function(storeType, "", {0x20, 0, 0x20, 1, 0x36, 2, 0, 0x0b}));
    b.exportItem("load", PrWasmExternKind_Function, b.function(loadType, "", {0x20, 0, 0x28, 2, 0, 0x0b}));
    b.exportItem("grow", PrWasmExternKind_Function, b.function(loadType, "", {0x20, 0, 0x40, 0, 0x0b}));
    b.exportItem("memory", PrWasmExternKind_Memory, 0);
    Compiled compiled(b.build());
    REQUIRE_MESSAGE(compiled.status == PrStatus_Ok, compiled.error);
    Instance instance(compiled.module);
    REQUIRE(instance.status == PrStatus_Ok);

    PrWasmValue values[2] = {valueI32(9)};
    CHECK(instance.call("load8", values) == PrWasmTrap_None);
    CHECK(values[0].int32 == 'i');

    values[0] = valueI32(100);
    values[1] = valueI32(0x12345678);
    CHECK(instance.call("store", values) == PrWasmTrap_None);
    values[0] = valueI32(100);
    CHECK(instance.call("load", values) == PrWasmTrap_None);
    CHECK(values[0].int32 == 0x12345678);

    values[0] = valueI32(65534);
    CHECK(instance.call("load", values) == PrWasmTrap_MemoryOutOfBounds);

    values[0] = valueI32(1);
    CHECK(instance.call("grow", values) == PrWasmTrap_None);
    CHECK(values[0].int32 == 1);
    values[0] = valueI32(65534);
    CHECK(instance.call("load", values) == PrWasmTrap_None);
    CHECK(values[0].int32 == 0);
    values[0] = valueI32(5);
    CHECK(instance.call("grow", values) == PrWasmTrap_None);
    CHECK(values[0].int32 == -1);

    PrWasmMemory* memory = instance.exported("memory").memory;
    CHECK(prWasmMemorySize(memory) == 2 * kPrWasmPageSize);
    CHECK(prWasmMemoryData(memory)[8] == 'h');
}

TEST_CASE("host functions, globals and call_indirect") {
    Builder b;
    uint32_t unary = b.type("i", "i");
    uint32_t twice = b.importFunction("host", "twice", unary);
    b.table(2);
    b.global(kI32, true, 5);
    // add_global(x) = twice(x) + global, and sets the global to the result.
    uint32_t addGlobal = b.function(unary, "", {0x20, 0, 0x10, uint8_t(twice), 0x23, 0, 0x6a, 0x24, 0, 0x23, 0, 0x0b});
    // dispatch(i) = call_indirect (type unary) (i32.const 3) (local 0)
    uint32_t dispatch = b.function(unary, "", {0x41, 3, 0x20, 0, 0x11, uint8_t(unary), 0, 0x0b});
    b.elements(0, {twice, addGlobal});
    b.exportItem("add_global", PrWasmExternKind_Function, addGlobal);
    b.exportItem("dispatch", PrWasmExternKind_Function, dispatch);
    b.exportItem("g", PrWasmExternKind_Global, 0);
    Compiled compiled(b.build());
    REQUIRE_MESSAGE(compiled.status == PrStatus_Ok, compiled.error);

    PrWasmStore* store = prWasmStoreCreate(compiled.engine, nullptr);
    PrWasmValueType i32Type = kI32;
    const PrWasmFuncType* type = prWasmFuncTypeIntern(compiled.engine, &i32Type, 1, &i32Type, 1);
    CHECK(type == prWasmFuncTypeIntern(compiled.engine, &i32Type, 1, &i32Type, 1));
    int calls = 0;
    PrWasmHostFn fn = [](void* context, PrWasmFunction*, PrWasmValue* values) {
        ++*static_cast<int*>(context);
        values[0].int32 *= 2;
        return true;
    };
    PrWasmExtern import = {
        .kind = PrWasmExternKind_Function,
        .function = prWasmFunctionCreateHost(store, type, 0, fn, &calls),
    };
    PrWasmInstance* instance = nullptr;
    REQUIRE(prWasmInstanceCreate(store, compiled.module, &import, 1, &instance, nullptr) == PrStatus_Ok);

    PrWasmValue values[1] = {valueI32(10)};
    CHECK(prWasmFunctionCall(store, prWasmInstanceExport(instance, 0).function, values) == PrWasmTrap_None);
    CHECK(values[0].int32 == 25);
    CHECK(calls == 1);
    PrWasmValue global = {};
    prWasmGlobalValue(prWasmInstanceExport(instance, 2).global, &global);
    CHECK(global.int32 == 25);

    // Element 0 is the host function and element 1 the module's, and 2 and past are out of bounds.
    values[0] = valueI32(0);
    CHECK(prWasmFunctionCall(store, prWasmInstanceExport(instance, 1).function, values) == PrWasmTrap_None);
    CHECK(values[0].int32 == 6);
    values[0] = valueI32(1);
    CHECK(prWasmFunctionCall(store, prWasmInstanceExport(instance, 1).function, values) == PrWasmTrap_None);
    CHECK(values[0].int32 == 31);
    values[0] = valueI32(2);
    CHECK(prWasmFunctionCall(store, prWasmInstanceExport(instance, 1).function, values) == PrWasmTrap_TableOutOfBounds);

    // An import of the wrong type does not link.
    PrWasmValueType i64Type = kI64;
    PrWasmExtern wrong = {
        .kind = PrWasmExternKind_Function,
        .function =
            prWasmFunctionCreateHost(store, prWasmFuncTypeIntern(compiled.engine, &i64Type, 1, &i64Type, 1), 0, fn, &calls),
    };
    PrWasmInstantiateError error = {};
    CHECK(prWasmInstanceCreate(store, compiled.module, &wrong, 1, &instance, &error) == PrStatus_NotAllowed);
    CHECK(error.import == 0);
    prWasmStoreDestroy(store);
}

TEST_CASE("deep recursion exhausts the stack") {
    Builder b;
    uint32_t type = b.type("", "");
    uint32_t loop = b.function(type, "", {0x10, 0, 0x0b});
    b.exportItem("loop", PrWasmExternKind_Function, loop);
    Compiled compiled(b.build());
    REQUIRE(compiled.status == PrStatus_Ok);
    Instance instance(compiled.module);
    CHECK(instance.call("loop", nullptr) == PrWasmTrap_Exhaustion);
    // The store runs calls again after a trap.
    CHECK(instance.call("loop", nullptr) == PrWasmTrap_Exhaustion);
}

TEST_CASE("float operations keep WebAssembly's rules") {
    Builder b;
    uint32_t binary = b.type("FF", "F");
    b.exportItem("min", PrWasmExternKind_Function, b.function(binary, "", {0x20, 0, 0x20, 1, 0xa4, 0x0b}));
    uint32_t unary = b.type("F", "F");
    b.exportItem("nearest", PrWasmExternKind_Function, b.function(unary, "", {0x20, 0, 0x9e, 0x0b}));
    uint32_t truncType = b.type("F", "i");
    b.exportItem("trunc", PrWasmExternKind_Function, b.function(truncType, "", {0x20, 0, 0xaa, 0x0b}));
    b.exportItem("sat", PrWasmExternKind_Function, b.function(truncType, "", {0x20, 0, 0xfc, 2, 0x0b}));
    uint32_t f32Type = b.type("f", "f");
    b.exportItem("f32neg", PrWasmExternKind_Function, b.function(f32Type, "", {0x20, 0, 0x8c, 0x0b}));
    Compiled compiled(b.build());
    REQUIRE_MESSAGE(compiled.status == PrStatus_Ok, compiled.error);
    Instance instance(compiled.module);

    PrWasmValue values[2] = {valueF64(0.0), valueF64(-0.0)};
    CHECK(instance.call("min", values) == PrWasmTrap_None);
    CHECK(values[0].bits == 0x8000000000000000ull);

    values[0] = valueF64(2.5);
    CHECK(instance.call("nearest", values) == PrWasmTrap_None);
    CHECK(values[0].float64 == 2.0);
    values[0] = valueF64(-3.5);
    CHECK(instance.call("nearest", values) == PrWasmTrap_None);
    CHECK(values[0].float64 == -4.0);

    values[0] = valueF64(-2147483648.9);
    CHECK(instance.call("trunc", values) == PrWasmTrap_None);
    CHECK(values[0].int32 == INT32_MIN);
    values[0] = valueF64(2147483648.0);
    CHECK(instance.call("trunc", values) == PrWasmTrap_IntegerOverflow);
    values[0].bits = 0x7ff8000000000000ull;
    CHECK(instance.call("trunc", values) == PrWasmTrap_InvalidConversion);
    values[0] = valueF64(1e10);
    CHECK(instance.call("sat", values) == PrWasmTrap_None);
    CHECK(values[0].int32 == INT32_MAX);

    // Negation flips the sign bit alone, so a NaN keeps its payload.
    values[0].bits = 0x7fa00001u;
    CHECK(instance.call("f32neg", values) == PrWasmTrap_None);
    CHECK(uint32_t(values[0].bits) == 0xffa00001u);
}

TEST_CASE("invalid modules fail validation") {
    {
        // i32.add of an i32 and an i64
        Builder b;
        uint32_t type = b.type("", "i");
        b.function(type, "", {0x41, 1, 0x42, 1, 0x6a, 0x0b});
        Compiled compiled(b.build());
        CHECK(compiled.status == PrStatus_InvalidData);
        CHECK(compiled.error.view().size != 0);
    }
    {
        // A branch past the outermost label
        Builder b;
        uint32_t type = b.type("", "");
        b.function(type, "", {0x0c, 1, 0x0b});
        Compiled compiled(b.build());
        CHECK(compiled.status == PrStatus_InvalidData);
    }
    {
        // Code after unreachable is polymorphic, so this validates.
        Builder b;
        uint32_t type = b.type("", "i");
        b.function(type, "", {0x00, 0x6a, 0x0b});
        Compiled compiled(b.build());
        CHECK_MESSAGE(compiled.status == PrStatus_Ok, compiled.error);
    }
    {
        // A load without a memory
        Builder b;
        uint32_t type = b.type("", "i");
        b.function(type, "", {0x41, 0, 0x28, 2, 0, 0x0b});
        Compiled compiled(b.build());
        CHECK(compiled.status == PrStatus_InvalidData);
    }
}

TEST_CASE("an out-of-bounds data segment traps at instantiation") {
    Builder b;
    b.memory(1);
    b.data(65535, "ab");
    Compiled compiled(b.build());
    REQUIRE(compiled.status == PrStatus_Ok);
    Instance instance(compiled.module);
    CHECK(instance.status == PrStatus_InvalidState);
    CHECK(instance.error.trap == PrWasmTrap_MemoryOutOfBounds);
}

TEST_CASE("the C API") {
    CHECK(prTestWasmCApi() == 0);
}
