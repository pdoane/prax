// The C API of the engine.

#include "pr/js.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/mem.h"
#include "pr/memory.h"

#include "js/src/js_api.h"
#include "js/src/js_atomics.h"
#include "js/src/js_bigint.h"
#include "js/src/js_builtins.h"
#include "js/src/js_class.h"
#include "js/src/js_collection.h"
#include "js/src/js_date.h"
#include "js/src/js_heap.h"
#include "js/src/js_interp.h"
#include "js/src/js_iterator.h"
#include "js/src/js_json.h"
#include "js/src/js_object.h"
#include "js/src/js_observable_array.h"
#include "js/src/js_promise.h"
#include "js/src/js_proxy.h"
#include "js/src/js_symbol.h"
#include "js/src/js_typed_array.h"
#include "js/src/js_weak_ref.h"

namespace pr_impl {

namespace {

// Returns true if an object is a Map or a Set, which the collection functions take.
bool isCollection(const JsObject* object) {
    return object->objectClass == JsObjectClass_Map || object->objectClass == JsObjectClass_Set;
}

JsKey nameKey(JsHeap* heap, PrStringView name) {
    return jsKeyOf(heap, jsNameString(heap, jsNameFromText(heap, name)));
}

// The key of a well-known symbol that a host names.
JsKey wellKnownKey(JsHeap* heap, PrJsWellKnownSymbol symbol) {
    const JsWellKnown symbols[] = {
        JsWellKnown_Iterator,    JsWellKnown_AsyncIterator,  JsWellKnown_ToStringTag,
        JsWellKnown_Unscopables, JsWellKnown_HasInstance, JsWellKnown_IsConcatSpreadable,
        JsWellKnown_ToPrimitive,
    };
    return jsWellKnownKey(heap, symbols[symbol]);
}

// Writes a result of script for the API's caller, kept in the current scope.
bool written(JsHeap* heap, bool ok, PrJsValue value, PrJsValue* PR_NULLABLE out) {
    if (out != nullptr)
        *out = ok ? value : kJsUndefined;
    if (ok)
        jsScopeKeep(heap, value);
    // The host's outermost call is a job, whose end lets weak references' targets go, unless the host lets them go.
    if (heap->depth == 0 && !heap->hostClearsKept)
        jsClearKeptObjects(heap);
    return ok;
}

// Writes the result of a host's call of a function, as written does, and calls the host's end-of-script function if the
// call was the outermost: the call's exception waits for the host's caller meanwhile, in the current scope, as a
// callback's cleanup comes before its caller reports what it threw (webidl/#call-a-user-objects-operation).
bool called(JsHeap* heap, bool ok, PrJsValue value, PrJsValue* PR_NULLABLE out) {
    written(heap, ok, value, out);
    if (heap->depth != 0 || heap->scriptEndFn == nullptr || heap->scriptEnding || (!ok && heap->terminating))
        return ok;
    PrJsValue exception = ok ? kJsUndefined : jsExceptionTake(heap);
    jsScopeKeep(heap, exception);
    heap->scriptEnding = true;
    heap->scriptEndFn(heap->scriptEndContext);
    heap->scriptEnding = false;
    // What the function's script threw it reported; a termination stops the host's caller too.
    if (heap->hasException && heap->terminating)
        return false;
    if (heap->hasException)
        jsExceptionTake(heap);
    if (!ok)
        jsThrowValue(heap, exception);
    return ok;
}

// Calls a job's function, which the job holds as its first value.
bool callJob(JsRealm* realm, const JsJob* job) {
    PrJsValue ignored = kJsUndefined;
    return jsCall(realm, job->values[0], kJsUndefined, nullptr, 0, &ignored);
}

// Runs a job that left its heap's jobs, in the current scope, and frees it.
void runJob(JsJob* queued) {
    JsHeap* heap = queued->heap;
    JsJob job = *queued;
    prMemoryFree(queued);
    // The job's values are in no register while it runs, so a scope keeps them.
    uint32_t mark = heap->scope.count;
    for (PrJsValue value : job.values) {
        if (JsCell* cell = jsCellOf(value))
            heap->scope.push(cell);
    }
    JsRealm* outer = jsEnter(heap, job.realm);
    job.fn(job.realm, &job);
    heap->entryRealm = outer;
    jsScopeRestore(heap, mark);
    if (heap->depth == 0 && !heap->hostClearsKept)
        jsClearKeptObjects(heap);
}

// Runs a job that the host queued.
bool hostJob(JsRealm*, const JsJob* job) {
    job->hostFn(job->data);
    return true;
}

// The data that a heap or a realm keeps under `key`, or null.
void* PR_NULLABLE hostData(const RawArray<JsHostData>& entries, const void* key) {
    for (uint32_t i = 0; i < entries.count; ++i) {
        if (entries.data[i].key == key)
            return entries.data[i].data;
    }
    return nullptr;
}
// The wrapper of `hostClass` or a class derived from it that `value` is or reaches, or null: a forwarding wrapper is
// what it presents to no realm in particular, and a host's proxy the wrapper that it stands for, which `indirect`
// tells.
JsWrapperObject* PR_NULLABLE wrapperOf(PrJsValue value, const PrJsHostClass* hostClass, bool* indirect) {
    JsObject* object = jsObjectOf(value);
    *indirect = false;
    if (object == nullptr)
        return nullptr;
    if (object->objectClass == JsObjectClass_Forwarding) {
        const JsWrapperObject* forwarding = jsAs<JsWrapperObject>(object);
        object = forwarding->hostClass->presentsFn(forwarding->handle, nullptr);
        if (object == nullptr)
            return nullptr;
        *indirect = true;
    }
    if (object->objectClass == JsObjectClass_Proxy && (jsAs<JsInternalObject>(object)->magic & JsProxyFlag_StandsFor) != 0) {
        object = jsObjectOf(jsAs<JsInternalObject>(object)->primitive);
        *indirect = true;
    }
    for (const PrJsHostClass* at = jsHostClassOf(object); at != nullptr; at = at->parent) {
        if (at == hostClass)
            return jsAs<JsWrapperObject>(object);
    }
    return nullptr;
}

// Gives a new wrapper its class's Instance members (PrJsMemberPlace_Instance), as own properties of its own that share
// their template's values, and records the shape that they give it.
void takeUnforgeables(JsRealm* realm, JsWrapperObject* wrapper) {
    uint32_t found = realm->hostPrototypes.find(uintptr_t(wrapper->hostClass));
    if (found == kArrayMissing)
        return;
    uint32_t index = realm->hostPrototypes.values.data[found];
    const JsObject* unforgeables = realm->hostUnforgeables.data[index];
    if (unforgeables == nullptr)
        return;
    jsCopyOwnNamed(realm->heap, unforgeables, wrapper);
    if (realm->hostUnforgeableShapes.data[index] == nullptr)
        realm->hostUnforgeableShapes.data[index] = wrapper->shape;
}
} // namespace

} // namespace pr_impl

using namespace pr_impl;

// ---------------------------------------------------------------------------------------------------------------------
// Values

PrJsValue prJsUndefined(void) {
    return kJsUndefined;
}

PrJsValue prJsNull(void) {
    return kJsNull;
}

PrJsValue prJsBool(bool value) {
    return jsBool(value);
}

PrJsValue prJsNumber(double value) {
    return jsNumber(value);
}

PrJsValue prJsObjectValue(const PrJsObject* object) {
    return jsCellValue(object);
}

bool prJsValueIsUndefined(PrJsValue value) {
    return jsIsUndefined(value);
}

bool prJsValueIsNull(PrJsValue value) {
    return jsIsNull(value);
}

bool prJsValueIsBool(PrJsValue value) {
    return jsIsBool(value);
}

bool prJsValueIsNumber(PrJsValue value) {
    return jsIsNumber(value);
}

bool prJsValueIsString(PrJsValue value) {
    return jsStringOf(value) != nullptr;
}

bool prJsValueIsSymbol(PrJsValue value) {
    return jsSymbolOf(value) != nullptr;
}

bool prJsValueIsBigInt(PrJsValue value) {
    return jsIsBigInt(value);
}

bool prJsValueIsCallable(PrJsValue value) {
    JsObject* object = jsObjectOf(value);
    return object != nullptr && jsIsCallable(object);
}

bool prJsValueIsConstructor(PrJsValue value) {
    return jsIsConstructor(value);
}

bool prJsValueBool(PrJsValue value) {
    PR_ASSERT(jsIsBool(value));
    return value.bits == kJsTrueBits;
}

double prJsValueNumber(PrJsValue value) {
    PR_ASSERT(jsIsNumber(value));
    return jsNumberOf(value);
}

PrJsObject* PR_NULLABLE prJsValueObject(PrJsValue value) {
    return jsApiObject(jsObjectOf(value));
}

PrJsValue prJsString(PrJsHeap* heap, PrStringView text) {
    return jsCellValue(jsStringFromText(heap, text));
}

PrStringView prJsStringView(PrJsValue value) {
    const JsString* string = jsStringOf(value);
    PR_ASSERT(string != nullptr);
    return jsStringView(string);
}

uint32_t prJsStringLength(PrJsValue string) {
    return jsStringOf(string)->length;
}

uint16_t prJsStringCodeUnit(PrJsValue string, uint32_t index) {
    PR_ASSERT(index < jsStringOf(string)->length);
    return jsStringUnitAt(jsStringOf(string), index);
}

uint32_t prJsStringCodePoint(PrJsValue string, uint32_t index) {
    PR_ASSERT(index < jsStringOf(string)->length);
    return jsStringCodePointAt(jsStringOf(string), index, nullptr);
}

void prJsStringReadCodeUnits(PrJsValue string, uint32_t start, uint32_t count, uint16_t* PR_NULLABLE out) {
    jsStringReadUnits(jsStringOf(string), start, count, out);
}

PrJsValue prJsStringFromCodeUnits(PrJsHeap* heap, const uint16_t* PR_NULLABLE units, uint32_t count) {
    return jsCellValue(jsStringFromUnits(heap, units, count));
}

PrJsValue prJsStringSlice(PrJsHeap* heap, PrJsValue string, uint32_t start, uint32_t end) {
    const JsString* text = jsStringOf(string);
    PR_ASSERT(start <= end && end <= text->length);
    return jsCellValue(jsStringSlice(heap, text, start, end));
}

bool prJsStringConcat(PrJsRealm* realm, PrJsValue a, PrJsValue b, PrJsValue* out) {
    JsString* joined = jsStringConcat(realm, jsStringOf(a), jsStringOf(b));
    if (joined == nullptr)
        return false;
    *out = jsCellValue(joined);
    return true;
}

bool prJsStringEquals(PrJsValue a, PrJsValue b) {
    return jsStringEquals(jsStringOf(a), jsStringOf(b));
}

int32_t prJsStringCompare(PrJsValue a, PrJsValue b) {
    return jsStringCompare(jsStringOf(a), jsStringOf(b));
}

PrJsValue prJsBigIntFromInt64(PrJsHeap* heap, int64_t value) {
    PrJsValue bigint = jsBigIntFromInt64(heap, value);
    jsScopeKeep(heap, bigint);
    return bigint;
}

PrJsValue prJsBigIntFromUint64(PrJsHeap* heap, uint64_t value) {
    PrJsValue bigint = jsBigIntFromUint64(heap, value);
    jsScopeKeep(heap, bigint);
    return bigint;
}

PrJsValue prJsSymbolCreate(PrJsHeap* heap, PrStringView description) {
    JsString* text = description.data != nullptr ? jsStringFromText(heap, description) : nullptr;
    if (text != nullptr)
        jsScopeKeep(heap, jsCellValue(text));
    PrJsValue symbol = jsKeyValue(heap, jsKeyName(jsSymbolName(jsSymbolCreate(heap, text))));
    jsScopeKeep(heap, symbol);
    return symbol;
}

// ---------------------------------------------------------------------------------------------------------------------
// Heaps

PrJsHeap* prJsHeapCreate(const PrClock* clock) {
    PrJsHeap* heap = allocZeroed<PrJsHeap>();
    heap->clock = clock;
    jsHeapInit(heap);
    return heap;
}

PrJsHeapLimits prJsHeapLimits(const PrJsHeap* heap) {
    return PrJsHeapLimits{
        .maxStringLength = heap->maxStringLength,
        .nativeStackSize = heap->nativeStackSize,
        .maxRegexBacktrackBytes = heap->maxRegexBacktrackBytes,
    };
}

void prJsHeapSetLimits(PrJsHeap* heap, const PrJsHeapLimits* limits) {
    PR_ASSERT(limits->maxStringLength <= kPrJsMaxStringLength);
    heap->maxStringLength = limits->maxStringLength;
    heap->nativeStackSize = limits->nativeStackSize;
    heap->maxRegexBacktrackBytes = limits->maxRegexBacktrackBytes;
}

void prJsHeapDestroy(PrJsHeap* PR_NULLABLE heap) {
    if (heap == nullptr)
        return;
    heap->destroying = true;
    // The host's jobs that never ran let go of their data first, while what they reach still lives. A queue of the host
    // that holds jobs frees them as it runs or drops them.
    while (JsJob* job = heap->jobsFirst) {
        jsUnlinkJob(job);
        if (job->hostDrop != nullptr)
            job->hostDrop(job->data);
        job->heap = nullptr;
        if (heap->enqueueJobFn == nullptr)
            prMemoryFree(job);
    }
    for (uint32_t i = heap->data.count; i-- != 0;)
        heap->data.data[i].destroy(heap->data.data[i].data);
    heap->data.reset();
    PR_ASSERT(heap->roots.count == 0);
    // The cells go first, as a wrapper's finalizer reads its realm, and then the realms, those that the host released
    // with their freed functions.
    RawArray<JsRealm*> realms = heap->realms;
    heap->realms = {};
    jsHeapReset(heap);
    for (uint32_t i = 0; i < realms.count; ++i)
        jsRealmDestroy(realms.data[i]);
    realms.reset();
    prMemoryFree(heap);
}

void prJsHeapSetData(PrJsHeap* heap, const void* key, void* data, PrJsHeapDataDestroyFn destroy,
        PrJsHeapDataTraceFn PR_NULLABLE trace) {
    PR_ASSERT(prJsHeapData(heap, key) == nullptr);
    heap->data.push({.key = key, .data = data, .destroy = destroy, .trace = trace});
}

void* PR_NULLABLE prJsHeapData(const PrJsHeap* heap, const void* key) {
    return hostData(heap->data, key);
}

void prJsHeapCollect(PrJsHeap* heap) {
    jsCollectFull(heap);
}

void prJsHeapSetCollectAlways(PrJsHeap* heap, bool always) {
    jsHeapSetCollectAlways(heap, always);
}

void prJsHeapSetCanBlock(PrJsHeap* heap, bool canBlock) {
    heap->canBlock = canBlock;
}

PrTimeZone prJsHeapLocalTimeZone(const PrJsHeap* heap) {
    return heap->localZone;
}

void prJsHeapSetLocalTimeZone(PrJsHeap* heap, PrTimeZone zone) {
    PR_ASSERT(zone < prTimeZoneCount() || prTimeZoneIsOffset(zone, nullptr));
    heap->localZone = zone;
}

void prJsHeapSafepoint(PrJsHeap* heap) {
    jsMaybeCollect(heap);
}
void prJsHeapSetInterrupt(PrJsHeap* heap, PrJsInterruptFn PR_NULLABLE fn, void* PR_NULLABLE context) {
    heap->interruptFn = fn;
    heap->interruptContext = context;
    heap->interruptCountdown = 1;
}

bool prJsHeapAskInterrupt(PrJsHeap* heap) {
    return heap->interruptFn != nullptr && heap->interruptFn(heap->interruptContext);
}

bool prJsTerminate(PrJsRealm* realm) {
    return jsTerminate(realm);
}

PrJsHeapStats prJsHeapStats(const PrJsHeap* heap) {
    PrJsHeapStats stats = heap->stats;
    stats.cells = heap->cellCount;
    stats.objects = heap->objectCount;
    stats.wrappers = heap->wrapperCells.count;
    stats.realms = heap->realms.count;
    return stats;
}

void prJsHeapAdjustExternal(PrJsHeap* heap, int64_t bytes) {
    jsHeapAdjustExternal(heap, bytes);
}

// ---------------------------------------------------------------------------------------------------------------------
// Scopes and roots

uint32_t prJsScopeBegin(PrJsHeap* heap) {
    return heap->scope.count;
}

void prJsScopeEnd(PrJsHeap* heap, uint32_t mark) {
    PR_ASSERT(mark <= heap->scope.count);
    jsScopeRestore(heap, mark);
}

void prJsScopeKeep(PrJsHeap* heap, PrJsValue value) {
    jsScopeKeep(heap, value);
}

PrJsRoot* prJsRootCreate(PrJsHeap* heap, PrJsValue value) {
    PrJsRoot* root = allocZeroed<PrJsRoot>();
    root->heap = heap;
    root->value = value;
    root->index = heap->roots.count;
    heap->roots.push(root);
    return root;
}

void prJsRootDestroy(PrJsRoot* PR_NULLABLE root) {
    if (root == nullptr)
        return;
    RawArray<JsRoot*>& roots = root->heap->roots;
    JsRoot* last = roots.last();
    roots.data[root->index] = last;
    last->index = root->index;
    roots.pop();
    prMemoryFree(root);
}

PrJsValue prJsRootValue(const PrJsRoot* root) {
    return root->value;
}

// ---------------------------------------------------------------------------------------------------------------------
// Objects

PrJsObject* prJsObjectCreate(PrJsHeap* heap) {
    return jsApiObject(jsObjectCreate(heap, nullptr, JsObjectClass_Plain));
}

PrJsObject* prJsObjectCreateInheriting(PrJsHeap* heap, PrJsObject* PR_NULLABLE prototype) {
    return jsApiObject(jsObjectCreate(heap, prototype, JsObjectClass_Plain));
}

void prJsObjectDefine(PrJsHeap* heap, PrJsObject* object, PrStringView name, PrJsValue value, PrJsAttributes flags) {
    jsDefineOwn(heap, object, nameKey(heap, name), value, JsPropertyFlags(flags));
}

void prJsObjectDefineAccessor(PrJsHeap* heap, PrJsObject* object, PrStringView name, PrJsObject* PR_NULLABLE getter,
        PrJsObject* PR_NULLABLE setter, PrJsAttributes flags) {
    JsAccessor* accessor = static_cast<JsAccessor*>(jsAllocate(heap, JsCellKind_Accessor, sizeof(JsAccessor)));
    accessor->getter = getter != nullptr ? jsCellValue(getter) : kJsUndefined;
    accessor->setter = setter != nullptr ? jsCellValue(setter) : kJsUndefined;
    // An accessor has no writable attribute.
    JsPropertyFlags attributes = JsPropertyFlags(JsPropertyFlags(flags & ~PrJsAttribute_Writable) |
        JsPropertyFlag_Accessor);
    jsDefineOwn(heap, object, nameKey(heap, name), jsCellValue(accessor), attributes);
}

void prJsObjectDefineIndex(PrJsHeap* heap, PrJsObject* object, uint32_t index, PrJsValue value, PrJsAttributes flags) {
    jsDefineOwn(heap, object, jsKeyIndex(index), value, JsPropertyFlags(flags));
}

PrJsValue prJsWellKnownSymbolValue(PrJsHeap* heap, PrJsWellKnownSymbol symbol) {
    return jsKeyValue(heap, wellKnownKey(heap, symbol));
}

void prJsObjectDefineSymbol(PrJsHeap* heap, PrJsObject* object, PrJsWellKnownSymbol symbol, PrJsValue value,
        PrJsAttributes flags) {
    jsDefineOwn(heap, object, wellKnownKey(heap, symbol), value, JsPropertyFlags(flags));
}

void prJsObjectSetPrototype(PrJsHeap* heap, PrJsObject* object, PrJsObject* PR_NULLABLE prototype) {
    jsObjectSetProto(heap, object, prototype);
}

PrJsValue prJsObjectOwnProperty(PrJsHeap* heap, const PrJsObject* object, PrStringView name) {
    JsProperty found = jsFindOwn(heap, const_cast<PrJsObject*>(object), nameKey(heap, name));
    if (found.value == nullptr || (found.flags & JsPropertyFlag_Accessor) != 0)
        return kJsUndefined;
    return *found.value;
}

// ---------------------------------------------------------------------------------------------------------------------
// Realms and script

PrJsRealm* prJsRealmCreate(PrJsHeap* heap, const PrJsRealmDesc* PR_NULLABLE desc) {
    PrJsRealm* realm = allocZeroed<PrJsRealm>();
    realm->heap = heap;
    realm->holds = 1;
    realm->clock = desc != nullptr && desc->clock != nullptr ? desc->clock : heap->clock;
    if (desc != nullptr) {
        realm->insecure = desc->insecure;
        realm->hostContext = desc->hostContext;
        realm->freedFn = desc->freedFn;
    }
    heap->realms.push(realm);
    uint32_t mark = heap->scope.count;
    jsRealmInit(realm);
    jsScopeRestore(heap, mark);
    return realm;
}

void prJsRealmRetain(PrJsRealm* realm) {
    ++realm->holds;
}

void prJsRealmRelease(PrJsRealm* realm) {
    PR_ASSERT(realm->holds != 0);
    if (--realm->holds == 0)
        ++realm->heap->realmsReleased;
}

PrJsHeap* prJsRealmHeap(const PrJsRealm* realm) {
    return static_cast<PrJsHeap*>(realm->heap);
}

PrJsObject* prJsRealmGlobal(const PrJsRealm* realm) {
    return jsApiObject(realm->global);
}

void prJsRealmSetGlobalThis(PrJsRealm* realm, PrJsObject* value) {
    realm->globalThis = value;
    jsDefineOwn(realm->heap, realm->global, jsKeyName(jsNameFromText(realm->heap, "globalThis")), jsCellValue(value),
        JsPropertyFlag_Hidden);
}

PrJsObject* prJsRealmGlobalThis(const PrJsRealm* realm) {
    return jsApiObject(realm->globalThisValue());
}

bool prJsFunctionRealm(PrJsRealm* realm, PrJsObject* function, PrJsRealm** out) {
    JsRealm* found = realm;
    bool ok = jsFunctionRealm(realm, function, &found);
    *out = static_cast<PrJsRealm*>(found);
    return ok;
}

PrJsObject* prJsRealmObjectPrototype(const PrJsRealm* realm) {
    return jsApiObject(realm->objectPrototype);
}

double prJsRealmNow(const PrJsRealm* realm) {
    return jsDateNow(realm);
}

void prJsRealmSetData(PrJsRealm* realm, const void* key, void* data, PrJsHeapDataDestroyFn destroy,
        PrJsHeapDataTraceFn PR_NULLABLE trace) {
    PR_ASSERT(prJsRealmData(realm, key) == nullptr);
    realm->data.push({.key = key, .data = data, .destroy = destroy, .trace = trace});
}

void* PR_NULLABLE prJsRealmData(const PrJsRealm* realm, const void* key) {
    return hostData(realm->data, key);
}

void* PR_NULLABLE prJsRealmHostContext(const PrJsRealm* realm) {
    return realm->hostContext;
}

const PrClock* prJsRealmClock(const PrJsRealm* realm) {
    return realm->clock;
}

PrJsObject* prJsObjectCreateArray(PrJsRealm* realm) {
    return jsApiObject(jsArrayCreate(realm->heap, realm, 0));
}

void prJsArrayPush(PrJsObject* array, PrJsValue value) {
    PR_ASSERT(array->objectClass == JsObjectClass_Array);
    jsArrayPush(array, value);
}

PrJsObject* prJsObjectCreateArrayIterator(PrJsRealm* realm, PrJsObject* array) {
    return jsApiObject(jsArrayIteratorCreate(realm, array, PrJsIterationKind_Values));
}

PrJsObject* prJsObjectCreateNamedProperties(PrJsRealm* realm, PrJsObject* PR_NULLABLE proto, PrJsNamedFn named,
        void* PR_NULLABLE context) {
    JsInternalObject* object = jsObjectCreateAs<JsInternalObject>(realm->heap, proto, JsObjectClass_NamedProperties);
    object->immutablePrototype = true; // webidl/#named-properties-object-setprototypeof
    object->namedFn = named;
    object->nativeContext = context;
    return jsApiObject(object);
}

bool prJsJsonParse(PrJsRealm* realm, PrStringView text, PrJsValue* out) {
    return jsJsonParse(realm, text, out);
}

bool prJsJsonStringify(PrJsRealm* realm, PrJsValue value, PrJsValue* out) {
    return jsJsonStringify(realm, value, out);
}

bool prJsObjectFreeze(PrJsRealm* realm, PrJsObject* object) {
    return jsSetIntegrityLevel(realm, object, JsIntegrityLevel_Frozen);
}

PrJsObject* prJsObjectCreateTypedArray(PrJsRealm* realm, PrJsTypedArrayType type, PrByteView bytes) {
    return jsApiObject(jsTypedArrayCreate(realm, JsElementType(type), bytes.data, bytes.size));
}

bool prJsTypedArrayType(PrJsValue value, PrJsTypedArrayType* out) {
    JsObject* object = jsObjectOf(value);
    if (object == nullptr || object->objectClass != JsObjectClass_TypedArray)
        return false;
    *out = jsAs<JsInternalObject>(object)->view->type;
    return true;
}

bool prJsValueBytes(PrJsValue value, bool allowShared, PrByteView* out) {
    *out = {};
    JsObject* object = jsObjectOf(value);
    if (object == nullptr)
        return false;
    if (object->objectClass == JsObjectClass_ArrayBuffer) {
        const JsArrayBuffer* bytes = jsAs<JsInternalObject>(object)->arrayBuffer;
        if (bytes->shared && !allowShared)
            return false;
        *out = {bytes->data, bytes->byteLength};
        return true;
    }
    if (object->objectClass != JsObjectClass_TypedArray && object->objectClass != JsObjectClass_DataView)
        return false;
    const JsInternalObject* view = jsAs<JsInternalObject>(object);
    const JsArrayBuffer* buffer = jsAs<JsInternalObject>(view->target)->arrayBuffer;
    if (buffer->shared && !allowShared)
        return false;
    if (jsViewOutOfBounds(view))
        return true;
    *out = {buffer->data + view->view->byteOffset, jsViewByteLength(view)};
    return true;
}

bool prJsTypedArrayBytes(PrJsValue value, uint8_t* PR_NULLABLE* PR_NONNULL data, size_t* size) {
    *data = nullptr;
    *size = 0;
    JsObject* object = jsObjectOf(value);
    if (object == nullptr || object->objectClass != JsObjectClass_TypedArray)
        return false;
    const JsInternalObject* array = jsAs<JsInternalObject>(object);
    if (!jsViewOutOfBounds(array)) {
        *data = jsAs<JsInternalObject>(array->target)->arrayBuffer->data + array->view->byteOffset;
        *size = jsViewByteLength(array);
    }
    return true;
}

PrJsObject* prJsObjectCreateArrayBuffer(PrJsRealm* realm, PrByteView bytes) {
    JsInternalObject* buffer = jsArrayBufferCreate(realm->heap, realm->arrayBufferPrototype, bytes.size);
    if (bytes.size != 0)
        prMemCopy(buffer->arrayBuffer->data, bytes.data, bytes.size);
    return jsApiObject(buffer);
}

PrJsObject* prJsObjectCreateArrayBufferOver(PrJsRealm* realm, uint8_t* PR_NULLABLE data, size_t size,
        const void* detachKey, PrJsValue owner) {
    JsInternalObject* buffer = jsArrayBufferCreateOver(realm->heap, realm->arrayBufferPrototype, data, size, detachKey);
    buffer->primitive = owner;
    return jsApiObject(buffer);
}

bool prJsArrayBufferDetach(PrJsValue buffer, const void* PR_NULLABLE key) {
    JsObject* object = jsObjectOf(buffer);
    if (object == nullptr || object->objectClass != JsObjectClass_ArrayBuffer ||
            jsAs<JsInternalObject>(object)->arrayBuffer->detachKey != key ||
            jsAs<JsInternalObject>(object)->arrayBuffer->immutable)
        return false;
    jsArrayBufferDetach(jsAs<JsInternalObject>(object));
    return true;
}

bool prJsEvaluate(PrJsRealm* realm, PrStringView source, PrStringView name, uint32_t firstLine, PrJsValue* PR_NULLABLE out) {
    JsRealm* outer = jsEnter(realm->heap, realm);
    PrJsValue value = kJsUndefined;
    bool ok = jsEvaluate(realm, source, name, firstLine, &value);
    realm->heap->entryRealm = outer;
    return written(realm->heap, ok, value, out);
}

bool prJsFunctionCreate(PrJsRealm* realm, PrStringView parameters, PrStringView body,
        const PrJsValue* PR_NULLABLE scopes, uint32_t scopeCount, PrStringView name, uint32_t firstLine,
        PrJsValue* PR_NULLABLE out) {
    JsRealm* outer = jsEnter(realm->heap, realm);
    PrJsValue value = kJsUndefined;
    bool ok = jsFunctionCreate(realm, parameters, body, scopes, scopeCount, name, firstLine, &value);
    realm->heap->entryRealm = outer;
    return written(realm->heap, ok, value, out);
}

bool prJsCall(PrJsRealm* realm, PrJsValue callee, PrJsValue receiver, const PrJsValue* PR_NULLABLE args,
        uint32_t argc, PrJsValue* PR_NULLABLE out) {
    JsRealm* entryRealm = realm;
    if (JsObject* function = jsObjectOf(callee); function != nullptr && !jsFunctionRealm(realm, function, &entryRealm))
        return written(realm->heap, false, kJsUndefined, out);
    JsRealm* outer = jsEnter(realm->heap, entryRealm);
    PrJsValue value = kJsUndefined;
    bool ok = jsCall(realm, callee, receiver, args, argc, &value);
    realm->heap->entryRealm = outer;
    return called(realm->heap, ok, value, out);
}

bool prJsConstruct(PrJsRealm* realm, PrJsValue callee, const PrJsValue* PR_NULLABLE args, uint32_t argc,
        PrJsValue newTarget, PrJsValue* PR_NULLABLE out) {
    if (!jsIsUndefined(newTarget) && !jsIsConstructor(newTarget))
        return written(realm->heap, jsThrow(realm, PrJsErrorKind_TypeError, "the new target is not a constructor"),
            kJsUndefined, out);
    JsRealm* entryRealm = realm;
    if (JsObject* function = jsObjectOf(callee); function != nullptr && !jsFunctionRealm(realm, function, &entryRealm))
        return written(realm->heap, false, kJsUndefined, out);
    JsRealm* outer = jsEnter(realm->heap, entryRealm);
    PrJsValue value = kJsUndefined;
    bool ok = jsConstruct(realm, callee, args, argc, jsIsUndefined(newTarget) ? callee : newTarget, &value);
    realm->heap->entryRealm = outer;
    return called(realm->heap, ok, value, out);
}

bool prJsCallback(PrJsRealm* realm, PrJsRealm* incumbent, PrJsValue callee, PrJsValue receiver,
        const PrJsValue* PR_NULLABLE args, uint32_t argc, PrJsValue* PR_NULLABLE out) {
    // The innermost script's realm is the incumbent of the natives that the call reaches, until script that it reaches
    // runs, which takes its own and gives this back as it returns.
    JsHeap* heap = realm->heap;
    JsRealm* outer = heap->scriptRealm;
    heap->scriptRealm = incumbent;
    bool ok = prJsCall(realm, callee, receiver, args, argc, out);
    heap->scriptRealm = outer;
    return ok;
}

bool prJsValueIsArray(PrJsRealm* realm, PrJsValue value, bool* out) {
    return jsIsArray(realm, value, out);
}

bool prJsValueProperty(PrJsRealm* realm, PrJsValue value, PrStringView name, PrJsValue* out) {
    PrJsValue property = kJsUndefined;
    bool ok = jsGet(realm, value, nameKey(realm->heap, name), &property);
    return written(realm->heap, ok, property, out);
}

bool prJsValueIndex(PrJsRealm* realm, PrJsValue value, uint32_t index, PrJsValue* out) {
    PrJsValue property = kJsUndefined;
    bool ok = jsGet(realm, value, jsKeyIndex(index), &property);
    return written(realm->heap, ok, property, out);
}

bool prJsValueKeyedProperty(PrJsRealm* realm, PrJsValue value, PrJsValue key, PrJsValue* out) {
    PR_ASSERT(prJsValueIsString(key) || prJsValueIsSymbol(key));
    JsKey property = {};
    PrJsValue found = kJsUndefined;
    bool ok = jsToPropertyKey(realm, key, &property) && jsGet(realm, value, property, &found);
    return written(realm->heap, ok, found, out);
}

bool prJsObjectHasProperty(PrJsRealm* realm, PrJsObject* object, PrStringView name, bool* out) {
    bool ok = jsHasProperty(realm, object, nameKey(realm->heap, name), out);
    return written(realm->heap, ok, kJsUndefined, nullptr);
}

bool prJsObjectDefinePropertyOrThrow(PrJsRealm* realm, PrJsObject* object, PrJsValue key, PrJsValue value,
        PrJsAttributes flags) {
    PR_ASSERT(prJsValueIsString(key) || prJsValueIsSymbol(key));
    JsKey property = {};
    JsDescriptor descriptor = {
        .fields = JsDescriptorField_Value | JsDescriptorField_Writable | JsDescriptorField_Enumerable |
            JsDescriptorField_Configurable,
        .writable = (flags & PrJsAttribute_Writable) != 0,
        .enumerable = (flags & PrJsAttribute_Enumerable) != 0,
        .configurable = (flags & PrJsAttribute_Configurable) != 0,
        .value = value,
    };
    bool ok = jsToPropertyKey(realm, key, &property) && jsDefinePropertyOrThrow(realm, object, property, descriptor);
    return written(realm->heap, ok, kJsUndefined, nullptr);
}

bool prJsOrdinaryHasInstance(PrJsRealm* realm, PrJsValue constructor, PrJsValue value, bool* out) {
    bool ok = jsOrdinaryHasInstance(realm, constructor, value, out);
    return written(realm->heap, ok, kJsUndefined, nullptr);
}

bool prJsValueSetProperty(PrJsRealm* realm, PrJsValue value, PrStringView name, PrJsValue property, bool throws) {
    bool ok = jsSet(realm, value, nameKey(realm->heap, name), property, throws);
    return written(realm->heap, ok, kJsUndefined, nullptr);
}

bool prJsObjectCreateDataProperty(PrJsRealm* realm, PrJsObject* object, PrStringView name, PrJsValue value) {
    bool ok = jsCreateDataProperty(realm, object, nameKey(realm->heap, name), value);
    return written(realm->heap, ok, kJsUndefined, nullptr);
}

bool prJsValueToString(PrJsRealm* realm, PrJsValue value, PrStringView* out) {
    JsString* string = nullptr;
    if (!jsToString(realm, value, &string))
        return written(realm->heap, false, kJsUndefined, nullptr);
    *out = jsStringView(string);
    return written(realm->heap, true, jsCellValue(string), nullptr);
}

bool prJsValueToBigInt64(PrJsRealm* realm, PrJsValue value, int64_t* out) {
    PrJsValue bigint = kJsUndefined;
    if (!jsToBigInt(realm, value, &bigint))
        return false;
    *out = jsBigIntToInt64(bigint);
    return true;
}

bool prJsValueToBigUint64Exact(PrJsRealm* realm, PrJsValue value, uint64_t* out, bool* exact) {
    PrJsValue bigint = kJsUndefined;
    if (!jsToBigInt(realm, value, &bigint))
        return false;
    *out = jsBigIntToUint64(bigint);
    *exact = jsBigIntEquals(bigint, jsBigIntFromUint64(realm->heap, *out));
    return true;
}

bool prJsValueToBigUint64(PrJsRealm* realm, PrJsValue value, uint64_t* out) {
    PrJsValue bigint = kJsUndefined;
    if (!jsToBigInt(realm, value, &bigint))
        return false;
    *out = jsBigIntToUint64(bigint);
    return true;
}

bool prJsValueSequence(PrJsRealm* realm, PrJsValue value, bool (*item)(void* PR_NULLABLE context, PrJsValue value),
        void* PR_NULLABLE context) {
    PrJsValue method = kJsUndefined;
    if (jsObjectOf(value) == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the value is not a sequence");
    if (!prJsValueMethod(realm, value, PrJsWellKnownSymbol_Iterator, &method))
        return false;
    if (jsIsUndefined(method))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the value is not iterable");
    return prJsValueIterate(realm, value, method, item, context);
}

bool prJsValueIterate(PrJsRealm* realm, PrJsValue value, PrJsValue method,
        bool (*item)(void* PR_NULLABLE context, PrJsValue value), void* PR_NULLABLE context) {
    JsIteratorRecord record = {};
    if (!jsGetIteratorFromMethod(realm, value, method, &record))
        return false;
    PrJsValue iterator = record.iterator;
    for (;;) {
        PrJsValue next = kJsUndefined;
        bool done = false;
        if (!jsIteratorStep(realm, record, &next, &done))
            return false;
        if (done)
            return true;
        if (!item(context, next)) {
            jsIteratorCloseQuietly(realm, iterator);
            return false;
        }
    }
}

bool prJsValueMethod(PrJsRealm* realm, PrJsValue value, PrJsWellKnownSymbol symbol, PrJsValue* out) {
    PrJsValue method = kJsUndefined;
    bool ok = jsGetMethod(realm, value, wellKnownKey(realm->heap, symbol), &method);
    return written(realm->heap, ok, method, out);
}

bool prJsValueOwnKeys(PrJsRealm* realm, PrJsValue value, bool (*key)(void* PR_NULLABLE context, PrStringView name),
        void* PR_NULLABLE context) {
    JsObject* object = jsObjectOf(value);
    if (object == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the value is not an object");
    RawArray<JsKey> keys = {};
    bool ok = jsOwnKeysFiltered(realm, object, JsKeyFilter(JsKeyFilter_Strings | JsKeyFilter_Enumerable), &keys);
    // Each name is kept in the scope before any callback runs script.
    RawArray<PrStringView> names = {};
    for (uint32_t i = 0; ok && i < keys.count; ++i) {
        JsString* name = nullptr;
        ok = jsToString(realm, jsKeyValue(realm->heap, keys.data[i]), &name);
        if (ok) {
            jsScopeKeep(realm->heap, jsCellValue(name));
            names.push(jsStringView(name));
        }
    }
    keys.reset();
    for (uint32_t i = 0; ok && i < names.count; ++i)
        ok = key(context, names.data[i]);
    names.reset();
    return ok;
}

bool prJsValueRecord(PrJsRealm* realm, PrJsValue value, bool (*key)(void* PR_NULLABLE context, PrJsValue name),
        bool (*item)(void* PR_NULLABLE context, PrJsValue value), void* PR_NULLABLE context) {
    JsObject* object = jsObjectOf(value);
    if (object == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the value is not an object");
    JsHeap* heap = realm->heap;
    RawArray<JsKey> keys = {};
    bool ok = jsOwnKeysFiltered(realm, object, JsKeyFilter_Strings, &keys);
    // Each key is kept in the scope before any of them runs script.
    for (uint32_t i = 0; ok && i < keys.count; ++i)
        jsScopeKeep(heap, jsKeyValue(heap, keys.data[i]));
    for (uint32_t i = 0; ok && i < keys.count; ++i) {
        JsDescriptor descriptor = {};
        ok = jsGetOwnProperty(realm, object, keys.data[i], &descriptor);
        if (!ok || descriptor.fields == 0 || !descriptor.enumerable)
            continue;
        PrJsValue property = kJsUndefined;
        ok = key(context, jsKeyValue(heap, keys.data[i])) && jsGet(realm, value, keys.data[i], &property);
        if (ok) {
            jsScopeKeep(heap, property);
            ok = item(context, property);
        }
    }
    keys.reset();
    return ok;
}

PrJsObject* prJsObjectCreateObservableArray(PrJsRealm* realm, PrJsValue owner, const PrJsObservableArrayHooks* hooks) {
    return jsApiObject(jsObservableArrayCreate(realm, owner, hooks));
}

bool prJsValueIsObservableArray(PrJsValue value) {
    JsObject* object = jsObjectOf(value);
    return object != nullptr && object->objectClass == JsObjectClass_Proxy && jsIsObservableArray(object);
}

uint32_t prJsObservableArrayLength(PrJsObject* array) {
    PR_ASSERT(jsIsObservableArray(array));
    return jsObservableArrayList(array).count;
}

PrJsValue prJsObservableArrayItem(PrJsObject* array, uint32_t index) {
    PR_ASSERT(jsIsObservableArray(array) && index < jsObservableArrayList(array).count);
    return jsObservableArrayList(array).data[index];
}

bool prJsObservableArraySet(PrJsRealm* realm, PrJsObject* array, PrJsValue values) {
    PR_ASSERT(jsIsObservableArray(array));
    return jsObservableArraySet(realm, array, values);
}

PrJsObject* prJsObjectCreateOpaque(PrJsRealm* realm, const void* kind, void* PR_NULLABLE cell) {
    return jsApiObject(jsOpaqueCreate(realm, kind, cell != nullptr ? jsHostCellOf(cell) : nullptr));
}

PrJsObject* prJsObjectCreateProxy(PrJsRealm* realm, PrJsObject* target, PrJsObject* handler,
        PrJsObject* PR_NULLABLE standsFor) {
    JsObject* proxy = nullptr;
    bool ok = jsProxyCreate(realm, jsCellValue(target), jsCellValue(handler), &proxy);
    PR_ASSERT(ok);
    (void)ok;
    if (standsFor != nullptr) {
        PR_ASSERT(standsFor->objectClass == JsObjectClass_Wrapper);
        JsInternalObject* internal = jsAs<JsInternalObject>(proxy);
        internal->magic |= JsProxyFlag_StandsFor;
        internal->primitive = jsCellValue(standsFor);
    }
    jsScopeKeep(realm->heap, jsCellValue(proxy));
    return jsApiObject(proxy);
}

bool prJsReflect(PrJsRealm* realm, PrJsProxyTrap trap, const PrJsValue* PR_NULLABLE args, uint32_t argc, PrJsValue* out) {
    PrJsValue value = kJsUndefined;
    bool ok = jsReflect(realm, trap, args, argc, &value);
    return written(realm->heap, ok, value, out);
}

void* PR_NULLABLE prJsOpaqueCell(PrJsValue value, const void* kind) {
    JsObject* object = jsObjectOf(value);
    if (object == nullptr || object->objectClass != JsObjectClass_Proxy || !jsIsOpaque(object))
        return nullptr;
    const JsInternalObject* opaque = jsAs<JsInternalObject>(object);
    JsCell* cell = jsCellOf(opaque->primitive);
    if (opaque->opaqueKind != kind || cell == nullptr)
        return nullptr;
    return jsHostCellBytes(static_cast<JsHostCell*>(cell));
}

bool prJsValueToNumber(PrJsRealm* realm, PrJsValue value, double* out) {
    return jsToNumber(realm, value, out);
}

bool prJsValueToUint32(PrJsRealm* realm, PrJsValue value, uint32_t* out) {
    double number = 0;
    if (!jsToNumber(realm, value, &number))
        return false;
    *out = jsNumberToUint32(number);
    return true;
}

bool prJsValueToInt32(PrJsRealm* realm, PrJsValue value, int32_t* out) {
    return jsToInt32(realm, value, out);
}

bool prJsValueToBoolean(PrJsValue value) {
    return jsToBoolean(value);
}

bool prJsValueToObject(PrJsRealm* realm, PrJsValue value, PrJsObject** out) {
    JsObject* object = nullptr;
    bool ok = jsToObject(realm, value, &object);
    *out = ok ? jsApiObject(object) : nullptr;
    return written(realm->heap, ok, ok ? jsCellValue(object) : kJsUndefined, nullptr);
}

bool prJsValueToPrimitive(PrJsRealm* realm, PrJsValue value, PrJsPreferredType preferred, PrJsValue* out) {
    PrJsValue primitive = kJsUndefined;
    bool ok = jsToPrimitive(realm, value, preferred, &primitive);
    return written(realm->heap, ok, primitive, out);
}

bool prJsExceptionPending(const PrJsHeap* heap) {
    return heap->hasException;
}

PrJsValue prJsExceptionTake(PrJsHeap* heap) {
    if (heap->terminating && heap->depth != 0)
        return kJsUndefined;
    heap->terminating = false;
    return jsExceptionTake(heap);
}

bool prJsExceptionTerminates(const PrJsHeap* heap) {
    return heap->hasException && heap->terminating;
}

bool prJsHeapScriptRunning(const PrJsHeap* heap) {
    return heap->depth != 0;
}

bool prJsThrow(PrJsHeap* heap, PrJsValue value) {
    return jsThrowValue(heap, value);
}

bool prJsThrowError(PrJsRealm* realm, PrJsErrorKind kind, PrStringView message) {
    return jsThrow(realm, kind, message);
}

void prJsObjectDefineStack(PrJsRealm* realm, PrJsObject* object, PrStringView header) {
    jsDefineStack(realm->heap, object, header, nullptr);
}

PrStringView prJsObjectStack(PrJsHeap* heap, const PrJsObject* object) {
    const JsString* stack = jsObjectStack(heap, object);
    return stack != nullptr ? jsStringView(stack) : PrStringView{};
}

void prJsObjectSetStack(PrJsHeap* heap, PrJsObject* object, PrStringView stack) {
    jsSetStack(heap, object, jsStringFromText(heap, stack));
}

void prJsObjectSetHtmlDda(PrJsObject* object) {
    object->htmlDda = true;
}

bool prJsErrorLocation(PrJsRealm* realm, PrJsValue error, PrStringView* name, uint32_t* line) {
    const JsObject* object = jsObjectOf(error);
    const JsString* location = object != nullptr ? jsLocation(realm->heap, object) : nullptr;
    if (location == nullptr)
        return false;
    PrStringView text = jsStringView(location);
    uint32_t value = 0;
    size_t at = 0;
    while (at < text.size && text.data[at] >= '0' && text.data[at] <= '9')
        value = value * 10 + uint32_t(text.data[at++] - '0');
    *line = value;
    *name = at < text.size ? PrStringView{text.data + at + 1, text.size - at - 1} : PrStringView{};
    return true;
}

void prJsErrorSetLocation(PrJsRealm* realm, PrJsValue error, PrStringView name, uint32_t line) {
    if (JsObject* object = jsObjectOf(error))
        jsSetLocation(realm->heap, object, jsStringFromText(realm->heap, name), line);
}

// ---------------------------------------------------------------------------------------------------------------------
// Native functions

PrJsObject* prJsObjectCreateFunction(PrJsRealm* realm, PrStringView name, uint32_t length, PrJsNativeFn fn,
        void* PR_NULLABLE context) {
    JsNativeObject* function = jsNativeCreate(realm, name, length, nullptr);
    function->hostFn = fn;
    function->nativeContext = context;
    return jsApiObject(function);
}

void* PR_NULLABLE prJsFunctionHostContext(const PrJsObject* function, PrJsNativeFn fn) {
    if (function->objectClass != JsObjectClass_Native)
        return nullptr;
    const JsNativeObject* native = jsAs<JsNativeObject>(function);
    return native->hostFn == fn ? native->nativeContext : nullptr;
}

PrJsObject* prJsObjectCreateFunctionHolding(PrJsRealm* realm, PrStringView name, uint32_t length, PrJsNativeFn fn,
        void* PR_NULLABLE context, PrJsValue held) {
    JsNativeObject* function = jsNativeCreate(realm, name, length, nullptr);
    function->hostFn = fn;
    function->nativeContext = context;
    function->primitive = held;
    return jsApiObject(function);
}

PrJsObject* prJsObjectCreateConstructor(PrJsRealm* realm, PrStringView name, uint32_t length, PrJsNativeFn fn,
        void* PR_NULLABLE context, PrJsObject* prototype) {
    JsHeap* heap = realm->heap;
    PrJsObject* constructor = prJsObjectCreateFunction(realm, name, length, fn, context);
    constructor->isConstructor = true;
    jsDefineOwn(heap, constructor, jsKeyName(heap->namePrototype), jsCellValue(prototype), 0);
    jsDefineOwn(heap, prototype, jsKeyName(heap->nameConstructor), jsCellValue(constructor), JsPropertyFlag_Hidden);
    return constructor;
}

void prJsObjectDefineMembers(PrJsRealm* realm, PrJsObject* object, const PrJsMember* members, uint32_t count,
        void* PR_NULLABLE context) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    for (uint32_t i = 0; i < count; ++i) {
        const PrJsMember& member = members[i];
        if ((member.flags & PrJsMemberFlag_SecureContext) != 0 && realm->insecure)
            continue;
        switch (member.kind) {
            case PrJsMemberKind_Method: {
                PrJsObject* function = prJsObjectCreateFunction(realm, member.name, member.length, member.function, context);
                if ((member.flags & PrJsMemberFlag_RequiresArguments) != 0)
                    jsRequireArguments(function, member.length);
                if ((member.flags & PrJsMemberFlag_ReturnsPromise) != 0)
                    jsAs<JsNativeObject>(function)->returnsPromise = true;
                jsAs<JsNativeObject>(function)->crossOrigin = (member.flags & PrJsMemberFlag_CrossOrigin) != 0;
                prJsObjectDefine(heap, object, member.name, prJsObjectValue(function), member.attributes);
                break;
            }
            case PrJsMemberKind_Accessor: {
                PrRawString name = prRawStringCopy("get ");
                prRawStringAppend(&name, member.name);
                PrJsObject* getter = prJsObjectCreateFunction(realm, prRawStringView(&name), 0, member.function, context);
                jsAs<JsNativeObject>(getter)->handleGetter = member.handleGetter;
                jsAs<JsNativeObject>(getter)->crossOrigin = (member.flags & PrJsMemberFlag_CrossOrigin) != 0;
                jsAs<JsNativeObject>(getter)->getter = true;
                if ((member.flags & PrJsMemberFlag_ReturnsPromise) != 0)
                    jsAs<JsNativeObject>(getter)->returnsPromise = true;
                PrJsObject* setter = nullptr;
                if (member.setter != nullptr) {
                    prRawStringReset(&name);
                    name = prRawStringCopy("set ");
                    prRawStringAppend(&name, member.name);
                    setter = prJsObjectCreateFunction(realm, prRawStringView(&name), 1, member.setter, context);
                    jsAs<JsNativeObject>(setter)->crossOrigin = (member.flags & PrJsMemberFlag_CrossOriginSetter) != 0;
                }
                prRawStringReset(&name);
                prJsObjectDefineAccessor(heap, object, member.name, getter, setter, member.attributes);
                break;
            }
            case PrJsMemberKind_Intrinsic: {
                // The realm's own value, which no script has replaced, as members are defined before script runs.
                PrJsValue value = prJsUndefined();
                if (member.intrinsic == PrJsIntrinsic_ObjectPrototypeValueOf)
                    value = prJsObjectOwnProperty(heap, prJsRealmObjectPrototype(realm), "valueOf");
                if ((member.flags & PrJsMemberFlag_Symbol) != 0)
                    prJsObjectDefineSymbol(heap, object, member.symbol, value, member.attributes);
                else
                    prJsObjectDefine(heap, object, member.name, value, member.attributes);
                break;
            }
            default:
                prJsObjectDefine(heap, object, member.name, prJsNumber(member.number), member.attributes);
                break;
        }
    }
}

bool prJsCallIsConstruct(const PrJsCall* call) {
    return call->construct;
}

PrJsValue prJsCallHeld(const PrJsCall* call) {
    return call->callee->primitive;
}

PrJsValue prJsCallNewTarget(const PrJsCall* call) {
    return call->construct ? call->newTarget : kJsUndefined;
}

PrJsRealm* prJsCallRealm(const PrJsCall* call) {
    return static_cast<PrJsRealm*>(call->realm);
}

PrJsValue prJsCallThis(const PrJsCall* call) {
    return call->receiver;
}

uint32_t prJsCallArgCount(const PrJsCall* call) {
    return call->argc;
}

PrJsValue prJsCallArg(const PrJsCall* call, uint32_t index) {
    return jsArg(call, index);
}

PrJsRealm* prJsCallIncumbentRealm(const PrJsCall* call) {
    JsRealm* realm = call->heap->scriptRealm;
    return static_cast<PrJsRealm*>(realm != nullptr ? realm : call->realm);
}

PrJsRealm* prJsCallEntryRealm(const PrJsCall* call) {
    JsRealm* realm = call->heap->entryRealm;
    return static_cast<PrJsRealm*>(realm != nullptr ? realm : call->realm);
}

bool prJsCallReturn(PrJsCall* call, PrJsValue value) {
    call->result = value;
    return true;
}

PrJsValue prJsCallResult(const PrJsCall* call) {
    return call->result;
}

// ---------------------------------------------------------------------------------------------------------------------
// Host objects

void prJsRealmSetHostCallScope(PrJsRealm* realm, const PrJsHostCallScope* PR_NULLABLE scope) {
    realm->hostCallScope = scope != nullptr ? *scope : PrJsHostCallScope{};
}

void prJsHeapSetRejectionTracker(PrJsHeap* heap, PrJsRejectionFn PR_NULLABLE fn, void* PR_NULLABLE context) {
    heap->rejectionFn = fn;
    heap->rejectionContext = context;
}

void prJsHeapSetScriptEndFn(PrJsHeap* heap, PrJsScriptEndFn PR_NULLABLE fn, void* PR_NULLABLE context) {
    heap->scriptEndFn = fn;
    heap->scriptEndContext = context;
}

void prJsRealmEnqueueJob(PrJsRealm* realm, PrJsJobFn fn, PrJsJobFn PR_NULLABLE drop, void* PR_NULLABLE data) {
    jsEnqueueJob(realm->heap, {.realm = realm, .fn = hostJob, .hostFn = fn, .hostDrop = drop, .data = data});
}

void prJsRealmEnqueueCall(PrJsRealm* realm, PrJsValue function) {
    jsEnqueueJob(realm->heap, {.realm = realm, .fn = callJob, .values = {function, kJsUndefined, kJsUndefined}});
}

void prJsHeapSetEnqueueJobFn(PrJsHeap* heap, PrJsEnqueueJobFn PR_NULLABLE fn, void* PR_NULLABLE context) {
    PR_ASSERT(heap->jobsFirst == nullptr);
    heap->enqueueJobFn = fn;
    heap->enqueueJobContext = context;
}

PrJsRealm* PR_NULLABLE prJsJobRealm(const PrJsJob* job) {
    return job->heap != nullptr ? static_cast<PrJsRealm*>(job->realm) : nullptr;
}

PrJsJobKind prJsJobKind(const PrJsJob* job) {
    return job->kind;
}

void prJsJobRun(PrJsJob* job) {
    if (job->heap == nullptr) {
        prMemoryFree(job);
        return;
    }
    jsUnlinkJob(job);
    runJob(job);
}

void prJsJobDrop(PrJsJob* job) {
    if (job->heap != nullptr) {
        jsUnlinkJob(job);
        if (job->hostDrop != nullptr)
            job->hostDrop(job->data);
    }
    prMemoryFree(job);
}

bool prJsHeapRunJob(PrJsHeap* heap, PrJsRealm** realm) {
    PR_ASSERT(heap->enqueueJobFn == nullptr);
    JsJob* job = heap->jobsFirst;
    if (job == nullptr)
        return false;
    if (realm != nullptr)
        *realm = static_cast<PrJsRealm*>(job->realm);
    jsUnlinkJob(job);
    runJob(job);
    return true;
}

bool prJsHeapJobsQueued(const PrJsHeap* heap) {
    return heap->jobsFirst != nullptr;
}

void prJsHeapSetTimeoutFn(PrJsHeap* heap, PrJsTimeoutFn PR_NULLABLE fn, void* PR_NULLABLE context) {
    heap->timeoutFn = fn;
    heap->timeoutContext = context;
}

void prJsHeapRunTimeout(PrJsHeap* heap, uint64_t timeout) {
    jsAtomicsTimeout(heap, timeout);
}

void prJsHeapSetHostClearsKeptObjects(PrJsHeap* heap, bool clears) {
    heap->hostClearsKept = clears;
}

void prJsHeapClearKeptObjects(PrJsHeap* heap) {
    jsClearKeptObjects(heap);
}

// ---------------------------------------------------------------------------------------------------------------------
// Promises

PrJsObject* prJsObjectCreateDate(PrJsRealm* realm, double time) {
    return jsApiObject(jsDateCreate(realm, time));
}

bool prJsValueDateTime(PrJsValue value, double* out) {
    const JsObject* object = jsObjectOf(value);
    if (object == nullptr || object->objectClass != JsObjectClass_Date)
        return false;
    *out = jsNumberOf(jsAs<JsInternalObject>(object)->primitive);
    return true;
}

PrJsObject* prJsObjectCreateMap(PrJsRealm* realm) {
    return jsApiObject(jsCollectionCreate(realm, true));
}

PrJsObject* prJsObjectCreateSet(PrJsRealm* realm) {
    return jsApiObject(jsCollectionCreate(realm, false));
}

PrJsObject* prJsObjectCreateWeakMap(PrJsRealm* realm) {
    JsInternalObject* map =
        jsObjectCreateAs<JsInternalObject>(realm->heap, realm->weakMapPrototype, JsObjectClass_WeakMap);
    jsWeakCreate(realm->heap, map, JsWeakKind_Map);
    return jsApiObject(map);
}

uint32_t prJsCollectionSize(const PrJsObject* collection) {
    PR_ASSERT(isCollection(collection));
    return jsAs<JsInternalObject>(collection)->length;
}

bool prJsCollectionHas(const PrJsObject* collection, PrJsValue key, PrJsValue* PR_NULLABLE value) {
    if (collection->objectClass == JsObjectClass_WeakMap) {
        const JsWeak* weak = jsWeakOf(jsCellValue(const_cast<PrJsObject*>(collection)), JsObjectClass_WeakMap);
        JsCell* cell = jsWeakCellOf(key);
        uint32_t entry = cell != nullptr ? jsWeakFind(weak, cell) : kJsNone;
        if (value != nullptr)
            *value = entry == kJsNone ? kJsUndefined : weak->entries.data[entry].value;
        return entry != kJsNone;
    }
    PR_ASSERT(isCollection(collection));
    const JsEntry* entry = jsCollectionFind(jsAs<JsInternalObject>(collection), key);
    if (value != nullptr)
        *value = entry == nullptr ? kJsUndefined : entry->value;
    return entry != nullptr;
}

void prJsCollectionSet(PrJsObject* collection, PrJsValue key, PrJsValue value) {
    if (collection->objectClass == JsObjectClass_WeakMap) {
        JsWeak* weak = jsWeakOf(jsCellValue(collection), JsObjectClass_WeakMap);
        JsCell* cell = jsWeakCellOf(key);
        PR_ASSERT(cell != nullptr);
        uint32_t entry = jsWeakFind(weak, cell);
        if (entry == kJsNone) {
            jsWeakAdd(weak, cell, value, nullptr);
        } else {
            jsWriteBarrier(weak);
            weak->entries.data[entry].value = value;
        }
        return;
    }
    PR_ASSERT(isCollection(collection));
    jsCollectionSet(jsAs<JsInternalObject>(collection), key, value);
}

bool prJsCollectionDelete(PrJsObject* collection, PrJsValue key) {
    if (collection->objectClass == JsObjectClass_WeakMap) {
        JsWeak* weak = jsWeakOf(jsCellValue(collection), JsObjectClass_WeakMap);
        JsCell* cell = jsWeakCellOf(key);
        uint32_t entry = cell != nullptr ? jsWeakFind(weak, cell) : kJsNone;
        if (entry != kJsNone)
            jsWeakRemove(weak, entry);
        return entry != kJsNone;
    }
    PR_ASSERT(isCollection(collection));
    return jsCollectionDelete(jsAs<JsInternalObject>(collection), key);
}

void prJsCollectionClear(PrJsObject* collection) {
    PR_ASSERT(isCollection(collection));
    jsCollectionClear(jsAs<JsInternalObject>(collection));
}

bool prJsCollectionTakeFirst(PrJsObject* collection, PrJsValue* key, PrJsValue* PR_NULLABLE value) {
    JsInternalObject* internal = jsAs<JsInternalObject>(collection);
    JsEntry* first = jsCollectionFirst(internal);
    if (first == nullptr)
        return false;
    // What the collection no longer holds the current scope keeps, as for any value that the API gives.
    *key = first->key;
    jsScopeKeep(jsCellHeap(collection), *key);
    if (value != nullptr) {
        *value = first->value;
        jsScopeKeep(jsCellHeap(collection), *value);
    }
    jsCollectionDelete(internal, first->key);
    return true;
}

void prJsCollectionAssign(PrJsObject* collection, const PrJsValue* PR_NULLABLE keys,
        const PrJsValue* PR_NULLABLE values, uint32_t count) {
    PR_ASSERT(isCollection(collection));
    JsInternalObject* internal = jsAs<JsInternalObject>(collection);
    bool map = collection->objectClass == JsObjectClass_Map;
    // The entries whose keys stay, found by their keys, and then the others deleted.
    JsHashTable kept{};
    for (uint32_t k = 0; k < count; ++k) {
        if (const JsEntry* entry = jsCollectionFind(internal, keys[k]))
            kept.findOrInsert(uintptr_t(entry), 1);
    }
    for (JsEntry* entry = jsCollectionFirst(internal); entry != nullptr;) {
        JsEntry* next = jsEntryLive(entry->next);
        if (kept.find(uintptr_t(entry)) == kArrayMissing)
            jsCollectionDelete(internal, entry->key);
        entry = next;
    }
    kept.reset();
    for (uint32_t k = 0; k < count; ++k)
        jsCollectionSet(internal, keys[k], map ? values[k] : kJsUndefined);
}

PrJsObject* prJsObjectCreateCollectionIterator(PrJsRealm* realm, PrJsObject* collection, PrJsIterationKind kind) {
    PR_ASSERT(isCollection(collection));
    return jsApiObject(jsCollectionIterator(realm, jsAs<JsInternalObject>(collection), PrJsIterationKind(kind)));
}

bool prJsCollectionForEach(PrJsRealm* realm, PrJsObject* collection, PrJsValue callback, PrJsValue thisArg,
        PrJsValue receiver) {
    PR_ASSERT(isCollection(collection));
    return jsCollectionForEach(realm, jsAs<JsInternalObject>(collection), callback, thisArg, receiver);
}

PrJsObject* prJsObjectCreatePromise(PrJsRealm* realm) {
    return jsApiObject(jsPromiseCreate(realm));
}

bool prJsPromiseResolve(PrJsRealm* realm, PrJsObject* promise, PrJsValue resolution) {
    return jsPromiseResolve(realm, jsAs<JsInternalObject>(promise), resolution);
}

void prJsPromiseReject(PrJsRealm* realm, PrJsObject* promise, PrJsValue reason) {
    jsPromiseReject(realm, jsAs<JsInternalObject>(promise), reason);
}

void prJsPromiseMarkHandled(PrJsObject* promise) {
    jsPromiseMarkHandled(jsAs<JsInternalObject>(promise));
}

bool prJsPromiseIsHandled(const PrJsObject* promise) {
    return jsAs<JsInternalObject>(promise)->length != 0;
}

bool prJsPromiseFromValue(PrJsRealm* realm, PrJsValue value, PrJsObject* PR_NULLABLE* PR_NONNULL out) {
    JsInternalObject* promise = nullptr;
    bool ok = jsPromiseResolveValue(realm, value, &promise);
    *out = ok ? jsApiObject(promise) : nullptr;
    return ok;
}

void prJsPromiseThen(PrJsRealm* realm, PrJsObject* promise, PrJsValue onFulfilled, PrJsValue onRejected) {
    jsPromiseThen(realm, jsAs<JsInternalObject>(promise), onFulfilled, onRejected);
}

void prJsTracerVisit(PrJsTracer* tracer, PrJsValue value) {
    if (tracer->counting) {
        if (!jsIsUndefined(value))
            ++tracer->count;
        return;
    }
    jsMarkValue(tracer->heap, value);
}

void prJsTracerVisitHandle(PrJsTracer* tracer, const PrJsHostClass* hostClass, void* handle) {
    // A handle edge is no state: a new wrapper would report it too.
    if (!tracer->counting)
        jsReviveRootOf(tracer->heap, hostClass, handle);
}

void prJsSlotSet(PrJsHeap* heap, PrJsSlot* slot, PrJsValue value) {
    slot->value = value;
    // The slot's wrapper is not at hand for the write barrier, so a young value is kept for the next minor collection
    // itself, which promotes it: from then on, the wrapper's tracing reaches an old cell. While a full collection marks
    // in steps, any value is kept, for its final step, since the wrapper may have been traced already.
    JsCell* cell = jsCellOf(value);
    if (cell != nullptr && (!cell->old || heap->marking))
        heap->rememberedValues.push(cell);
}

bool prJsHeapOpaqueRootIsLive(const PrJsHeap* heap, const void* root) {
    return heap->liveRoots.find(uintptr_t(root)) != kArrayMissing;
}

void prJsRealmSetPrototype(PrJsRealm* realm, const PrJsHostClass* hostClass, PrJsObject* prototype) {
    uint32_t* index = realm->hostPrototypes.findOrInsert(uintptr_t(hostClass), realm->hostPrototypeObjects.count);
    if (*index == realm->hostPrototypeObjects.count) {
        realm->hostPrototypeObjects.push(prototype);
        realm->hostUnforgeables.push(nullptr);
        realm->hostUnforgeableShapes.push(nullptr);
    } else
        realm->hostPrototypeObjects.data[*index] = prototype;
}

void prJsRealmSetGlobalHandle(PrJsRealm* realm, const PrJsHostClass* hostClass, void* handle, PrJsGlobalFlags flags) {
    JsHeap* heap = realm->heap;
    realm->globalFlags = flags;
    PR_ASSERT(realm->global->objectClass == JsObjectClass_Plain);
    // The global object was made in a wrapper's cell, for this (jsObjectCreateLaidOut).
    realm->global->objectClass = JsObjectClass_Wrapper;
    JsWrapperObject* global = jsAs<JsWrapperObject>(realm->global);
    global->hostClass = hostClass;
    global->handle = handle;
    global->realm = realm;
    global->immutablePrototype = true; // webidl/#Global
    if (JsObject* prototype = jsHostPrototypeMade(realm, hostClass))
        jsObjectSetProto(realm->heap, global, prototype);
    if (hostClass->retainFn != nullptr)
        hostClass->retainFn(handle);
    if (hostClass->wrapperSlotFn != nullptr) {
        void** slot = hostClass->wrapperSlotFn(handle);
        PR_ASSERT(*slot == nullptr);
        *slot = global;
    } else {
        PR_ASSERT(heap->wrappers.find(uintptr_t(handle)) == kArrayMissing);
        *heap->wrappers.findOrInsert(uintptr_t(handle), 0) = heap->wrapperCells.count;
    }
    heap->wrapperCells.push(global);
}

PrJsObject* prJsWrap(PrJsRealm* realm, const PrJsHostClass* hostClass, void* handle) {
    JsHeap* heap = realm->heap;
    if (PrJsObject* found = prJsWrapperFind(static_cast<PrJsHeap*>(heap), hostClass, handle))
        return found;
    void** slot = hostClass->wrapperSlotFn != nullptr ? hostClass->wrapperSlotFn(handle) : nullptr;
    // A forwarding wrapper has neither a prototype nor a shape of its own, so that every read of it takes the generic
    // path to what it presents, and no property cache answers for it.
    bool forwarding = hostClass->presentsFn != nullptr;
    JsWrapperObject* object = jsObjectCreateAs<JsWrapperObject>(heap,
        forwarding ? nullptr : jsHostPrototypeMade(realm, hostClass),
        forwarding ? JsObjectClass_Forwarding : JsObjectClass_Wrapper);
    if (forwarding)
        object->shape = nullptr;
    object->hostClass = hostClass;
    object->handle = handle;
    object->realm = forwarding ? nullptr : realm;
    object->immutablePrototype = (hostClass->flags & PrJsHostClassFlag_ImmutablePrototype) != 0;
    if (!forwarding)
        takeUnforgeables(realm, object);
    if (hostClass->retainFn != nullptr)
        hostClass->retainFn(handle);
    if (slot != nullptr)
        *slot = object;
    else
        *heap->wrappers.findOrInsert(uintptr_t(handle), 0) = heap->wrapperCells.count;
    heap->wrapperCells.push(object);
    return jsApiObject(object);
}

PrJsObject* PR_NULLABLE prJsWrapperFind(PrJsHeap* heap, const PrJsHostClass* hostClass, void* handle) {
    void** slot = hostClass->wrapperSlotFn != nullptr ? hostClass->wrapperSlotFn(handle) : nullptr;
    JsObject* object = nullptr;
    if (slot != nullptr) {
        object = static_cast<JsObject*>(*slot);
    } else {
        uint32_t found = heap->wrappers.find(uintptr_t(handle));
        if (found != kArrayMissing)
            object = heap->wrapperCells.data[heap->wrappers.values.data[found]];
    }
    if (object == nullptr)
        return nullptr;
    heap->scope.push(object);
    return jsApiObject(object);
}

void* PR_NULLABLE prJsWrapperHandle(const PrJsObject* object) {
    return JsWrapperObject::holds(object->objectClass) ? jsAs<JsWrapperObject>(object)->handle : nullptr;
}

void* PR_NULLABLE prJsValueHandle(PrJsValue value, const PrJsHostClass* hostClass) {
    bool indirect = false;
    JsWrapperObject* wrapper = wrapperOf(value, hostClass, &indirect);
    return wrapper != nullptr ? wrapper->handle : nullptr;
}

void* PR_NULLABLE prJsCallThisHandle(PrJsCall* call, const PrJsHostClass* hostClass) {
    PrJsValue receiver = call->receiver;
    if (receiver == kJsUndefined || receiver == kJsNull)
        receiver = prJsObjectValue(prJsRealmGlobal(prJsCallRealm(call)));
    bool indirect = false;
    JsWrapperObject* wrapper = wrapperOf(receiver, hostClass, &indirect);
    if (wrapper == nullptr) {
        jsThrow(call->realm, PrJsErrorKind_TypeError, "Illegal invocation");
        return nullptr;
    }
    // A wrapper that script reaches through another object may be another origin's
    // (webidl/#dfn-perform-a-security-check).
    if (indirect && (call->callee == nullptr || !call->callee->crossOrigin)) {
        for (const PrJsHostClass* at = wrapper->hostClass; at != nullptr; at = at->parent) {
            if (at->thisCheckFn != nullptr) {
                if (!at->thisCheckFn(wrapper->handle, static_cast<PrJsRealm*>(call->realm)))
                    return nullptr;
                break;
            }
        }
    }
    call->thisWrapper = wrapper;
    return wrapper->handle;
}

PrJsObject* prJsCallThisWrapper(const PrJsCall* call) {
    PR_ASSERT(call->thisWrapper != nullptr);
    return static_cast<PrJsObject*>(call->thisWrapper);
}

PrJsRealm* prJsWrapperRealm(const PrJsObject* wrapper) {
    return static_cast<PrJsRealm*>(jsAs<JsWrapperObject>(wrapper)->realm);
}

void prJsWrapperSetInternal(PrJsObject* wrapper, uint32_t index, PrJsValue value) {
    jsWriteBarrier(wrapper);
    RawArray<PrJsValue>& internals = jsAs<JsWrapperObject>(wrapper)->elements;
    while (internals.count <= index)
        internals.push(kJsUndefined);
    internals.data[index] = value;
}

PrJsValue prJsWrapperInternal(const PrJsObject* wrapper, uint32_t index) {
    const RawArray<PrJsValue>& internals = jsAs<JsWrapperObject>(wrapper)->elements;
    return index < internals.count ? internals.data[index] : kJsUndefined;
}

void* prJsCellCreate(PrJsHeap* heap, const PrJsCellClass* cellClass, size_t size) {
    JsHostCell* cell = static_cast<JsHostCell*>(jsAllocate(heap, JsCellKind_Host, sizeof(JsHostCell) + size));
    jsScopeRestore(heap, heap->scope.count - 1);
    cell->cellClass = cellClass;
    return jsHostCellBytes(cell);
}

void prJsScopeKeepCell(PrJsHeap* heap, void* cell) {
    heap->scope.push(jsHostCellOf(cell));
}

void prJsCellWritten(void* cell) {
    jsWriteBarrier(jsHostCellOf(cell));
}

void prJsTracerVisitCell(PrJsTracer* tracer, void* PR_NULLABLE cell) {
    if (cell == nullptr)
        return;
    if (tracer->counting) {
        ++tracer->count;
        return;
    }
    jsMarkCell(tracer->heap, jsHostCellOf(cell));
}

void prJsTracerVisitRealm(PrJsTracer* tracer, PrJsRealm* realm) {
    if (tracer->counting) {
        ++tracer->count;
        return;
    }
    jsMarkRealm(tracer->heap, realm);
}
