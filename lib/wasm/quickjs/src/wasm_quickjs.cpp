// JavaScript binding of WebAssembly: the WebAssembly namespace, its classes and its errors.
//
// wasm-js-api-2 - https://webassembly.github.io/spec/js-api/
// wasm-web-api-2 - https://webassembly.github.io/spec/web-api/

#include "pr/wasm_quickjs.h"

#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/mem.h"
#include "pr/quickjs_binding.h"
#include "pr/quickjs_callback.h"
#include "pr/raw_string.h"
#include "pr/webidl_quickjs.h"

namespace pr_impl {

namespace {

JSClassID moduleClass;
JSClassID instanceClass;
JSClassID memoryClass;
JSClassID tableClass;
JSClassID globalClass;
JSClassID functionClass;

// The class of the objects that stand for a store's GC objects (wasm-js-api-2/#exported-gc-object).
JSClassID objectClass;

// The errors of the namespace. Each is a class with no objects of its own, whose prototype in each realm is the error's
// prototype, so that a realm finds its own.
enum {
    ErrorKind_Compile,
    ErrorKind_Link,
    ErrorKind_Runtime,
    ErrorKind_Count,
};
typedef uint8_t ErrorKind;
JSClassID errorClasses[ErrorKind_Count];
constexpr const char* kErrorNames[ErrorKind_Count] = {"CompileError", "LinkError", "RuntimeError"};

// The most elements that a table may have, as the JS API's implementation limits allow.
constexpr double kMaxTableElements = 10000000;

// The key of a value that an externref holds: its tag and the bits of its payload.
struct RefKey {
    int64_t tag;
    uint64_t bits;
};

// What the bindings of one runtime share: the store, and the values that externrefs hold.
struct WasmAgent {
    PrWasmStore* store;

    // The values that externrefs hold, in a script array whose index is the reference less one. The array is a root, so
    // each value lives as long as the runtime. `buckets` finds a value's reference by its key, open-addressed.
    JsCallback* PR_NULLABLE refs;
    RawArray<RefKey> refKeys;               // by reference less one
    RawArray<uint32_t> refBuckets;          // indices into refKeys, or kNoRef

    // The callables of host functions made from script functions, which `hosts` owns.
    RawArray<struct HostImport*> hosts;
};

constexpr uint32_t kNoRef = 0xffffffffu;

// A host function made from a script function: the function, which is a root, and its type.
struct HostImport {
    JsCallback* callback;
    const PrWasmFuncType* type;
};

// A memory's buffer as script sees it, which the memory's slot holds until the memory grows.
struct MemoryBuffer {
    JsCallback* buffer;
};

void memoryGrown(void* PR_NULLABLE, PrWasmEntity* entity) {
    PrWasmMemory* memory = prWasmEntityMemory(entity);
    if (memory == nullptr)
        return;
    // wasm-js-api-2/#refresh-the-memory-buffer: the old buffer is detached, and the next read of `buffer` makes a new
    // one.
    MemoryBuffer* held = static_cast<MemoryBuffer*>(prWasmMemorySlot(memory));
    if (held == nullptr)
        return;
    prWasmMemorySetSlot(memory, nullptr);
    if (held->buffer->runtime != nullptr)
        JS_DetachArrayBuffer(held->buffer->ctx, held->buffer->value);
    jsCallbackRelease(held->buffer);
    prMemoryFree(held);
}

void* makeAgent() {
    WasmAgent* agent = allocZeroed<WasmAgent>();
    PrWasmStoreOptions options = prWasmStoreOptionsDefault();
    options.grownFn = memoryGrown;
    // The runtime's engine is its store's, which holds it.
    PrWasmEngine* engine = prWasmEngineCreate();
    agent->store = prWasmStoreCreate(engine, &options);
    prWasmEngineRelease(engine);
    return agent;
}

void destroyAgent(void* value) {
    WasmAgent* agent = static_cast<WasmAgent*>(value);
    for (uint32_t i = 0; i < agent->hosts.count; ++i) {
        jsCallbackRelease(agent->hosts.data[i]->callback);
        prMemoryFree(agent->hosts.data[i]);
    }
    agent->hosts.reset();
    jsCallbackRelease(agent->refs);
    agent->refKeys.reset();
    agent->refBuckets.reset();
    prWasmStoreDestroy(agent->store);
    prMemoryFree(agent);
}

constexpr int kAgentKey = 0;

WasmAgent* agentOf(JSContext* ctx) {
    return static_cast<WasmAgent*>(jsRuntimeOwned(JS_GetRuntime(ctx), &kAgentKey, makeAgent, destroyAgent));
}

PrWasmStore* storeOf(JSContext* ctx) {
    return agentOf(ctx)->store;
}

PrWasmEngine* engineOf(JSContext* ctx) {
    return prWasmStoreEngine(storeOf(ctx));
}

// ---------------------------------------------------------------------------------------------------------------------
// Errors

// Throws a new error of `kind` with `message`, and returns JS_EXCEPTION.
JSValue throwError(JSContext* ctx, ErrorKind kind, PrStringView message) {
    JSValue error = JS_NewError(ctx);
    if (JS_IsException(error))
        return error;
    JSValue proto = JS_GetClassProto(ctx, errorClasses[kind]);
    JS_SetPrototype(ctx, error, proto);
    JS_FreeValue(ctx, proto);
    JS_DefinePropertyValueStr(ctx, error, "message", JS_NewStringLen(ctx, message.data != nullptr ? message.data : "",
        message.size), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    return JS_Throw(ctx, error);
}

// Throws the error for a trap: a RangeError for an exhausted stack, as script's own exhaustion throws, and otherwise a
// RuntimeError. A trap of a host function keeps the exception that the host threw.
JSValue throwTrap(JSContext* ctx, PrWasmTrap trap) {
    if (trap == PrWasmTrap_Host)
        return JS_EXCEPTION;
    if (trap == PrWasmTrap_Exhaustion)
        return JS_ThrowRangeError(ctx, "Maximum call stack size exceeded");
    return throwError(ctx, ErrorKind_Runtime, prWasmTrapMessage(trap));
}

// wasm-js-api-2/#exceptiondef-compileerror and the others: constructs an error of the kind that the magic names.
JSValue errorConstruct(JSContext* ctx, JSValueConst newTarget, int argc, JSValueConst* argv, int magic) {
    JSValue proto = JS_UNDEFINED;
    if (!JS_IsUndefined(newTarget)) {
        proto = JS_GetPropertyStr(ctx, newTarget, "prototype");
        if (JS_IsException(proto))
            return proto;
    }
    if (!JS_IsObject(proto)) {
        JS_FreeValue(ctx, proto);
        proto = JS_GetClassProto(ctx, errorClasses[magic]);
    }
    JSValue error = JS_NewError(ctx);
    JS_SetPrototype(ctx, error, proto);
    JS_FreeValue(ctx, proto);
    if (jsArgGiven(argc, argv, 0)) {
        JSValue message = JS_ToString(ctx, argv[0]);
        if (JS_IsException(message)) {
            JS_FreeValue(ctx, error);
            return message;
        }
        JS_DefinePropertyValueStr(ctx, error, "message", message, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    }
    if (argc > 1 && JS_IsObject(argv[1])) {
        JSAtom causeAtom = JS_NewAtom(ctx, "cause");
        int has = JS_HasProperty(ctx, argv[1], causeAtom);
        JS_FreeAtom(ctx, causeAtom);
        if (has > 0) {
            JSValue cause = JS_GetPropertyStr(ctx, argv[1], "cause");
            JS_DefinePropertyValueStr(ctx, error, "cause", cause, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        }
    }
    return error;
}

// Defines the error of `kind` on `ns`, as a NativeError constructor whose prototype inherits Error.prototype.
void defineError(JSContext* ctx, JSValueConst ns, ErrorKind kind) {
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue errorConstructor = JS_GetPropertyStr(ctx, global, "Error");
    JSValue errorProto = JS_GetPropertyStr(ctx, errorConstructor, "prototype");
    JS_FreeValue(ctx, global);

    JSValue proto = JS_NewObjectProto(ctx, errorProto);
    JSCFunctionType function = {.constructor_magic = errorConstruct};
    JSValue constructor = JS_NewCFunction3(ctx, function.generic, kErrorNames[kind], 1,
        JS_CFUNC_constructor_or_func_magic, kind, errorConstructor, 0);
    JS_SetConstructor(ctx, constructor, proto);
    JS_DefinePropertyValueStr(ctx, proto, "name", JS_NewString(ctx, kErrorNames[kind]),
        JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_DefinePropertyValueStr(ctx, proto, "message", JS_NewString(ctx, ""), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_SetClassProto(ctx, errorClasses[kind], proto);
    JS_DefinePropertyValueStr(ctx, ns, kErrorNames[kind], constructor, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_FreeValue(ctx, errorProto);
    JS_FreeValue(ctx, errorConstructor);
}

// ---------------------------------------------------------------------------------------------------------------------
// Values

// wasm-js-api-2/#tojsvalue and wasm-js-api-2/#towebassemblyvalue

JSValue wrapFunction(JSContext* ctx, PrWasmFunction* function);

uint64_t refKeyHash(RefKey key) {
    return (uint64_t(key.tag) * 0x9e3779b97f4a7c15ull) ^ (key.bits * 0xc2b2ae3d27d4eb4full);
}

RefKey refKeyOf(JSValueConst value) {
    RefKey key = {.tag = JS_VALUE_GET_TAG(value)};
    if (JS_VALUE_HAS_REF_COUNT(value)) {
        key.bits = uint64_t(uintptr_t(JS_VALUE_GET_PTR(value)));
    } else if (JS_VALUE_GET_TAG(value) == JS_TAG_FLOAT64) {
        double number = JS_VALUE_GET_FLOAT64(value);
        prMemCopy(&key.bits, &number, sizeof(number));
    } else {
        key.bits = uint64_t(uint32_t(JS_VALUE_GET_INT(value)));
    }
    return key;
}

// Returns the host value reference that holds `value`, which is not null, or zero if the agent's array could not grow.
PrWasmRef hostRefOf(JSContext* ctx, JSValueConst value) {
    WasmAgent* agent = agentOf(ctx);
    if (agent->refs == nullptr) {
        JSValue array = JS_NewArray(ctx);
        agent->refs = jsCallbackCreate(ctx, array, JS_UNDEFINED);
        JS_FreeValue(ctx, array);
        if (agent->refs == nullptr)
            return 0;
    }
    RefKey key = refKeyOf(value);
    uint64_t hash = refKeyHash(key);
    RawArray<uint32_t>& buckets = agent->refBuckets;
    if (buckets.count != 0) {
        for (uint32_t at = uint32_t(hash) & (buckets.count - 1);; at = (at + 1) & (buckets.count - 1)) {
            uint32_t index = buckets.data[at];
            if (index == kNoRef)
                break;
            const RefKey& found = agent->refKeys.data[index];
            if (found.tag == key.tag && found.bits == key.bits)
                return prWasmRefFromHost(index);
        }
    }
    uint32_t index = agent->refKeys.count;
    if (JS_SetPropertyUint32(ctx, agent->refs->value, index, JS_DupValue(ctx, value)) < 0)
        return 0;
    agent->refKeys.push(key);
    if (agent->refKeys.count * 2 > buckets.count) {
        uint32_t size = buckets.count == 0 ? 64 : buckets.count * 2;
        buckets.reset();
        buckets.resize(size);
        prMemFill(buckets.data, 0xff, size_t(size) * sizeof(uint32_t));
        for (uint32_t i = 0; i < agent->refKeys.count; ++i) {
            uint32_t at = uint32_t(refKeyHash(agent->refKeys.data[i])) & (size - 1);
            while (buckets.data[at] != kNoRef)
                at = (at + 1) & (size - 1);
            buckets.data[at] = i;
        }
    } else {
        uint32_t at = uint32_t(hash) & (buckets.count - 1);
        while (buckets.data[at] != kNoRef)
            at = (at + 1) & (buckets.count - 1);
        buckets.data[at] = index;
    }
    return prWasmRefFromHost(index);
}

PrWasmObject* PR_NULLABLE objectOf(JSValueConst value) {
    return static_cast<PrWasmObject*>(JS_GetOpaque(value, objectClass));
}

void objectFinalizer(JSRuntime*, JSValue value) {
    PrWasmObject* object = objectOf(value);
    if (object != nullptr && prWasmObjectSlot(object) == JS_VALUE_GET_PTR(value))
        prWasmObjectSetSlot(object, nullptr);
}

// A GC object's object refuses every change, and has no properties.
int objectRefuses(JSContext* ctx) {
    JS_ThrowTypeError(ctx, "The object is a WebAssembly GC object, which has no properties to change");
    return -1;
}

int objectGetOwnProperty(JSContext*, JSPropertyDescriptor*, JSValueConst, JSAtom) {
    return 0;
}

int objectOwnPropertyNames(JSContext*, JSPropertyEnum** table, uint32_t* count, JSValueConst) {
    *table = nullptr;
    *count = 0;
    return 0;
}

int objectDelete(JSContext* ctx, JSValueConst, JSAtom) {
    return objectRefuses(ctx);
}

int objectDefine(JSContext* ctx, JSValueConst, JSAtom, JSValueConst, JSValueConst, JSValueConst, int) {
    return objectRefuses(ctx);
}

int objectSet(JSContext* ctx, JSValueConst, JSAtom, JSValueConst, JSValueConst, int) {
    return objectRefuses(ctx);
}

constexpr JSClassExoticMethods kObjectExotic = {
    .get_own_property = objectGetOwnProperty,
    .get_own_property_names = objectOwnPropertyNames,
    .delete_property = objectDelete,
    .define_own_property = objectDefine,
    .set_property = objectSet,
};

// Returns the GC object's object, which is the same object while it lives: one of no prototype, which is not
// extensible.
JSValue wrapObject(JSContext* ctx, PrWasmObject* object) {
    if (void* held = prWasmObjectSlot(object))
        return JS_DupValue(ctx, JS_MKPTR(JS_TAG_OBJECT, held));
    JSValue value = JS_NewObjectProtoClass(ctx, JS_NULL, objectClass);
    if (JS_IsException(value))
        return value;
    JS_SetOpaque(value, object);
    JS_PreventExtensions(ctx, value);
    prWasmObjectSetSlot(object, JS_VALUE_GET_PTR(value));
    return value;
}

// The value of a reference of the any or the extern hierarchy (wasm-js-api-2/#tojsvalue).
JSValue refToJs(JSContext* ctx, PrWasmRef ref) {
    if (ref == 0)
        return JS_NULL;
    if (prWasmRefIsI31(ref))
        return JS_NewInt32(ctx, prWasmRefI31(ref));
    if (PrWasmObject* object = prWasmRefObject(ref))
        return wrapObject(ctx, object);
    return JS_GetPropertyUint32(ctx, agentOf(ctx)->refs->value, uint32_t(prWasmRefHost(ref)));
}

// The reference of the any and the extern hierarchies that holds `value`, which is not null
// (wasm-js-api-2/#towebassemblyvalue), or zero if the agent's array could not grow.
PrWasmRef refOf(JSContext* ctx, JSValueConst value) {
    if (JS_VALUE_GET_TAG(value) == JS_TAG_INT) {
        int32_t number = JS_VALUE_GET_INT(value);
        if (number >= -1073741824 && number <= 1073741823)
            return prWasmRefFromI31(number);
    } else if (JS_VALUE_GET_TAG(value) == JS_TAG_FLOAT64) {
        double number = JS_VALUE_GET_FLOAT64(value);
        if (number >= -1073741824.0 && number <= 1073741823.0 && prF64Trunc(number) == number &&
                !(number == 0 && prF64SignBit(number)))
            return prWasmRefFromI31(int32_t(number));
    }
    if (PrWasmObject* object = objectOf(value))
        return prWasmRefFromObject(object);
    return hostRefOf(ctx, value);
}

JSValue toJs(JSContext* ctx, PrWasmValueType type, PrWasmValue value) {
    switch (type) {
        case PrWasmValueType_I32:
            return JS_NewInt32(ctx, value.int32);
        case PrWasmValueType_I64:
            return JS_NewBigInt64(ctx, value.int64);
        case PrWasmValueType_F32:
            return JS_NewFloat64(ctx, double(value.float32));
        case PrWasmValueType_F64:
            return JS_NewFloat64(ctx, value.float64);
        default:
            if (!prWasmValueTypeIsReference(type))
                return JS_ThrowTypeError(ctx, "Unsupported value type");
            if (prWasmHeapTypeTop(engineOf(ctx), prWasmRefTypeHeap(type)) == PrWasmHeapType_Func)
                return value.funcRef != nullptr ? wrapFunction(ctx, value.funcRef) : JS_NULL;
            return refToJs(ctx, value.ref);
    }
}

PrWasmFunction* PR_NULLABLE functionOf(JSValueConst value) {
    return static_cast<PrWasmFunction*>(JS_GetOpaque(value, functionClass));
}

// Converts `input` to a reference of `type`, by the type's hierarchy: an exported function of a function type, any
// value for an extern type, and a value whose reference matches the type for an any type. Null is a value only of a
// nullable type, and the only value of a bottom type.
bool toWasmRef(JSContext* ctx, JSValueConst input, PrWasmValueType type, PrWasmValue* out) {
    if (!prWasmValueTypeIsReference(type)) {
        JS_ThrowTypeError(ctx, "Unsupported value type");
        return false;
    }
    PrWasmEngine* engine = engineOf(ctx);
    PrWasmHeapType heap = prWasmRefTypeHeap(type);
    if (JS_IsNull(input)) {
        if (prWasmRefTypeIsNullable(type))
            return true;
        JS_ThrowTypeError(ctx, "The value is null, which the type does not allow");
        return false;
    }
    switch (prWasmHeapTypeTop(engine, heap)) {
        case PrWasmHeapType_Func: {
            out->funcRef = functionOf(input);
            const PrWasmFuncType* expected = prWasmHeapTypeFuncType(engine, heap);
            if (out->funcRef == nullptr || heap == PrWasmHeapType_NoFunc ||
                    (expected != nullptr && !prWasmFuncTypeMatches(prWasmFunctionType(out->funcRef), expected))) {
                JS_ThrowTypeError(ctx, "Expected a WebAssembly function of the type");
                return false;
            }
            return true;
        }
        case PrWasmHeapType_Extern:
            if (heap == PrWasmHeapType_NoExtern) {
                JS_ThrowTypeError(ctx, "Expected null");
                return false;
            }
            out->ref = refOf(ctx, input);
            return out->ref != 0;
        case PrWasmHeapType_Any:
            out->ref = refOf(ctx, input);
            if (out->ref == 0)
                return false;
            if (!prWasmRefMatches(engine, out->ref, type)) {
                JS_ThrowTypeError(ctx, "The value is not of the type");
                return false;
            }
            return true;
        default:
            JS_ThrowTypeError(ctx, "Unsupported reference type");
            return false;
    }
}

// Converts `input` to a value of `type`. Returns false, with an exception pending, if it does not convert.
bool toWasm(JSContext* ctx, JSValueConst input, PrWasmValueType type, PrWasmValue* out) {
    *out = {};
    switch (type) {
        case PrWasmValueType_I32:
            return JS_ToInt32(ctx, &out->int32, input) >= 0;
        case PrWasmValueType_I64:
            return JS_ToBigInt64(ctx, &out->int64, input) >= 0;
        case PrWasmValueType_F32: {
            double number = 0;
            if (JS_ToFloat64(ctx, &number, input) < 0)
                return false;
            out->float32 = float(number);
            return true;
        }
        case PrWasmValueType_F64:
            return JS_ToFloat64(ctx, &out->float64, input) >= 0;
        default:
            return toWasmRef(ctx, input, type, out);
    }
}

// The value of a table's or a global's type when none is given (wasm-js-api-2/#defaultvalue).
bool defaultValue(JSContext* ctx, PrWasmValueType type, PrWasmValue* out) {
    *out = {};
    if (type == PrWasmValueType_ExternRef)
        return toWasm(ctx, JS_UNDEFINED, type, out);
    return true;
}

// Reads a value type's name, as a descriptor's `value` or `element` names it. Returns None for a name that is no type.
PrWasmValueType valueTypeFromName(PrStringView name, bool references) {
    if (references) {
        if (name == "anyfunc" || name == "funcref")
            return PrWasmValueType_FuncRef;
        if (name == "externref")
            return PrWasmValueType_ExternRef;
        return PrWasmValueType_None;
    }
    if (name == "i32")
        return PrWasmValueType_I32;
    if (name == "i64")
        return PrWasmValueType_I64;
    if (name == "f32")
        return PrWasmValueType_F32;
    if (name == "f64")
        return PrWasmValueType_F64;
    return valueTypeFromName(name, true);
}

// ---------------------------------------------------------------------------------------------------------------------
// Exported functions (wasm-js-api-2/#exported-function)

// wasm-js-api-2/#exported-function: calls the function with the arguments converted to its parameters, and returns its
// results: undefined for none, the value for one, and an array for more.
JSValue callFunction(JSContext* ctx, JSValueConst functionObject, JSValueConst, int argc, JSValueConst* argv, int flags) {
    if ((flags & JS_CALL_FLAG_CONSTRUCTOR) != 0)
        return JS_ThrowTypeError(ctx, "WebAssembly function is not a constructor");
    PrWasmFunction* function = functionOf(functionObject);
    if (function == nullptr)
        return JS_ThrowTypeError(ctx, "Illegal invocation");
    const PrWasmFuncType* type = prWasmFunctionType(function);
    uint32_t params = prWasmFuncTypeParamCount(type);
    uint32_t results = prWasmFuncTypeResultCount(type);
    uint32_t width = params > results ? params : results;
    PrWasmValue local[16];
    PrWasmValue* values = local;
    if (width > countOf(local))
        values = static_cast<PrWasmValue*>(prMemoryAlloc(size_t(width) * sizeof(PrWasmValue)));
    JSValue result = JS_UNDEFINED;
    bool converted = true;
    for (uint32_t i = 0; i < params && converted; ++i)
        converted = toWasm(ctx, int(i) < argc ? argv[i] : JS_UNDEFINED, prWasmFuncTypeParam(type, i), &values[i]);
    if (!converted) {
        result = JS_EXCEPTION;
    } else if (PrWasmTrap trap = prWasmFunctionCall(storeOf(ctx), function, values); trap != PrWasmTrap_None) {
        result = throwTrap(ctx, trap);
    } else if (results == 1) {
        result = toJs(ctx, prWasmFuncTypeResult(type, 0), values[0]);
    } else if (results > 1) {
        result = JS_NewArray(ctx);
        for (uint32_t i = 0; i < results; ++i)
            JS_SetPropertyUint32(ctx, result, i, toJs(ctx, prWasmFuncTypeResult(type, i), values[i]));
    }
    if (values != local)
        prMemoryFree(values);
    return result;
}

void functionFinalizer(JSRuntime*, JSValue object) {
    PrWasmFunction* function = functionOf(object);
    if (function != nullptr && prWasmFunctionSlot(function) == JS_VALUE_GET_PTR(object))
        prWasmFunctionSetSlot(function, nullptr);
}

// Returns the function's object, which is the same object while it lives.
JSValue wrapFunction(JSContext* ctx, PrWasmFunction* function) {
    if (void* held = prWasmFunctionSlot(function))
        return JS_DupValue(ctx, JS_MKPTR(JS_TAG_OBJECT, held));
    JSValue object = JS_NewObjectClass(ctx, functionClass);
    if (JS_IsException(object))
        return object;
    JS_SetOpaque(object, function);
    const PrWasmFuncType* type = prWasmFunctionType(function);
    JS_DefinePropertyValueStr(ctx, object, "length", JS_NewUint32(ctx, prWasmFuncTypeParamCount(type)),
        JS_PROP_CONFIGURABLE);
    char name[16];
    PrRawString text = prRawStringNull();
    prRawStringAppendU64(&text, prWasmFunctionIndex(function), 10);
    PrStringView view = prRawStringView(&text);
    prMemCopy(name, view.data, view.size);
    JS_DefinePropertyValueStr(ctx, object, "name", JS_NewStringLen(ctx, name, view.size), JS_PROP_CONFIGURABLE);
    prRawStringReset(&text);
    prWasmFunctionSetSlot(function, JS_VALUE_GET_PTR(object));
    return object;
}

// Calls a script function that an instance imported, with the call's arguments converted to script values, and converts
// what it returns to the function's results.
bool callHost(void* PR_NULLABLE context, PrWasmFunction*, PrWasmValue* values) {
    HostImport* host = static_cast<HostImport*>(context);
    JSContext* ctx = host->callback->ctx;
    uint32_t params = prWasmFuncTypeParamCount(host->type);
    uint32_t results = prWasmFuncTypeResultCount(host->type);
    RawArray<JSValue> arguments{};
    bool ok = true;
    for (uint32_t i = 0; i < params; ++i) {
        JSValue argument = toJs(ctx, prWasmFuncTypeParam(host->type, i), values[i]);
        ok = ok && !JS_IsException(argument);
        arguments.push(argument);
    }
    JSValue result = JS_EXCEPTION;
    if (ok)
        result = jsCallbackCall(host->callback, nullptr, JS_UNDEFINED, int(params), arguments.data);
    for (uint32_t i = 0; i < arguments.count; ++i)
        JS_FreeValue(ctx, arguments.data[i]);
    arguments.reset();
    if (JS_IsException(result))
        return false;
    if (results == 1) {
        ok = toWasm(ctx, result, prWasmFuncTypeResult(host->type, 0), &values[0]);
    } else if (results > 1) {
        // An iterable of exactly as many values as the results.
        RawArray<JSValue> items{};
        ok = jsSequence(ctx, result, [&](JSValue item) {
            items.push(item);
            return true;
        });
        if (ok && items.count != results) {
            JS_ThrowTypeError(ctx, "Expected %u results", results);
            ok = false;
        }
        for (uint32_t i = 0; ok && i < results; ++i)
            ok = toWasm(ctx, items.data[i], prWasmFuncTypeResult(host->type, i), &values[i]);
        for (uint32_t i = 0; i < items.count; ++i)
            JS_FreeValue(ctx, items.data[i]);
        items.reset();
    }
    JS_FreeValue(ctx, result);
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Modules (wasm-js-api-2/#modules)

const PrWasmModule* PR_NULLABLE moduleOf(JSContext* ctx, JSValueConst value) {
    return jsValueOf<const PrWasmModule>(ctx, value, moduleClass, "WebAssembly.Module");
}

// Compiles the BufferSource `bytes` into a module. Returns null, with a TypeError or a CompileError pending, if it does
// not compile.
const PrWasmModule* PR_NULLABLE compile(JSContext* ctx, JSValueConst bytes) {
    const uint8_t* data = nullptr;
    size_t size = 0;
    if (!jsBufferSource(ctx, bytes, &data, &size)) {
        JS_ThrowTypeError(ctx, "Expected a BufferSource");
        return nullptr;
    }
    const PrWasmModule* module = nullptr;
    PrRawString error = prRawStringNull();
    PrStatus status = prWasmModuleCreate(engineOf(ctx), {data, size}, &module, &error);
    if (status != PrStatus_Ok)
        throwError(ctx, ErrorKind_Compile, prRawStringView(&error));
    prRawStringReset(&error);
    return module;
}

JSValue wrapModule(JSContext* ctx, const PrWasmModule* module) {
    JSValue object = jsWrap(ctx, moduleClass, JS_UNDEFINED, const_cast<PrWasmModule*>(module), true);
    if (JS_IsException(object))
        prWasmModuleRelease(module);
    return object;
}

void moduleFinalizer(JSRuntime* runtime, JSValue object) {
    jsFinalize<PrWasmModule>(runtime, object, moduleClass, [](PrWasmModule* module) { prWasmModuleRelease(module); });
}

JSValue moduleConstruct(JSContext* ctx, JSValueConst newTarget, int argc, JSValueConst* argv) {
    if (!jsArgCount(ctx, argc, 1))
        return JS_EXCEPTION;
    const PrWasmModule* module = compile(ctx, argv[0]);
    if (module == nullptr)
        return JS_EXCEPTION;
    return jsConstructed(ctx, newTarget, wrapModule(ctx, module));
}

const char* kindName(PrWasmExternKind kind) {
    switch (kind) {
        case PrWasmExternKind_Function:
            return "function";
        case PrWasmExternKind_Table:
            return "table";
        case PrWasmExternKind_Memory:
            return "memory";
        default:
            return "global";
    }
}

// wasm-js-api-2/#dom-module-exports and wasm-js-api-2/#dom-module-imports, selected by the magic.
JSValue moduleDescriptors(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
    if (!jsArgCount(ctx, argc, 1))
        return JS_EXCEPTION;
    const PrWasmModule* module = moduleOf(ctx, argv[0]);
    if (module == nullptr)
        return JS_EXCEPTION;
    JSValue array = JS_NewArray(ctx);
    uint32_t count = magic == 0 ? prWasmModuleExportCount(module) : prWasmModuleImportCount(module);
    for (uint32_t i = 0; i < count; ++i) {
        JSValue descriptor = JS_NewObject(ctx);
        if (magic == 0) {
            PrWasmExport exported = prWasmModuleExport(module, i);
            JS_SetPropertyStr(ctx, descriptor, "name", jsNewStringView(ctx, exported.name));
            JS_SetPropertyStr(ctx, descriptor, "kind", JS_NewString(ctx, kindName(exported.type.kind)));
        } else {
            PrWasmImport imported = prWasmModuleImport(module, i);
            JS_SetPropertyStr(ctx, descriptor, "module", jsNewStringView(ctx, imported.module));
            JS_SetPropertyStr(ctx, descriptor, "name", jsNewStringView(ctx, imported.name));
            JS_SetPropertyStr(ctx, descriptor, "kind", JS_NewString(ctx, kindName(imported.type.kind)));
        }
        JS_SetPropertyUint32(ctx, array, i, descriptor);
    }
    return array;
}

// wasm-js-api-2/#dom-module-customsections
JSValue moduleCustomSections(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (!jsArgCount(ctx, argc, 2))
        return JS_EXCEPTION;
    const PrWasmModule* module = moduleOf(ctx, argv[0]);
    StringArgument name = {ctx};
    if (module == nullptr || !name.read(argv[1]))
        return JS_EXCEPTION;
    JSValue array = JS_NewArray(ctx);
    uint32_t found = 0;
    for (uint32_t i = 0; i < prWasmModuleCustomSectionCount(module); ++i) {
        PrWasmCustomSection section = prWasmModuleCustomSection(module, i);
        if (section.name != name.value())
            continue;
        JSValue buffer = JS_NewArrayBufferCopy(ctx, section.contents.data, section.contents.size);
        JS_SetPropertyUint32(ctx, array, found++, buffer);
    }
    return array;
}

// ---------------------------------------------------------------------------------------------------------------------
// Memories (wasm-js-api-2/#memories)

PrWasmMemory* PR_NULLABLE memoryOf(JSContext* ctx, JSValueConst value) {
    return jsThis<PrWasmMemory>(ctx, value, memoryClass);
}

JSValue wrapMemory(JSContext* ctx, PrWasmMemory* memory) {
    return jsWrap(ctx, memoryClass, JS_UNDEFINED, memory, false);
}

// Converts an address or a size of `address`'s type, as 64-bit addresses extend the API: a Number with [EnforceRange]
// for i32, and a BigInt for i64. Returns false, with an exception pending, if it does not convert.
bool readAddressValue(JSContext* ctx, JSValueConst value, PrWasmAddress address, double* out) {
    if (address == PrWasmAddress_I32)
        return jsEnforceRange(ctx, value, 0, 4294967295.0, out);
    if (!JS_IsBigInt(value)) {
        JS_ThrowTypeError(ctx, "Expected a BigInt");
        return false;
    }
    int64_t number = 0;
    if (JS_ToBigInt64(ctx, &number, value) < 0)
        return false;
    if (number < 0) {
        JS_ThrowTypeError(ctx, "Expected an unsigned value");
        return false;
    }
    *out = double(number);
    return true;
}

// Returns an address or a size of `address`'s type as a script value.
JSValue addressValue(JSContext* ctx, uint64_t value, PrWasmAddress address) {
    return address == PrWasmAddress_I32 ? JS_NewUint32(ctx, uint32_t(value)) : JS_NewBigUint64(ctx, value);
}

// Reads the limits of a memory's or a table's descriptor, `initial` and `maximum` as addresses of `address`'s type,
// each at most `largest`. Returns false, with an exception pending, if they do not convert or are out of range.
bool readLimits(JSContext* ctx, JSValueConst descriptor, PrWasmAddress address, double largest, PrWasmLimits* limits) {
    JSValue initial = JS_GetPropertyStr(ctx, descriptor, "initial");
    if (JS_IsException(initial))
        return false;
    double min = 0;
    bool ok = true;
    if (JS_IsUndefined(initial)) {
        JS_ThrowTypeError(ctx, "Missing required member initial");
        ok = false;
    } else {
        ok = readAddressValue(ctx, initial, address, &min);
    }
    JS_FreeValue(ctx, initial);
    if (!ok)
        return false;
    JSValue maximum = JS_GetPropertyStr(ctx, descriptor, "maximum");
    if (JS_IsException(maximum))
        return false;
    double max = 0;
    limits->hasMax = !JS_IsUndefined(maximum);
    if (limits->hasMax)
        ok = readAddressValue(ctx, maximum, address, &max);
    JS_FreeValue(ctx, maximum);
    if (!ok)
        return false;
    if (min > largest || (limits->hasMax && max > largest)) {
        JS_ThrowRangeError(ctx, "Limits are past the largest size");
        return false;
    }
    if (limits->hasMax && max < min) {
        JS_ThrowRangeError(ctx, "The maximum is below the initial size");
        return false;
    }
    limits->min = uint64_t(min);
    limits->max = uint64_t(max);
    return true;
}

// Reads a descriptor's `address`, i32 if it is not given.
bool readAddress(JSContext* ctx, JSValueConst descriptor, PrWasmAddress* out) {
    StringArgument address = {ctx};
    bool given = false;
    if (!jsDictString(ctx, descriptor, "address", &address, &given))
        return false;
    *out = PrWasmAddress_I32;
    if (!given || address.value() == "i32")
        return true;
    if (address.value() == "i64") {
        *out = PrWasmAddress_I64;
        return true;
    }
    JS_ThrowTypeError(ctx, "Unknown address type");
    return false;
}

JSValue memoryConstruct(JSContext* ctx, JSValueConst newTarget, int argc, JSValueConst* argv) {
    if (!jsArgCount(ctx, argc, 1))
        return JS_EXCEPTION;
    if (!JS_IsObject(argv[0]))
        return JS_ThrowTypeError(ctx, "Expected a memory descriptor");
    PrWasmLimits limits = {};
    PrWasmAddress address = PrWasmAddress_I32;
    bool shared = false;
    if (!readAddress(ctx, argv[0], &address) || !readLimits(ctx, argv[0], address, kPrWasmMaxPages, &limits) ||
            !jsDictBool(ctx, argv[0], "shared", &shared))
        return JS_EXCEPTION;
    if (address != PrWasmAddress_I32)
        return JS_ThrowTypeError(ctx, "64-bit memories are not supported");
    if (shared)
        return JS_ThrowTypeError(ctx, "Shared memories are not supported");
    PrWasmMemory* memory = prWasmMemoryCreate(storeOf(ctx), limits);
    return jsConstructed(ctx, newTarget, wrapMemory(ctx, memory));
}

// wasm-js-api-2/#dom-memory-buffer: the memory's bytes, as one ArrayBuffer until the memory grows.
JSValue memoryBuffer(JSContext* ctx, JSValueConst memoryObject) {
    PrWasmMemory* memory = memoryOf(ctx, memoryObject);
    if (memory == nullptr)
        return JS_EXCEPTION;
    if (MemoryBuffer* held = static_cast<MemoryBuffer*>(prWasmMemorySlot(memory)))
        return JS_DupValue(ctx, held->buffer->value);
    static uint8_t empty;
    uint8_t* data = prWasmMemoryData(memory);
    size_t size = size_t(prWasmMemorySize(memory));
    JSValue buffer = JS_NewArrayBuffer(ctx, data != nullptr ? data : &empty, size, 0, nullptr, nullptr, false);
    if (JS_IsException(buffer))
        return buffer;
    JsCallback* callback = jsCallbackCreate(ctx, buffer, JS_UNDEFINED);
    if (callback != nullptr) {
        MemoryBuffer* held = allocZeroed<MemoryBuffer>();
        held->buffer = callback;
        prWasmMemorySetSlot(memory, held);
    }
    return buffer;
}

JSValue memoryGrow(JSContext* ctx, JSValueConst memoryObject, int argc, JSValueConst* argv) {
    PrWasmMemory* memory = memoryOf(ctx, memoryObject);
    double delta = 0;
    if (memory == nullptr || !jsArgCount(ctx, argc, 1) || !jsEnforceRange(ctx, argv[0], 0, 4294967295.0, &delta))
        return JS_EXCEPTION;
    uint64_t old = 0;
    if (!prWasmMemoryGrow(memory, uint64_t(delta), &old))
        return JS_ThrowRangeError(ctx, "The memory cannot grow past its maximum");
    return JS_NewFloat64(ctx, double(old));
}

// ---------------------------------------------------------------------------------------------------------------------
// Tables (wasm-js-api-2/#tables)

PrWasmTable* PR_NULLABLE tableOf(JSContext* ctx, JSValueConst value) {
    return jsThis<PrWasmTable>(ctx, value, tableClass);
}

JSValue wrapTable(JSContext* ctx, PrWasmTable* table) {
    return jsWrap(ctx, tableClass, JS_UNDEFINED, table, false);
}

// Reads the value that the optional argument `index` gives, or the default value of `type` if it is not given. An
// undefined argument is not given.
bool readElement(JSContext* ctx, PrWasmValueType type, int argc, JSValueConst* argv, int index, PrWasmValue* out) {
    if (jsArgGiven(argc, argv, index))
        return toWasm(ctx, argv[index], type, out);
    return defaultValue(ctx, type, out);
}

JSValue tableConstruct(JSContext* ctx, JSValueConst newTarget, int argc, JSValueConst* argv) {
    if (!jsArgCount(ctx, argc, 1))
        return JS_EXCEPTION;
    if (!JS_IsObject(argv[0]))
        return JS_ThrowTypeError(ctx, "Expected a table descriptor");
    PrWasmAddress address = PrWasmAddress_I32;
    if (!readAddress(ctx, argv[0], &address))
        return JS_EXCEPTION;
    StringArgument element = {ctx};
    bool given = false;
    if (!jsDictString(ctx, argv[0], "element", &element, &given))
        return JS_EXCEPTION;
    if (!given)
        return JS_ThrowTypeError(ctx, "Missing required member element");
    PrWasmTableType type = {.element = valueTypeFromName(element.value(), true), .address = address};
    if (type.element == PrWasmValueType_None)
        return JS_ThrowTypeError(ctx, "Unknown element type");
    if (!readLimits(ctx, argv[0], address, kMaxTableElements, &type.limits))
        return JS_EXCEPTION;
    PrWasmValue initial = {};
    if (!readElement(ctx, type.element, argc, argv, 1, &initial))
        return JS_EXCEPTION;
    PrWasmTable* table = prWasmTableCreate(storeOf(ctx), type, initial);
    return jsConstructed(ctx, newTarget, wrapTable(ctx, table));
}

JSValue tableLength(JSContext* ctx, JSValueConst tableObject) {
    PrWasmTable* table = tableOf(ctx, tableObject);
    if (table == nullptr)
        return JS_EXCEPTION;
    return addressValue(ctx, prWasmTableSize(table), prWasmTableType(table).address);
}

// Reads argument 0 as an index of `table`. Throws a RangeError past its end.
bool readTableIndex(JSContext* ctx, PrWasmTable* table, int argc, JSValueConst* argv, uint32_t* index) {
    double value = 0;
    if (!jsArgCount(ctx, argc, 1) || !readAddressValue(ctx, argv[0], prWasmTableType(table).address, &value))
        return false;
    if (value >= prWasmTableSize(table)) {
        JS_ThrowRangeError(ctx, "Index is past the end of the table");
        return false;
    }
    *index = uint32_t(value);
    return true;
}

JSValue tableGet(JSContext* ctx, JSValueConst tableObject, int argc, JSValueConst* argv) {
    PrWasmTable* table = tableOf(ctx, tableObject);
    uint32_t index = 0;
    if (table == nullptr || !readTableIndex(ctx, table, argc, argv, &index))
        return JS_EXCEPTION;
    return toJs(ctx, prWasmTableType(table).element, prWasmTableElement(table, index));
}

JSValue tableSet(JSContext* ctx, JSValueConst tableObject, int argc, JSValueConst* argv) {
    PrWasmTable* table = tableOf(ctx, tableObject);
    uint32_t index = 0;
    PrWasmValue value = {};
    if (table == nullptr || !readTableIndex(ctx, table, argc, argv, &index))
        return JS_EXCEPTION;
    // An undefined value is a value to convert, which a funcref table rejects, and only a missing one is the default.
    PrWasmValueType element = prWasmTableType(table).element;
    bool converted = argc > 1 ? toWasm(ctx, argv[1], element, &value) : defaultValue(ctx, element, &value);
    if (!converted)
        return JS_EXCEPTION;
    prWasmTableSetElement(storeOf(ctx), table, index, value);
    return JS_UNDEFINED;
}

JSValue tableGrow(JSContext* ctx, JSValueConst tableObject, int argc, JSValueConst* argv) {
    PrWasmTable* table = tableOf(ctx, tableObject);
    double delta = 0;
    PrWasmValue value = {};
    if (table == nullptr || !jsArgCount(ctx, argc, 1) ||
            !readAddressValue(ctx, argv[0], prWasmTableType(table).address, &delta) ||
            !readElement(ctx, prWasmTableType(table).element, argc, argv, 1, &value))
        return JS_EXCEPTION;
    uint32_t old = 0;
    if (delta > 4294967295.0 || !prWasmTableGrow(storeOf(ctx), table, uint32_t(delta), value, &old))
        return JS_ThrowRangeError(ctx, "The table cannot grow past its maximum");
    return addressValue(ctx, old, prWasmTableType(table).address);
}

// ---------------------------------------------------------------------------------------------------------------------
// Globals (wasm-js-api-2/#globals)

PrWasmGlobal* PR_NULLABLE globalOf(JSContext* ctx, JSValueConst value) {
    return jsThis<PrWasmGlobal>(ctx, value, globalClass);
}

JSValue wrapGlobal(JSContext* ctx, PrWasmGlobal* global) {
    return jsWrap(ctx, globalClass, JS_UNDEFINED, global, false);
}

JSValue globalConstruct(JSContext* ctx, JSValueConst newTarget, int argc, JSValueConst* argv) {
    if (!jsArgCount(ctx, argc, 1))
        return JS_EXCEPTION;
    if (!JS_IsObject(argv[0]))
        return JS_ThrowTypeError(ctx, "Expected a global descriptor");
    PrWasmGlobalType type = {};
    StringArgument name = {ctx};
    bool given = false;
    if (!jsDictBool(ctx, argv[0], "mutable", &type.isMutable) || !jsDictString(ctx, argv[0], "value", &name, &given))
        return JS_EXCEPTION;
    if (!given)
        return JS_ThrowTypeError(ctx, "Missing required member value");
    type.value = valueTypeFromName(name.value(), false);
    if (type.value == PrWasmValueType_None)
        return JS_ThrowTypeError(ctx, "Unknown value type");
    PrWasmValue value = {};
    if (!readElement(ctx, type.value, argc, argv, 1, &value))
        return JS_EXCEPTION;
    PrWasmGlobal* global = prWasmGlobalCreate(storeOf(ctx), type, &value);
    return jsConstructed(ctx, newTarget, wrapGlobal(ctx, global));
}

JSValue globalValueGet(JSContext* ctx, JSValueConst globalObject) {
    PrWasmGlobal* global = globalOf(ctx, globalObject);
    if (global == nullptr)
        return JS_EXCEPTION;
    PrWasmValue value = {};
    prWasmGlobalValue(global, &value);
    return toJs(ctx, prWasmGlobalType(global).value, value);
}

JSValue globalValueOf(JSContext* ctx, JSValueConst globalObject, int, JSValueConst*) {
    return globalValueGet(ctx, globalObject);
}

JSValue globalValueSet(JSContext* ctx, JSValueConst globalObject, JSValueConst input) {
    PrWasmGlobal* global = globalOf(ctx, globalObject);
    if (global == nullptr)
        return JS_EXCEPTION;
    PrWasmGlobalType type = prWasmGlobalType(global);
    if (!type.isMutable)
        return JS_ThrowTypeError(ctx, "The global is immutable");
    PrWasmValue value = {};
    if (!toWasm(ctx, input, type.value, &value))
        return JS_EXCEPTION;
    prWasmGlobalSetValue(storeOf(ctx), global, &value);
    return JS_UNDEFINED;
}

// ---------------------------------------------------------------------------------------------------------------------
// Instances (wasm-js-api-2/#instances)

PrWasmInstance* PR_NULLABLE instanceOf(JSContext* ctx, JSValueConst value) {
    return jsThis<PrWasmInstance>(ctx, value, instanceClass);
}

// wasm-js-api-2/#read-the-imports: resolves each import of `module` in `imports` into `externs`. Returns false, with a
// TypeError or a LinkError pending, if an import is missing or of the wrong kind.
bool readImports(JSContext* ctx, const PrWasmModule* module, JSValueConst imports, RawArray<PrWasmExtern>* externs) {
    uint32_t count = prWasmModuleImportCount(module);
    if (count != 0 && !JS_IsObject(imports)) {
        JS_ThrowTypeError(ctx, "The module has imports, and the import object is not an object");
        return false;
    }
    PrWasmStore* store = storeOf(ctx);
    for (uint32_t i = 0; i < count; ++i) {
        PrWasmImport imported = prWasmModuleImport(module, i);
        JSValue moduleName = jsNewStringView(ctx, imported.module);
        JSAtom moduleAtom = JS_ValueToAtom(ctx, moduleName);
        JS_FreeValue(ctx, moduleName);
        JSValue object = JS_GetProperty(ctx, imports, moduleAtom);
        JS_FreeAtom(ctx, moduleAtom);
        if (JS_IsException(object))
            return false;
        if (!JS_IsObject(object)) {
            JS_FreeValue(ctx, object);
            JS_ThrowTypeError(ctx, "Import module is not an object");
            return false;
        }
        JSValue fieldName = jsNewStringView(ctx, imported.name);
        JSAtom fieldAtom = JS_ValueToAtom(ctx, fieldName);
        JS_FreeValue(ctx, fieldName);
        JSValue value = JS_GetProperty(ctx, object, fieldAtom);
        JS_FreeAtom(ctx, fieldAtom);
        JS_FreeValue(ctx, object);
        if (JS_IsException(value))
            return false;

        PrWasmExtern resolved = {.kind = imported.type.kind};
        bool ok = true;
        switch (imported.type.kind) {
            case PrWasmExternKind_Function:
                if (!JS_IsFunction(ctx, value)) {
                    throwError(ctx, ErrorKind_Link, "Imported function is not callable");
                    ok = false;
                } else if (PrWasmFunction* function = functionOf(value)) {
                    resolved.function = function;
                } else {
                    JsCallback* callback = jsCallbackCreate(ctx, value, JS_UNDEFINED);
                    ok = callback != nullptr;
                    if (ok) {
                        HostImport* host = allocZeroed<HostImport>();
                        host->callback = callback;
                        resolved.function = prWasmFunctionCreateHost(store, imported.type.function, 0, callHost, host);
                        host->type = prWasmFunctionType(resolved.function);
                        agentOf(ctx)->hosts.push(host);
                    }
                }
                break;
            case PrWasmExternKind_Global: {
                PrWasmGlobalType type = imported.type.global;
                if (PrWasmGlobal* global = jsHandleAs<PrWasmGlobal>(ctx, value, globalClass)) {
                    resolved.global = global;
                    break;
                }
                bool number = JS_IsNumber(value) || JS_IsBigInt(value);
                if (number && ((type.value == PrWasmValueType_I64) != JS_IsBigInt(value))) {
                    throwError(ctx, ErrorKind_Link, "Imported global's value does not match its type");
                    ok = false;
                    break;
                }
                if ((!number && !prWasmValueTypeIsReference(type.value)) || type.isMutable) {
                    throwError(ctx, ErrorKind_Link, "Imported global is not a WebAssembly.Global");
                    ok = false;
                    break;
                }
                PrWasmValue initial = {};
                ok = toWasm(ctx, value, type.value, &initial);
                if (ok)
                    resolved.global = prWasmGlobalCreate(store, type, &initial);
                break;
            }
            case PrWasmExternKind_Memory:
                resolved.memory = jsHandleAs<PrWasmMemory>(ctx, value, memoryClass);
                if (resolved.memory == nullptr) {
                    throwError(ctx, ErrorKind_Link, "Imported memory is not a WebAssembly.Memory");
                    ok = false;
                }
                break;
            case PrWasmExternKind_Table:
                resolved.table = jsHandleAs<PrWasmTable>(ctx, value, tableClass);
                if (resolved.table == nullptr) {
                    throwError(ctx, ErrorKind_Link, "Imported table is not a WebAssembly.Table");
                    ok = false;
                }
                break;
            default:
                throwError(ctx, ErrorKind_Link, "Unsupported import");
                ok = false;
                break;
        }
        JS_FreeValue(ctx, value);
        if (!ok)
            return false;
        externs->push(resolved);
    }
    return true;
}

// wasm-js-api-2/#create-an-exports-object: a frozen object without a prototype, with a property for each export.
JSValue exportsObject(JSContext* ctx, PrWasmInstance* instance) {
    const PrWasmModule* module = prWasmInstanceModule(instance);
    JSValue exports = JS_NewObjectProto(ctx, JS_NULL);
    for (uint32_t i = 0; i < prWasmModuleExportCount(module); ++i) {
        PrWasmExport exported = prWasmModuleExport(module, i);
        PrWasmExtern value = prWasmInstanceExport(instance, i);
        JSValue item = JS_UNDEFINED;
        switch (value.kind) {
            case PrWasmExternKind_Function:
                item = wrapFunction(ctx, value.function);
                break;
            case PrWasmExternKind_Table:
                item = wrapTable(ctx, value.table);
                break;
            case PrWasmExternKind_Memory:
                item = wrapMemory(ctx, value.memory);
                break;
            case PrWasmExternKind_Global:
                item = wrapGlobal(ctx, value.global);
                break;
            default:
                break;
        }
        JSValue name = jsNewStringView(ctx, exported.name);
        JSAtom atom = JS_ValueToAtom(ctx, name);
        JS_FreeValue(ctx, name);
        JS_DefinePropertyValue(ctx, exports, atom, item, JS_PROP_ENUMERABLE);
        JS_FreeAtom(ctx, atom);
    }
    JS_PreventExtensions(ctx, exports);
    return exports;
}

// Instantiates `module` with `imports`, and returns its Instance object, or JS_EXCEPTION.
JSValue instantiate(JSContext* ctx, const PrWasmModule* module, JSValueConst imports, JSValueConst newTarget) {
    RawArray<PrWasmExtern> externs{};
    if (!readImports(ctx, module, imports, &externs)) {
        externs.reset();
        return JS_EXCEPTION;
    }
    PrWasmInstance* instance = nullptr;
    PrWasmInstantiateError error = {};
    PrStatus status = prWasmInstanceCreate(storeOf(ctx), module, externs.data, externs.count, &instance, &error);
    externs.reset();
    if (status == PrStatus_NotAllowed)
        return throwError(ctx, ErrorKind_Link, "An import does not match its type");
    if (status != PrStatus_Ok)
        return throwTrap(ctx, error.trap);
    JSValue object = jsWrap(ctx, instanceClass, JS_UNDEFINED, instance, false);
    if (JS_IsException(object))
        return object;
    JSValue exports = exportsObject(ctx, instance);
    jsSetSameObject(ctx, object, "exports", exports);
    JS_FreeValue(ctx, exports);
    return JS_IsUndefined(newTarget) ? object : jsConstructed(ctx, newTarget, object);
}

JSValue instanceConstruct(JSContext* ctx, JSValueConst newTarget, int argc, JSValueConst* argv) {
    if (!jsArgCount(ctx, argc, 1))
        return JS_EXCEPTION;
    const PrWasmModule* module = moduleOf(ctx, argv[0]);
    if (module == nullptr)
        return JS_EXCEPTION;
    JSValueConst imports = argc > 1 ? argv[1] : JS_UNDEFINED;
    if (!JS_IsUndefined(imports) && !JS_IsObject(imports))
        return JS_ThrowTypeError(ctx, "The import object is not an object");
    return instantiate(ctx, module, imports, newTarget);
}

JSValue instanceExports(JSContext* ctx, JSValueConst instanceObject) {
    if (instanceOf(ctx, instanceObject) == nullptr)
        return JS_EXCEPTION;
    return jsSameObject(ctx, instanceObject, "exports");
}

// ---------------------------------------------------------------------------------------------------------------------
// The namespace (wasm-js-api-2/#webassembly-namespace)

JSValue validate(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (!jsArgCount(ctx, argc, 1))
        return JS_EXCEPTION;
    const uint8_t* data = nullptr;
    size_t size = 0;
    if (!jsBufferSource(ctx, argv[0], &data, &size))
        return JS_ThrowTypeError(ctx, "Expected a BufferSource");
    const PrWasmModule* module = nullptr;
    bool valid = prWasmModuleCreate(engineOf(ctx), {data, size}, &module, nullptr) == PrStatus_Ok;
    prWasmModuleRelease(module);
    return JS_NewBool(ctx, valid);
}

// Returns a promise settled with what `result` holds: resolved with it, or rejected with the pending exception if it is
// JS_EXCEPTION. Takes ownership of `result`.
JSValue settle(JSContext* ctx, JSValue result) {
    if (!JS_IsException(result)) {
        JSValue promise = jsSettledPromise(ctx, result, false);
        JS_FreeValue(ctx, result);
        return promise;
    }
    JSValue error = JS_GetException(ctx);
    JSValue promise = jsSettledPromise(ctx, error, true);
    JS_FreeValue(ctx, error);
    return promise;
}

// Compiles `bytes` and returns its Module object, or JS_EXCEPTION.
JSValue compileValue(JSContext* ctx, JSValueConst bytes) {
    const PrWasmModule* module = compile(ctx, bytes);
    return module != nullptr ? wrapModule(ctx, module) : JS_EXCEPTION;
}

// Compiles `bytes` and instantiates the module with `imports`, and returns the result object {module, instance}, or
// JS_EXCEPTION.
JSValue instantiateValue(JSContext* ctx, JSValueConst bytes, JSValueConst imports) {
    JSValue moduleObject = compileValue(ctx, bytes);
    if (JS_IsException(moduleObject))
        return moduleObject;
    JSValue instance = instantiate(ctx, moduleOf(ctx, moduleObject), imports, JS_UNDEFINED);
    if (JS_IsException(instance)) {
        JS_FreeValue(ctx, moduleObject);
        return instance;
    }
    JSValue result = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, result, "module", moduleObject);
    JS_SetPropertyStr(ctx, result, "instance", instance);
    return result;
}

JSValue compileMethod(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (!jsArgCount(ctx, argc, 1))
        return settle(ctx, JS_EXCEPTION);
    return settle(ctx, compileValue(ctx, argv[0]));
}

// Calls `object`'s method `name` with `argument`, and returns its result.
JSValue invoke(JSContext* ctx, JSValueConst object, const char* name, int argc, JSValueConst* argv);

// Instantiates the module that argv[0] holds, once it compiles, with the import object that data[0] holds, and returns
// the result object {module, instance}.
JSValue compiledInstantiate(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int, JSValueConst* data) {
    JSValueConst moduleObject = argc > 0 ? argv[0] : JS_UNDEFINED;
    const PrWasmModule* module = moduleOf(ctx, moduleObject);
    if (module == nullptr)
        return JS_EXCEPTION;
    JSValue instance = instantiate(ctx, module, data[0], JS_UNDEFINED);
    if (JS_IsException(instance))
        return instance;
    JSValue result = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, result, "module", JS_DupValue(ctx, moduleObject));
    JS_SetPropertyStr(ctx, result, "instance", instance);
    return result;
}

JSValue instantiateMethod(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (!jsArgCount(ctx, argc, 1))
        return settle(ctx, JS_EXCEPTION);
    JSValueConst imports = argc > 1 ? argv[1] : JS_UNDEFINED;
    if (!JS_IsUndefined(imports) && !JS_IsObject(imports))
        return settle(ctx, JS_ThrowTypeError(ctx, "The import object is not an object"));
    if (const PrWasmModule* module = jsHandleAs<const PrWasmModule>(ctx, argv[0], moduleClass))
        return settle(ctx, instantiate(ctx, module, imports, JS_UNDEFINED));

    // wasm-js-api-2/#asynchronously-compile-a-webassembly-module: the imports are read once the module compiles, in a
    // later job.
    JSValue compiled = settle(ctx, compileValue(ctx, argv[0]));
    JSValue next = JS_NewCFunctionData(ctx, JsCallScoped<compiledInstantiate>::call, 1, 0, 1, &imports);
    JSValue result = invoke(ctx, compiled, "then", 1, &next);
    JS_FreeValue(ctx, next);
    JS_FreeValue(ctx, compiled);
    return result;
}

JSValue invoke(JSContext* ctx, JSValueConst object, const char* name, int argc, JSValueConst* argv) {
    JSValue method = JS_GetPropertyStr(ctx, object, name);
    if (JS_IsException(method))
        return method;
    JSValue result = JS_Call(ctx, method, object, argc, argv);
    JS_FreeValue(ctx, method);
    return result;
}

// wasm-web-api-2/#compile-a-potential-webassembly-response, after the bytes arrive: compiles them, and with magic 1
// instantiates the module with the import object that data[0] holds.
JSValue streamedBytes(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic, JSValueConst* data) {
    JSValueConst bytes = argc > 0 ? argv[0] : JS_UNDEFINED;
    if (magic == 0)
        return compileValue(ctx, bytes);
    return instantiateValue(ctx, bytes, data[0]);
}

// wasm-web-api-2/#compile-a-potential-webassembly-response, once the response arrives: checks it, and reads its bytes.
JSValue streamedResponse(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic, JSValueConst* data) {
    JSValueConst response = argc > 0 ? argv[0] : JS_UNDEFINED;
    if (!JS_IsObject(response))
        return JS_ThrowTypeError(ctx, "Expected a Response");
    JSValue headers = JS_GetPropertyStr(ctx, response, "headers");
    if (JS_IsException(headers))
        return headers;
    JSValue name = JS_NewString(ctx, "Content-Type");
    JSValue type = JS_IsObject(headers) ? invoke(ctx, headers, "get", 1, &name) : JS_NULL;
    JS_FreeValue(ctx, name);
    JS_FreeValue(ctx, headers);
    if (JS_IsException(type))
        return type;
    StringArgument mime = {ctx};
    bool isWasm = JS_IsString(type) && mime.read(type) && mime.value() == "application/wasm";
    JS_FreeValue(ctx, type);
    if (!isWasm)
        return JS_ThrowTypeError(ctx, "The response's MIME type is not application/wasm");
    JSValue ok = JS_GetPropertyStr(ctx, response, "ok");
    bool succeeded = JS_ToBool(ctx, ok) > 0;
    JS_FreeValue(ctx, ok);
    if (!succeeded)
        return JS_ThrowTypeError(ctx, "The response's status is not ok");
    JSValue bytes = invoke(ctx, response, "arrayBuffer", 0, nullptr);
    if (JS_IsException(bytes))
        return bytes;
    JSValue next = JS_NewCFunctionData(ctx, JsCallScoped<streamedBytes>::call, 1, magic, 1, data);
    JSValue promise = invoke(ctx, bytes, "then", 1, &next);
    JS_FreeValue(ctx, next);
    JS_FreeValue(ctx, bytes);
    return promise;
}

// wasm-web-api-2/#dom-webassembly-compilestreaming and wasm-web-api-2/#dom-webassembly-instantiatestreaming, selected
// by the magic.
JSValue streamingMethod(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
    if (!jsArgCount(ctx, argc, 1))
        return settle(ctx, JS_EXCEPTION);
    JSValueConst imports = argc > 1 ? argv[1] : JS_UNDEFINED;
    if (magic == 1 && !JS_IsUndefined(imports) && !JS_IsObject(imports))
        return settle(ctx, JS_ThrowTypeError(ctx, "The import object is not an object"));
    JSValue resolving[2];
    JSValue promise = JS_NewPromiseCapability(ctx, resolving);
    if (JS_IsException(promise))
        return promise;
    JSValue resolved = JS_Call(ctx, resolving[0], JS_UNDEFINED, 1, argv);
    JS_FreeValue(ctx, resolved);
    JS_FreeValue(ctx, resolving[0]);
    JS_FreeValue(ctx, resolving[1]);
    JSValue next = JS_NewCFunctionData(ctx, JsCallScoped<streamedResponse>::call, 1, magic, 1, &imports);
    JSValue result = invoke(ctx, promise, "then", 1, &next);
    JS_FreeValue(ctx, next);
    JS_FreeValue(ctx, promise);
    return result;
}

// ---------------------------------------------------------------------------------------------------------------------
// Definitions

constexpr JSCFunctionListEntry kModuleStatic[] = {
    PR_JS_MAGIC("exports", 1, moduleDescriptors, 0),
    PR_JS_MAGIC("imports", 1, moduleDescriptors, 1),
    PR_JS_METHOD("customSections", 2, moduleCustomSections),
};

constexpr JSCFunctionListEntry kModuleProto[] = {PR_JS_TAG("WebAssembly.Module")};

constexpr JSCFunctionListEntry kInstanceProto[] = {
    PR_JS_TAG("WebAssembly.Instance"),
    PR_JS_GET("exports", instanceExports),
};

constexpr JSCFunctionListEntry kMemoryProto[] = {
    PR_JS_TAG("WebAssembly.Memory"),
    PR_JS_METHOD("grow", 1, memoryGrow),
    PR_JS_GET("buffer", memoryBuffer),
};

constexpr JSCFunctionListEntry kTableProto[] = {
    PR_JS_TAG("WebAssembly.Table"),
    PR_JS_GET("length", tableLength),
    PR_JS_METHOD("get", 1, tableGet),
    PR_JS_METHOD("set", 1, tableSet),
    PR_JS_METHOD("grow", 1, tableGrow),
};

constexpr JSCFunctionListEntry kGlobalProto[] = {
    PR_JS_TAG("WebAssembly.Global"),
    PR_JS_METHOD("valueOf", 0, globalValueOf),
    PR_JS_GET_SET("value", globalValueGet, globalValueSet),
};

constexpr JSCFunctionListEntry kNamespace[] = {
    PR_JS_TAG("WebAssembly"),
    PR_JS_METHOD("validate", 1, validate),
    PR_JS_METHOD("compile", 1, compileMethod),
    PR_JS_METHOD("instantiate", 1, instantiateMethod),
    PR_JS_MAGIC("compileStreaming", 1, streamingMethod, 0),
    PR_JS_MAGIC("instantiateStreaming", 1, streamingMethod, 1),
};

// Defines the class that `definition` describes on the namespace instead of the global object.
void defineClass(JSContext* ctx, JSValueConst ns, JsClassDefinition definition, const char* name) {
    definition.unexposed = true;
    JSValue constructor = jsDefineClass(ctx, definition);
    JS_DefinePropertyValueStr(ctx, ns, name, constructor, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prJsWasmBind(JSContext* ctx) {
    JSRuntime* runtime = JS_GetRuntime(ctx);
    JSClassDef function = {
        .class_name = "Function",
        .finalizer = functionFinalizer,
        .call = JsCallScoped<callFunction>::call,
    };
    jsRegisterClass(runtime, &functionClass, function);
    jsRegisterClass(runtime, &objectClass, JSClassDef{
        .class_name = "Object",
        .finalizer = objectFinalizer,
        .exotic = const_cast<JSClassExoticMethods*>(&kObjectExotic),
    });
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue functionConstructor = JS_GetPropertyStr(ctx, global, "Function");
    JS_SetClassProto(ctx, functionClass, JS_GetPropertyStr(ctx, functionConstructor, "prototype"));
    JS_FreeValue(ctx, functionConstructor);
    for (uint32_t i = 0; i < ErrorKind_Count; ++i)
        jsRegisterClass(runtime, &errorClasses[i], JSClassDef{.class_name = kErrorNames[i]});

    JSValue ns = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, ns, kNamespace, int(countOf(kNamespace)));
    defineClass(ctx, ns, {
        PR_JS_CLASS("Module", moduleClass, moduleFinalizer, kModuleProto),
        .statics = kModuleStatic,
        .staticCount = int(countOf(kModuleStatic)),
        .constructor = moduleConstruct,
        .length = 1,
    }, "Module");
    defineClass(ctx, ns, {
        PR_JS_CLASS("Instance", instanceClass, jsViewFinalizer<&instanceClass>, kInstanceProto),
        .constructor = instanceConstruct,
        .length = 1,
    }, "Instance");
    defineClass(ctx, ns, {
        PR_JS_CLASS("Memory", memoryClass, jsViewFinalizer<&memoryClass>, kMemoryProto),
        .constructor = memoryConstruct,
        .length = 1,
    }, "Memory");
    defineClass(ctx, ns, {
        PR_JS_CLASS("Table", tableClass, jsViewFinalizer<&tableClass>, kTableProto),
        .constructor = tableConstruct,
        .length = 1,
    }, "Table");
    defineClass(ctx, ns, {
        PR_JS_CLASS("Global", globalClass, jsViewFinalizer<&globalClass>, kGlobalProto),
        .constructor = globalConstruct,
        .length = 1,
    }, "Global");
    for (uint32_t i = 0; i < ErrorKind_Count; ++i)
        defineError(ctx, ns, ErrorKind(i));

    JS_DefinePropertyValueStr(ctx, global, "WebAssembly", ns, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_FreeValue(ctx, global);
}
